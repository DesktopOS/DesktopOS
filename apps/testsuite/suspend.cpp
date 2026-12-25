/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include "../microphone/recording.h"

#include <algorithm>
#include <atomic>
#include <audio.capnp.h>
#include <audio.rpc.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/power.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/systemcall.h>
#include <base/timer.h>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <fcntl.h>
#include <functional>
#include <gpu/native.h>
#include <optional>
#include <playback.capnp.h>
#include <playback.rpc.h>
#include <power.capnp.h>
#include <power.rpc.h>
#include <settings/registry.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>

// Suspending to RAM and waking. See services/power.md#suspending. Only x86-64 has anything to wake.
#ifdef __x86_64__
namespace desktop::suspend_test {
namespace {
uint64_t microseconds(clockid_t clock) {
  timespec now = {};
  if (clock_gettime(clock, &now)) {
    return 0;
  }
  return (static_cast<uint64_t>(now.tv_sec) * 1000000) +
         (static_cast<uint64_t>(now.tv_nsec) / 1000);
}

// Whether a device of `deviceClass` has an identifier starting with `prefix`.
bool hasDevice(const char *deviceClass, std::string_view prefix) {
  base::Executor executor;
  if (!executor.valid()) {
    return false;
  }

  auto found = false;
  executor.spawn([](base::Executor &executor, const char *deviceClass, std::string_view prefix,
                    bool &found) -> base::Task {
    auto opened = co_await base::openService(executor, "devices");
    if (opened.ok()) {
      base::rpc::Client transport(executor, opened.handles.service.take(),
                                  rpc::DeviceRegistry::kInterfaceId);
      rpc::DeviceRegistry::Client devices(transport);
      transport.start();
      auto request = devices.describeRequest();
      request.setClass(deviceClass);
      auto answer = co_await request.send();
      if (answer.ok()) {
        for (auto device : answer.results().getDevices()) {
          for (auto identifier : device.getIdentifiers()) {
            found = found || std::string_view(identifier.cStr()).starts_with(prefix);
          }
        }
      }
      transport.stop();
    }
    executor.stop();
  }(executor, deviceClass, prefix, found));
  executor.run();
  return found;
}

// Whether the sound device is virtio's, which only a virtual machine has and which does not carry
// a playing stream across a suspend; see drivers/README.md#suspend-and-resume.
bool virtioSound() { return hasDevice("audio-output", "pci:1af4:"); }
} // namespace

// Whether a display is the firmware's framebuffer, whose driver refuses to suspend to RAM since it
// could not bring the picture back; see drivers/firmwarefb. The hardware device set has one. A
// suspend to idle, which `sleep=idle` on the command line asks for, keeps the display powered, and
// the driver accepts it. The power button's test uses it too.
bool firmwareDisplay() {
  return hasDevice("display", "firmware:framebuffer") &&
         (base::commandLineOption("sleep") != "idle");
}

// Whether a GPU speaks Venus, which only VirtioGpu's does on the UTM machine. Its driver refuses to
// suspend, since resetting the device would discard every context's state on the host; see
// drivers/gpu.md.
bool venusGpu() {
  auto *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_VENUS);
  desktop_gpu_close(gpu);
  return gpu != nullptr;
}

