/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Camera tests
 *   Desktop Test Suite
 **********************************************************/
#include "../camera/picture.h"
#include "../camera/stream.h"
#include "peripheral.h"

#include <algorithm>
#include <array>
#include <baritem.capnp.h>
#include <baritem.rpc.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <camera.capnp.h>
#include <camera.rpc.h>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <device.capnp.h>
#include <device.rpc.h>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <spawn.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

// Cameras against the two tools/usb/cameras.py plays over QEMU's usb-redir: a color one that
// streams isochronously, as Motion JPEG and as YUYV, and an infrared one that streams in bulk. Each
// picture carries its count and known colors, so a picture put together from the wrong packets
// fails. Then packets are lost, the stream falls silent, and the camera is unplugged and plugged
// back in. Then two programs share the color camera through the camera service, which names them on
// the bar, `cam` takes a picture, and pictures are decoded as the Camera application decodes them.
// Runs where tools/run.py started them and named their control port in camport=. See
// drivers/camera.md.

namespace desktop::camera_test {
namespace {
using namespace std::chrono_literals;

constexpr int kReadyAttempts = 100;
constexpr auto kReadyInterval = 200ms;

// The colors of the bars, in the simulation's order, as luma and the chroma differences over
// video's range (BARS and limited in tools/usb/cameras.py), and as luma over the full range.
constexpr std::array<std::array<uint8_t, 3>, 8> kYuyvBars{{{180, 128, 128},
                                                           {161, 43, 141},
                                                           {131, 156, 43},
                                                           {112, 72, 57},
                                                           {83, 183, 197},
                                                           {64, 99, 211},
                                                           {34, 211, 114},
                                                           {16, 128, 128}}};
constexpr std::array<uint8_t, 8> kGrayBars{191, 169, 134, 112, 79, 57, 22, 0};
constexpr unsigned kCounterCells = 16;

struct Picture {
  uint32_t length = 0;
  uint64_t time = 0;
  uint64_t sequence = 0;
  std::span<const uint8_t> bytes;
};

// The count a picture of luma samples `step` bytes apart carries, or nothing when its bars are not
// the ones expected.
std::optional<uint32_t> countOf(std::span<const uint8_t> bytes, uint32_t width, uint32_t height,
                                uint32_t step) {
  if (bytes.size() != size_t{width} * height * step) {
    return std::nullopt;
  }
  auto row = [&](uint32_t at) { return bytes.subspan(size_t{at} * width * step, width * step); };
  auto barWidth = width / kGrayBars.size();
  for (uint32_t at : {0u, height / 3, (height * 3 / 4) - 1}) {
    for (size_t bar = 0; bar < kGrayBars.size(); ++bar) {
      auto sample = row(at).subspan(((bar * barWidth) + (barWidth / 2 & ~1u)) * step);
      bool right = (step == 1)
                       ? (sample[0] == kGrayBars[bar])
                       : ((sample[0] == kYuyvBars[bar][0]) && (sample[1] == kYuyvBars[bar][1]) &&
                          (sample[3] == kYuyvBars[bar][2]));
      if (!right) {
        return std::nullopt;
      }
    }
  }
  // Every row of the counter says the same, which one put together from two pictures does not.
  std::optional<uint32_t> count;
  for (uint32_t at = height * 3 / 4; at < height; ++at) {
    uint32_t value = 0;
    for (unsigned cell = 0; cell < kCounterCells; ++cell) {
      auto cellWidth = width / kCounterCells;
      auto luma = row(at)[((cell * cellWidth) + (cellWidth / 2 & ~1u)) * step];
      value = (value << 1) | (luma > 128);
    }
    if (count && (*count != value)) {
      return std::nullopt;
    }
    count = value;
  }
  return count;
}

// Whether a Motion JPEG picture is whole: each row of its blocks ends in a restart marker, which
// count round from zero to seven.
bool wholeJpeg(std::span<const uint8_t> bytes, uint32_t height) {
  while (!bytes.empty() && !bytes.back()) {
    bytes = bytes.first(bytes.size() - 1);
  }
  if ((bytes.size() < 4) || (bytes[0] != 0xff) || (bytes[1] != 0xd8) ||
      (bytes[bytes.size() - 2] != 0xff) || (bytes.back() != 0xd9)) {
    return false;
  }
  uint32_t restarts = 0;
  for (size_t at = 2; at + 1 < bytes.size(); ++at) {
    if ((bytes[at] == 0xff) && (bytes[at + 1] >= 0xd0) && (bytes[at + 1] <= 0xd7)) {
      if ((bytes[at + 1] & 7u) != (restarts & 7u)) {
        return false;
      }
      ++restarts;
    }
  }
  return restarts == (height / 8) - 1;
}

base::Async<bool> pause(base::Executor &executor, std::chrono::milliseconds time) {
  auto timer = base::Timer::create();
  timer.setAfter(time);
  (void)co_await base::Awaitable(executor, timer.handle());
  co_return true;
}

// Ends a connection whose picture is 20 seconds late, which fails the check that waits for it
// rather than the run.
struct Patience {
  bool closed = false;
  unsigned seconds = 0;
  std::shared_ptr<base::rpc::Client> transport;
};

base::Task runPatience(base::Executor &executor, std::shared_ptr<Patience> patience) {
  while (!patience->closed && (++patience->seconds < 20)) {
    (void)co_await pause(executor, 1s);
  }
  patience->transport->stop();
}

// A connection to one camera's driver.
class Camera {
public:
  Camera(base::Executor &executor, base::Channel channel)
      : patience_(std::make_shared<Patience>()),
        transport_(std::make_shared<base::rpc::Client>(executor, std::move(channel),
                                                       rpc::CameraDevice::kInterfaceId)),
        client(*transport_) {
    transport_->start();
    patience_->transport = transport_;
    executor.spawn(runPatience(executor, patience_));
  }
  ~Camera() {
    // Closed rather than stopped, since runPatience holds it for up to a second more.
    patience_->closed = true;
    transport_->close();
  }
  Camera(const Camera &) = delete;
  Camera &operator=(const Camera &) = delete;

