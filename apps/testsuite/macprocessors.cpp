/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <base/log.h>
#include <base/stats.h>
#include <base/system/system.h>
#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

namespace desktop {
namespace {
// The time a processor was busy at its fastest state.
uint64_t atFastest(const stats::Processor &processor) {
  const auto &states = processor.performanceStateMicroseconds;
  return states.empty() ? 0 : states.front();
}

// The time it spent idle without power.
uint64_t withoutPower(const stats::Processor &processor) {
  const auto &states = processor.idleStateMicroseconds;
  return (states.size() > 1) ? states[1] : 0;
}
} // namespace
} // namespace desktop

// That the kernel knows a Mac's fast processors from its efficient ones, runs a busy one at its
// fastest and turns an idle one's power off. On the stand-in for one and on a real one. See
// kernel/performance.md#clusters and kernel/idle.md.
int useMacProcessors() {
  using namespace desktop;
  int failures = 0;
  auto check = [&](bool okay, const char *message) {
    if (!okay) {
      base::logError("A Mac's processors: %s.", message);
      ++failures;
    }
    return okay;
  };

  std::vector<stats::SensorDevice> devices;
  if (!stats::readSensors(devices) ||
      std::none_of(devices.begin(), devices.end(),
                   [](const auto &device) { return device.driver == "driver.applesmc"; })) {
    printf("  No processors of a Mac here.\n");
    return 0;
  }

  std::vector<stats::Processor> before;
  uint64_t uptime = 0;
  if (!check(stats::readProcessors(before, uptime), "they could not be read")) {
    return failures;
  }
  auto slowestBig = UINT32_MAX;
  auto fastestLittle = uint32_t{0};
  for (const auto &processor : before) {
    check(processor.performanceState != kNoPerformanceState, "one's speed is not chosen");
    if (processor.coreKind == SystemCoreKind::kBig) {
      slowestBig = std::min(slowestBig, processor.capacity);
    } else if (check(processor.coreKind == SystemCoreKind::kLittle, "one's kind is not known")) {
      fastestLittle = std::max(fastestLittle, processor.capacity);
    }
  }
  check(fastestLittle && (slowestBig > fastestLittle), "an efficient one is as fast as a fast one");

  // Busy for several of the periods the kernel judges by, and then idle for as long.
  constexpr std::chrono::milliseconds kLong(200);
  auto end = std::chrono::steady_clock::now() + kLong;
  while (std::chrono::steady_clock::now() < end) {
  }
  std::this_thread::sleep_for(kLong);

  std::vector<stats::Processor> after;
  if (!check(stats::readProcessors(after, uptime) && (after.size() == before.size()),
             "they could not be read again")) {
    return failures;
  }
  uint64_t fast = 0;
  uint64_t off = 0;
  for (size_t index = 0; index < after.size(); ++index) {
    fast += atFastest(after[index]) - atFastest(before[index]);
    off += withoutPower(after[index]) - withoutPower(before[index]);
  }
  check(fast > 50'000, "a busy one did not run at its fastest");
  check(off > 50'000, "the idle ones kept their power");
  printf("  Busy for %llu ms at the fastest, idle for %llu ms without power.\n",
         static_cast<unsigned long long>(fast / 1000), static_cast<unsigned long long>(off / 1000));
  return failures;
}
