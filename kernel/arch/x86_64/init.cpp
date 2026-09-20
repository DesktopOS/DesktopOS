/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Kernel initialization
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/boot.h>
#include <arch/descriptor.h>
#include <arch/exception.h>
#include <arch/msr.h>
#include <arch/port.h>
#include <arch/time.h>
#include <kernel/acpi.h>
#include <kernel/boot.h>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>
#include <machine/firmware_tables.h>
#include <x86intrin.h>

extern void *StartAp16;
extern void *StartApEnd;

namespace desktop::kernel::boot {

constexpr uint64_t kKernelPat = 0x0007040100070406;
static bool BootPatInitialized;

void initializeBootPat() {
  asm volatile("wbinvd" ::: "memory");
  invalidateTlb();
  writeMsr(kIA32Pat, kKernelPat);
  invalidateTlb();
  BootPatInitialized = true;
}

struct CpuidRegisters {
  uint32_t eax;
  uint32_t ebx;
  uint32_t ecx;
  uint32_t edx;
};

GdtRegister GdtRegister = {.limit = sizeof(GdtBsp) - 1};

struct IdtRegister {
  uint16_t limit;
  uint64_t base;
} Packed(2);

IdtRegister IdtRegister = {.limit = sizeof(Idt) - 1, .base = reinterpret_cast<uint64_t>(Idt)};

uintptr_t InitialStack[0x600] Aligned(kPageSize);

static void initializeRealtimeClock();

static void calibrateTimer() {
  assert(!ApicCyclesInOneMillisecond);
  assert(!TscCyclesInOneMicrosecond);

  // Disable speaker and enable timer 2.
  constexpr uint16_t kControlPortB = 0x61;
  writePort8(kControlPortB, (readPort8(kControlPortB) & ~2) | 1);

  // Disable timer 0.
  constexpr uint16_t kCounter0 = 0x40;
  constexpr uint16_t kPicControl = 0x43;
  writePort8(kPicControl, 0x30);
  writePort8(kCounter0, 0);
  writePort8(kCounter0, 0);

  // Set PIT to use counter 2 in binary counter mode with 2x read/write, in one-shot mode.
  writePort8(kPicControl, 0xb0);

  // 32 ms is represented by 1193181.7 Hz/(1000 ms / 32 ms) = 38182. Setting this value starts the
  // timer.
  constexpr uint16_t kCounter2 = 0x42;
  writePort8(kCounter2, 0x26);
  writePort8(kCounter2, 0x95);

  auto start = __rdtsc();

  // Start the APIC timer.
  writeApicRegister(ApicRegister::kInitialCount, 0xffffffff);

  // Loop until PIT triggers.
  while ((readPort8(kControlPortB) & 0x20) == 0) {
    ;
  }

  TscCyclesInOneMicrosecond = __rdtsc() - start;
  TscCyclesInOneMicrosecond /= 32000;

  // Capture the current count and turn off the timer.
  ApicCyclesInOneMillisecond = (0xffffffff - readApicRegister(ApicRegister::kCurrentCount)) / 32;
  writeApicRegister(ApicRegister::kInitialCount, 0);
  DbgPrintf("1 ms: %u APIC cycles (divided by 16)", ApicCyclesInOneMillisecond);
  DbgPrintf("1 us: %lu TSC cycles", TscCyclesInOneMicrosecond);
}

static void cpuid(unsigned code, CpuidRegisters *cpuid) {
  asm volatile("cpuid"
               : "=a"(cpuid->eax), "=b"(cpuid->ebx), "=c"(cpuid->ecx), "=d"(cpuid->edx)
               : "a"(code));
}

static void initializeProcessor() {
  // Every port denied, on this processor's own task state segment. It has to happen before
  // anything reaches ring three: the segment is otherwise zeroed memory, and a zero bit is a port
  // the processor would let a program touch.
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

  // Set up the GS segment to point to the PCB.
  constexpr uint32_t kIA32GsBase = 0xc0000101;
  constexpr uint32_t kIA32KernelGsBase = 0xc0000102;
  writeMsr(kIA32GsBase, reinterpret_cast<uint64_t>(StartApData->pcb));
  writeMsr(kIA32KernelGsBase, reinterpret_cast<uint64_t>(StartApData->pcb));

  // Point the syscall instruction at the system call entry. The selectors are the bases the
  // processor counts from rather than the ones it loads: syscall takes kernel ss from eight bytes
  // past the kernel code descriptor, and sysretq takes user ss and cs from eight and sixteen bytes
  // past kUserCode32Selector, with the requested privilege level forced to three.
  //
  // Long mode is what makes this instruction available, so the feature bit is checked rather than
  // acted on. A processor that reached here without it could not have got this far.
  CpuidRegisters extended;
  cpuid(0x80000001, &extended);
  assert(extended.edx & (1 << 11));

  writeMsr(kIA32Star,
           (uint64_t{kUserCode32Selector} << 48) | (uint64_t{kKernelCodeSelector} << 32));
  writeMsr(kIA32Lstar, reinterpret_cast<uint64_t>(systemCallEntry));
  writeMsr(kIA32Fmask, kSystemCallFlagMask);

  // Enable the APIC, naming the spurious vector rather than keeping the one already in the
  // register. Nothing the kernel has done resets that field, so on a warm start it still holds
  // whatever the firmware or the last operating system put there, and a spurious interrupt would
  // arrive on a vector this kernel installed no handler at.
  writeApicRegister(ApicRegister::kSpuriousInterruptVector, kApicEnabled | kSpuriousVector);

  // Enabling it also brings back every local vector table entry, and the ones this kernel does not
  // drive hold whatever was left in them -- a thermal or performance counter interrupt, on a vector
  // chosen by something else. Mask them. Which of them exist is what the version register's maximum
  // entry field says, one less than the count, and writing one the processor does not implement
  // raises a general protection exception. Timer is not here because the line below programs it.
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
  writeApicRegister(ApicRegister::kLvtTimer, 0xd0);

  // Set the timer divide register to divide by 16.
  writeApicRegister(ApicRegister::kDivideConfiguration, 3);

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
    invokeScheduler(-1);
  }
}