  base::Async<SystemCallError> start(uint16_t format, uint32_t interval) {
    patience_->seconds = 0;
    auto request = client.startRequest();
    request.setFormat(format);
    request.setInterval(interval);
    auto started = co_await request.send();
    if (!started.ok()) {
      co_return started.status();
    }
    pages_ = started.handles.pages.take();
    frameSize_ = started.results().getFrameSize();
    frames_ = started.results().getFrames();
    interval_ = started.results().getInterval();
    auto size = (size_t{frameSize_} * frames_ + 0xfff) & ~size_t{0xfff};
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
    view_ = reinterpret_cast<const uint8_t *>(mapping_.map(pages_, size, MemoryPermissions::kRead));
    co_return SystemCallError::kSuccess;
  }

  // The next picture, or why there is none.
  base::Async<SystemCallError> next(Picture &picture) {
    patience_->seconds = 0;
    auto taken = co_await client.nextFrameRequest().send();
    if (!taken.ok()) {
      co_return taken.status();
    }
    auto results = taken.results();
    if ((results.getFrame() >= frames_) || (results.getLength() > frameSize_)) {
      co_return SystemCallError::kInvalid;
    }
    picture = {results.getLength(), results.getTime(), results.getSequence(),
               std::span(view_ + (size_t{results.getFrame()} * frameSize_), results.getLength())};
    co_return SystemCallError::kSuccess;
  }

  uint32_t interval() const { return interval_; }

private:
  std::shared_ptr<Patience> patience_;
  std::shared_ptr<base::rpc::Client> transport_;
  base::Pageset pages_;
  base::Vmar mapping_;
  const uint8_t *view_ = nullptr;
  uint32_t frameSize_ = 0;
  uint32_t frames_ = 0;
  uint32_t interval_ = 0;

public:
  rpc::CameraDevice::Client client;
};

class Test {
public:
  Test(base::Executor &executor, bluetooth_test::Peripheral &simulation)
      : executor_(executor), simulation_(simulation) {}

  base::Task run();
  int failures() const { return failures_; }

private:
  void fail(const char *what) {
    base::logError("Cameras: %s.", what);
    ++failures_;
  }
  void fail(const char *what, SystemCallError status) {
    base::logError("Cameras: %s: %ld.", what, static_cast<long>(status));
    ++failures_;
  }
  bool steer(const std::string &command) {
    auto answer = simulation_.ask(command);
    if (!answer.starts_with("ok")) {
      base::logError("Cameras: the simulation answered \"%s\" with \"%s\".", command.c_str(),
                     answer.c_str());
      ++failures_;
      return false;
    }
    return true;
  }

