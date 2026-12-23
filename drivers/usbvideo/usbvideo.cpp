/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB camera driver
 *   Desktop Drivers
 **********************************************************/
#include "../usb/client.h"
#include "frames.h"
#include "uvc.h"

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <camera.capnp.h>
#include <camera.rpc.h>
#include <chrono>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <usb.capnp.h>
#include <usb.rpc.h>
#include <vector>

// A camera of the USB Video Class. The driver binds a streaming interface, so a device with a color
// and an infrared sensor is two cameras, negotiates a format with it, and puts together the
// pictures it streams. See drivers/camera.md.
namespace desktop::usb_video {
namespace {
constexpr size_t kPageSize = 0x1000;

// Requests to an interface (UVC 1.5, 4.1), and the streaming interface's controls (4.3).
constexpr uint8_t kSetInterface = 0x21;
constexpr uint8_t kGetInterface = 0xa1;
constexpr uint8_t kSetCurrent = 0x01;
constexpr uint8_t kGetCurrent = 0x81;
constexpr uint16_t kProbeControl = 0x01 << 8;
constexpr uint16_t kCommitControl = 0x02 << 8;

constexpr uint8_t kEndpointIn = 0x80;
constexpr unsigned kTransferIsochronous = 1;
constexpr unsigned kTransferBulk = 2;

// Where pictures go: one the client reads, one being put together, and two waiting, so a client
// that is late by a picture misses none.
constexpr uint32_t kFrames = 4;

// The stream's blocks (usb.capnp's startStream): how long one lasts at a high-speed camera's packet
// every 125 us, how many wait for this driver, and a bulk transfer's most.
constexpr uint32_t kBlockPackets = 32;
constexpr uint32_t kBlocks = 16;
constexpr uint32_t kBulkTransfer = 64 * 1024;

// How often a stream is looked at, how long it may go without a picture before it is started again,
// and how many times in a row before it is given up. Some cameras take a second to send the first.
constexpr auto kCheckInterval = std::chrono::seconds(1);
constexpr unsigned kChecksWithoutPicture = 3;
constexpr unsigned kRestarts = 3;

const char *nameOf(Encoding encoding) {
  switch (encoding) {
  case Encoding::kMjpeg:
    return "Motion JPEG";
  case Encoding::kYuyv:
    return "YUYV";
  case Encoding::kNv12:
    return "NV12";
  case Encoding::kGray:
    return "luma";
  }
  return "";
}

::CameraEncoding wire(Encoding encoding) {
  switch (encoding) {
  case Encoding::kYuyv:
    return ::CameraEncoding::YUYV;
  case Encoding::kNv12:
    return ::CameraEncoding::NV12;
  case Encoding::kGray:
    return ::CameraEncoding::GRAY;
  case Encoding::kMjpeg:
    break;
  }
  return ::CameraEncoding::MJPEG;
}

// The most an endpoint moves in a service interval (UsbEndpoint's fields; USB 2.0, 5.6.3, and a
// SuperSpeed companion's count).
uint32_t intervalBytes(::UsbEndpoint::Reader endpoint) {
  return endpoint.getBytesPerInterval()
             ? endpoint.getBytesPerInterval()
             : uint32_t{endpoint.getMaxPacketSize()} * (endpoint.getMult() + 1u);
}

class Camera : public FrameSink {
public:
  Camera(base::Executor &executor, std::string node)
      : executor_(executor), node_(std::move(node)), usb_(executor), changes_(executor),
        arrived_(executor) {}

  // Reads what the interface describes. False declines it.
  base::Async<bool> open(base::Channel transport);

  // Starts the stream for `client`, or answers why it did not.
  base::Async<SystemCallError> start(const void *client, const Format &format, uint32_t interval);

  // Stops it, if it is `client`'s.
  base::Async<bool> stop(const void *client);

  // Stops the camera while the machine sleeps, and starts it again after.
  base::Async<bool> suspend();
  base::Async<bool> resume();

  // The device is gone.
  void remove();

