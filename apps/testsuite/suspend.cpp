/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/power.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/systemcall.h>
#include <cerrno>
#include <cstdint>
#include <ctime>
#include <device.capnp.h>
#include <device.rpc.h>
#include <fcntl.h>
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
// waking. Everything after this in the suite runs on the woken machine.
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

  auto monotonic = microseconds(CLOCK_MONOTONIC);
  auto realtime = microseconds(CLOCK_REALTIME);

  // Without the firmware's display, which refuses: every other device is still suspended and
  // checked. Forcing only then keeps a driver that stops answering suspend from going unnoticed.
  auto force = firmwareDisplay();
  if (force) {
    base::logInfo("Suspend: the display is the firmware's, which cannot resume; suspending "
                  "without it.");
  }

  // The harness waits for QEMU to report the guest asleep, which follows this by the flush and
  // the devices suspending, then wakes it a second later.
  base::logInfo("SUSPEND requested");
  if (!power::suspend("the suite's suspend test", error, force)) {
    base::logError("Suspend: suspending failed with %ld.", error);
    return 1;
  }

  // The monotonic clock did not count the sleep; the realtime clock did, to the CMOS clock's
  // second, so it advanced by at least as much less that second.
  auto failures = 0;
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