static void initializeRealtimeClock() {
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

  // Both fields are in the units the clock keeps them in rather than the ones struct tm wants. The
  // year is two digits from 2000, and tm_year counts from 1900. The month is one based, and tm_mon
  // is zero based -- without the adjustment every date reads one month late.
  now.tm_year += 100;
  now.tm_mon -= 1;

  // Microseconds, matching getMonotonicTicks, which is what the offset is added to. Both readers of
  // getRealtimeClock -- __clock_gettime in kernel/kernel/interop.cpp and
  // __llvm_libc_timespec_get_utc in kernel/runtime/libc.cpp -- divide by a million, and now the
  // system call does too.
  RealtimeClockOffset = mktime(&now) * 1000000 - getMonotonicTicks();
  DbgPrintf("Time from epoch is %lu seconds", getRealtimeClock() / 1000000);
}

static void startProcessor(uint8_t apicId) {
  sendIpi(0, apicId, ApicDeliveryMode::kInit);

  StartApData->initFinished = false;

  // Allocate a PCB for the processor. Counted only once it is in the table, because a processor
  // already running walks the two together to reach every magazine.
  StartApData->pcb = new ProcessorControlBlock(NumProcessors);
  Processors->push_back(StartApData->pcb);
  ++NumProcessors;
  StartApData->pcb->apicId = apicId;
  StartApData->pcb->currentProcess = currentPcb()->currentProcess;
  StartApData->pcb->pageDirectory = StartApData->pageDirectory;

  // Allocate the TSS and panic stack.
  auto tss = new Tss();
  tss->ist1 = addPtr(allocatePool(size_t{3} * kPageSize, MemoryPermissions::kReadWrite), 0x2ff0);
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
  new (&Idt[0]) IdtEntry(IdtEntry::Type::kTrap, exception00);
  new (&Idt[1]) IdtEntry(IdtEntry::Type::kTrap, exception01);
  new (&Idt[2]) IdtEntry(IdtEntry::Type::kInterrupt, nmiInterrupt, 0, 1);
  new (&Idt[3]) IdtEntry(IdtEntry::Type::kTrap, exception03);
  new (&Idt[4]) IdtEntry(IdtEntry::Type::kTrap, exception04);
  new (&Idt[5]) IdtEntry(IdtEntry::Type::kTrap, exception05);
  new (&Idt[6]) IdtEntry(IdtEntry::Type::kTrap, exception06);
  new (&Idt[7]) IdtEntry(IdtEntry::Type::kTrap, exception07);
  new (&Idt[8]) IdtEntry(IdtEntry::Type::kInterrupt, exception08, 0, 1);
  new (&Idt[0xa]) IdtEntry(IdtEntry::Type::kTrap, exception0a);
  new (&Idt[0xb]) IdtEntry(IdtEntry::Type::kTrap, exception0b);
  new (&Idt[0xc]) IdtEntry(IdtEntry::Type::kTrap, exception0c);
  new (&Idt[0xd]) IdtEntry(IdtEntry::Type::kTrap, exception0d);
  // An interrupt gate, unlike its neighbours. The handler reads cr2, which the next fault on this
  // processor overwrites, so nothing may run between the fault and that read.
  new (&Idt[0xe]) IdtEntry(IdtEntry::Type::kInterrupt, exception0e);
  new (&Idt[0x10]) IdtEntry(IdtEntry::Type::kTrap, exception10);
  new (&Idt[0x11]) IdtEntry(IdtEntry::Type::kTrap, exception11);
  new (&Idt[0x12]) IdtEntry(IdtEntry::Type::kInterrupt, exception12, 0, 1);
  new (&Idt[0x13]) IdtEntry(IdtEntry::Type::kTrap, exception13);
  new (&Idt[0x14]) IdtEntry(IdtEntry::Type::kTrap, exception14);
  new (&Idt[kDpcVector]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt20);
  new (&Idt[kSchedulerVector]) IdtEntry(IdtEntry::Type::kInterrupt, schedulerInterrupt);
  new (&Idt[kIrq0Vector]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt30);
  new (&Idt[kIrq0Vector + 1]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt31);
  new (&Idt[kIrq0Vector + 2]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt32);
  new (&Idt[kIrq0Vector + 3]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt33);
  new (&Idt[kIrq0Vector + 4]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt34);
  new (&Idt[kIrq0Vector + 5]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt35);
  new (&Idt[kIrq0Vector + 6]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt36);
  new (&Idt[kIrq0Vector + 7]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt37);
  new (&Idt[kIrq0Vector + 8]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt38);
  new (&Idt[kIrq0Vector + 9]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt39);
  new (&Idt[kIrq0Vector + 0xa]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt3a);
  new (&Idt[kIrq0Vector + 0xb]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt3b);
  new (&Idt[kIrq0Vector + 0xc]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt3c);
  new (&Idt[kIrq0Vector + 0xd]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt3d);
  new (&Idt[kIrq0Vector + 0xe]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt3e);
  new (&Idt[kIrq0Vector + 0xf]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt3f);
  new (&Idt[kIrq0Vector + 0x10]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt40);
  new (&Idt[kIrq0Vector + 0x11]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt41);
  new (&Idt[kIrq0Vector + 0x12]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt42);
  new (&Idt[kIrq0Vector + 0x13]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt43);
  new (&Idt[kIrq0Vector + 0x14]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt44);
  new (&Idt[kIrq0Vector + 0x15]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt45);
  new (&Idt[kIrq0Vector + 0x16]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt46);
  new (&Idt[kIrq0Vector + 0x17]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt47);
  new (&Idt[kIrq0Vector + 0x18]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt48);
  new (&Idt[kIrq0Vector + 0x19]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt49);
  new (&Idt[kIrq0Vector + 0x1a]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt4a);
  new (&Idt[kIrq0Vector + 0x1b]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt4b);
  new (&Idt[kIrq0Vector + 0x1c]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt4c);
  new (&Idt[kIrq0Vector + 0x1d]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt4d);
  new (&Idt[kIrq0Vector + 0x1e]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt4e);
  new (&Idt[kIrq0Vector + 0x1f]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt4f);
  new (&Idt[kIrq0Vector + 0x20]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt50);
  new (&Idt[kIrq0Vector + 0x21]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt51);
  new (&Idt[kIrq0Vector + 0x22]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt52);
  new (&Idt[kIrq0Vector + 0x23]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt53);
  new (&Idt[kIrq0Vector + 0x24]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt54);
  new (&Idt[kIrq0Vector + 0x25]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt55);
  new (&Idt[kIrq0Vector + 0x26]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt56);
  new (&Idt[kIrq0Vector + 0x27]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt57);
  new (&Idt[kIrq0Vector + 0x28]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt58);
  new (&Idt[kIrq0Vector + 0x29]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt59);
  new (&Idt[kIrq0Vector + 0x2a]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt5a);
  new (&Idt[kIrq0Vector + 0x2b]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt5b);
  new (&Idt[kIrq0Vector + 0x2c]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt5c);
  new (&Idt[kIrq0Vector + 0x2d]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt5d);
  new (&Idt[kIrq0Vector + 0x2e]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt5e);
  new (&Idt[kIrq0Vector + 0x2f]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt5f);
  new (&Idt[kIrq0Vector + 0x30]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt60);
  new (&Idt[kIrq0Vector + 0x31]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt61);
  new (&Idt[kIrq0Vector + 0x32]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt62);
  new (&Idt[kIrq0Vector + 0x33]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt63);
  new (&Idt[kIrq0Vector + 0x34]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt64);
  new (&Idt[kIrq0Vector + 0x35]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt65);
  new (&Idt[kIrq0Vector + 0x36]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt66);
  new (&Idt[kIrq0Vector + 0x37]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt67);
  new (&Idt[kIrq0Vector + 0x38]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt68);
  new (&Idt[kIrq0Vector + 0x39]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt69);
  new (&Idt[kIrq0Vector + 0x3a]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt6a);
  new (&Idt[kIrq0Vector + 0x3b]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt6b);
  new (&Idt[kIrq0Vector + 0x3c]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt6c);
  new (&Idt[kIrq0Vector + 0x3d]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt6d);
  new (&Idt[kIrq0Vector + 0x3e]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt6e);
  new (&Idt[kIrq0Vector + 0x3f]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt6f);
  new (&Idt[kIrq0Vector + 0x40]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt70);
  new (&Idt[kIrq0Vector + 0x41]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt71);
  new (&Idt[kIrq0Vector + 0x42]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt72);
  new (&Idt[kIrq0Vector + 0x43]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt73);
  new (&Idt[kIrq0Vector + 0x44]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt74);
  new (&Idt[kIrq0Vector + 0x45]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt75);
  new (&Idt[kIrq0Vector + 0x46]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt76);
  new (&Idt[kIrq0Vector + 0x47]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt77);
  new (&Idt[kIrq0Vector + 0x48]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt78);
  new (&Idt[kIrq0Vector + 0x49]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt79);
  new (&Idt[kIrq0Vector + 0x4a]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt7a);
  new (&Idt[kIrq0Vector + 0x4b]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt7b);
  new (&Idt[kIrq0Vector + 0x4c]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt7c);
  new (&Idt[kIrq0Vector + 0x4d]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt7d);
  new (&Idt[kIrq0Vector + 0x4e]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt7e);
  new (&Idt[kIrq0Vector + 0x4f]) IdtEntry(IdtEntry::Type::kInterrupt, interrupt7f);
  new (&Idt[0xd0]) IdtEntry(IdtEntry::Type::kInterrupt, interruptd0);
  new (&Idt[kIpiVector]) IdtEntry(IdtEntry::Type::kInterrupt, interrupte0);
  new (&Idt[0xff]) IdtEntry(IdtEntry::Type::kInterrupt, spuriousInterrupt);
  asm volatile("lidtq %0" ::"m"(IdtRegister));

  std::set_terminate(&terminateHandler);

  for (int i = 0; i < countof(IsrListLock); ++i) {
    new (&IsrListLock[i]) Spinlock(static_cast<Irql>((kIrq0Vector + i) >> 4));
  }
}