  struct Taken {
    SystemCallError status = SystemCallError::kSuccess;
    uint32_t frame = 0;
    uint32_t length = 0;
    uint64_t time = 0;
    uint64_t sequence = 0;
  };
  base::Async<Taken> next(const void *client);

  uint8_t *begin() override;
  void finish(size_t length, bool whole) override;

  const std::string &node() const { return node_; }
  const std::string &name() const { return name_; }
  const std::string &identity() const { return identity_; }
  bool infrared() const { return infrared_; }
  const std::vector<Format> &formats() const { return stream_.formats; }
  bool gone() const { return gone_; }

  uint32_t interval() const { return interval_ / 10; }
  size_t frameSize() const { return frameSize_; }
  base::Pageset pages() const {
    return pages_.pages.duplicate(PagesetRights::kRead | PagesetRights::kDuplicate |
                                  PagesetRights::kTransfer);
  }

private:
  struct Endpoint {
    uint8_t address = 0;
    unsigned type = 0;
    uint32_t packet = 0;
  };

  // The stream itself, with changes_ held: begin() negotiates and starts it, end() stops it.
  base::Async<SystemCallError> beginStream();
  base::Async<bool> endStream();
  base::Async<bool> negotiate(Probe &agreed);
  base::Async<bool> probe(uint8_t request, uint16_t control);
  base::Async<SystemCallError> select(const Probe &agreed, Endpoint &endpoint);

  base::Task reading(uint64_t run);
  base::Task watching(uint64_t client);
  void fail(SystemCallError status);

  base::Executor &executor_;
  std::string node_;
  usb::Usb usb_;
  usb::Staging control_;

  std::string name_;
  std::string identity_;
  bool infrared_ = false;
  uint16_t version_ = 0;
  uint8_t interface_ = 0;
  StreamingInterface stream_;
  std::vector<Setting> settings_;
  Endpoint bulk_;

  // What the client asked for. `client_` is whose stream it is, null with none, and `clients_`
  // counts them, for a watch left from the one before to see it is over.
  const void *client_ = nullptr;
  uint64_t clients_ = 0;
  Format format_;
  uint32_t interval_ = 0;
  SystemCallError failed_ = SystemCallError::kSuccess;

  // Held while the stream starts or stops.
  base::AsyncMutex changes_;
  bool suspended_ = false;
  bool gone_ = false;

  // The stream running, if one is: which run it is, where its blocks are, and what puts its
  // pictures together.
  bool running_ = false;
  uint64_t runs_ = 0;
  Endpoint endpoint_;
  usb::Staging blocks_;
  uint32_t blockSize_ = 0;
  uint32_t largestPayload_ = 0;
  std::unique_ptr<FrameAssembler> assembler_;

  // The pictures.
  struct Ready {
    uint32_t frame = 0;
    uint32_t length = 0;
    uint64_t time = 0;
    uint64_t sequence = 0;
  };
  usb::Staging pages_;
  size_t frameSize_ = 0;
  std::deque<uint32_t> free_;
  std::deque<Ready> ready_;
  std::optional<uint32_t> lent_;
  uint32_t filling_ = 0;
  uint64_t blockTime_ = 0;
  uint64_t fillingSince_ = 0;
  uint64_t sequence_ = 0;
  bool waiting_ = false;
  base::Waiters arrived_;

