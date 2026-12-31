/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/apic.h>
#include <arch/boot.h>
#include <arch/cpuid.h>
#include <arch/descriptor.h>
#include <arch/exception.h>
#include <arch/guest_cpu.h>
#include <arch/machine_check.h>
#include <arch/msr.h>
#include <arch/port.h>
#include <arch/time.h>
#include <kernel/boot.h>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>
#include <machine/firmware_tables.h>
#include <stdlib.h>
#include <x86intrin.h>

extern void *StartAp16;
extern void *StartApEnd;

namespace desktop::kernel::boot {

static bool BootPatInitialized;
bool SupervisorAccessPrevention;

void initializeBootPat() {
  asm volatile("wbinvd" ::: "memory");
  invalidateTlb();
  writeMsr(kIA32Pat, kKernelPat);
  invalidateTlb();
  BootPatInitialized = true;
}

GdtRegister GdtRegister = {.limit = sizeof(GdtBsp) - 1};

struct IdtRegister {
  uint16_t limit;
  uint64_t base;
} Packed(2);

IdtRegister IdtRegister = {.limit = sizeof(Idt) - 1, .base = reinterpret_cast<uint64_t>(Idt)};

alignas(kPageSize) uintptr_t InitialStack[0x600];

static void initializeRealtimeClock();

// The divide configuration initializeLocalApic gives the APIC timer, by which its count runs slower
// than its input clock.
constexpr uint32_t kApicTimerDivisor = 16;

// In hertz, the APIC timer's as it counts, after the divisor. Zero where unknown.
struct TimerFrequencies {
  uint64_t tsc;
  uint64_t apic;
  constexpr bool known() const { return tsc && apic; }
};

// The TSC's and the APIC timer's rates from what CPUID leaves 0x15 and 0x16 report, as Intel
// processors do from Skylake on. Leaf 0x15 gives the ratio of the TSC to the core crystal clock
// (EBX / EAX) and the crystal's frequency in hertz (ECX), which some leave zero; the crystal then
// follows from leaf 0x16's nominal frequency in megahertz. The APIC timer's input is that crystal
// whenever leaf 0x15 gives the ratio (Intel SDM volume 3A, 11.5.4). Unknown if anything needed is
// zero.
constexpr TimerFrequencies timerFrequencies(uint32_t denominator, uint32_t numerator,
                                            uint32_t crystalHertz, uint32_t nominalMegahertz) {
  if (!denominator || !numerator) {
    return {};
  }

  uint64_t crystal = crystalHertz;
  if (!crystal) {
    crystal = uint64_t{nominalMegahertz} * 1000000 * denominator / numerator;
  }

  return {.tsc = crystal * numerator / denominator, .apic = crystal / kApicTimerDivisor};
}

// The Core 5 320 in the Dell XPS 13 DX13260: a 38.4 MHz crystal and a TSC at 130/2 of it.
static_assert(timerFrequencies(2, 0x82, 38400000, 0).tsc == 2496000000);
static_assert(timerFrequencies(2, 0x82, 38400000, 0).apic == 2400000);
// A processor leaving the crystal out: 2.5 GHz nominal at the same ratio gives the same crystal.
static_assert(timerFrequencies(2, 0x82, 0, 2496).apic == 2400000);
static_assert(!timerFrequencies(0, 0, 0, 0).known());

// The time stamp counter halfway through `operation`, which it surrounds: when what the operation
// did happened, to within half of what it took.
template <typename Operation> static uint64_t timeOf(Operation operation) {
  auto before = readTimeStampCounter();
  operation();
  return before + (readTimeStampCounter() - before) / 2;
}

static void calibrateTimer() {
  assert(!ApicTimerHertz);
  assert(!TscRate.known());

  auto highest = cpuid(0).eax;
  if (highest >= 0x15) {
    auto ratio = cpuid(0x15);
    auto nominal = (highest >= 0x16) ? (cpuid(0x16).eax & 0xffff) : 0;
    auto frequencies = timerFrequencies(ratio.eax, ratio.ebx, ratio.ecx, nominal);
    if (frequencies.known()) {
      TscRate = CounterRate(frequencies.tsc);
      ApicTimerHertz = frequencies.apic;
      DbgPrintf("The TSC runs at %lu Hz and the APIC timer at %lu Hz, from CPUID", TscRate.hertz(),
                ApicTimerHertz);
      return;
    }
  }

  // Otherwise the TSC is measured against the PIT's channel 2, whose output port 0x61 shows, and
  // the APIC timer against the TSC. Disable the speaker and enable the channel's gate.
  constexpr uint16_t kControlPortB = 0x61;
  writePort8(kControlPortB, (readPort8(kControlPortB) & ~2) | 1);

  stopLegacyTimer();

  // Set PIT to use counter 2 in binary counter mode with 2x read/write, in one-shot mode.
  constexpr uint16_t kPicControl = 0x43;
  writePort8(kPicControl, 0xb0);

  // The PIT counts at a third of 3.579545 MHz, so this is 32 ms. Setting the high byte starts the
  // count.
  constexpr uint64_t kThreePitHertz = 3579545;
  constexpr uint16_t kPitCounts = 38182;
  constexpr uint16_t kCounter2 = 0x42;
  writePort8(kCounter2, kPitCounts & 0xff);
  auto start = timeOf([] { writePort8(kCounter2, kPitCounts >> 8); });

  constexpr uint32_t kMostApicCounts = 0xffffffff;
  auto apicStart = timeOf([] { writeApicRegister(ApicRegister::kInitialCount, kMostApicCounts); });

  // Loop until the PIT expires. A port read takes around a microsecond, so the 32 ms take some tens
  // of thousands of reads. Firmware can gate the PIT's clock, as recent Intel platforms allow, and
  // then it never expires; ten million reads end the wait with a panic that says so rather than a
  // hang that says nothing. It expired between the read that shows it and the one before.
  constexpr unsigned kMostReads = 10000000;
  unsigned reads = 0;
  auto last = start;
  auto end = start;
  for (;;) {
    bool expired = false;
    auto read = timeOf([&] { expired = (readPort8(kControlPortB) & 0x20) != 0; });
    if (expired) {
      end = last + (read - last) / 2;
      break;
    }
    last = read;
    if (++reads == kMostReads) {
      panic("The PIT's channel 2 never expired, so the timers cannot be calibrated: CPUID does not "
            "give their frequencies on this processor, and firmware may have gated the PIT");
    }
  }

  uint64_t apicCounts = 0;
  auto apicEnd =
      timeOf([&] { apicCounts = kMostApicCounts - readApicRegister(ApicRegister::kCurrentCount); });
  writeApicRegister(ApicRegister::kInitialCount, 0);

  auto tscHertz = (end - start) * kThreePitHertz / (3 * kPitCounts);
  TscRate = CounterRate(tscHertz);
  ApicTimerHertz = apicCounts * tscHertz / (apicEnd - apicStart);
  DbgPrintf("The TSC runs at %lu Hz and the APIC timer at %lu Hz", TscRate.hertz(), ApicTimerHertz);
}

void stopLegacyTimer() {
  // Counter 0 in mode 0 with a count of zero: one interrupt after 65536 ticks, then nothing.
  constexpr uint16_t kCounter0 = 0x40;
  constexpr uint16_t kPicControl = 0x43;
  writePort8(kPicControl, 0x30);
  writePort8(kCounter0, 0);
  writePort8(kCounter0, 0);
}

// Supervisor mode execution and access prevention: ring zero faults on fetching from, reading or
// writing a page ring three can reach, so a kernel bug that follows a user pointer stops rather
// than running or reading what a program placed there. The kernel never needs either: it reaches
// user memory through the direct map (kernel/memory/memory.md#user-memory), and its cache
// maintenance by user address is empty on this architecture, so nothing here uses stac or clac
// around an access.
//
// Both depend on the processor: x86-64-v3 includes Haswell, which has SMEP but not SMAP. Every
// processor is assumed to report what the boot processor does, since the flag below is one for the
// machine.
static void enableSupervisorProtection() {
  constexpr uint64_t kCr4Smep = 1u << 20;
  constexpr uint64_t kCr4Smap = 1u << 21;
  constexpr uint32_t kLeaf7Smep = 1u << 7;
  constexpr uint32_t kLeaf7Smap = 1u << 20;

  CpuidRegisters features{};
  if (cpuid(0).eax >= 7) {
    features = cpuid(7);
  }

  uint64_t cr4;
  asm volatile("mov %%cr4, %0" : "=r"(cr4));
  if (features.ebx & kLeaf7Smep) {
    cr4 |= kCr4Smep;
  }
  auto access = (features.ebx & kLeaf7Smap) != 0;
  if (access) {
    cr4 |= kCr4Smap;
  }
  asm volatile("mov %0, %%cr4" ::"r"(cr4) : "memory");

  if (StartApData->pcb->number == 0) {
    SupervisorAccessPrevention = access;
    DbgPrintf("Supervisor mode execution prevention %s, access prevention %s",
              (features.ebx & kLeaf7Smep) ? "on" : "unavailable", access ? "on" : "unavailable");
  }
}

// The Intel models whose invlpg may leave a global translation in place while PCIDs are on: Alder
// Lake, Alder Lake-N and Raptor Lake, as Linux lists them (invlpg_miss_ids). Kernel pages are
// global and invalidated with invlpg, so these run without PCIDs. Microcode fixes it, but which
// revision a processor has is not looked at.
static bool missesGlobalTranslations() {
  constexpr uint32_t kIntel = 0x756e6547;
  constexpr uint32_t kModels[] = {0x97, 0x9a, 0xb7, 0xba, 0xbe, 0xbf};

  auto signature = cpuid(1).eax;
  auto model = ((signature >> 4) & 0xf) | ((signature >> 12) & 0xf0);
  return (cpuid(0).ebx == kIntel) && (((signature >> 8) & 0xf) == 6) &&
         std::ranges::contains(kModels, model);
}

// Process-context identifiers, which tag each translation with its address space so that loading
// another keeps it (kernel/memory/memory.md#address-space-tags). Each processor decides for itself,
// since the tags are its own. cr4 takes the bit only in long mode with PCID zero loaded, so this
// cannot be with the others in the trampoline.
static void enableAddressSpaceTags() {
  constexpr uint64_t kCr4Pcide = 1u << 17;
  constexpr uint32_t kLeaf1Pcid = 1u << 17;

  // tlbtags= limits how many are used, for asking whether a fault needs them.
  unsigned count = 0;
  if ((cpuid(1).ecx & kLeaf1Pcid) && !missesGlobalTranslations()) {
    count = static_cast<unsigned>(std::min<uint64_t>(
        commandLineNumber("tlbtags", ProcessorTags::kMostTags), ProcessorTags::kMostTags));
  }

  if (count >= 2) {
    uint64_t cr4;
    asm volatile("mov %%cr4, %0" : "=r"(cr4));
    asm volatile("mov %0, %%cr4" ::"r"(cr4 | kCr4Pcide) : "memory");
    currentPcb()->tags.enable(count);
  }

  if (currentPcb()->number == 0) {
    if (count >= 2) {
      reportPrintf("Address space tags: %u PCIDs on each processor", count);
    } else {
      reportPrintf("Address space tags: off");
    }
  }
}

static void initializeProcessor() {
  // Set up the GS segment to point to the PCB, before anything takes a lock, since a lock reads and
  // writes the protection level there. The boot processor has kept its level in the stand-in block
  // until now (startup.S); an application processor has taken no lock yet, and starts at kNormal.
  // Ring three's gs base, which the entry stubs swap with it, is the same block.
  constexpr uint32_t kIA32GsBase = 0xc0000101;
  constexpr uint32_t kIA32KernelGsBase = 0xc0000102;
  if (StartApData->pcb->number == 0) {
    auto &early = *reinterpret_cast<ProcessorControlBlock *>(EarlyControlBlock);
    StartApData->pcb->irql = early.irql;
    StartApData->pcb->deferredDispatch = early.deferredDispatch;
  }
  writeMsr(kIA32GsBase, reinterpret_cast<uint64_t>(StartApData->pcb));
  writeMsr(kIA32KernelGsBase, reinterpret_cast<uint64_t>(StartApData->pcb));

  // Deny every port in this processor's TSS before anything reaches ring three: the TSS is
  // otherwise zeroed, and a zero bit allows access to that port.
  initializeIoMap(*static_cast<Tss *>(StartApData->pcb->tss));

  // Initialize the PAT as follows:
  //
  // PAT0 = write-back
  // PAT1 = write-through
  // PAT2 = uncacheable
  // PAT3 = strong-uncacheable
  // PAT4 = write-combine
  // PAT5 = write-through
  // PAT6 = uncacheable
  // PAT7 = strong-uncacheable
  if (StartApData->pcb->number != 0 || !BootPatInitialized) {
    writeMsr(kIA32Pat, kKernelPat);
  }

  if (StartApData->pcb->number != 0) {
    asm volatile("lidtq %0" ::"m"(IdtRegister));
  }

  DbgPrintf("Processor %u (apic id %lu) initialized", StartApData->pcb->number,
            StartApData->pcb->apicId);

  initializeSystemCallRegisters();
  enableSupervisorProtection();
  enableAddressSpaceTags();
  initializeMachineChecks();
  initializeLocalApic();
  initializeEnergyCounters();
  initializePerformance();
  initializeGuests();

  if (currentPcb()->number == 0) {
    calibrateTimer();
    initializeRealtimeClock();
  }

  // Enable interrupts.
  asm volatile("sti");

  // Create the idle thread (if this is an AP) and invoke the scheduler.
  if (currentPcb()->number != 0) {
    currentPcb()->idleThread =
        Thread::create(idleThread, const_cast<bool *>(&StartApData->initFinished));

    currentPcb()->idleThread->setPriority(Thread::Priority::kIdle);

    // Never back here: the startup trampoline that called this has nothing after the call.
    scheduleFromBoot("An application processor was never scheduled");
  }
}

void initializeSystemCallRegisters() {
  // Point the syscall instruction at the system call entry. The selectors are bases the processor
  // offsets from: syscall loads kernel ss from eight bytes past the kernel code descriptor, and
  // sysretq loads user ss and cs from eight and sixteen bytes past kUserCode32Selector, with RPL
  // forced to three.
  //
  // Long mode guarantees the instruction exists, so the feature bit is only checked, not acted on.
  assert(cpuid(0x80000001).edx & (1 << 11));

  writeMsr(kIA32Star,
           (uint64_t{kUserCode32Selector} << 48) | (uint64_t{kKernelCodeSelector} << 32));
  writeMsr(kIA32Lstar, reinterpret_cast<uint64_t>(systemCallEntry));
  writeMsr(kIA32Fmask, kSystemCallFlagMask);
}

void initializeLocalApic() {
  enterApicMode();

  // Enable the APIC with an explicit spurious vector. Nothing has reset that field, so on a warm
  // start it holds whatever the firmware or previous OS set, and spurious interrupts would arrive
  // on a vector with no handler.
  writeApicRegister(ApicRegister::kSpuriousInterruptVector, kApicEnabled | kSpuriousVector);

  // Enabling the APIC also re-enables every local vector table entry, and the ones this kernel does
  // not use hold leftover settings (a thermal or performance counter interrupt on someone else's
  // vector), so mask them. The version register's max LVT entry field (count minus one) says which
  // exist; writing an unimplemented one raises #GP. The timer is excluded because it is programmed
  // below.
  struct MaskableLvt {
    ApicRegister reg;
    uint32_t leastEntries;
  };

  constexpr MaskableLvt kMaskableLvts[] = {
      {ApicRegister::kLvtLint0, 5},   {ApicRegister::kLvtLint1, 5},
      {ApicRegister::kLvtError, 5},   {ApicRegister::kLvtPerformanceCounter, 5},
      {ApicRegister::kLvtThermal, 6}, {ApicRegister::kLvtCmci, 7},
  };

  auto entries = ((readApicRegister(ApicRegister::kLocalApicVersion) >> 16) & 0xff) + 1;
  for (const auto &lvt : kMaskableLvts) {
    if (entries >= lvt.leastEntries) {
      writeApicRegister(lvt.reg, kLvtMasked);
    }
  }

  // Unmask the timer, set to one-shot mode, and specify vector d0.
  writeApicRegister(ApicRegister::kLvtTimer, kTimerVector);

  // Set the timer divide register to divide by kApicTimerDivisor, 16.
  static_assert(kApicTimerDivisor == 16);
  writeApicRegister(ApicRegister::kDivideConfiguration, 3);
}

static void initializeRealtimeClock() {
  setRealtimeClock(readCmosClock() * 1000000);
  DbgPrintf("Time from epoch is %lu seconds", getRealtimeClock() / 1000000);
}

uint64_t readCmosClock() {
  constexpr uint16_t kCmosControl = 0x70;
  constexpr uint16_t kCmosData = 0x71;

  tm now;
  tm prev = {};
  now.tm_isdst = -1;

  for (;;) {
    // Loop until there is no update in progress.
    do {
      writePort8(kCmosControl, 0x8a);
    } while (readPort8(kCmosData) & 0x80);

    writePort8(kCmosControl, 0x80);
    now.tm_sec = readPort8(kCmosData);

    writePort8(kCmosControl, 0x82);
    now.tm_min = readPort8(kCmosData);

    writePort8(kCmosControl, 0x84);
    now.tm_hour = readPort8(kCmosData);

    writePort8(kCmosControl, 0x87);
    now.tm_mday = readPort8(kCmosData);

    writePort8(kCmosControl, 0x88);
    now.tm_mon = readPort8(kCmosData);

    writePort8(kCmosControl, 0x89);
    now.tm_year = readPort8(kCmosData);

    // Data can change between register reads and become inconsistent, so ensure that the same
    // information has been read twice before proceeding.
    if ((prev.tm_sec == now.tm_sec) && (prev.tm_min == now.tm_min) &&
        (prev.tm_hour == now.tm_hour) && (prev.tm_mday == now.tm_mday) &&
        (prev.tm_mon == now.tm_mon) && (prev.tm_year == now.tm_year)) {
      break;
    }

    prev.tm_sec = now.tm_sec;
    prev.tm_min = now.tm_min;
    prev.tm_hour = now.tm_hour;
    prev.tm_mday = now.tm_mday;
    prev.tm_mon = now.tm_mon;
    prev.tm_year = now.tm_year;
  }

  writePort8(kCmosControl, 0xb);
  auto statusB = readPort8(kCmosData);
  if (!(statusB & 4)) {
    // Convert from BCD.
    now.tm_sec = (now.tm_sec & 0xf) + ((now.tm_sec / 16) * 10);
    now.tm_min = (now.tm_min & 0xf) + ((now.tm_min / 16) * 10);
    now.tm_hour = ((now.tm_hour & 0xf) + (((now.tm_hour & 0x70) / 16) * 10)) | (now.tm_hour & 0x80);
    now.tm_mday = (now.tm_mday & 0xf) + ((now.tm_mday / 16) * 10);
    now.tm_mon = (now.tm_mon & 0xf) + ((now.tm_mon / 16) * 10);
    now.tm_year = (now.tm_year & 0xf) + ((now.tm_year / 16) * 10);
  }

  if (!(statusB & 2) && (now.tm_hour & 0x80)) {
    // Convert from 12 hour clock.
    now.tm_hour = ((now.tm_hour & 0x7f) + 12) % 24;
  }

  // Convert the clock's units to struct tm's: the year is two digits from 2000 (tm_year counts from
  // 1900), and the month is one-based (tm_mon is zero-based).
  now.tm_year += 100;
  now.tm_mon -= 1;

  return static_cast<uint64_t>(mktime(&now));
}

static void startProcessor(uint32_t apicId) {
  sendIpi(0, apicId, ApicDeliveryMode::kInit);

  StartApData->initFinished = false;

  // Allocate a PCB for the processor. NumProcessors is only incremented once it is in the table,
  // because running processors walk the table and count together to reach every magazine.
  StartApData->pcb = new ProcessorControlBlock(NumProcessors);
  Processors->push_back(StartApData->pcb);
  ++NumProcessors;
  StartApData->pcb->apicId = apicId;
  StartApData->pcb->currentProcess = currentPcb()->currentProcess;
  StartApData->pcb->pageDirectory = StartApData->pageDirectory;

  // Allocate the TSS and panic stack.
  auto tss = new Tss();
  tss->ist1 =
      addPtr(allocatePool(size_t{3} * kPageSize, MemoryPermissions::kReadWrite, KernelUse::kStacks),
             0x2ff0);
  StartApData->pcb->tss = tss;

  // Create a GDT based on the BSP GDT, and set up the TSS descriptor.
  StartApData->gdtr.base = offsetof(ApStartupData, tempGdt) + 0x9000;
  StartApData->gdt = reinterpret_cast<uint32_t *>(memalign(16, sizeof(GdtBsp)));
  auto tssAddr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(tss));
  StartApData->tempGdt[8] = (tssAddr << 16) | kTssLimit;
  StartApData->tempGdt[9] = ((tssAddr >> 16) & 0xff) | 0x8900 | (tssAddr & 0xff000000);
  StartApData->tempGdt[10] = static_cast<uint32_t>(reinterpret_cast<uint64_t>(tss) >> 32);
  StartApData->tempGdt[11] = 0;
  memcpy(StartApData->gdt, StartApData->tempGdt, sizeof(StartApData->tempGdt));