void initializeKernel() {
  CpuidRegisters registers;
  cpuid(0, &registers);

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

  // Allocate a PCB for the processor and set up initial information.
  // Counted only once it is in the table, because a processor already running walks the two
  // together to reach every magazine and a count that leads the table is an index off the end.
  StartApData->pcb = new ProcessorControlBlock(NumProcessors);
  Processors->push_back(StartApData->pcb);
  ++NumProcessors;
  StartApData->pcb->apicId = readApicRegister(ApicRegister::kLocalApicId) >> 24;
  StartApData->pcb->tss = &TssBsp;
  asm volatile("mov %%cr3, %0" : "=r"(StartApData->pcb->pageDirectory));

  // Copy the page directory (which must be below 4 GB) to the AP startup data.
  assert(StartApData->pcb->pageDirectory < UINT_MAX);
  StartApData->pageDirectory = static_cast<uint32_t>(StartApData->pcb->pageDirectory);

  // Set up a temporary GDT that can be accessed from real and protected mode.
  memcpy(StartApData->tempGdt, GdtBsp, sizeof(GdtBsp));
  StartApData->gdtr.limit = sizeof(StartApData->tempGdt) - 1;

  // Initialize other startup data.
  StartApData->initializeProcessor = initializeProcessor;

  // Perform non-BSP-specific processor initialization.
  initializeProcessor();

  // Pages may be kept in control blocks from here on. Not before: currentPcb() reads a register
  // this function programs, and archPrepareKernelAddressSpace allocates well before it runs.
  PageMagazinesEnabled = true;
}

