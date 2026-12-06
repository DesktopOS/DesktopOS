/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Processor package state
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/cpuid.h>
#include <arch/msr.h>
#include <arch/time.h>
#include <base/system/system.h>
#include <iterator>
#include <kernel/kernel.h>
#include <kernel/package.h>
#include <kernel/processor.h>

// Reads Intel's thermal, power limit and package idle state registers. See kernel/package.md.
namespace desktop::kernel {
namespace {
// "GenuineIntel", by its first four bytes in EBX.
constexpr uint32_t kIntel = 0x756e6547;

// CPUID leaf 6, EAX: each processor's temperature sensor and the package's.
constexpr uint32_t kCpuidProcessorSensor = 1u << 0;
constexpr uint32_t kCpuidPackageSensor = 1u << 6;

// These two are architectural, and CPUID says whether they exist.
constexpr uint32_t kProcessorThermalStatus = 0x19c;
constexpr uint32_t kPackageThermalStatus = 0x1b1;

// The rest are particular to models, so each is read with readMsrSafe. A processor without one, or
// a hypervisor answering zero for it, leaves the figure out.
constexpr uint32_t kTemperatureTarget = 0x1a2;
constexpr uint32_t kPowerUnit = 0x606;
constexpr uint32_t kPackagePowerLimit = 0x610;
constexpr uint32_t kThrottledTime = 0x613;
constexpr uint32_t kPackagePowerInfo = 0x614;
constexpr uint32_t kPlatformPowerLimit = 0x65c;
constexpr uint32_t kPeakPowerLimit = 0x601;
constexpr uint32_t kCoreLimitReasons = 0x64f;

struct IdleState {
  uint32_t reg;
  uint32_t state;
};

// The package's residency registers, which count at the time stamp counter's rate.
constexpr IdleState kIdleStates[] = {
    {0x60d, 2}, {0x3f8, 3}, {0x3f9, 6}, {0x3fa, 7}, {0x630, 8}, {0x631, 9}, {0x632, 10},
};
static_assert(std::size(kIdleStates) <= kMaxPackageIdleStates);

// A thermal status register gives the temperature as how far it is below the one
// TEMPERATURE_TARGET names, where the hardware slows the processor whatever it was asked to do.
// That register's offset moves the point where it starts doing so down.
constexpr int32_t maximum(uint64_t target) { return static_cast<int32_t>((target >> 16) & 0xff); }

constexpr int32_t limit(uint64_t target) {
  return maximum(target) - static_cast<int32_t>((target >> 24) & 0x3f);
}

constexpr int32_t temperature(uint64_t target, uint64_t status) {
  return maximum(target) - static_cast<int32_t>((status >> 16) & 0x7f);
}

// Power in the unit register's bits 3:0, as 1/2^n W.
constexpr uint32_t milliwatts(uint64_t unit, uint64_t value) {
  return static_cast<uint32_t>((value * 1000) >> (unit & 0xf));
}

// Time in the unit register's bits 19:16, as 1/2^n s.
constexpr uint64_t microseconds(uint64_t unit, uint64_t value) {
  return (value * 1000000) >> ((unit >> 16) & 0xf);
}

// Half of a power limit register: the power in bits 14:0, whether the limit is on in bit 15, and
// the window in bits 23:17, as 2^Y * (1 + Z/4) with Y in the low five and Z in the high two.
constexpr SystemPowerLimit powerLimit(uint64_t unit, uint32_t half) {
  if (!(half & (1u << 15))) {
    return {};
  }
  auto window = (uint64_t{1} << ((half >> 17) & 0x1f)) * (4 + ((half >> 22) & 3));
  return {.milliwatts = milliwatts(unit, half & 0x7fff),
          .windowMilliseconds = static_cast<uint32_t>(microseconds(unit, window) / 4000)};
}

struct Reason {
  uint32_t bit;
  uint32_t flag;
};

// CORE_PERF_LIMIT_REASONS, whose low half is what holds now and its high half what has since the
// register was cleared, which nothing here does. Left out are bit 4, where the hardware keeps the
// cores' idle time steady, and bit 13, where it only smooths a change of speed.
constexpr Reason kReasons[] = {
    {0, kLimitedByHotSignal},
    {1, kLimitedByTemperature},
    {5, kLimitedByAverageTemperature},
    {6, kLimitedByRegulatorTemperature},
    {7, kLimitedByRegulatorCurrent},
    {8, kLimitedByOther},
    {10, kLimitedBySustainedPower},
    {11, kLimitedByBurstPower},
    {12, kLimitedByTurbo},
};

constexpr uint32_t limitReasons(uint32_t half) {
  uint32_t flags = 0;
  for (const auto &reason : kReasons) {
    if (half & (1u << reason.bit)) {
      flags |= reason.flag;
    }
  }
  return flags;
}

// What an XPS 13 DX13260's registers held under Linux, which read them as 34 C, 15 W over 32 s, 35
// W over 1 ms, and 90 W over 28 s and 95 W for the platform.
constexpr uint64_t kTestTarget = 0x80640000;
constexpr uint64_t kTestUnit = 0x000a0e03;
static_assert(limit(kTestTarget) == 100);
static_assert(limit(kTestTarget | (10u << 24)) == 90);
static_assert(temperature(kTestTarget, 0x88420800) == 34);
static_assert(powerLimit(kTestUnit, 0x001f8078).milliwatts == 15000);
static_assert(powerLimit(kTestUnit, 0x001f8078).windowMilliseconds == 32000);
static_assert(powerLimit(kTestUnit, 0x00018118).milliwatts == 35000);
static_assert(powerLimit(kTestUnit, 0x00018118).windowMilliseconds == 0);
static_assert(powerLimit(kTestUnit, 0x00dd82d0).milliwatts == 90000);
static_assert(powerLimit(kTestUnit, 0x00dd82d0).windowMilliseconds == 28000);
static_assert(powerLimit(kTestUnit, 0x000082f8).milliwatts == 95000);
static_assert(powerLimit(kTestUnit, 0x00000078).milliwatts == 0);
static_assert(milliwatts(kTestUnit, 0x2e8) == 93000);
static_assert(limitReasons(0x1900) == (kLimitedByOther | kLimitedByBurstPower | kLimitedByTurbo));

bool hasSensor(uint32_t bit) {
  auto highest = cpuid(0);
  return (highest.ebx == kIntel) && (highest.eax >= 6) && (cpuid(6).eax & bit);
}

// Where the processors' temperatures go. Each writes only its own.
struct Temperatures {
  SystemProcessorTemperature entries[kMaxProcessorInfoCount];
  bool read[kMaxProcessorInfoCount];
};

// On every processor, at IPI level. The target is read beside the status, since a hybrid machine's
// kinds of core can differ in it.
void readTemperature(void *context) {
  auto &temperatures = *static_cast<Temperatures *>(context);
  auto number = currentPcb()->number;
  uint64_t target = 0;
  if ((number >= kMaxProcessorInfoCount) || !readMsrSafe(kTemperatureTarget, target) ||
      !maximum(target)) {
    return;
  }
  temperatures.entries[number] = {.processor = static_cast<uint32_t>(number),
                                  .celsius = temperature(target, readMsr(kProcessorThermalStatus)),
                                  .limitCelsius = limit(target)};
  temperatures.read[number] = true;
}
} // namespace

SystemCallError readPackage(SystemPackageInfo &info) {
  if (!hasSensor(kCpuidPackageSensor)) {
    return SystemCallError::kNoCall;
  }

  info = {};
  uint64_t value = 0;
  if (readMsrSafe(kTemperatureTarget, value) && maximum(value)) {
    info.known |= kPackageTemperature;
    info.celsius = temperature(value, readMsr(kPackageThermalStatus));
    info.limitCelsius = limit(value);
  }

  if (readMsrSafe(kCoreLimitReasons, value)) {
    info.known |= kPackageLimitReasons;
    info.limitedBy = limitReasons(static_cast<uint32_t>(value) & 0xffff);
    info.wasLimitedBy = limitReasons(static_cast<uint32_t>(value) >> 16);
  }

  uint64_t unit = 0;
  if (readMsrSafe(kPowerUnit, unit)) {
    if (readMsrSafe(kPackagePowerLimit, value)) {
      info.sustained = powerLimit(unit, static_cast<uint32_t>(value));
      info.burst = powerLimit(unit, static_cast<uint32_t>(value >> 32));
    }
    if (readMsrSafe(kPlatformPowerLimit, value)) {
      info.platformSustained = powerLimit(unit, static_cast<uint32_t>(value));
      info.platformBurst = powerLimit(unit, static_cast<uint32_t>(value >> 32));
    }
    if (readMsrSafe(kPeakPowerLimit, value)) {
      info.peakMilliwatts = milliwatts(unit, value & 0x1fff);
    }
    if (readMsrSafe(kPackagePowerInfo, value)) {
      info.baseMilliwatts = milliwatts(unit, value & 0x7fff);
    }
    if (readMsrSafe(kThrottledTime, value)) {
      info.known |= kPackageThrottledTime;
      info.throttledMicroseconds = microseconds(unit, static_cast<uint32_t>(value));
    }
  }

  info.idleStateCount = static_cast<uint32_t>(readPackageIdleStates(info.idleStates));
  return SystemCallError::kSuccess;
}

size_t readPackageIdleStates(SystemPackageIdleState *states) {
  if (cpuid(0).ebx != kIntel) {
    return 0;
  }

  size_t count = 0;
  for (const auto &state : kIdleStates) {
    uint64_t value = 0;
    if (readMsrSafe(state.reg, value) && value) {
      states[count++] = {.state = state.state, .microseconds = value / TscCyclesInOneMicrosecond};
    }
  }
  return count;
}

SystemCallError readProcessorTemperatures(SystemProcessorTemperature *entries, size_t capacity,
                                          size_t &count) {
  if (!hasSensor(kCpuidProcessorSensor)) {
    return SystemCallError::kNoCall;
  }

  Temperatures temperatures = {};
  ipiCall(readTemperature, &temperatures);

  count = 0;
  for (size_t number = 0; (number < kMaxProcessorInfoCount) && (count < capacity); ++number) {
    if (temperatures.read[number]) {
      entries[count++] = temperatures.entries[number];
    }
  }
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel
