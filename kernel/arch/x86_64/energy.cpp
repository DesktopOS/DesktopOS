/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Energy counters
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/msr.h>
#include <arch/time.h>
#include <base/system/system.h>
#include <cstdio>
#include <kernel/energy.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/spinlock.h>
#include <kernel/trace.h>

// Extends AMD's 32-bit energy counters into totals since boot. See kernel/energy.md.
namespace desktop::kernel {
namespace {
// The energy unit (bits 12:8, the energy as 1/2^n J), each core's counter and the package's. Family
// 17h and later; Hygon's family 18h has the same.
constexpr uint32_t kAmdPowerUnit = 0xc0010299;
constexpr uint32_t kAmdCoreEnergy = 0xc001029a;
constexpr uint32_t kAmdPackageEnergy = 0xc001029b;

// How often a counter is folded into its total at most. The hardware updates the counters about
// every millisecond, so a shorter interval would mostly read the same value; this one makes the
// power trace's figures good to about 1.5 mW at the usual 15.3 uJ unit.
constexpr uint64_t kSamplePeriod = 10000;

// How often a processor that stays busy reads them, by its timer. A busy processor takes no timer
// interrupt of its own when nothing else wants it, and a core's counter wraps after hours at most.
constexpr uint64_t kBusyPeriod = 60000000;

// "AuthenticAMD" and "HygonGenuine", by the first four bytes in EBX.
constexpr uint32_t kAmd = 0x68747541;
constexpr uint32_t kHygon = 0x6f677948;

struct CpuidRegisters {
  uint32_t eax, ebx, ecx, edx;
};

CpuidRegisters cpuid(uint32_t leaf) {
  CpuidRegisters registers;
  asm volatile("cpuid"
               : "=a"(registers.eax), "=b"(registers.ebx), "=c"(registers.ecx), "=d"(registers.edx)
               : "a"(leaf), "c"(0));
  return registers;
}

unsigned family() {
  auto eax = cpuid(1).eax;
  auto base = (eax >> 8) & 0xf;
  return (base == 0xf) ? base + ((eax >> 20) & 0xff) : base;
}

// One hardware counter extended to 64 bits, and the total when it was last sampled, which the
// power trace measures from.
struct Counter {
  uint32_t last = 0;
  bool started = false;
  uint64_t units = 0;
  uint64_t sampledAt = 0;
  uint64_t sampledUnits = 0;
};

// Adds what the counter advanced since it was last read. It wraps at 32 bits, which at the usual
// unit is 65.5 kJ: over an hour at 15 W. Read more often than that, the difference modulo 2^32 is
// the advance.
void fold(Counter &counter, uint32_t raw) {
  if (counter.started) {
    counter.units += static_cast<uint32_t>(raw - counter.last);
  }
  counter.last = raw;
  counter.started = true;
}

struct Core {
  // What tells this core from the others: CPUID's core ID, or the APIC ID without topology
  // extensions, which treats every processor as a core of its own.
  uint32_t key = 0;
  uint32_t processor = 0;
  Counter counter;
};

// Set on the boot processor before any other starts, and not changed after.
bool Supported = false;
unsigned EnergyShift = 0;

// Guards the counters. A core's siblings share its counter, and any processor reads the package's.
// Timer level, since the timer interrupt samples.
Spinlock EnergyLock("energy counters", Irql::kTimer);
Counter Package;
Core Cores[kMaxProcessorInfoCount];
size_t CoreCount = 0;

// Per processor: its core, as an index into Cores plus one (zero for none), when it last sampled,
// and when its timer next samples while it stays busy, or zero. Each processor writes only its own,
// at timer level.
uint8_t CoreOf[kMaxProcessorInfoCount] = {};
uint64_t SampledAt[kMaxProcessorInfoCount] = {};
uint64_t Due[kMaxProcessorInfoCount] = {};

uint64_t microjoules(uint64_t units) {
  auto fraction = units & ((uint64_t{1} << EnergyShift) - 1);
  return (units >> EnergyShift) * 1000000 + ((fraction * 1000000) >> EnergyShift);
}

// The counter's power in milliwatts since it was last sampled, then a new sample from `now`, or
// nothing if the last sample is too recent to say. The clock is each processor's own TSC, so `now`
// can be a little behind another processor's sample.
bool sample(Counter &counter, uint64_t now, uint64_t &milliwatts) {
  if (counter.sampledAt &&
      ((now <= counter.sampledAt) || (now - counter.sampledAt < kSamplePeriod))) {
    return false;
  }
  auto known = counter.sampledAt != 0;
  if (known) {
    milliwatts =
        microjoules(counter.units - counter.sampledUnits) * 1000 / (now - counter.sampledAt);
  }
  counter.sampledAt = now;
  counter.sampledUnits = counter.units;
  return known;
}

// Folds processor `number`'s core counter and the package's into their totals, unless it did so
// within the last period, and records their power if the power category is traced. At timer level.
void energySample(unsigned number, uint64_t now) {
  if ((now > SampledAt[number]) && (now - SampledAt[number] < kSamplePeriod)) {
    return;
  }
  SampledAt[number] = now;

  uint64_t packagePower = 0;
  uint64_t corePower = 0;
  bool packageKnown = false;
  bool coreKnown = false;
  unsigned processor = 0;
  {
    Spinlock::Region region(EnergyLock);
    auto &core = Cores[CoreOf[number] - 1];
    fold(core.counter, static_cast<uint32_t>(readMsr(kAmdCoreEnergy)));
    coreKnown = sample(core.counter, now, corePower);
    processor = core.processor;

    if (!Package.sampledAt ||
        ((now > Package.sampledAt) && (now - Package.sampledAt >= kSamplePeriod))) {
      fold(Package, static_cast<uint32_t>(readMsr(kAmdPackageEnergy)));
      packageKnown = sample(Package, now, packagePower);
    }
  }

  if (!traceEnabled(TraceCategory::kPower)) {
    return;
  }
  if (packageKnown) {
    traceCounter(TraceCategory::kPower, "packagePower", packagePower);
  }
  if (coreKnown) {
    // Named by the core's first processor, so both threads of a core draw one line.
    char name[24];
    snprintf(name, sizeof(name), "core%uPower", processor);
    traceCounter(TraceCategory::kPower, name, corePower);
  }
}

// This processor's number, if it has a core to sample.
bool sampling(unsigned &number) {
  number = currentPcb()->number;
  return Supported && (number < kMaxProcessorInfoCount) && CoreOf[number];
}
} // namespace

void initializeEnergyCounters() {
  auto number = currentPcb()->number;
  if (number == 0) {
    auto vendor = cpuid(0).ebx;
    auto highest = cpuid(0x80000000).eax;
    Supported = ((vendor == kAmd) || (vendor == kHygon)) && (family() >= 0x17) &&
                (highest >= 0x80000007) && (cpuid(0x80000007).edx & (1u << 14));
    if (Supported) {
      EnergyShift = (readMsr(kAmdPowerUnit) >> 8) & 0x1f;
    }
  }
  if (!Supported || (number >= kMaxProcessorInfoCount)) {
    return;
  }

  // Topology extensions give the core ID; both threads of a core report the same one.
  auto topology = (cpuid(0x80000000).eax >= 0x8000001e) && (cpuid(0x80000001).ecx & (1u << 22));
  auto key =
      topology ? (cpuid(0x8000001e).ebx & 0xff) : static_cast<uint32_t>(currentPcb()->apicId);

  Spinlock::Region region(EnergyLock);
  auto *end = Cores + CoreCount;
  auto *core = std::find_if(Cores, end, [key](const Core &core) { return core.key == key; });
  if (core == end) {
    core->key = key;
    core->processor = number;
    ++CoreCount;
  }
  core->processor = std::min(core->processor, number);
  CoreOf[number] = static_cast<uint8_t>(core - Cores + 1);
}

void resumeEnergyCounters() {
  if (!Supported) {
    return;
  }

  Spinlock::Region region(EnergyLock);
  Package.started = false;
  Package.sampledAt = 0;
  for (size_t index = 0; index < CoreCount; ++index) {
    Cores[index].counter.started = false;
    Cores[index].counter.sampledAt = 0;
  }
}

void energySwitch(bool toIdle, uint64_t now) {
  InterruptProtection::Region protection(Irql::kTimer);
  unsigned number = 0;
  if (!sampling(number)) {
    return;
  }

  energySample(number, now);

  // An idle processor's counter barely moves, and a timer would only wake it.
  if (toIdle) {
    if (Due[number]) {
      withdrawPreemption(Due[number]);
      Due[number] = 0;
    }
  } else if (!Due[number]) {
    Due[number] = now + kBusyPeriod;
    requestPreemption(Due[number]);
  }
}

uint64_t energyTimer(uint64_t now) {
  unsigned number = 0;
  if (!sampling(number)) {
    return kNoDeadline;
  }

  // Every timer interrupt is a chance to read, which keeps a busy processor's trace samples close
  // together; the busy timer only guarantees one a minute.
  energySample(number, now);
  if (Due[number] && (now >= Due[number])) {
    Due[number] = now + kBusyPeriod;
  }
  return Due[number] ? Due[number] : kNoDeadline;
}

SystemCallError readEnergy(uint64_t &packageMicrojoules, SystemCoreEnergy *cores, size_t capacity,
                           size_t &count) {
  if (!Supported) {
    return SystemCallError::kNoCall;
  }

  // The package's counter is read now. So is this processor's core's, since it is awake to do it;
  // the others are as their processors last sampled them.
  Spinlock::Region region(EnergyLock);
  fold(Package, static_cast<uint32_t>(readMsr(kAmdPackageEnergy)));
  auto number = currentPcb()->number;
  if ((number < kMaxProcessorInfoCount) && CoreOf[number]) {
    fold(Cores[CoreOf[number] - 1].counter, static_cast<uint32_t>(readMsr(kAmdCoreEnergy)));
  }

  packageMicrojoules = microjoules(Package.units);
  count = std::min(capacity, CoreCount);
  for (size_t index = 0; index < count; ++index) {
    cores[index] = {.processor = Cores[index].processor,
                    .microjoules = microjoules(Cores[index].counter.units)};
  }
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel
