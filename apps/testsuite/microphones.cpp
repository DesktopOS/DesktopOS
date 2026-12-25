/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Microphone tests
 *   Desktop Test Suite
 **********************************************************/
#include "../microphone/recording.h"

#include <algorithm>
#include <audio.capnp.h>
#include <audio.rpc.h>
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
#include <chrono>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <functional>
#include <memory>
#include <microphones.capnp.h>
#include <microphones.rpc.h>
#include <spawn.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

// Recording, where tools/run.py gave the sound device a microphone (audiotest=recording): what a
// driver answers, and that its periods come in order and at the rate asked for. Then two programs
// share a microphone through the microphone service, which names them on the bar, is muted, and
// gives `mic` a file. See drivers/audio.md#recording and services/microphones.md.
namespace desktop::microphone_test {
namespace {
using namespace std::chrono_literals;

constexpr uint32_t kFrameBytes = 4;

// A connection to a recording device's driver.
class Recorder {
public:
  Recorder(base::Executor &executor, base::Channel channel)
      : transport_(executor, std::move(channel), rpc::AudioInput::kInterfaceId),
        client(transport_) {
    transport_.start();
  }
  ~Recorder() { transport_.stop(); }

  base::Async<SystemCallError> start(const char *input, uint32_t rate, uint32_t frames) {
    auto request = client.startRequest();
    request.setInput(input);
    request.setSampleRate(rate);
    request.setPeriodFrames(frames);
    auto started = co_await request.send();
    if (!started.ok()) {
      co_return started.status();
    }
    pages_ = started.handles.pages.take();
    placeSize_ = started.results().getPlaceSize();
    places_ = started.results().getPlaces();
    if ((placeSize_ < frames * kFrameBytes) || (places_ < 2) ||
        (size_t{placeSize_} * places_ > pages_.size())) {
      co_return SystemCallError::kUnexpected;
    }
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, pages_.size());
    view_ = reinterpret_cast<const uint8_t *>(
        mapping_.map(pages_, pages_.size(), MemoryPermissions::kRead));
    co_return SystemCallError::kSuccess;
  }

private:
  base::rpc::Client transport_;
  base::Pageset pages_;
  base::Vmar mapping_;
  const uint8_t *view_ = nullptr;
  uint32_t placeSize_ = 0, places_ = 0;

public:
  rpc::AudioInput::Client client;
};

class Test {
public:
  explicit Test(base::Executor &executor) : executor_(executor) {}
  base::Task run();
  int failures() const { return failures_; }

private:
  void check(bool okay, const char *what) {
    if (!okay) {
      base::logError("Microphones: %s.", what);
      ++failures_;
    }
  }
  void check(SystemCallError status, SystemCallError expected, const char *what) {
    if (status != expected) {
      base::logError("Microphones: %s: %ld.", what, static_cast<long>(status));
      ++failures_;
    }
  }
  base::Async<bool> pause(std::chrono::milliseconds time) {
    auto timer = base::Timer::create();
    timer.setAfter(time);
    (void)co_await base::Awaitable(executor_, timer.handle());
    co_return true;
  }
  base::Async<bool> useDevices();
  base::Async<bool> useDevice(rpc::DeviceRegistry::Client &registry, const std::string &name);
  base::Async<bool> follow(Recorder &recorder, uint32_t rate, uint32_t frames, unsigned periods);
  base::Async<bool> share();
  base::Async<bool> hear(microphone::Recording &recording, const microphone::Format &format,
                         unsigned periods);
  base::Async<bool> bar(const std::function<bool(::BarItem::State::Reader)> &right);
  void recordFile();