  // TODO: Sleep 10 ms.

  sendIpi(reinterpret_cast<uintptr_t>(StartApCode) / kPageSize, apicId, ApicDeliveryMode::kStartUp);

  while (!StartApData->initFinished) {
    _mm_pause();
  }
}

void initializeExceptionHandling() {
#define TRAP(vector, handler, gate, ist, error, dpl)                                               \
  new (&Idt[vector]) IdtEntry(IdtEntry::Type::gate, handler##Entry, dpl, ist);
#include <arch/traps.inc>
#undef TRAP

  // NMI gets its own stack, since it can arrive while the current stack is unusable, and a panic
  // raises it on other processors to stop them wherever they are.
  new (&Idt[2]) IdtEntry(IdtEntry::Type::kInterrupt, nmiInterrupt, 0, 1);

  new (&Idt[kDpcVector]) IdtEntry(IdtEntry::Type::kInterrupt, dpcInterrupt);
  new (&Idt[kSchedulerVector]) IdtEntry(IdtEntry::Type::kInterrupt, schedulerInterrupt);
  new (&Idt[kGuestVector]) IdtEntry(IdtEntry::Type::kInterrupt, guestInterrupt);

  for (unsigned line = 0; line < kInterruptLineCount; ++line) {
    new (&Idt[kIrq0Vector + line]) IdtEntry(IdtEntry::Type::kInterrupt, InterruptLineStubs[line]);
  }

  new (&Idt[kTimerVector]) IdtEntry(IdtEntry::Type::kInterrupt, timerInterrupt);
  new (&Idt[kIpiVector]) IdtEntry(IdtEntry::Type::kInterrupt, ipiInterrupt);
  new (&Idt[kSleepVector]) IdtEntry(IdtEntry::Type::kInterrupt, sleepInterrupt);
  new (&Idt[kSpuriousVector]) IdtEntry(IdtEntry::Type::kInterrupt, spuriousInterrupt);
  asm volatile("lidtq %0" ::"m"(IdtRegister));

  std::set_terminate(&terminateHandler);

  for (int i = 0; i < countof(IsrListLock); ++i) {
    new (&IsrListLock[i]) InterruptLineLock(static_cast<Irql>((kIrq0Vector + i) >> 4));
  }
}

void initializeKernel() {
  Processors = new std::vector<ProcessorControlBlock *>;

  // Map the APIC base address (same for each processor).
  ApicBase = reinterpret_cast<volatile uint32_t *>(mapIoSpace(
      0xfee00000, kPageSize, MemoryPermissions::kReadWrite, MemoryCache::kStrongUncacheable));

  // Copy the AP startup code into the low page.
  auto apCodeSize =
      reinterpret_cast<uintptr_t>(&StartApEnd) - reinterpret_cast<uintptr_t>(&StartAp16);

  assert(apCodeSize <= kPageSize);
  memcpy(StartApCode, reinterpret_cast<const void *>(&StartAp16), apCodeSize);

  // Apply proper protections to the AP startup code page.
  protectPages(StartApCode, kPageSize, MemoryPermissions::kReadExecute);

  // Allocate a PCB for the processor. NumProcessors is only incremented once it is in the table,
  // because running processors walk the table and count together to reach every magazine, and a
  // count ahead of the table would index past its end.
  StartApData->pcb = new ProcessorControlBlock(NumProcessors);
  Processors->push_back(StartApData->pcb);
  ++NumProcessors;
  selectApicMode();
  StartApData->pcb->apicId = localApicId();
  StartApData->pcb->tss = &TssBsp;
  asm volatile("mov %%cr3, %0" : "=r"(StartApData->pcb->pageDirectory));

  // Copy the page directory (which must be below 4 GB) to the AP startup data.
  assert(StartApData->pcb->pageDirectory < UINT_MAX);
  StartApData->pageDirectory = static_cast<uint32_t>(StartApData->pcb->pageDirectory);

  // Set up a temporary GDT that can be accessed from real and protected mode.
  memcpy(StartApData->tempGdt, GdtBsp, sizeof(GdtBsp));
  StartApData->gdtr.limit = sizeof(StartApData->tempGdt) - 1;

  // Initialize other startup data. Processors start one at a time on the boot stack, as the boot
  // processor did, which has finished with it by now.
  StartApData->initializeProcessor = initializeProcessor;
  StartApData->stack = reinterpret_cast<uintptr_t>(&InitialStack[countof(InitialStack)]) - 0x10;

  // Perform non-BSP-specific processor initialization.
  initializeProcessor();

  // Pages may be cached in control blocks from now on. Not before: currentPcb() reads a register
  // this function sets, and archPrepareKernelAddressSpace allocates well before this.
  PageMagazinesEnabled = true;

#ifdef DBG
  lockOrderStart();
  lockOrderSelfTest();
  msrSelfTest();
#endif
}

void initializeProcessors() {
  const auto &tables = firmware::readTables();
  if (!tables.hasMadt) {
    // This system does not have an MADT.
    return;
  }

  // Initialize a bitmask to represent legacy IRQs that have been hooked up to the IO APIC. IRQ 2
  // is the cascade interrupt and is not to be connected to the IO APIC.
  int legacyIrq = 1 << 2;

  // Number of processors to start, for diagnosis: a fault that disappears with one processor
  // involves several, and one that persists does not. If absent, every processor the firmware
  // describes starts.
  auto processorLimit = commandLineNumber("smp", 0);

  for (const auto &entry : firmware::madtEntries()) {
    switch (entry.kind) {
    case firmware::MadtEntry::Kind::kProcessor: {
      const auto &processor = entry.processor;

      // The boot processor is running already. Firmware usually lists it first, but nothing says
      // it must, so it is recognized by its ID.
      if (processor.apicId == pcb(0)->apicId) {
        break;
      }

      if (!processor.enabled) {
        DbgPrintf("Processor %llu is disabled",
                  static_cast<unsigned long long>(processor.processorId));
        break;
      }

      if (processorLimit && (NumProcessors >= processorLimit)) {
        DbgPrintf("Processor %llu is not started: smp=%llu",
                  static_cast<unsigned long long>(processor.processorId),
                  static_cast<unsigned long long>(processorLimit));
        break;
      }

      // A device interrupt cannot name a processor above kHighestInterruptDestination without
      // remapping, which this kernel does not use for that, so such a processor would get only
      // interprocessor interrupts.
      if (processor.apicId > kHighestInterruptDestination) {
        DbgPrintf("Processor %llu is not started: its APIC ID %u is beyond interrupt destinations",
                  static_cast<unsigned long long>(processor.processorId), processor.apicId);
        break;
      }

      startProcessor(processor.apicId);
      break;
    }

    case firmware::MadtEntry::Kind::kIoApic: {
      auto itr = IoApics.begin();
      for (; itr != IoApics.end(); ++itr) {
        if (itr->irqBase < entry.ioApic.irqBase) {
          break;
        }
      }

      IoApic ioapic = {.address = reinterpret_cast<volatile uint32_t *>(mapIoSpace(
                           entry.ioApic.address, kPageSize, MemoryPermissions::kReadWrite,
                           MemoryCache::kStrongUncacheable)),

                       .irqBase = entry.ioApic.irqBase,
                       .id = entry.ioApic.id};

      IoApics.insert(itr, ioapic);
      break;
    }

    case firmware::MadtEntry::Kind::kInterruptOverride: {
      const auto &redirect = entry.interruptOverride;
      legacyIrq |= 1 << redirect.source;

      writeIoApicIrq(static_cast<int>(redirect.globalIrq), !redirect.activeLow,
                     redirect.level ? IrqTriggerMode::kLevel : IrqTriggerMode::kEdge);
      break;
    }
    }
  }

  // Program remaining legacy IRQs.
  for (int i = 0; i < 16; ++i) {
    if (legacyIrq & (1 << i)) {
      continue;
    }

    writeIoApicIrq(i);
  }
}
} // namespace desktop::kernel::boot
