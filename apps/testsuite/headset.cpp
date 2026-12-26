/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   USB headset tests
 *   Desktop Test Suite
 **********************************************************/
#include "peripheral.h"

#include <algorithm>
#include <atomic>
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
#include <cstdlib>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <microphones.capnp.h>
#include <microphones.rpc.h>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// UsbAudio against the headset tools/usb/headset.py plays over QEMU's usb-redir: plugging it in and
// out, what the driver sets on it, and that every frame crosses both ways, at the headset's own
// pace. Runs where tools/run.py started it and named its control port in headsetport=. See
// drivers/usbaudio.md#testing-under-qemu.
namespace desktop::headset_test {
namespace {
using namespace std::chrono_literals;

constexpr const char *kHeadphones = "usb:1209:ca10:01";
constexpr const char *kMicrophone = "usb:1209:ca10:02";
constexpr uint32_t kRate = 48000;
// The rate the headset plays and records at, in its own time.
constexpr double kHeadsetRate = kRate * 1.002;

// What Audio.outputs or Microphones.list answered: which is in use, and which there are.
struct Listed {
  uint32_t generation = 0;
  std::string used;
  std::vector<std::string> all;
  bool has(const char *identity) const { return std::ranges::find(all, identity) != all.end(); }
};

class Test {
public:
  Test(base::Executor &executor, bluetooth_test::Peripheral &simulation)
      : executor_(executor), simulation_(simulation) {}
  base::Task run();
  int failures() const { return failures_; }

private:
  bool check(bool okay, const char *what) {
    if (!okay) {
      base::logError("USB headset: %s.", what);
      ++failures_;
    }
    return okay;
  }
  bool check(SystemCallError status, const char *what) {
    if (status != SystemCallError::kSuccess) {
      base::logError("USB headset: %s: %ld.", what, static_cast<long>(status));
      ++failures_;
    }
    return status == SystemCallError::kSuccess;
  }
  base::Async<bool> pause(std::chrono::milliseconds time) {
    auto timer = base::Timer::create();
    timer.setAfter(time);
    (void)co_await base::Awaitable(executor_, timer.handle());
    co_return true;
  }
  // The numbers the simulation answers a command with, after `word` where there is one.
  std::vector<int64_t> ask(const std::string &command, const std::string &word = {}) {
    std::istringstream answer(simulation_.ask(command));
    std::string first;
    answer >> first;
    if (!check(first == "ok", "the simulation refused a command")) {
      return {};
    }
    if (!word.empty() && (!(answer >> first) || (first != word))) {
      return {};
    }
    std::vector<int64_t> numbers;
    for (int64_t number = 0; answer >> number;) {
      numbers.push_back(number);
    }
    return numbers;
  }

  base::Async<bool> exercise(rpc::Audio::Client &audio, rpc::Microphones::Client &microphones,
                             rpc::DeviceRegistry::Client &registry);
  base::Async<Listed> outputs(rpc::Audio::Client &audio, uint32_t since);
  base::Async<Listed> inputs(rpc::Microphones::Client &microphones, uint32_t since);
  // The device of a class whose list names `identity`.
  template <typename Interface, typename List>
  base::Async<base::Channel> find(rpc::DeviceRegistry::Client &registry, const char *deviceClass,
                                  List list);
  base::Task play(rpc::AudioOutput::Client &output, bool &playing, bool &ended);
  base::Async<bool> usePlayback(rpc::AudioOutput::Client &output);
  base::Async<bool> useRecording(rpc::AudioInput::Client &input, rpc::AudioOutput::Client &output);

