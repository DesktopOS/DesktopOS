/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Energy counters
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/cpuid.h>
#include <arch/msr.h>
#include <arch/time.h>
#include <base/system/system.h>
#include <cstdio>
#include <kernel/debug.h>
#include <kernel/energy.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/spinlock.h>
#include <kernel/trace.h>

// Extends the processor's 32-bit energy counters into totals since boot: AMD's per core and
// package, and Intel's RAPL domains. See kernel/energy.md.
namespace desktop::kernel {
namespace {
// The energy unit (bits 12:8, the energy as 1/2^n J), each core's counter and the package's. Family
// 17h and later; Hygon's family 18h has the same.
constexpr uint32_t kAmdPowerUnit = 0xc0010299;
constexpr uint32_t kAmdCoreEnergy = 0xc001029a;
constexpr uint32_t kAmdPackageEnergy = 0xc001029b;

// Intel's RAPL unit register, whose bits 12:8 give the energy unit as AMD's do.
constexpr uint32_t kIntelPowerUnit = 0x606;

// How often a counter is folded into its total at most. The hardware updates the counters about
// every millisecond, so a shorter interval would mostly read the same value; this one makes the
// power trace's figures good to about 1.5 mW at AMD's usual 15.3 uJ unit.
constexpr uint64_t kSamplePeriod = 10000;

// How often a processor that stays busy reads them, by its timer. A busy processor takes no timer
// interrupt of its own when nothing else wants it, and a counter wraps after hours at most.
constexpr uint64_t kBusyPeriod = 60000000;

// "AuthenticAMD", "HygonGenuine" and "GenuineIntel", by the first four bytes in EBX.
constexpr uint32_t kAmd = 0x68747541;
constexpr uint32_t kHygon = 0x6f677948;
constexpr uint32_t kIntel = 0x756e6547;

// The parts of the machine counted as a whole, wherever a processor reads them: their RAPL status
// register on Intel, where SystemEnergyInfo reports them, and their power trace counter.
struct Domain {
  uint32_t intelRegister;
  uint32_t bit;
  uint64_t SystemEnergyInfo::*field;
  const char *traceName;
};

constexpr Domain kDomains[] = {
    {0x611, kEnergyPackage, &SystemEnergyInfo::package, "packagePower"},
    {0x639, kEnergyCores, &SystemEnergyInfo::cores, "coresPower"},
    {0x641, kEnergyGraphics, &SystemEnergyInfo::graphics, "graphicsPower"},
    {0x619, kEnergyMemory, &SystemEnergyInfo::memory, "memoryPower"},
    {0x64d, kEnergyPlatform, &SystemEnergyInfo::platform, "platformPower"},
};
constexpr size_t kDomainCount = sizeof(kDomains) / sizeof(kDomains[0]);
constexpr size_t kPackageDomain = 0;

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

// Adds what the counter advanced since it was last read. It wraps at 32 bits, which at AMD's usual
// unit is 65.5 kJ, over an hour at 15 W, and at Intel's usual 61 uJ is 262 kJ. Read more often than
// that, the difference modulo 2^32 is the advance.
void fold(Counter &counter, uint32_t raw) {
  if (counter.started) {
    counter.units += static_cast<uint32_t>(raw - counter.last);
  }
  counter.last = raw;
  counter.started = true;
}

// Whether the counter has ever moved from zero. One that has not belongs to a domain the processor
// has a register for and does not count, or has not used yet.
bool counts(const Counter &counter) { return counter.last || counter.units; }

struct Core {
  // What tells this core from the others: CPUID's core ID, or the APIC ID without topology
  // extensions, which treats every processor as a core of its own.
  uint32_t key = 0;
  uint32_t processor = 0;
  Counter counter;
};

// Which counters the processor has. Set on the boot processor before any other starts, and not
// changed after; so are EnergyShift and DomainRegisters.
enum class Counters { kNone, kAmd, kIntel };
Counters Kind = Counters::kNone;
unsigned EnergyShift = 0;

// Each domain's status register, or zero where it is not counted. AMD counts only the package as a
// whole; its cores are counted one by one.
uint32_t DomainRegisters[kDomainCount] = {};

// Guards the counters. A core's siblings share its counter, and any processor reads the domains'.
// Timer level, since the timer interrupt samples.
Spinlock EnergyLock("energy counters", Irql::kTimer);
Counter Domains[kDomainCount];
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

// Folds processor `number`'s core counter, if it has one, and the domains' into their totals,
// unless it did so within the last period, and records their power if the power category is
// traced. At timer level.
void energySample(unsigned number, uint64_t now) {
  if ((now > SampledAt[number]) && (now - SampledAt[number] < kSamplePeriod)) {
    return;
  }
  SampledAt[number] = now;

  uint64_t domainPower[kDomainCount] = {};
  bool domainKnown[kDomainCount] = {};
  uint64_t corePower = 0;
  bool coreKnown = false;
  unsigned processor = 0;
  {
    Spinlock::Region region(EnergyLock);
    if (CoreOf[number]) {
      auto &core = Cores[CoreOf[number] - 1];
      fold(core.counter, static_cast<uint32_t>(readMsr(kAmdCoreEnergy)));
      coreKnown = sample(core.counter, now, corePower);
      processor = core.processor;
    }

    // The domains are sampled together, so the package's sample says when all of them were.
    const auto &package = Domains[kPackageDomain];
    if (!package.sampledAt ||
        ((now > package.sampledAt) && (now - package.sampledAt >= kSamplePeriod))) {
      for (size_t domain = 0; domain < kDomainCount; ++domain) {
        if (DomainRegisters[domain]) {
          fold(Domains[domain], static_cast<uint32_t>(readMsr(DomainRegisters[domain])));
          domainKnown[domain] =
              sample(Domains[domain], now, domainPower[domain]) && counts(Domains[domain]);
        }
      }
    }
  }

  if (!traceEnabled(TraceCategory::kPower)) {
    return;
  }
  for (size_t domain = 0; domain < kDomainCount; ++domain) {
    if (domainKnown[domain]) {
      traceCounter(TraceCategory::kPower, kDomains[domain].traceName, domainPower[domain]);
    }
  }
  if (coreKnown) {
    // Named by the core's first processor, so both threads of a core draw one line.
    char name[24];
    snprintf(name, sizeof(name), "core%uPower", processor);
    traceCounter(TraceCategory::kPower, name, corePower);
  }
}

// This processor's number, if it has counters to sample: on AMD its core's, on Intel the domains',
// which any processor reads.
bool sampling(unsigned &number) {
  number = currentPcb()->number;
  if ((Kind == Counters::kNone) || (number >= kMaxProcessorInfoCount)) {
    return false;
  }
  return (Kind == Counters::kIntel) || CoreOf[number];
}

// Whether this Intel processor has RAPL, and which of its domains it counts. CPUID does not say,
// and a model list would need updating for every new processor, so each register is read with
// readMsrSafe. A domain whose register exists is read from then on, and reported once it has moved
// from zero: the graphics domain's can still be zero this early, while nothing has used the GPU. A
// virtual machine without the registers faults on the unit register.
bool probeIntel() {
  uint64_t unit = 0;
  if (!readMsrSafe(kIntelPowerUnit, unit)) {
    return false;
  }

  uint32_t found[kDomainCount] = {};
  bool moved[kDomainCount] = {};
  for (size_t domain = 0; domain < kDomainCount; ++domain) {
    uint64_t value = 0;
    if (readMsrSafe(kDomains[domain].intelRegister, value)) {
      found[domain] = kDomains[domain].intelRegister;
      moved[domain] = static_cast<uint32_t>(value) != 0;
    }
  }
  if (!moved[kPackageDomain]) {
    return false;
  }

  std::copy_n(found, kDomainCount, DomainRegisters);
  EnergyShift = (unit >> 8) & 0x1f;
  DbgPrintf("RAPL energy counters: package%s%s%s%s, unit 1/%llu J", moved[1] ? ", cores" : "",
            moved[2] ? ", graphics" : "", moved[3] ? ", memory" : "", moved[4] ? ", platform" : "",
            static_cast<unsigned long long>(1ull << EnergyShift));
  return true;
}
} // namespace

void initializeEnergyCounters() {
  auto number = currentPcb()->number;
  if (number == 0) {
    auto vendor = cpuid(0).ebx;
    auto highest = cpuid(0x80000000).eax;
    if (((vendor == kAmd) || (vendor == kHygon)) && (family() >= 0x17) && (highest >= 0x80000007) &&
        (cpuid(0x80000007).edx & (1u << 14))) {
      Kind = Counters::kAmd;
      EnergyShift = (readMsr(kAmdPowerUnit) >> 8) & 0x1f;
      DomainRegisters[kPackageDomain] = kAmdPackageEnergy;
    } else if ((vendor == kIntel) && probeIntel()) {
      Kind = Counters::kIntel;
    }
  }

  // Intel counts its cores only together, so only AMD's processors need their cores found.
  if ((Kind != Counters::kAmd) || (number >= kMaxProcessorInfoCount)) {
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
  if (Kind == Counters::kNone) {
    return;
  }

  Spinlock::Region region(EnergyLock);
  for (auto &domain : Domains) {
    domain.started = false;
    domain.sampledAt = 0;
  }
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

SystemCallError readEnergy(SystemEnergyInfo &info, SystemCoreEnergy *cores, size_t capacity,
                           size_t &count) {
  if (Kind == Counters::kNone) {
    return SystemCallError::kNoCall;
  }

  // The domains are read now. So is this processor's core's counter, since it is awake to do it;
  // the other cores' are as their processors last sampled them.
  info = {};
  Spinlock::Region region(EnergyLock);
  for (size_t domain = 0; domain < kDomainCount; ++domain) {
    if (DomainRegisters[domain]) {
      fold(Domains[domain], static_cast<uint32_t>(readMsr(DomainRegisters[domain])));
      if (counts(Domains[domain])) {
        info.domains |= kDomains[domain].bit;
        info.*kDomains[domain].field = microjoules(Domains[domain].units);
      }
    }
  }

  auto number = currentPcb()->number;
  if ((number < kMaxProcessorInfoCount) && CoreOf[number]) {
    fold(Cores[CoreOf[number] - 1].counter, static_cast<uint32_t>(readMsr(kAmdCoreEnergy)));
  }

  // AMD's cores together are the sum of their own counters.
  if (CoreCount) {
    info.domains |= kEnergyCores;
    for (size_t index = 0; index < CoreCount; ++index) {
      info.cores += microjoules(Cores[index].counter.units);
    }
  }

  count = std::min(capacity, CoreCount);
  for (size_t index = 0; index < count; ++index) {
    cores[index] = {.processor = Cores[index].processor,
                    .microjoules = microjoules(Cores[index].counter.units)};
  }
  return SystemCallError::kSuccess;
}
} // namespace desktop::kernel