// Follows the Power service until a suspend that starts after this sends its first watch has
// finished: the stage back at idle after this has seen it suspending, with `resumed` and every
// device back once the machine has slept and woken, or without if it could not sleep, which
// `refuses` says to expect.
// The first answer can be about an earlier suspend, which `resumed` alone would not tell apart;
// the stage cannot be missed, since it lasts at least the flush. `what` names the suspend in the
// log. Sets `settled` and calls `finish` at the end.
base::Task followSuspend(rpc::Power::Client &power, bool refuses, const char *what, bool &settled,
                         int &failures, std::function<void()> finish) {
  uint64_t seen = 0;
  auto suspending = false;
  for (;;) {
    auto request = power.watchRequest();
    request.setSeen(seen);
    auto told = co_await request.send();
    if (!told.ok()) {
      base::logError("Power: watching for %s failed with %ld.", what,
                     static_cast<long>(told.status()));
      ++failures;
      break;
    }

    seen = told.results().getCount();
    auto stage = told.results().getStage();
    suspending = suspending || (stage == ::Power::Stage::SUSPENDING);
    if (suspending && (stage == ::Power::Stage::IDLE)) {
      if (told.results().getEvent() == ::Power::Event::RESUMED) {
        base::logInfo("Power: %s slept, and the machine woke.", what);

        // Power never forces a suspend it starts itself, so nothing was left awake. The Device
        // Manager has logged which device did not come back.
        auto woken = told.results().getWoken();
        if (woken.getFailed() || woken.getRefused()) {
          base::logError("Power: after %s, %u device(s) did not resume and %u were left awake.",
                         what, woken.getFailed(), woken.getRefused());
          ++failures;
        }
      } else if (refuses) {
        base::logInfo("Power: %s was refused, as this machine's display does.", what);
      } else {
        base::logError("Power: %s did not sleep.", what);
        ++failures;
      }
      break;
    }
  }

  settled = true;
  finish();
}

namespace {
// Writes a file on the data volume, syncs it, and reads it back: the sync reaches the disk, which
// waking reset.
int useDiskAfterWaking(const std::string &dataRoot) {
  const auto path = dataRoot + "/Suspended.bin";
  const auto *kPath = path.c_str();
  constexpr size_t kLength = 20000;

  std::vector<unsigned char> written(kLength);
  for (size_t index = 0; index < kLength; ++index) {
    written[index] = static_cast<unsigned char>((index * 31 + 7) & 0xff);
  }

  unlink(kPath);
  auto descriptor = open(kPath, O_CREAT | O_WRONLY | O_TRUNC, 0644);
  if (descriptor < 0) {
    base::logError("Suspend: creating %s after waking said errno %d.", kPath, errno);
    return 1;
  }

  auto failures = 0;
  if ((write(descriptor, written.data(), kLength) != static_cast<ssize_t>(kLength)) ||
      fsync(descriptor)) {
    base::logError("Suspend: writing %s after waking said errno %d.", kPath, errno);
    ++failures;
  }
  close(descriptor);

  std::vector<unsigned char> read(kLength);
  descriptor = open(kPath, O_RDONLY);
  if ((descriptor < 0) ||
      (::read(descriptor, read.data(), kLength) != static_cast<ssize_t>(kLength)) ||
      (read != written)) {
    base::logError("Suspend: %s did not read back as written after waking.", kPath);
    ++failures;
  }
  if (descriptor >= 0) {
    close(descriptor);
  }

  unlink(kPath);
  return failures;
}

// Plays silence through the Audio service on a thread of its own, one submission after another,
// to check that a stream carries on across a suspend. A submission needs no samples written: the
// service's pool starts out zero, which is silence.
class SilentStream {
public:
  enum class State { kStarting, kPlaying, kNoDevice, kFailed };

  SilentStream() {
    thread_ = std::thread([this] {
      executor_.spawn(play());
      executor_.run();
      // Fails every call still outstanding, so the coroutine waiting for one finishes while what
      // it uses exists. Closing is also how the service learns the stream has ended.
      if (transport_) {
        transport_->close();
      }
      executor_.drain();
      audio_.reset();
      transport_.reset();
    });
  }

  ~SilentStream() {
    executor_.post([this] { executor_.stop(); });
    thread_.join();
  }

  // Waits until the stream has played something, or could not. The device is the service's to
  // choose; a machine without one answers kNoDevice.
  State started() {
    auto deadline = std::chrono::steady_clock::now() + kPatience;
    while ((state_ == State::kStarting) || ((state_ == State::kPlaying) && !finished_)) {
      if (std::chrono::steady_clock::now() >= deadline) {
        return State::kFailed;
      }
      usleep(1000);
    }
    return state_;
  }