  // For the log: what became of the pictures since the client started.
  uint64_t whole_ = 0;
  uint64_t broken_ = 0;
  uint64_t skipped_ = 0;
  uint64_t lostPackets_ = 0;
  uint64_t droppedBlocks_ = 0;
};

base::Async<bool> Camera::open(base::Channel transport) {
  usb_.open(std::move(transport));
  auto information = co_await usb_.client().infoRequest().send();
  if (!information.ok()) {
    co_return false;
  }
  auto interface = information.results().getInterface();
  auto vendor = interface.getDeviceVendor();
  auto product = interface.getDeviceProduct();
  interface_ = interface.getInterfaceNumber();
  auto descriptors = interface.getDescriptors();
  if ((interface.getInterfaceClass() != kClassVideo) ||
      (interface.getInterfaceSubclass() != kSubclassStreaming) ||
      !parseStreaming({descriptors.begin(), descriptors.size()}, stream_) ||
      stream_.formats.empty()) {
    base::logInfo("Declining %s: USB %04x:%04x describes no pictures this driver takes.",
                  node_.c_str(), vendor, product);
    co_return false;
  }

  // An isochronous camera has its endpoint in every setting but 0, with more bandwidth in each; a
  // bulk one has it in setting 0.
  for (auto setting : interface.getAlternateSettings()) {
    for (auto endpoint : setting.getEndpoints()) {
      auto type = endpoint.getAttributes() & 3u;
      if (!(endpoint.getAddress() & kEndpointIn) ||
          (stream_.endpoint && (endpoint.getAddress() != stream_.endpoint))) {
        continue;
      }
      if (type == kTransferIsochronous) {
        settings_.push_back({setting.getNumber(), intervalBytes(endpoint)});
      } else if ((type == kTransferBulk) && !setting.getNumber()) {
        bulk_ = {endpoint.getAddress(), type, endpoint.getMaxPacketSize()};
      }
    }
  }
  if (settings_.empty() && !bulk_.address) {
    base::logWarning("Declining %s: USB %04x:%04x has no video endpoint.", node_.c_str(), vendor,
                     product);
    co_return false;
  }

  // The control interface that lists this one says which version of the class they speak. It comes
  // before its streaming interfaces. Only its description is read, which leaves it to be opened
  // again for another of them.
  for (int number = interface_ - 1; (number >= 0) && !version_; --number) {
    auto request = usb_.client().openInterfaceRequest();
    request.setNumber(static_cast<uint8_t>(number));
    auto opened = co_await request.send();
    if (!opened.ok()) {
      continue;
    }
    usb::Usb other(executor_);
    other.open(opened.handles.device.take());
    auto described = co_await other.client().infoRequest().send();
    if (!described.ok()) {
      continue;
    }
    auto candidate = described.results().getInterface();
    auto bytes = candidate.getDescriptors();
    ControlInterface control;
    if ((candidate.getInterfaceClass() == kClassVideo) &&
        (candidate.getInterfaceSubclass() == kSubclassControl) &&
        parseControl({bytes.begin(), bytes.size()}, control) &&
        (std::find(control.streaming.begin(), control.streaming.end(), interface_) !=
         control.streaming.end())) {
      version_ = control.version;
    }
  }
  if (!version_) {
    base::logWarning("Declining %s: no control interface of USB %04x:%04x has it.", node_.c_str(),
                     vendor, product);
    co_return false;
  }

  try {
    control_.create(kPageSize);
  } catch (const std::exception &thrown) {
    base::logError("Declining %s: no memory for its requests (%s).", node_.c_str(), thrown.what());
    co_return false;
  }
  infrared_ = std::all_of(stream_.formats.begin(), stream_.formats.end(),
                          [](const Format &format) { return format.infrared; });
  name_ = co_await usb_.productName(control_);

  // Linux's gadgets and many cameras give the product's name twice, as "Name: Name".
  if (auto colon = name_.find(": ");
      (colon != std::string::npos) && (name_.substr(0, colon) == name_.substr(colon + 2))) {
    name_.resize(colon);
  }
  if (name_.empty()) {
    name_ = "USB Camera";
  }
  char identity[32];
  snprintf(identity, sizeof(identity), "usb:%04x:%04x:%02x", vendor, product, interface_);
  identity_ = identity;

  auto allow = usb_.client().allowSuspendRequest();
  allow.setAllowed(true);
  (void)co_await allow.send();

  base::logInfo("Took %s: \"%s\", USB %04x:%04x, UVC %x.%02x%s, %s, %zu format(s).", node_.c_str(),
                name_.c_str(), vendor, product, version_ >> 8, version_ & 0xff,
                infrared_ ? ", infrared" : "", bulk_.address ? "bulk" : "isochronous",
                stream_.formats.size());
  for (const auto &format : stream_.formats) {
    base::logDebug("%s: format %u.%u is %ux%u %s, up to %u bytes, %zu interval(s) from %u us.",
                   node_.c_str(), format.formatIndex, format.frameIndex, format.width,
                   format.height, nameOf(format.encoding), format.largest, format.intervals.size(),
                   format.intervals.front() / 10);
  }
  for (const auto &setting : settings_) {
    base::logDebug("%s: setting %u moves %u bytes an interval.", node_.c_str(), setting.number,
                   setting.bytes);
  }
  co_return true;
}

base::Async<bool> Camera::probe(uint8_t request, uint16_t control) {
  auto length = probeLength(version_);
  auto set = request == kSetCurrent;
  auto answer = co_await usb_.control(set ? kSetInterface : kGetInterface, request, control,
                                      interface_, &control_, length);

  // Some cameras speak an older version than they say, and answer with its shorter control.
  if (!answer.ok() || (answer.transferred < 26)) {
    base::logWarning("%s: request %02x of control %x failed: status %u, %u byte(s).", node_.c_str(),
                     request, control >> 8, static_cast<unsigned>(answer.status),
                     answer.transferred);
    co_return false;
  }
  co_return true;
}

// Asks for the format, is told what the camera makes of it, and agrees (UVC 1.5, 4.3.1.1.1).
base::Async<bool> Camera::negotiate(Probe &agreed) {
  memset(control_.memory, 0, kPageSize);
  std::span<uint8_t> bytes(control_.memory, probeLength(version_));
  writeProbe(bytes, {format_.formatIndex, format_.frameIndex, interval_, 0, 0});
  if (!(co_await probe(kSetCurrent, kProbeControl)) ||
      !(co_await probe(kGetCurrent, kProbeControl)) || !readProbe(bytes, agreed)) {
    co_return false;
  }
  if ((agreed.formatIndex != format_.formatIndex) || (agreed.frameIndex != format_.frameIndex)) {
    base::logWarning("%s answered format %u.%u when asked for %u.%u.", node_.c_str(),
                     agreed.formatIndex, agreed.frameIndex, format_.formatIndex,
                     format_.frameIndex);
    co_return false;
  }
  if (!(co_await probe(kSetCurrent, kCommitControl))) {
    co_return false;
  }
  interval_ = agreed.interval ? agreed.interval : interval_;
  co_return true;
}

// Selects the setting whose endpoint carries the stream. The controller refuses one the bus has no
// bandwidth left for.
base::Async<SystemCallError> Camera::select(const Probe &agreed, Endpoint &endpoint) {
  if (bulk_.address) {
    endpoint = bulk_;
    co_return SystemCallError::kSuccess;
  }
  auto status = SystemCallError::kNotReady;
  for (const auto &setting : chooseSettings(settings_, agreed.largestPayload)) {
    auto request = usb_.client().selectAlternateRequest();
    request.setSetting(setting.number);
    auto selected = co_await request.send();
    if (!selected.ok()) {
      status = (selected.status() == SystemCallError::kCanceled) ? SystemCallError::kCanceled
                                                                 : SystemCallError::kNotReady;
      if (status == SystemCallError::kCanceled) {
        break;
      }
      continue;
    }
    for (auto candidate : selected.results().getInterface().getEndpoints()) {
      if (((candidate.getAttributes() & 3u) == kTransferIsochronous) &&
          (candidate.getAddress() & kEndpointIn)) {
        endpoint = {candidate.getAddress(), kTransferIsochronous, setting.bytes};
        co_return SystemCallError::kSuccess;
      }
    }
  }
  co_return status;
}

base::Async<SystemCallError> Camera::beginStream() {
  Probe agreed;
  if (!(co_await negotiate(agreed))) {
    co_return gone_ ? SystemCallError::kCanceled : SystemCallError::kNotReady;
  }
  auto status = co_await select(agreed, endpoint_);
  if (status != SystemCallError::kSuccess) {
    base::logWarning("%s: no setting carries %u bytes an interval (%u).", node_.c_str(),
                     agreed.largestPayload, static_cast<unsigned>(status));
    co_return status;
  }

  largestPayload_ = agreed.largestPayload;
  blockSize_ = (endpoint_.type == kTransferBulk)
                   ? bulkTransferSize(agreed.largestPayload, endpoint_.packet, kBulkTransfer)
                   : endpoint_.packet * kBlockPackets;
  try {
    if (blocks_.size < size_t{blockSize_} * kBlocks) {
      blocks_ = {};
      blocks_.create(size_t{blockSize_} * kBlocks);
    }
  } catch (const std::exception &) {
    co_return SystemCallError::kNoMemory;
  }

  // Whatever picture was being put together ended with the last stream.
  free_.clear();
  for (uint32_t frame = 0; frame < kFrames; ++frame) {
    auto held =
        (lent_ == frame) || std::any_of(ready_.begin(), ready_.end(),
                                        [&](const Ready &one) { return one.frame == frame; });
    if (!held) {
      free_.push_back(frame);
    }
  }
  assembler_ = std::make_unique<FrameAssembler>(*this, frameSize_, format_.exactSize());

  auto request = usb_.client().startStreamRequest();
  request.setEndpoint(endpoint_.address);
  request.setBlockSize(blockSize_);
  request.setBlocks(kBlocks);
  request.handles.buffer = blocks_.pages.duplicate();
  auto started = co_await request.send();
  if (!started.ok()) {
    base::logWarning("%s: its stream did not start (%u).", node_.c_str(),
                     static_cast<unsigned>(started.status()));
    co_return started.status();
  }
  running_ = true;
  base::logInfo("%s sends %ux%u %s at %.1f pictures a second, %u bytes %s.", node_.c_str(),
                format_.width, format_.height, nameOf(format_.encoding), 10'000'000.0 / interval_,
                agreed.largestPayload,
                (endpoint_.type == kTransferBulk) ? "a payload" : "an interval at most");
  executor_.spawn(reading(++runs_));
  co_return SystemCallError::kSuccess;
}

base::Async<bool> Camera::endStream() {
  if (!running_) {
    co_return true;
  }
  running_ = false;
  ++runs_;
  auto stop = usb_.client().stopStreamRequest();
  stop.setEndpoint(endpoint_.address);
  (void)co_await stop.send();
  if (gone_) {
    co_return false;
  }

  // Setting 0 has no bandwidth, and selecting it stops the camera. A bulk one stops as its endpoint
  // is cleared, as Linux's uvcvideo and Windows' driver tell it to.
  if (endpoint_.type == kTransferBulk) {
    co_return co_await usb_.clearHalt(endpoint_.address);
  }
  auto request = usb_.client().selectAlternateRequest();
  request.setSetting(0);
  co_return (co_await request.send()).ok();
}

base::Async<SystemCallError> Camera::start(const void *client, const Format &format,
                                           uint32_t interval) {
  auto held = co_await changes_.lock();
  if (gone_) {
    co_return SystemCallError::kCanceled;
  }
  if (client_) {
    co_return (client_ == client) ? SystemCallError::kInvalid : SystemCallError::kBusy;
  }

  format_ = format;
  interval_ = format.nearest(interval);
  frameSize_ = (format.capacity() + kPageSize - 1) & ~(kPageSize - 1);
  pages_ = {};
  ready_.clear();
  lent_.reset();
  try {
    pages_.create(frameSize_ * kFrames);
  } catch (const std::exception &) {
    co_return SystemCallError::kNoMemory;
  }

  auto wake = usb_.client().allowSuspendRequest();
  (void)co_await wake.send();
  sequence_ = whole_ = broken_ = skipped_ = lostPackets_ = droppedBlocks_ = 0;
  failed_ = SystemCallError::kSuccess;

  // While the machine sleeps the camera waits to be started by resume.
  auto status = suspended_ ? SystemCallError::kSuccess : co_await beginStream();
  if (status != SystemCallError::kSuccess) {
    auto allow = usb_.client().allowSuspendRequest();
    allow.setAllowed(true);
    (void)co_await allow.send();
    co_return status;
  }
  client_ = client;
  executor_.spawn(watching(++clients_));
  co_return SystemCallError::kSuccess;
}

base::Async<bool> Camera::stop(const void *client) {
  auto held = co_await changes_.lock();
  if (!client_ || (client_ != client)) {
    co_return false;
  }
  client_ = nullptr;
  ++clients_;
  arrived_.notify();
  (void)co_await endStream();
  assembler_.reset();
  pages_ = {};
  auto allow = usb_.client().allowSuspendRequest();
  allow.setAllowed(true);
  (void)co_await allow.send();
  base::logInfo("%s stopped after %llu picture(s): %llu whole, %llu broken, %llu not taken, %llu "
                "packet(s) lost, %llu block(s) dropped.",
                node_.c_str(), static_cast<unsigned long long>(sequence_),
                static_cast<unsigned long long>(whole_), static_cast<unsigned long long>(broken_),
                static_cast<unsigned long long>(skipped_),
                static_cast<unsigned long long>(lostPackets_),
                static_cast<unsigned long long>(droppedBlocks_));
  co_return true;
}

base::Async<bool> Camera::suspend() {
  auto held = co_await changes_.lock();
  suspended_ = true;
  co_return co_await endStream();
}

base::Async<bool> Camera::resume() {
  auto held = co_await changes_.lock();
  suspended_ = false;
  if (client_ && !gone_ && (failed_ == SystemCallError::kSuccess)) {
    auto status = co_await beginStream();
    if (status != SystemCallError::kSuccess) {
      fail(status);
    }
  }
  co_return true;
}

void Camera::remove() {
  gone_ = true;
  running_ = false;
  ++runs_;
  ++clients_;
  arrived_.notify();
}

// The client's stream is over, though the client has not stopped it.
void Camera::fail(SystemCallError status) {
  failed_ = status;
  arrived_.notify();
}

base::Task Camera::reading(uint64_t run) {
  while (running_ && (run == runs_)) {
    auto request = usb_.client().nextBlockRequest();
    request.setEndpoint(endpoint_.address);
    auto block = co_await request.send();
    if (!running_ || (run != runs_)) {
      break;
    }

    // The watch starts it again: a stall or a transfer error, since nothing else ends it here.
    if (!block.ok()) {
      if (block.status() != SystemCallError::kCanceled) {
        base::logWarning("%s: its stream ended (%u).", node_.c_str(),
                         static_cast<unsigned>(block.status()));
      }
      break;
    }

    auto results = block.results();
    blockTime_ = results.getTime();
    if (results.getDropped()) {
      droppedBlocks_ += results.getDropped();
      assembler_->lost();
    }
    const auto *bytes = blocks_.memory + size_t{results.getBlock()} * blockSize_;
    for (auto packet : results.getPackets()) {
      if (packet.getLost()) {
        ++lostPackets_;
        assembler_->lost();
        continue;
      }
      std::span<const uint8_t> data(bytes, packet.getLength());
      bytes += packet.getLength();
      if (endpoint_.type == kTransferBulk) {
        assembler_->bulk(data, blockSize_, largestPayload_);
      } else {
        assembler_->payload(data);
      }
    }
  }
}

// Starts a stream that has sent no whole picture for a while again, as a camera that lost its place
// or a controller that missed the end of its transfers needs.
base::Task Camera::watching(uint64_t client) {
  auto timer = base::Timer::create();
  uint64_t seen = 0;
  unsigned without = 0;
  unsigned restarts = 0;
  for (;;) {
    timer.setAfter(kCheckInterval);
    (void)co_await base::Awaitable(executor_, timer.handle());
    if ((client != clients_) || (failed_ != SystemCallError::kSuccess)) {
      break;
    }
    if (suspended_ || (whole_ != seen)) {
      restarts = (whole_ != seen) ? 0 : restarts;
      seen = whole_;
      without = 0;
      continue;
    }
    if (++without < kChecksWithoutPicture) {
      continue;
    }
    without = 0;

    auto held = co_await changes_.lock();
    if ((client != clients_) || suspended_) {
      continue;
    }
    if (++restarts > kRestarts) {
      base::logError("%s stopped sending pictures.", node_.c_str());
      (void)co_await endStream();
      fail(SystemCallError::kTimedOut);
      break;
    }
    base::logWarning(
        "%s has sent no picture for %lld s (%llu broken, %llu packet(s) lost); starting "
        "it again.",
        node_.c_str(), static_cast<long long>((kCheckInterval * kChecksWithoutPicture).count()),
        static_cast<unsigned long long>(broken_), static_cast<unsigned long long>(lostPackets_));
    (void)co_await endStream();
    auto status = co_await beginStream();
    if (status != SystemCallError::kSuccess) {
      fail(status);
      break;
    }
  }
}

// Every place is free, lent or ready but the one filling, so with none free the oldest picture not
// yet taken gives way.
uint8_t *Camera::begin() {
  if (free_.empty()) {
    free_.push_back(ready_.front().frame);
    ready_.pop_front();
    ++skipped_;
  }
  filling_ = free_.front();
  free_.pop_front();
  fillingSince_ = blockTime_;
  return pages_.memory + size_t{filling_} * frameSize_;
}

void Camera::finish(size_t length, bool whole) {
  auto sequence = sequence_++;
  if (!whole) {
    ++broken_;
    free_.push_front(filling_);
    return;
  }
  ++whole_;
  ready_.push_back({filling_, static_cast<uint32_t>(length), fillingSince_, sequence});
  arrived_.notify();
}

base::Async<Camera::Taken> Camera::next(const void *client) {
  if (!client_ || (client_ != client)) {
    co_return Taken{SystemCallError::kInvalid};
  }
  if (waiting_) {
    co_return Taken{SystemCallError::kNotReady};
  }
  if (lent_) {
    free_.push_back(*std::exchange(lent_, {}));
  }

  waiting_ = true;
  while (!gone_ && (client_ == client) && ready_.empty() &&
         (failed_ == SystemCallError::kSuccess)) {
    co_await arrived_;
  }
  waiting_ = false;
  if (gone_ || (client_ != client)) {
    co_return Taken{SystemCallError::kCanceled};
  }
  if (ready_.empty()) {
    co_return Taken{failed_};
  }
  auto ready = ready_.front();
  ready_.pop_front();
  lent_ = ready.frame;
  co_return Taken{SystemCallError::kSuccess, ready.frame, ready.length, ready.time, ready.sequence};
}

// One connection to a camera.
class Session : public rpc::CameraDevice::Service {
public:
  Session(base::Executor &executor, Camera &camera, base::Channel channel)
      : executor_(executor), camera_(camera), server_(executor, std::move(channel), *this) {
    server_.onEnded([](void *self) { static_cast<Session *>(self)->ended(); }, this);
    server_.start();
  }