#ifdef DBG
// The same walk through ACPICA, so that the fixed-format reader is checked against the interpreter
// on every machine the tests run on for as long as both are in the kernel. Reports rather than
// asserts: a disagreement is worth seeing in full, and a test build that panics here would say
// nothing about which of the two was wrong.
void verifyMadt() {
  char signature[] = ACPI_SIG_MADT;
  ACPI_TABLE_HEADER *madt = nullptr;
  auto found = AcpiGetTable(signature, 1, &madt) == AE_OK;
  if (found != firmware::readTables().hasMadt) {
    DbgPrintf("MADT disagreement: ACPICA %s it, the table reader %s",
              found ? "found" : "did not find", firmware::readTables().hasMadt ? "did" : "did not");
  }

  if (!found) {
    return;
  }

  auto entry = firmware::madtEntries().begin();
  auto end = firmware::madtEntries().end();
  for (size_t i = sizeof(ACPI_TABLE_MADT); i < madt->Length;) {
    auto subheader = reinterpret_cast<const ACPI_SUBTABLE_HEADER *>(addPtr(madt, i));
    i += subheader->Length;

    bool matched = true;
    switch (subheader->Type) {
    case ACPI_MADT_TYPE_LOCAL_APIC: {
      auto lapic = reinterpret_cast<const ACPI_MADT_LOCAL_APIC *>(subheader);
      matched = (entry != end) && ((*entry).kind == firmware::MadtEntry::Kind::kProcessor) &&
                ((*entry).processor.apicId == lapic->Id) &&
                ((*entry).processor.enabled == ((lapic->LapicFlags & ACPI_MADT_ENABLED) != 0));
      break;
    }

    case ACPI_MADT_TYPE_IO_APIC: {
      auto ioapic = reinterpret_cast<const ACPI_MADT_IO_APIC *>(subheader);
      matched = (entry != end) && ((*entry).kind == firmware::MadtEntry::Kind::kIoApic) &&
                ((*entry).ioApic.address == ioapic->Address) &&
                ((*entry).ioApic.irqBase == ioapic->GlobalIrqBase);
      break;
    }

    case ACPI_MADT_TYPE_INTERRUPT_OVERRIDE: {
      auto intover = reinterpret_cast<const ACPI_MADT_INTERRUPT_OVERRIDE *>(subheader);
      matched = (entry != end) &&
                ((*entry).kind == firmware::MadtEntry::Kind::kInterruptOverride) &&
                ((*entry).interruptOverride.globalIrq == intover->GlobalIrq) &&
                ((*entry).interruptOverride.source == intover->SourceIrq);
      break;
    }

    default:
      // Not a kind the reader reports, so there is nothing to line up against.
      continue;
    }

    if (!matched) {
      DbgPrintf("The table reader disagrees with ACPICA about MADT entry %hhu", subheader->Type);

      break;
    }

    ++entry;
  }

  if (entry != end) {
    DbgPrintf("The table reader found MADT entries ACPICA did not");
  }

  AcpiPutTable(madt);
}
#endif

void initializeProcessors() {
  const auto &tables = firmware::readTables();

#ifdef DBG
  verifyMadt();
#endif

  if (!tables.hasMadt) {
    // This system does not have an MADT.
    return;
  }

  // Initialize a bitmask to represent legacy IRQs that have been hooked up to the IO APIC. IRQ 2
  // is the cascade interrupt and is not to be connected to the IO APIC.
  int legacyIrq = 1 << 2;

  // How many processors to start. Bringing a machine up is the reason it exists: a fault that goes
  // away at one has something to do with more than one, and a fault that does not has nothing to do
  // with them at all. Absent, and every processor the firmware describes is started.
  auto processorLimit = commandLineNumber("smp", 0);

  bool bspProcessed = false;
  for (const auto &entry : firmware::madtEntries()) {
    switch (entry.kind) {
    case firmware::MadtEntry::Kind::kProcessor: {
      const auto &processor = entry.processor;

      if (!bspProcessed) {
        bspProcessed = true;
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

                       .irqBase = entry.ioApic.irqBase};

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