  // Whether `count` more submissions finish in the time they could take many times over.
  bool playsOn(uint64_t count) {
    auto target = finished_ + count;
    auto deadline = std::chrono::steady_clock::now() + kPatience;
    while (finished_ < target) {
      if ((state_ != State::kPlaying) || (std::chrono::steady_clock::now() >= deadline)) {
        return false;
      }
      usleep(1000);
    }
    return true;
  }

  uint64_t finished() const { return finished_; }

private:
  static constexpr auto kPatience = std::chrono::seconds(10);

  base::Task play() {
    auto opened = co_await base::openService(executor_, "audio");
    if (!opened.ok()) {
      state_ = State::kFailed;
      co_return;
    }
    transport_.emplace(executor_, opened.handles.service.take(), rpc::Audio::kInterfaceId);
    audio_.emplace(*transport_);
    transport_->start();

    auto configure = audio_->configureRequest();
    configure.setSampleRate(48000);
    configure.setChannels(2);
    auto configured = co_await configure.send();
    if (!configured.ok()) {
      state_ =
          (configured.status() == SystemCallError::kNotFound) ? State::kNoDevice : State::kFailed;
      co_return;
    }
    auto frames = std::min<uint32_t>(1024, configured.results().getMaxFrames());
    auto depth = std::min<size_t>(4, configured.results().getQueueBuffers());

    std::deque<rpc::Audio::SubmitSend> pending;
    auto enqueue = [&]() -> base::Async<bool> {
      auto acquired = co_await audio_->acquireRequest().send();
      if (!acquired.ok()) {
        co_return false;
      }
      auto submit = audio_->submitRequest();
      submit.setBuffer(acquired.results().getBuffer());
      submit.setLease(acquired.results().getLease());
      submit.setFrames(frames);
      pending.push_back(submit.send());
      co_return true;
    };

    while (pending.size() < depth) {
      if (!co_await enqueue()) {
        state_ = State::kFailed;
        co_return;
      }
    }
    state_ = State::kPlaying;
    while (!pending.empty()) {
      auto played = co_await pending.front();
      pending.pop_front();
      if (!played.ok()) {
        // A transport closed by the destructor; a stream already judged needs no more.
        state_ = State::kFailed;
        co_return;
      }
      ++finished_;
      if (!co_await enqueue()) {
        state_ = State::kFailed;
        co_return;
      }
    }
  }

  base::Executor executor_;
  std::optional<base::rpc::Client> transport_;
  std::optional<rpc::Audio::Client> audio_;
  std::atomic<State> state_{State::kStarting};
  std::atomic<uint64_t> finished_{0};
  std::thread thread_;
};

// Records through the microphone service on a thread of its own, to check that a recording carries
// on across a suspend.
class SilentRecording {
public:
  SilentRecording() {
    thread_ = std::thread([this] {
      executor_.spawn(record());
      executor_.run();
      recording_.reset();
      executor_.drain();
    });
  }
  ~SilentRecording() {
    executor_.post([this] { executor_.stop(); });
    thread_.join();
  }

  // Whether the machine has a microphone, once that is known.
  bool present() const {
    while (!failed_ && !heard_) {
      usleep(1000);
    }
    return !absent_;
  }

  // Whether `count` more periods come in the time they could take many times over.
  bool goesOn(uint64_t count) const {
    auto target = heard_ + count;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (heard_ < target) {
      if (failed_ || (std::chrono::steady_clock::now() >= deadline)) {
        return false;
      }
      usleep(1000);
    }
    return true;
  }

private:
  base::Task record() {
    recording_.emplace(executor_);
    auto status = co_await recording_->open();
    if (status == SystemCallError::kSuccess) {
      status = co_await recording_->start("", {});
      absent_ = status == SystemCallError::kNotFound;
    }
    while (status == SystemCallError::kSuccess) {
      microphone::Sound sound;
      status = co_await recording_->next(sound);
      heard_ += status == SystemCallError::kSuccess;
    }
    failed_ = true;
  }