  base::rpc::Handled info(InfoContext context) override {
    auto results = context.results();
    results.setName(camera_.name().c_str());
    results.setIdentity(camera_.identity().c_str());
    results.setInfrared(camera_.infrared());
    auto listed = results.initFormats(static_cast<unsigned>(camera_.formats().size()));
    unsigned at = 0;
    for (const auto &format : camera_.formats()) {
      auto entry = listed[at++];
      entry.setEncoding(wire(format.encoding));
      entry.setWidth(format.width);
      entry.setHeight(format.height);
      entry.setBt709(format.bt709 && (format.encoding != Encoding::kMjpeg));
      entry.setFullRange((format.encoding == Encoding::kMjpeg) ||
                         (format.encoding == Encoding::kGray));
      auto intervals = entry.initIntervals(static_cast<unsigned>(format.intervals.size()));
      for (unsigned index = 0; index < format.intervals.size(); ++index) {
        intervals.set(index, format.intervals[index] / 10);
      }
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled start(StartContext context) override {
    auto index = context.params().getFormat();
    if (index >= camera_.formats().size()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto status =
        co_await camera_.start(this, camera_.formats()[index], context.params().getInterval());
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.handles.pages = camera_.pages();
    context.results().setFrameSize(static_cast<uint32_t>(camera_.frameSize()));
    context.results().setFrames(kFrames);
    context.results().setInterval(camera_.interval());
    context.reply();
    co_return;
  }

  base::rpc::Handled nextFrame(NextFrameContext context) override {
    auto taken = co_await camera_.next(this);
    if (taken.status != SystemCallError::kSuccess) {
      context.fail(taken.status);
      co_return;
    }
    context.results().setFrame(taken.frame);
    context.results().setLength(taken.length);
    context.results().setTime(taken.time);
    context.results().setSequence(taken.sequence);
    context.reply();
    co_return;
  }

  base::rpc::Handled stop(StopContext context) override {
    if (!(co_await camera_.stop(this))) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    context.reply();
    co_return;
  }

  bool finished() const { return stopped_ && server_.finished() && server_.idle(); }

private:
  void ended() { executor_.spawn(close()); }

  // A client that went leaves the camera on.
  base::Task close() {
    (void)co_await camera_.stop(this);
    stopped_ = true;
  }

  base::Executor &executor_;
  Camera &camera_;
  rpc::CameraDevice::Server server_;
  bool stopped_ = false;
};

struct BoundCamera : rpc::DeviceProvider::Service {
  BoundCamera(base::Executor &executor, std::string name)
      : executor(executor), camera(executor, std::move(name)) {}

  base::Channel serve() {
    auto pair = base::Channel::create();
    server = std::make_unique<rpc::DeviceProvider::Server>(executor, std::move(pair.first), *this);
    server->start();
    return std::move(pair.second);
  }

  base::rpc::Handled connect(ConnectContext context) override {
    if (camera.gone()) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    std::erase_if(sessions, [](const auto &session) { return session->finished(); });
    sessions.push_back(
        std::make_unique<Session>(executor, camera, context.paramHandles.client.take()));
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    camera.remove();
    context.reply();
    co_return;
  }

  base::rpc::Handled suspend(SuspendContext context) override {
    (void)co_await camera.suspend();
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    (void)co_await camera.resume();
    context.reply();
    co_return;
  }

  base::Executor &executor;
  Camera camera;
  std::unique_ptr<rpc::DeviceProvider::Server> server;
  std::vector<std::unique_ptr<Session>> sessions;
};

class UsbVideo : public rpc::DriverProvider::Service {
public:
  explicit UsbVideo(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    std::string name = context.params().getDevice().getName().cStr();
    auto bound = std::make_unique<BoundCamera>(executor_, std::move(name));
    if (!(co_await bound->camera.open(context.paramHandles.transport.take()))) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.handles.provider = bound->serve();
    context.reply();
    bound_.push_back(std::move(bound));
    co_return;
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<BoundCamera>> bound_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, UsbVideo &driver)
      : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  UsbVideo &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::usb_video

int main(int, char *[], char *[]) {
  using namespace desktop;

  auto provider = base::providerChannel();
  if (!provider.isValid()) {
    base::logWarning("Not started as a service.");
    return 1;
  }

  base::Executor executor;
  if (!executor.valid()) {
    base::logWarning("Could not create an executor.");
    return 1;
  }

  usb_video::UsbVideo driver(executor);
  usb_video::ProviderImplementation answering(executor, driver);
  rpc::Provider::Server server(executor, base::Channel(provider), answering);
  server.start();

  executor.run();

  base::logError("Executor returned unexpectedly.");
  return 1;
}
