/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/power.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/systemcall.h>
#include <base/timer.h>
#include <cerrno>
#include <cstdint>
#include <ctime>
#include <device.capnp.h>
#include <device.rpc.h>
#include <fcntl.h>
#include <functional>
#include <gpu/native.h>
#include <power.capnp.h>
#include <power.rpc.h>
#include <settings/registry.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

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
} // namespace

// Whether a display is the firmware's framebuffer, whose driver refuses to suspend since it could
// not bring the picture back; see drivers/firmwarefb. The hardware device set has one. The power
// button's test uses it too.
bool firmwareDisplay() {
  base::Executor executor;
  if (!executor.valid()) {
    return false;
  }

  auto found = false;
  executor.spawn([](base::Executor &executor, bool &found) -> base::Task {
    auto opened = co_await base::openService(executor, "devices");
    if (opened.ok()) {
      base::rpc::Client transport(executor, opened.handles.service.take(),
                                  rpc::DeviceRegistry::kInterfaceId);
      rpc::DeviceRegistry::Client devices(transport);
      transport.start();
      auto request = devices.describeRequest();
      request.setClass("display");
      auto answer = co_await request.send();
      if (answer.ok()) {
        for (auto device : answer.results().getDevices()) {
          for (auto identifier : device.getIdentifiers()) {
            found = found || (std::string_view(identifier.cStr()) == "firmware:framebuffer");
          }
        }
      }
      transport.stop();
    }
    executor.stop();
  }(executor, found));
  executor.run();
  return found;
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

  // The harness waits for QEMU to report the guest asleep, which follows this by the flush and
  // the devices suspending, then wakes it a second later.
  base::logInfo("SUSPEND requested");
  power::Woken woken;
  if (!power::suspend("the suite's suspend test", error, force, &woken)) {
    base::logError("Suspend: suspending failed with %ld.", error);
    return 1;
  }

  // The Device Manager has logged which.
  auto failures = 0;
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

// Has the Power service suspend the machine for having had no input: sets system.power.sleepOnAC to
// fifteen seconds, which a machine without an AC adapter, as QEMU's are, uses, and waits for the
// suspend. Nothing in the suite types or points, so the compositor has been idle long enough
// already, and the suspend starts as soon as Power follows the setting. The setting is put back
// as soon as the machine wakes, before its next fifteen seconds run out.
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

  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  auto failures = 0;
  auto settled = false;
  auto timer = base::Timer::create();
  executor.spawn([](base::Executor &executor, settings::Store &store, bool refuses,
                    base::Timer &timer, bool &settled, int &failures) -> base::Task {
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

    // Watching before the setting changes, so the suspend it causes is the one followed.
    executor.spawn(followSuspend(power, refuses, "the idle suspend", settled, failures,
                                 [&executor] { executor.stop(); }));

    settings::Diagnostic error;
    if (!store.set("sleepOnAC", settings::Value(0.25), error) || !store.save(error)) {
      base::logError("Idle sleep: setting sleepOnAC failed: %s.", error.format().c_str());
      ++failures;
      executor.stop();
      co_return;
    }

    // Power follows the setting within a moment and the suspend takes seconds; a minute means
    // something is stuck.
    timer.setAfter(std::chrono::microseconds(60'000'000));
    co_await base::Awaitable(executor, timer.handle());
    if (!settled) {
      base::logError("Idle sleep: no suspend finished within a minute of the setting changing.");
      ++failures;
      executor.stop();
    }
  }(executor, *store, refuses, timer, settled, failures));
  executor.run();

  if (!store->reset("sleepOnAC", error) || !store->save(error)) {
    base::logError("Idle sleep: putting sleepOnAC back failed: %s.", error.format().c_str());
    ++failures;
  }
  return failures;
#endif
}