  base::Executor executor_;
  std::optional<microphone::Recording> recording_;
  std::atomic<bool> absent_{false}, failed_{false};
  std::atomic<uint64_t> heard_{0};
  std::thread thread_;
};

// Unlocks the session, which stays locked over a suspend.
int unlockSession() {
  base::Executor executor;
  auto failures = 0;
  executor.spawn([](base::Executor &executor, int &failures) -> base::Task {
    auto windows = co_await base::openService(executor, "windows");
    if (windows.ok()) {
      base::rpc::Client transport(executor, windows.handles.service.take(),
                                  rpc::Compositor::kInterfaceId);
      rpc::Compositor::Client compositor(transport);
      transport.start();
      if (!(co_await compositor.lockedRequest().send()).results().getLocked() ||
          !(co_await compositor.unlockRequest().send()).ok()) {
        ++failures;
      }
      transport.close();
    } else {
      ++failures;
    }
    if (failures) {
      base::logError("Idle sleep: the session did not stay locked, or could not be unlocked.");
    }
    executor.stop();
  }(executor, failures));
  executor.run();
  return failures;
}

// One idle suspend, as useIdleSleep describes: by system.power.sleepOnAC after a hold ends, or with
// the session locked, by system.power.idleWhileLocked.
int sleepsWhenIdle(settings::Store &store, bool refuses, bool locked) {
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  const auto *key = locked ? "idleWhileLocked" : "sleepOnAC";
  auto failures = 0;
  auto settled = false;
  auto timer = base::Timer::create();
  executor.spawn([](base::Executor &executor, settings::Store &store, const char *key, bool refuses,
                    bool locked, base::Timer &timer, bool &settled, int &failures) -> base::Task {
    auto opened = co_await base::openService(executor, "power");
    if (!opened.ok()) {
      base::logError("Idle sleep: opening \"power\" failed with %ld.",
                     static_cast<long>(opened.status()));
      ++failures;
      executor.stop();
      co_return;
    }

    base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Power::kInterfaceId);
    rpc::Power::Client power(transport);
    transport.start();

    // Held before the setting changes, so nothing sleeps until the hold is released
    // (services/power.md#holding-the-machine-awake).
    auto hold = power.holdRequest();
    hold.setKind(::HoldKind::MACHINE);
    hold.setReason("testing idle sleep");
    auto held = co_await hold.send();
    if (!held.ok()) {
      base::logError("Idle sleep: holding the machine failed with %ld.",
                     static_cast<long>(held.status()));
      ++failures;
      executor.stop();
      co_return;
    }
    auto holding = held.handles.hold.take();

    // Locked, the session stays so over the suspend.
    auto windows = co_await base::openService(executor, "windows");
    if (!windows.ok()) {
      base::logError("Idle sleep: opening \"windows\" failed with %ld.",
                     static_cast<long>(windows.status()));
      ++failures;
      executor.stop();
      co_return;
    }
    base::rpc::Client screen(executor, windows.handles.service.take(),
                             rpc::Compositor::kInterfaceId);
    rpc::Compositor::Client compositor(screen);
    screen.start();
    if (locked && !(co_await compositor.lockRequest().send()).ok()) {
      base::logError("Idle sleep: the session could not be locked.");
      ++failures;
    }

    // Watching before the setting changes, so the suspend it causes is the one followed.
    executor.spawn(followSuspend(power, refuses, "the idle suspend", settled, failures,
                                 [&executor] { executor.stop(); }));

    // Six seconds.
    settings::Diagnostic error;
    if (!store.set(key, settings::Value(0.1), error) || !store.save(error)) {
      base::logError("Idle sleep: setting %s failed: %s.", key, error.format().c_str());
      ++failures;
      executor.stop();
      co_return;
    }

    // Past the timeout, the hold has kept the machine up.
    timer.setAfter(std::chrono::microseconds(12'000'000));
    co_await base::Awaitable(executor, timer.handle());
    auto stage = co_await power.statusRequest().send();
    if (settled || !stage.ok() || (stage.results().getStage() != ::Power::Stage::IDLE)) {
      base::logError("Idle sleep: the machine began to sleep while it was held.");
      ++failures;
      executor.stop();
      co_return;
    }

    // Released, the countdown starts over, and the suspend comes once it runs out. Power follows
    // the release within a moment and the suspend takes seconds; a minute means something is
    // stuck.
    holding = {};
    timer.setAfter(std::chrono::microseconds(60'000'000));
    co_await base::Awaitable(executor, timer.handle());
    if (!settled) {
      base::logError("Idle sleep: no suspend finished within a minute of the hold's release.");
      ++failures;
      executor.stop();
    }
  }(executor, store, key, refuses, locked, timer, settled, failures));
  executor.run();