  base::Async<std::unique_ptr<Camera>> find(std::string_view identity, int attempts);
  base::Async<bool> stream(Camera &camera, const char *what, uint16_t format, uint32_t interval,
                           unsigned pictures, const std::function<bool(const Picture &)> &right,
                           unsigned forgiven = 0);
  base::Async<bool> useColor();
  base::Async<bool> useInfrared();
  base::Async<bool> unplug();

  base::Executor &executor_;
  bluetooth_test::Peripheral &simulation_;
  int failures_ = 0;
};

// The camera that says it is `identity`, once its driver has bound it.
base::Async<std::unique_ptr<Camera>> Test::find(std::string_view identity, int attempts) {
  auto service = co_await base::openService(executor_, "devices");
  if (!service.ok()) {
    co_return nullptr;
  }
  base::rpc::Client transport(executor_, service.handles.service.take(),
                              rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(transport);
  transport.start();
  std::unique_ptr<Camera> found;
  for (int attempt = 0; !found && (attempt < attempts); ++attempt) {
    if (attempt) {
      (void)co_await pause(executor_, kReadyInterval);
    }
    auto request = registry.describeRequest();
    request.setClass("camera");
    auto described = co_await request.send();
    if (!described.ok()) {
      continue;
    }
    for (auto device : described.results().getDevices()) {
      auto open = registry.openRequest();
      open.setName(device.getName());
      auto opened = co_await open.send();
      if (!opened.ok()) {
        continue;
      }
      auto camera = std::make_unique<Camera>(executor_, opened.handles.device.take());
      auto info = co_await camera->client.infoRequest().send();
      if (info.ok() && (info.results().getIdentity() == identity.data())) {
        found = std::move(camera);
        break;
      }
    }
  }
  transport.stop();
  co_return std::move(found);
}

// On a busy build machine QEMU falls behind the simulation and drops packets without telling the
// guest, as no controller does. The driver knows an uncompressed picture they were in by its
// length, and takes one in Motion JPEG for whole.
constexpr unsigned kForgivenJpegs = 3;

// Starts a format and reads `pictures` of it, each of which has to be `right`, but for as many as
// are `forgiven`, and later than the one before.
base::Async<bool> Test::stream(Camera &camera, const char *what, uint16_t format, uint32_t interval,
                               unsigned pictures, const std::function<bool(const Picture &)> &right,
                               unsigned forgiven) {
  if (auto status = co_await camera.start(format, interval); status != SystemCallError::kSuccess) {
    fail(what, status);
    co_return false;
  }
  if (camera.interval() / 100 != interval / 100) {
    fail("the camera chose another interval than the one it lists");
  }
  uint64_t first = 0;
  Picture last;
  for (unsigned index = 0; index < pictures; ++index) {
    Picture picture;
    if (auto status = co_await camera.next(picture); status != SystemCallError::kSuccess) {
      fail(what, status);
      co_return false;
    }
    if (!right(picture)) {
      base::logWarning("Cameras: %s: picture %llu, of %u bytes, is wrong.", what,
                       static_cast<unsigned long long>(picture.sequence), picture.length);
      if (!forgiven--) {
        fail("too many pictures are wrong");
        co_return false;
      }
    }
    // Pictures that arrived while the machine was busy may be taken from the controller at once,
    // and then have the same time.
    if (index && ((picture.sequence <= last.sequence) || (picture.time < last.time))) {
      base::logError("Cameras: %s: picture %llu at %llu us came after %llu at %llu us.", what,
                     static_cast<unsigned long long>(picture.sequence),
                     static_cast<unsigned long long>(picture.time),
                     static_cast<unsigned long long>(last.sequence),
                     static_cast<unsigned long long>(last.time));
      fail("a picture came out of order");
      co_return false;
    }
    first = index ? first : picture.time;
    last = picture;
  }
  base::logInfo("Cameras: %s: %u pictures over %llu ms, sequence to %llu.", what, pictures,
                static_cast<unsigned long long>((last.time - first) / 1000),
                static_cast<unsigned long long>(last.sequence));
  co_return true;
}

base::Async<bool> Test::useColor() {
  auto camera = co_await find("usb:1209:ca01:01", kReadyAttempts);
  if (!camera) {
    fail("the color camera did not appear");
    co_return false;
  }
  auto info = co_await camera->client.infoRequest().send();
  if (!info.ok()) {
    fail("info failed", info.status());
    co_return false;
  }
  auto about = info.results();
  if (about.getInfrared() || (std::string_view(about.getName().cStr()) != "Simulated Camera")) {
    base::logError("Cameras: the color camera is \"%s\"%s.", about.getName().cStr(),
                   about.getInfrared() ? ", infrared" : "");
    ++failures_;
  }
  std::optional<uint16_t> jpeg;
  std::optional<uint16_t> yuyv;
  for (uint16_t index = 0; index < about.getFormats().size(); ++index) {
    auto format = about.getFormats()[index];
    if ((format.getEncoding() == ::CameraEncoding::MJPEG) && (format.getWidth() == 1280) &&
        (format.getHeight() == 720)) {
      jpeg = index;
    }
    if ((format.getEncoding() == ::CameraEncoding::YUYV) && (format.getWidth() == 320) &&
        (format.getHeight() == 240)) {
      yuyv = index;
    }
  }
  if (!jpeg || !yuyv || (about.getFormats().size() != 3)) {
    fail("the color camera lists other formats than it has");
    co_return false;
  }

  auto rightYuyv = [](const Picture &picture) {
    return countOf(picture.bytes, 320, 240, 2).has_value();
  };
  auto rightJpeg = [](const Picture &picture) { return wholeJpeg(picture.bytes, 720); };
  if (!co_await stream(*camera, "YUYV", *yuyv, 33333, 30, rightYuyv)) {
    co_return false;
  }

  // A second connection waits for the first to stop.
  auto other = co_await find("usb:1209:ca01:01", 1);
  if (!other) {
    fail("the camera would not open twice");
    co_return false;
  }
  if (auto status = co_await other->start(*yuyv, 33333); status != SystemCallError::kBusy) {
    fail("two connections streamed at once", status);
  }
  (void)co_await camera->client.stopRequest().send();
  if (!simulation_.ask("color state").starts_with("ok idle")) {
    fail("the camera kept streaming once stopped");
  }
  if (!co_await stream(*other, "Motion JPEG", *jpeg, 33333, 30, rightJpeg, kForgivenJpegs)) {
    co_return false;
  }

  // Lost packets cost the pictures they were in, and no other. Tried again for the packets QEMU
  // drops itself.
  for (unsigned attempt = 0; steer("color lose 400"); ++attempt) {
    auto whole = true;
    for (int index = 0; index < 30; ++index) {
      Picture picture;
      if (auto status = co_await other->next(picture); status != SystemCallError::kSuccess) {
        fail("the stream ended when packets were lost", status);
        co_return false;
      }
      whole = whole && rightJpeg(picture);
    }
    if (whole) {
      break;
    }
    if (attempt == kForgivenJpegs) {
      fail("pictures with lost packets were delivered");
      break;
    }
  }

  // A camera that stops sending is started again.
  if (steer("color silence")) {
    for (int index = 0; index < 10; ++index) {
      Picture picture;
      if (auto status = co_await other->next(picture); status != SystemCallError::kSuccess) {
        fail("the stream did not start again after a silence", status);
        co_return false;
      }
    }
  }

  // Closing the connection stops it too.
  other.reset();
  for (int attempt = 0;; ++attempt) {
    if (simulation_.ask("color state").starts_with("ok idle")) {
      break;
    }
    if (attempt == 50) {
      fail("the camera kept streaming once its connection closed");
      break;
    }
    (void)co_await pause(executor_, 100ms);
  }
  co_return true;
}

base::Async<bool> Test::useInfrared() {
  auto camera = co_await find("usb:1209:ca02:01", kReadyAttempts);
  if (!camera) {
    fail("the infrared camera did not appear");
    co_return false;
  }
  auto info = co_await camera->client.infoRequest().send();
  if (!info.ok() || !info.results().getInfrared() || (info.results().getFormats().size() != 1)) {
    fail("the infrared camera does not say what it is");
    co_return false;
  }
  co_return co_await stream(*camera, "luma", 0, 66666, 15, [](const Picture &picture) {
    return countOf(picture.bytes, 320, 240, 1).has_value();
  });
}

// Taking the camera away ends the stream, and one plugged back in works.
base::Async<bool> Test::unplug() {
  auto camera = co_await find("usb:1209:ca01:01", 1);
  if (!camera) {
    fail("the color camera is gone");
    co_return false;
  }
  if (auto status = co_await camera->start(0, 33333); status != SystemCallError::kSuccess) {
    fail("the camera would not start again", status);
    co_return false;
  }
  Picture picture;
  auto status = co_await camera->next(picture);
  if ((status != SystemCallError::kSuccess) || !steer("color unplug")) {
    fail("no picture before the camera was unplugged", status);
    co_return false;
  }
  for (int index = 0; (index < 100) && (status == SystemCallError::kSuccess); ++index) {
    status = co_await camera->next(picture);
  }
  if ((status != SystemCallError::kCanceled) && (status != SystemCallError::kPeerClosed)) {
    fail("unplugging the camera did not end its stream", status);
  }
  camera.reset();
  if (!steer("color plug")) {
    co_return false;
  }
  camera = co_await find("usb:1209:ca01:01", kReadyAttempts);
  if (!camera) {
    fail("the camera did not come back when it was plugged in");
    co_return false;
  }
  co_return co_await stream(
      *camera, "Motion JPEG after plugging in", 0, 33333, 5,
      [](const Picture &picture) { return wholeJpeg(picture.bytes, 720); }, kForgivenJpegs);
}

base::Task Test::run() {
  if (co_await useColor()) {
    (void)co_await unplug();
  }
  (void)co_await useInfrared();
  executor_.stop();
}

// The camera service, with the connection the Camera application and `cam` make to it.
class ServiceTest {
public:
  ServiceTest(base::Executor &executor, bluetooth_test::Peripheral &simulation)
      : executor_(executor), simulation_(simulation) {}

  base::Task run() {
    (void)co_await share();
    executor_.stop();
  }
  int failures() const { return failures_; }

private:
  void fail(const char *what, SystemCallError status = SystemCallError::kSuccess) {
    base::logError("Camera service: %s (%ld).", what, static_cast<long>(status));
    ++failures_;
  }

  base::Async<bool> share();
  base::Async<bool> readRight(camera::Stream &stream, unsigned pictures);
  base::Async<bool> showsOnBar(bool used);
  void decode(const camera::Format &format, std::span<const uint8_t> bytes);
  void takePhoto();

  base::Executor &executor_;
  bluetooth_test::Peripheral &simulation_;
  int failures_ = 0;
};

// The luma in the middle of each bar, and the count, of a picture drawn as a window shows it.
std::optional<uint32_t> drawnCount(const std::vector<uint8_t> &luma, const camera::Format &format,
                                   const std::array<uint8_t, 8> &bars, bool mirrored) {
  auto at = [&](uint32_t row, uint32_t column) {
    return luma[size_t{row} * format.width + (mirrored ? format.width - 1 - column : column)];
  };
  auto barWidth = format.width / static_cast<uint32_t>(bars.size());
  for (uint32_t bar = 0; bar < bars.size(); ++bar) {
    if (std::abs(at(format.height / 3, bar * barWidth + barWidth / 2) - bars[bar]) > 2) {
      return std::nullopt;
    }
  }
  uint32_t count = 0;
  for (uint32_t cell = 0; cell < kCounterCells; ++cell) {
    auto width = format.width / kCounterCells;
    count = (count << 1) | (at(format.height * 7 / 8, cell * width + width / 2) > 128);
  }
  return count;
}

// Decodes a Motion JPEG picture without Huffman tables, plain and mirrored, and saves it as a file
// that has them.
void ServiceTest::decode(const camera::Format &format, std::span<const uint8_t> bytes) {
  std::vector<uint8_t> luma(size_t{format.width} * format.height);
  std::vector<uint8_t> chroma(luma.size() / 2);
  camera::Planes planes{luma.data(), format.width, chroma.data(), format.width};
  if (!camera::draw(format, bytes, planes, false)) {
    fail("a Motion JPEG picture could not be decoded");
    return;
  }
  auto plain = drawnCount(luma, format, kGrayBars, false);
  auto yellow = size_t{format.height / 6} * format.width + (format.width * 3 / 16 & ~1u);
  if (!plain || (std::abs(chroma[yellow] - 32) > 2) || (std::abs(chroma[yellow + 1] - 143) > 2)) {
    fail("a decoded picture is not the one the camera sent");
  }
  if (!camera::draw(format, bytes, planes, true) ||
      (drawnCount(luma, format, kGrayBars, true) != plain)) {
    fail("a mirrored picture is not the one the camera sent");
  }
  auto file = camera::encode(format, bytes);
  constexpr std::array<uint8_t, 2> kTables{0xff, 0xc4};
  if (std::ranges::search(file, kTables).empty() || !camera::draw(format, file, planes, false) ||
      (drawnCount(luma, format, kGrayBars, false) != plain)) {
    fail("a saved picture is not the one the camera sent");
  }
}

base::Async<bool> ServiceTest::readRight(camera::Stream &stream, unsigned pictures) {
  for (unsigned index = 0; index < pictures; ++index) {
    camera::Picture picture;
    if (auto status = co_await stream.next(picture); status != SystemCallError::kSuccess) {
      fail("a program was given no picture", status);
      co_return false;
    }
    auto step = (stream.format().encoding == camera::Encoding::kGray) ? 1u : 2u;
    if (!countOf(picture.bytes, stream.format().width, stream.format().height, step)) {
      fail("a program was given a wrong picture");
      co_return false;
    }
  }
  co_return true;
}

// Whether the bar names this program for its use of a camera, or once it stops, goes on to say
// nothing.
base::Async<bool> ServiceTest::showsOnBar(bool used) {
  auto channel = co_await base::openService(executor_, "bar.camera");
  if (!channel.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor_, channel.handles.service.take(),
                              rpc::BarItem::kInterfaceId);
  rpc::BarItem::Client item(transport);
  transport.start();
  auto right = false;
  uint64_t generation = 0;
  for (int attempt = 0; !right && (attempt < 10); ++attempt) {
    auto request = item.stateRequest();
    request.setSince(generation);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      break;
    }
    generation = answered.results().getGeneration();
    auto state = answered.results().getState();
    right = used ? (state.getShown() &&
                    std::string_view(state.getTooltip().cStr()).ends_with("in use by TestSuite"))
                 : !state.getShown();
  }
  transport.stop();
  co_return right;
}

// `cam photo`, which is another program.
void ServiceTest::takePhoto() {
  std::string file = "/tmp/camera-test.jpg";
  std::vector<std::string> words{"cam", "photo", file, "--camera", "Simulated Camera"};
  std::vector<char *> arguments;
  for (auto &word : words) {
    arguments.push_back(word.data());
  }
  arguments.push_back(nullptr);
  char *environment[] = {const_cast<char *>("PATH=/Desktop/Tools"), nullptr};
  pid_t child = -1;
  int status = -1;
  if (posix_spawnp(&child, "cam", nullptr, nullptr, arguments.data(), environment) ||
      (waitpid(child, &status, 0) != child) || !WIFEXITED(status) || WEXITSTATUS(status)) {
    fail("cam could not take a photo");
    return;
  }
  struct stat about{};
  if (stat(file.c_str(), &about) || (about.st_size < 1024)) {
    fail("cam saved no photo");
  }
  (void)unlink(file.c_str());
}

base::Async<bool> ServiceTest::share() {
  camera::Stream first(executor_);
  camera::Stream second(executor_);
  if (auto status = co_await first.open(); status != SystemCallError::kSuccess) {
    fail("the camera service would not open", status);
    co_return false;
  }
  if (auto status = co_await second.open(); status != SystemCallError::kSuccess) {
    fail("the camera service would not open twice", status);
    co_return false;
  }

  // The service lists a camera once it has asked it what it is.
  uint32_t generation = 0;
  std::vector<camera::Camera> cameras;
  while (cameras.size() < 2) {
    if (auto status = co_await first.list(generation, cameras);
        status != SystemCallError::kSuccess) {
      fail("the cameras could not be listed", status);
      co_return false;
    }
  }
  auto color = std::ranges::find(cameras, std::string("Simulated Camera"), &camera::Camera::name);
  if ((color == cameras.end()) || (color->identity != "usb:1209:ca01:01") || color->infrared ||
      (std::ranges::count(cameras, true, &camera::Camera::infrared) != 1)) {
    fail("the cameras are not the two there are");
    co_return false;
  }
  auto yuyv = camera::choose(color->formats, 320, 240);
  auto jpeg = camera::choose(color->formats);
  if (!yuyv || !jpeg || (color->formats[*jpeg].width != 1280)) {
    fail("the camera lists other formats than it has");
    co_return false;
  }

  // The second program asks for another format and is given the one the first started.
  auto started = co_await first.start(*color, *yuyv);
  auto joined = co_await second.start(*color, *jpeg);
  if ((started != SystemCallError::kSuccess) || (joined != SystemCallError::kSuccess) ||
      (second.format().encoding != camera::Encoding::kYuyv)) {
    fail("two programs could not share a camera",
         (started != SystemCallError::kSuccess) ? started : joined);
    co_return false;
  }
  if (!co_await readRight(first, 5) || !co_await readRight(second, 5)) {
    co_return false;
  }
  if (!co_await showsOnBar(true)) {
    fail("the bar does not name the program using a camera");
  }

  // One leaving leaves the other its pictures, and the last stops the camera.
  (void)co_await second.stop();
  if (!co_await readRight(first, 10)) {
    co_return false;
  }
  (void)co_await first.stop();
  if (!simulation_.ask("color state").starts_with("ok idle")) {
    fail("the camera went on without a program using it");
  }

  if (auto status = co_await second.start(*color, *jpeg); status != SystemCallError::kSuccess) {
    fail("a program could not start a camera again", status);
    co_return false;
  }
  camera::Picture picture;
  if (auto status = co_await second.next(picture); status == SystemCallError::kSuccess) {
    decode(second.format(), picture.bytes);
  } else {
    fail("no Motion JPEG picture came", status);
  }

  // A program may ask for another camera without waiting for its last to stop. The first program
  // has this one going, so there is nothing to wait for before the pictures come.
  auto infrared = std::ranges::find(cameras, true, &camera::Camera::infrared);
  if (auto status = co_await first.start(*infrared, 0); status != SystemCallError::kSuccess) {
    fail("the infrared camera would not start", status);
    co_return false;
  }
  auto leaving = second.stop();
  auto moving = second.start(*infrared, 0);
  auto left = co_await leaving;
  auto moved = co_await moving;
  if ((left != SystemCallError::kSuccess) || (moved != SystemCallError::kSuccess)) {
    fail("a program could not go from one camera to another",
         (left != SystemCallError::kSuccess) ? left : moved);
    co_return false;
  }
  if (!co_await readRight(second, 5) || !co_await readRight(first, 5)) {
    co_return false;
  }
  (void)co_await second.stop();
  (void)co_await first.stop();
  takePhoto();
  if (!co_await showsOnBar(false)) {
    fail("the bar shows a camera nothing uses");
  }
  co_return true;
}
} // namespace
} // namespace desktop::camera_test

int useCameras() {
  using namespace desktop;
  auto port = base::commandLineOption("camport");
  if (!port) {
    base::logInfo("Skipping the cameras: tools/run.py did not start any.");
    return 0;
  }
  bluetooth_test::Peripheral simulation(static_cast<uint16_t>(atoi(port->c_str())));
  if (!simulation.valid()) {
    base::logError("Cameras: the simulation at port %s did not answer.", port->c_str());
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  camera_test::Test test(executor, simulation);
  executor.spawn(test.run());
  executor.run();
  executor.drain();
  return test.failures() ? 1 : 0;
}

int useCameraService() {
  using namespace desktop;
  auto port = base::commandLineOption("camport");
  if (!port) {
    return 0;
  }
  bluetooth_test::Peripheral simulation(static_cast<uint16_t>(atoi(port->c_str())));
  base::Executor executor;
  if (!simulation.valid() || !executor.valid()) {
    return 1;
  }
  camera_test::ServiceTest test(executor, simulation);
  executor.spawn(test.run());
  executor.run();
  executor.drain();
  return test.failures() ? 1 : 0;
}
