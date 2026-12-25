/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Microphone tests
 *   Desktop Test Suite
 **********************************************************/
#include <algorithm>
#include <audio.capnp.h>
#include <audio.rpc.h>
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
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Recording, where tools/run.py gave the sound device a microphone (audiotest=recording): what a
// driver answers, and that its periods come in order and at the rate asked for. See
// drivers/audio.md#recording.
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

base::Task Test::run() {
  try {
    co_await useDevices();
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