  base::Executor &executor_;
  int failures_ = 0;
};

// Takes `periods` periods, which have to follow one another, and to take about as long as they
// say they are.
base::Async<bool> Test::follow(Recorder &recorder, uint32_t rate, uint32_t frames,
                               unsigned periods) {
  uint64_t first = 0, expected = 0, time = 0;
  for (unsigned index = 0; index < periods; ++index) {
    auto taken = co_await recorder.client.nextRequest().send();
    if (!taken.ok()) {
      check(taken.status(), SystemCallError::kSuccess, "a period did not come");
      co_return false;
    }
    auto period = taken.results();
    check(period.getFrames() == frames, "a period has another length than was asked for");
    // A busy build machine may keep the guest from running for longer than the driver keeps.
    check(period.getPosition() >= expected, "a period came out of order");
    check(!index || (period.getTime() > time), "a period was taken before the one it follows");
    first = index ? first : period.getTime();
    time = period.getTime();
    expected = period.getPosition() + frames;
  }
  auto lasted = time - first, should = uint64_t{expected - frames} * 1'000'000 / rate;
  base::logInfo("Microphones: %u periods of %u frames took %llu us of an expected %llu.", periods,
                frames, static_cast<unsigned long long>(lasted),
                static_cast<unsigned long long>(should));
  check((lasted > should / 2) && (lasted < should * 2), "periods did not come at their rate");
  co_return true;
}

base::Async<bool> Test::useDevice(rpc::DeviceRegistry::Client &registry, const std::string &name) {
  auto open = [&]() -> base::Async<std::unique_ptr<Recorder>> {
    auto request = registry.openRequest();
    request.setName(name);
    auto opened = co_await request.send();
    if (!opened.ok()) {
      check(opened.status(), SystemCallError::kSuccess, "a device did not open");
      co_return nullptr;
    }
    co_return std::make_unique<Recorder>(executor_, opened.handles.device.take());
  };
  auto recorder = co_await open(), other = co_await open();
  if (!recorder || !other) {
    co_return false;
  }
  auto info = co_await recorder->client.infoRequest().send();
  auto listed = co_await recorder->client.inputsRequest().send();
  if (!info.ok() || !listed.ok() || !info.results().getSampleRates().size() ||
      !listed.results().getInputs().size()) {
    check(false, "a device did not say what it records");
    co_return false;
  }
  auto minimum = info.results().getMinPeriodFrames(), maximum = info.results().getMaxPeriodFrames();
  auto rate = info.results().getSampleRates()[0];
  for (auto each : info.results().getSampleRates()) {
    rate = each == 48000 ? each : rate;
  }
  auto input = listed.results().getInputs()[0];
  base::logInfo("Microphones: %s has \"%s\" (%s, %s).", name.c_str(), input.getName().cStr(),
                input.getIdentifier().cStr(), input.getIdentity().cStr());
  check(input.getIdentifier().size() && input.getName().size() && input.getIdentity().size() &&
            listed.results().getGeneration(),
        "an input has no identifier, name or identity");

  check((co_await recorder->client.nextRequest().send()).status(), SystemCallError::kInvalid,
        "a period was given with nothing recording");
  check(co_await recorder->start("", rate, minimum - 1), SystemCallError::kInvalid,
        "a period below the minimum was accepted");
  check(co_await recorder->start("", rate, maximum + 1), SystemCallError::kInvalid,
        "a period above the maximum was accepted");
  check(co_await recorder->start("nothing", rate, maximum), SystemCallError::kNotFound,
        "an input not listed was recorded");

  auto frames = std::clamp(rate / 100, minimum, maximum);
  auto started = co_await recorder->start("", rate, frames);
  check(started, SystemCallError::kSuccess, "recording did not start");
  if (started != SystemCallError::kSuccess) {
    co_return false;
  }
  check(co_await recorder->start("", rate, frames), SystemCallError::kInvalid,
        "a second recording was started");
  check(co_await other->start("", rate, frames), SystemCallError::kBusy,
        "another connection recorded meanwhile");
  check((co_await other->client.stopRequest().send()).status(), SystemCallError::kInvalid,
        "another connection stopped the recording");
  if (!co_await follow(*recorder, rate, frames, 50)) {
    co_return false;
  }

  // A reader that is late has lost the oldest periods, and is told how many.
  auto before = co_await recorder->client.nextRequest().send();
  (void)co_await pause(500ms);
  auto after = co_await recorder->client.nextRequest().send();
  check(before.ok() && after.ok() &&
            (after.results().getPosition() > before.results().getPosition() + frames),
        "a late reader was not told of what it missed");

  // Stopping ends a wait.
  auto last = recorder->client.nextRequest().send();
  check((co_await recorder->client.stopRequest().send()).status(), SystemCallError::kSuccess,
        "recording did not stop");
  auto ended = (co_await last).status();
  check((ended == SystemCallError::kSuccess) || (ended == SystemCallError::kCanceled),
        "stopping did not end the wait for a period");
  check((co_await recorder->client.nextRequest().send()).status(), SystemCallError::kInvalid,
        "a period was given after stopping");

  // Another may record then, with the shortest periods, and closing its connection stops it.
  check(co_await other->start("", rate, minimum), SystemCallError::kSuccess,
        "recording did not start again");
  (void)co_await other->client.nextRequest().send();
  other = nullptr;
  auto status = SystemCallError::kBusy;
  for (unsigned attempt = 0; (attempt < 50) && (status == SystemCallError::kBusy); ++attempt) {
    (void)co_await pause(20ms);
    status = co_await recorder->start("", rate, maximum);
  }
  check(status, SystemCallError::kSuccess, "a closed connection went on recording");
  if (status == SystemCallError::kSuccess) {
    co_await follow(*recorder, rate, maximum, 20);
    check((co_await recorder->client.stopRequest().send()).status(), SystemCallError::kSuccess,
          "recording did not stop");
  }
  co_return true;
}

base::Async<bool> Test::useDevices() {
  auto service = co_await base::openService(executor_, "devices");
  if (!service.ok()) {
    check(service.status(), SystemCallError::kSuccess, "the device registry did not open");
    co_return false;
  }
  base::rpc::Client transport(executor_, service.handles.service.take(),
                              rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(transport);
  transport.start();
  auto request = registry.listRequest();
  request.setClass("audio-input");
  auto listed = co_await request.send();
  check(listed.ok() && listed.results().getDevices().size(), "no driver records");
  if (listed.ok()) {
    for (auto name : listed.results().getDevices()) {
      co_await useDevice(registry, name.cStr());
    }
  }
  transport.stop();
  co_return true;
}

// Takes `periods` periods as the service gives them, none lost, in about the time they last.
base::Async<bool> Test::hear(microphone::Recording &recording, const microphone::Format &format,
                             unsigned periods) {
  uint64_t first = 0, begin = 0, expected = 0, time = 0;
  for (unsigned index = 0; index < periods; ++index) {
    microphone::Sound sound;
    if (auto status = co_await recording.next(sound); status != SystemCallError::kSuccess) {
      check(status, SystemCallError::kSuccess, "a program was given no sound");
      co_return false;
    }
    check(sound.samples.size() == size_t{format.frames} * format.channels,
          "a program was given a period of another length");
    if (!index) {
      first = sound.time;
      begin = sound.position;
    } else {
      check(sound.position >= expected, "a program was given sound out of order");
    }
    time = sound.time;
    expected = sound.position + format.frames;
  }
  auto lasted = time - first, should = (expected - format.frames - begin) * 1'000'000 / format.rate;
  check((lasted > should / 2) && (lasted < should * 2), "sound did not come at its rate");
  co_return true;
}

// Whether the bar's microphone comes to show what is `right`.
base::Async<bool> Test::bar(const std::function<bool(::BarItem::State::Reader)> &right) {
  auto opened = co_await base::openService(executor_, "bar.microphone");
  if (!opened.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::BarItem::kInterfaceId);
  rpc::BarItem::Client item(transport);
  transport.start();
  auto shown = false;
  uint64_t generation = 0;
  for (int attempt = 0; !shown && (attempt < 10); ++attempt) {
    auto request = item.stateRequest();
    request.setSince(generation);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      break;
    }
    generation = answered.results().getGeneration();
    shown = right(answered.results().getState());
  }
  transport.stop();
  co_return shown;
}

// `mic record`, which is another program.
void Test::recordFile() {
  std::string file = "/tmp/microphone-test.wav";
  std::vector<std::string> words{"mic", "record", file, "1", "--rate", "16000"};
  std::vector<char *> arguments;
  for (auto &word : words) {
    arguments.push_back(word.data());
  }
  arguments.push_back(nullptr);
  char *environment[] = {const_cast<char *>("PATH=/Desktop/Tools"), nullptr};
  pid_t child = -1;
  int status = -1;
  check(!posix_spawnp(&child, "mic", nullptr, nullptr, arguments.data(), environment) &&
            (waitpid(child, &status, 0) == child) && WIFEXITED(status) && !WEXITSTATUS(status),
        "mic could not record");
  struct stat about{};
  check(!stat(file.c_str(), &about) && (about.st_size == 44 + 16000 * 2),
        "mic recorded a file of another length");
  (void)unlink(file.c_str());
}

base::Async<bool> Test::share() {
  microphone::Recording first(executor_), second(executor_);
  auto opened = co_await first.open();
  check(opened, SystemCallError::kSuccess, "the microphone service did not open");
  if ((opened != SystemCallError::kSuccess) ||
      (co_await second.open() != SystemCallError::kSuccess)) {
    co_return false;
  }
  uint32_t generation = 0;
  std::vector<microphone::Microphone> microphones;
  std::string chosen;
  auto listed = co_await first.list(generation, microphones, chosen);
  if ((listed != SystemCallError::kSuccess) || microphones.empty() || chosen.empty() ||
      !generation) {
    check(false, "the service listed no microphone");
    co_return false;
  }
  auto controlled = co_await base::openService(executor_, "microphone.control");
  if (!controlled.ok()) {
    check(controlled.status(), SystemCallError::kSuccess, "microphone.control did not open");
    co_return false;
  }
  base::rpc::Client transport(executor_, controlled.handles.service.take(),
                              rpc::MicrophoneControl::kInterfaceId);
  rpc::MicrophoneControl::Client control(transport);
  transport.start();
  auto mute = [&](bool muted) {
    auto request = control.setMutedRequest();
    request.setMuted(muted);
    return request.send();
  };
  // The data volume keeps what earlier runs left; put back after.
  auto before = co_await control.stateRequest().send();
  check(before.ok() && (co_await mute(false)).ok(), "the microphones could not be unmuted");

  for (microphone::Format wrong :
       {microphone::Format{4000, 1, 40}, {48000, 3, 480}, {48000, 1, 48}, {48000, 1, 48000}}) {
    check(co_await first.start("", wrong), SystemCallError::kInvalid,
          "a format out of range was recorded");
  }
  check(co_await first.start("nothing", {}), SystemCallError::kNotFound,
        "a microphone not listed was recorded");

  microphone::Format wide{44100, 2, 441}, narrow{16000, 1, 320};
  auto started = co_await first.start("", wide),
       joined = co_await second.start(microphones[0].identity, narrow);
  check(started, SystemCallError::kSuccess, "recording did not start");
  check(joined, SystemCallError::kSuccess, "a second program could not record");
  if ((started == SystemCallError::kSuccess) && (joined == SystemCallError::kSuccess)) {
    co_await hear(first, wide, 50);
    co_await hear(second, narrow, 10);
    check(co_await first.start("", wide), SystemCallError::kInvalid,
          "a program that recorded started again");
    check(co_await bar([](auto state) {
            return state.getShown() && (std::string_view(state.getTooltip().cStr()) ==
                                        "Microphone in use by TestSuite");
          }),
          "the bar does not name the program that records");
    auto state = co_await control.stateRequest().send();
    check(state.ok() && (state.results().getPrograms().size() == 2),
          "the service does not list who records");

    // Muted, and not only for the period already taken.
    check((co_await control.toggleMutedRequest().send()).ok(), "muting failed");
    microphone::Sound sound;
    for (int index = 0; (index < 20) && !sound.muted; ++index) {
      if (co_await first.next(sound) != SystemCallError::kSuccess) {
        break;
      }
    }
    check(sound.muted && std::ranges::all_of(sound.samples, [](auto each) { return !each; }),
          "a program was given sound while muted");
    check(co_await bar([](auto state) {
            return std::string_view(state.getTooltip().cStr()) ==
                   "Muted microphone in use by TestSuite";
          }),
          "the bar does not say the microphone is muted");
    check((co_await mute(false)).ok(), "unmuting failed");

    // One leaving leaves the other its sound.
    check(co_await second.stop(), SystemCallError::kSuccess, "a program could not stop");
    co_await hear(first, wide, 50);
  }
  (void)co_await first.stop();
  (void)co_await second.stop();
  recordFile();
  check(co_await bar([](auto state) { return !state.getShown(); }),
        "the bar shows a microphone nothing uses");
  if (before.ok()) {
    (void)co_await mute(before.results().getMuted());
  }
  transport.stop();
  co_return true;
}

base::Task Test::run() {
  try {
    co_await useDevices();
    co_await share();
  } catch (const std::exception &thrown) {
    check(false, thrown.what());
  }
  executor_.stop();
}
} // namespace
} // namespace desktop::microphone_test

int useMicrophones() {
  using namespace desktop;
  if (base::commandLineOption("audiotest") != "recording") {
    base::logInfo("Skipping microphones: tools/run.py --audio none attaches one.");
    return 0;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  microphone_test::Test test(executor);
  executor.spawn(test.run());
  executor.run();
  executor.drain();
  return test.failures();
}