  settings::Diagnostic error;
  if (!store.reset(key, error) || !store.save(error)) {
    base::logError("Idle sleep: putting %s back failed: %s.", key, error.format().c_str());
    ++failures;
  }
  if (locked) {
    failures += unlockSession();
  }
  return failures;
}
} // namespace
} // namespace desktop::suspend_test
#endif

// Suspends the machine and checks that it carries on. On x86-64 under the headless harness, which
// wakes a suspended QEMU over QMP once it reads the marker below, this is the whole sequence: Power
// flushes, the Device Manager suspends every device and the firmware puts the machine to sleep, the
// kernel stops and restores every processor, and every driver brings back a device QEMU reset on
// waking, which fails here if one did not. Everything after this in the suite runs on the woken
// machine.
//
// Elsewhere only the refusal is checked: the virt board has no S3, and nothing would wake a
// physical machine.
int useSuspend(const std::string &dataRoot) {
  using namespace desktop;

  long error = 0;
#ifndef __x86_64__
  if (power::suspend("the suite's suspend test", error) ||
      (error != static_cast<long>(SystemCallError::kNoCall))) {
    base::logError("Suspend: a machine without S3 answered %ld rather than kNoCall.", error);
    return 1;
  }
  return 0;
#else
  using namespace desktop::suspend_test;

  struct stat harness = {};
  if (stat("/Volumes/USBTEST/UsbFixture.txt", &harness)) {
    return 0;
  }

  // Forcing past a Venus GPU's refusal would leave its driver awake on a device QEMU resets on
  // waking, so only the refusal is checked.
  if (venusGpu()) {
    if (power::suspend("the suite's suspend test", error) ||
        (error != static_cast<long>(SystemCallError::kNoCall))) {
      base::logError("Suspend: a machine with a Venus GPU answered %ld rather than kNoCall.",
                     error);
      return 1;
    }
    base::logInfo("Suspend: refused, since the display's GPU runs Venus.");
    return 0;
  }

  auto monotonic = microseconds(CLOCK_MONOTONIC);
  auto realtime = microseconds(CLOCK_REALTIME);

  // Without the firmware's display, which refuses: every other device is still suspended and
  // checked. Forcing only then, and expecting that display to be the only device left awake, keeps
  // a driver that stops answering suspend from going unnoticed.
  auto force = firmwareDisplay();
  if (force) {
    base::logInfo("Suspend: the display is the firmware's, which cannot resume; suspending "
                  "without it.");
  }

  // Sound playing as the machine sleeps, on a machine with sound to play: it goes on after waking,
  // and the device is given up when the last stream ends, which a later stream's configure waits
  // for.
  auto failures = 0;
  std::optional<SilentStream> playing;
  if (!virtioSound()) {
    playing.emplace();
    auto state = playing->started();
    if (state != SilentStream::State::kPlaying) {
      if (state != SilentStream::State::kNoDevice) {
        base::logError("Suspend: a stream did not start playing before the suspend.");
        ++failures;
      }
      playing.reset();
    }
  }

  // A recording, on a machine with a microphone, which goes on after waking too.
  std::optional<SilentRecording> recording(std::in_place);
  if (!recording->present()) {
    recording.reset();
  } else if (!recording->goesOn(1)) {
    base::logError("Suspend: a recording did not start before the suspend.");
    ++failures;
    recording.reset();
  }

  // The harness waits for QEMU to report the guest asleep, which follows this by the flush and
  // the devices suspending, then wakes it a second later.
  base::logInfo("SUSPEND requested");
  power::Woken woken;
  if (!power::suspend("the suite's suspend test", error, force, &woken)) {
    base::logError("Suspend: suspending failed with %ld.", error);
    return 1;
  }

  if (playing) {
    constexpr uint64_t kAfterWaking = 16;
    if (!playing->playsOn(kAfterWaking)) {
      base::logError("Suspend: the stream playing as the machine slept finished %llu submissions "
                     "in all and stopped after waking.",
                     static_cast<unsigned long long>(playing->finished()));
      ++failures;
    }
    playing.reset();

    SilentStream next;
    if (next.started() != SilentStream::State::kPlaying) {
      base::logError("Suspend: a stream did not start after the one playing across the suspend.");
      ++failures;
    }
  }

  if (recording) {
    base::logInfo("Suspend: recording as the machine slept.");
    if (!recording->goesOn(50)) {
      base::logError("Suspend: the recording going on as the machine slept stopped after waking.");
      ++failures;
    }
    recording.reset();
  }

  // The Device Manager has logged which.
  if (woken.failed) {
    base::logError("Suspend: %u device(s) did not resume.", woken.failed);
    ++failures;
  }
  if (woken.refused != (force ? 1u : 0u)) {
    base::logError("Suspend: %u device(s) were left awake rather than %u.", woken.refused,
                   force ? 1u : 0u);
    ++failures;
  }

  // The monotonic clock did not count the sleep; the realtime clock did, to the CMOS clock's
  // second, so it advanced by at least as much less that second.
  auto awake = microseconds(CLOCK_MONOTONIC) - monotonic;
  auto passed = microseconds(CLOCK_REALTIME) - realtime;
  if (awake > 60'000'000) {
    base::logError("Suspend: the monotonic clock advanced %llu us across the suspend.",
                   static_cast<unsigned long long>(awake));
    ++failures;
  }
  if (passed + 1'000'000 < awake) {
    base::logError("Suspend: the realtime clock advanced %llu us, less than the monotonic %llu us.",
                   static_cast<unsigned long long>(passed), static_cast<unsigned long long>(awake));
    ++failures;
  }

  failures += useDiskAfterWaking(dataRoot);
  base::logInfo("Suspend: woke with %llu ms awake and %llu ms passed.",
                static_cast<unsigned long long>(awake / 1000),
                static_cast<unsigned long long>(passed / 1000));
  return failures;
#endif
}

// Has the Power service suspend the machine for having had no input: holds the machine awake, sets
// system.power.sleepOnAC to six seconds, which a machine without an AC adapter, as QEMU's are,
// uses, checks that nothing sleeps while it is held, then releases the hold and waits for the
// suspend. Nothing in the suite types or points, so the compositor has been idle long enough
// already, and the suspend comes once the countdown that the release starts over runs out. The
// setting is put back as soon as the machine wakes, before its next six seconds run out. Then the
// same with the session locked and system.power.idleWhileLocked, which applies only while it is.
//
// Only on x86-64 under the harness, for the same reasons as useSuspend.
int useIdleSleep() {
#ifndef __x86_64__
  return 0;
#else
  using namespace desktop;
  using namespace desktop::suspend_test;

  struct stat harness = {};
  if (stat("/Volumes/USBTEST/UsbFixture.txt", &harness)) {
    return 0;
  }

  auto refuses = firmwareDisplay() || venusGpu();

  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.power", error);
  if (!store) {
    base::logError("Idle sleep: the power settings did not open: %s.", error.format().c_str());
    return 1;
  }
  auto failures = sleepsWhenIdle(*store, refuses, false);
  return failures ? failures : sleepsWhenIdle(*store, refuses, true);
#endif
}