  base::Executor &executor_;
  bluetooth_test::Peripheral &simulation_;
  int failures_ = 0;
};

base::Async<Listed> Test::outputs(rpc::Audio::Client &audio, uint32_t since) {
  auto request = audio.outputsRequest();
  request.setSince(since);
  auto answered = co_await request.send();
  Listed listed;
  if (check(answered.status(), "the outputs were not listed")) {
    listed.generation = answered.results().getGeneration();
    listed.used = answered.results().getPlaying().cStr();
    for (auto output : answered.results().getOutputs()) {
      listed.all.push_back(output.getIdentity().cStr());
    }
  }
  co_return listed;
}

base::Async<Listed> Test::inputs(rpc::Microphones::Client &microphones, uint32_t since) {
  auto request = microphones.listRequest();
  request.setSince(since);
  auto answered = co_await request.send();
  Listed listed;
  if (check(answered.status(), "the microphones were not listed")) {
    listed.generation = answered.results().getGeneration();
    listed.used = answered.results().getChosen().cStr();
    for (auto microphone : answered.results().getMicrophones()) {
      listed.all.push_back(microphone.getIdentity().cStr());
    }
  }
  co_return listed;
}

// Plays the count the headset checks: each frame's left sample one more than the last one's, and
// the right one its complement.
base::Task Test::play(rpc::AudioOutput::Client &output, bool &playing, bool &ended) {
  auto configure = output.configureRequest();
  configure.setSampleRate(kRate);
  configure.setPeriodFrames(480);
  auto configured = co_await configure.send();
  if (!check(configured.status(), "the headphones were not configured")) {
    ended = true;
    co_return;
  }
  auto pages = configured.handles.pages.take();
  auto mapping = base::Vmar::reserve(kCurrentAddressSpace, pages.size());
  auto *memory =
      reinterpret_cast<uint8_t *>(mapping.map(pages, pages.size(), MemoryPermissions::kReadWrite));
  uint16_t count = 0;
  std::deque<rpc::AudioOutput::SubmitSend> pending;
  auto started = false, okay = true;
  while (okay && (playing || !pending.empty())) {
    while (okay && playing && (pending.size() < 6)) {
      auto acquired = co_await output.acquireRequest().send();
      okay = check(acquired.status(), "no period was free");
      if (!okay) {
        break;
      }
      auto *samples = reinterpret_cast<uint16_t *>(memory + acquired.results().getOffset());
      for (unsigned frame = 0; frame < 480; ++frame, ++count) {
        samples[frame * 2] = count;
        samples[frame * 2 + 1] = static_cast<uint16_t>(~count);
      }
      std::atomic_thread_fence(std::memory_order_release);
      auto submit = output.submitRequest();
      submit.setBuffer(acquired.results().getBuffer());
      submit.setLease(acquired.results().getLease());
      submit.setFrames(480);
      pending.push_back(submit.send());
    }
    if (okay && !std::exchange(started, true)) {
      okay =
          check((co_await output.startRequest().send()).status(), "the headphones did not start");
    }
    if (okay && !pending.empty()) {
      okay = check((co_await pending.front()).status(), "a period was not played");
      pending.pop_front();
    }
  }
  check((co_await output.stopRequest().send()).status(), "the headphones did not stop");
  ended = true;
}

base::Async<bool> Test::usePlayback(rpc::AudioOutput::Client &output) {
  auto playing = true, ended = false;
  executor_.spawn(play(output, playing, ended));
  // Past the feedback QEMU holds back at first.
  (void)co_await pause(500ms);
  auto before = ask("state", "playing");
  (void)co_await pause(1000ms);
  auto after = ask("state", "playing");
  auto controls = ask("controls");
  playing = false;
  while (!ended) {
    (void)co_await pause(10ms);
  }
  if (!check((before.size() == 5) && (after.size() == 5), "the headset did not play")) {
    co_return false;
  }
  base::logInfo("USB headset: %lld frames in %lld packets, %lld of silence and %lld wrong.",
                static_cast<long long>(after[1]), static_cast<long long>(after[2]),
                static_cast<long long>(after[3]), static_cast<long long>(after[4]));
  check(after[0] == kRate, "the headset plays at another rate");
  check(after[1] > kRate / 2, "too little reached the headset");
  check(!after[4], "what the headset heard was not what was played");
  auto frames = (after[1] + after[3]) - (before[1] + before[3]), packets = after[2] - before[2];
  auto pace = packets ? static_cast<double>(frames) / static_cast<double>(packets) * 8000 : 0;
  base::logInfo("USB headset: sent %.1f frames a second, of %.1f.", pace, kHeadsetRate);
  check(std::abs(pace - kHeadsetRate) < 20, "playback did not keep to the headset's pace");
  check((controls.size() == 3) && !controls[0] && !controls[1] && !controls[2],
        "the headphones were not unmuted and turned up");
  co_return true;
}

base::Async<bool> Test::useRecording(rpc::AudioInput::Client &input,
                                     rpc::AudioOutput::Client &output) {
  auto start = input.startRequest();
  start.setSampleRate(kRate);
  start.setPeriodFrames(480);
  auto started = co_await start.send();
  if (!check(started.status(), "the microphone did not start")) {
    co_return false;
  }
  auto pages = started.handles.pages.take();
  auto placeSize = started.results().getPlaceSize();
  auto mapping = base::Vmar::reserve(kCurrentAddressSpace, pages.size());
  const auto *memory =
      reinterpret_cast<const uint8_t *>(mapping.map(pages, pages.size(), MemoryPermissions::kRead));

  // Both directions share the headset's clock.
  auto configure = output.configureRequest();
  configure.setSampleRate(96000);
  configure.setPeriodFrames(480);
  check((co_await configure.send()).status() == SystemCallError::kBusy,
        "the headphones took another rate than the microphone's");

  // Frames that count on, silence for the packets lost, and any other: QEMU on a busy build
  // machine drops packets.
  unsigned counted = 0, silent = 0, jumps = 0;
  auto lost = false;
  uint16_t last = 0;
  uint64_t expected = 0;
  for (unsigned period = 0; period < 150; ++period) {
    auto taken = co_await input.nextRequest().send();
    if (!check(taken.status(), "a period did not come")) {
      co_return false;
    }
    if (period == 50) {
      (void)ask("lose 20");
    }
    jumps += taken.results().getPosition() != expected;
    expected = taken.results().getPosition() + taken.results().getFrames();
    std::atomic_thread_fence(std::memory_order_acquire);
    const auto *samples =
        reinterpret_cast<const uint16_t *>(memory + size_t{taken.results().getPlace()} * placeSize);
    for (unsigned frame = 0; frame < taken.results().getFrames(); ++frame) {
      auto value = samples[frame * 2];
      check(value == samples[frame * 2 + 1], "a microphone in mono is not on both channels");
      if (!value && (last != 0xffff)) {
        ++silent;
        lost = true;
        continue;
      }
      jumps += counted && !lost && (value != static_cast<uint16_t>(last + 1));
      lost = false;
      last = value;
      ++counted;
    }
  }
  base::logInfo("USB headset: recorded %u frames, %u of silence, with %u jump(s).", counted, silent,
                jumps);
  check(counted > 60000, "too little came from the microphone");
  check((silent >= 480) && (silent <= 4800), "lost packets were not made up with silence");
  check(jumps <= 3, "what the microphone heard was not what was recorded");
  check((co_await input.stopRequest().send()).status(), "the microphone did not stop");
  co_return true;
}

template <typename Interface, typename List>
base::Async<base::Channel> Test::find(rpc::DeviceRegistry::Client &registry,
                                      const char *deviceClass, List list) {
  auto request = registry.listRequest();
  request.setClass(deviceClass);
  auto listed = co_await request.send();
  if (!check(listed.status(), "devices were not listed")) {
    co_return {};
  }
  for (auto name : listed.results().getDevices()) {
    for (auto attempt = 0; attempt < 2; ++attempt) {
      auto open = registry.openRequest();
      open.setName(name);
      auto opened = co_await open.send();
      if (!opened.ok()) {
        break;
      }
      // The connection that asked is not the one handed back, which has to be unused.
      if (attempt) {
        co_return opened.handles.device.take();
      }
      base::rpc::Client transport(executor_, opened.handles.device.take(), Interface::kInterfaceId);
      typename Interface::Client client(transport);
      transport.start();
      auto right = co_await list(client);
      transport.stop();
      if (!right) {
        break;
      }
    }
  }
  co_return {};
}

base::Async<bool> Test::exercise(rpc::Audio::Client &audio, rpc::Microphones::Client &microphones,
                                 rpc::DeviceRegistry::Client &registry) {
  auto heard = co_await outputs(audio, 0);
  auto recorded = co_await inputs(microphones, 0);
  auto before = heard.used;
  if (!check(!heard.has(kHeadphones), "the headset was there before it was plugged in")) {
    co_return false;
  }
  (void)ask("plug");
  while (!heard.has(kHeadphones)) {
    heard = co_await outputs(audio, heard.generation);
    if (!heard.generation) {
      co_return false;
    }
  }
  check(heard.used == kHeadphones, "the headphones do not play once plugged in");
  while (!recorded.has(kMicrophone)) {
    recorded = co_await inputs(microphones, recorded.generation);
    if (!recorded.generation) {
      co_return false;
    }
  }
  check(recorded.used == kMicrophone, "the headset's microphone is not the one in use");

  auto playing = co_await find<rpc::AudioOutput>(
      registry, "audio-output", [](rpc::AudioOutput::Client &client) -> base::Async<bool> {
        auto listed = co_await client.outputsRequest().send();
        co_return listed.ok() && listed.results().getOutputs().size() &&
            (listed.results().getOutputs()[0].getIdentity() == kHeadphones);
      });
  auto recording = co_await find<rpc::AudioInput>(
      registry, "audio-input", [](rpc::AudioInput::Client &client) -> base::Async<bool> {
        auto listed = co_await client.inputsRequest().send();
        co_return listed.ok() && listed.results().getInputs().size() &&
            (listed.results().getInputs()[0].getIdentity() == kMicrophone);
      });
  if (!check(playing.valid() && recording.valid(), "the headset's devices were not found")) {
    co_return false;
  }
  base::rpc::Client outputTransport(executor_, std::move(playing), rpc::AudioOutput::kInterfaceId);
  base::rpc::Client inputTransport(executor_, std::move(recording), rpc::AudioInput::kInterfaceId);
  rpc::AudioOutput::Client output(outputTransport);
  rpc::AudioInput::Client input(inputTransport);
  outputTransport.start();
  inputTransport.start();
  (void)co_await usePlayback(output);
  (void)co_await useRecording(input, output);

  // Taken away while it plays.
  auto configure = output.configureRequest();
  configure.setSampleRate(kRate);
  configure.setPeriodFrames(480);
  check((co_await configure.send()).status(), "the headphones were not configured again");
  check((co_await output.startRequest().send()).status(), "the headphones did not start again");
  (void)ask("unplug");
  while (heard.has(kHeadphones)) {
    heard = co_await outputs(audio, heard.generation);
    if (!heard.generation) {
      co_return false;
    }
  }
  check(heard.used == before, "what played before the headset does not play after it");
  auto status = (co_await output.acquireRequest().send()).status();
  check((status == SystemCallError::kCanceled) || (status == SystemCallError::kPeerClosed),
        "the headphones' session outlived them");
  outputTransport.stop();
  inputTransport.stop();
  co_return true;
}

base::Task Test::run() {
  auto audio = co_await base::openService(executor_, "audio");
  auto microphones = co_await base::openService(executor_, "microphone");
  auto devices = co_await base::openService(executor_, "devices");
  if (check(audio.ok() && microphones.ok() && devices.ok(), "a service did not open")) {
    base::rpc::Client audioTransport(executor_, audio.handles.service.take(),
                                     rpc::Audio::kInterfaceId);
    base::rpc::Client microphoneTransport(executor_, microphones.handles.service.take(),
                                          rpc::Microphones::kInterfaceId);
    base::rpc::Client deviceTransport(executor_, devices.handles.service.take(),
                                      rpc::DeviceRegistry::kInterfaceId);
    rpc::Audio::Client audioClient(audioTransport);
    rpc::Microphones::Client microphoneClient(microphoneTransport);
    rpc::DeviceRegistry::Client registry(deviceTransport);
    audioTransport.start();
    microphoneTransport.start();
    deviceTransport.start();
    (void)co_await exercise(audioClient, microphoneClient, registry);
    audioTransport.stop();
    microphoneTransport.stop();
    deviceTransport.stop();
  }
  executor_.stop();
}
} // namespace
} // namespace desktop::headset_test

int useHeadset() {
  using namespace desktop;
  auto port = base::commandLineOption("headsetport");
  if (!port) {
    base::logInfo("Skipping the USB headset: tools/run.py did not start it.");
    return 0;
  }
  bluetooth_test::Peripheral simulation(static_cast<uint16_t>(atoi(port->c_str())));
  if (!simulation.valid()) {
    base::logError("USB headset: the simulation at port %s did not answer.", port->c_str());
    return 1;
  }
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  headset_test::Test test(executor, simulation);
  executor.spawn(test.run());
  executor.run();
  return test.failures();
}
