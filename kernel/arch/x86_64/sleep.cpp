/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Suspending to RAM
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/apic.h>
#include <arch/boot.h>
#include <arch/cpuid.h>
#include <arch/descriptor.h>
#include <arch/exception.h>
#include <arch/machine_check.h>
#include <arch/msr.h>
#include <arch/svm.h>
#include <arch/time.h>
#include <atomic>
#include <base/system/system.h>
#include <cstddef>
#include <emmintrin.h>
#include <kernel/debug.h>
#include <kernel/iommu.h>
#include <kernel/kernel.h>
#include <kernel/package.h>
#include <kernel/power.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>
#include <kernel/semaphore.h>
#include <optional>

// Suspending to RAM stops every processor where it is and keeps memory powered; waking starts them
// all again from the reset state. Suspending to idle stops them in their deepest idle states until
// an interrupt. See kernel/suspend.md.
namespace desktop::kernel {

// The registers compiled code needs to carry on after a processor loses power, in the order sleep.S
// stores them.
struct SleepContext {
  uint64_t rbx;
  uint64_t rbp;
  uint64_t r12;
  uint64_t r13;
  uint64_t r14;
  uint64_t r15;
  uint64_t rsp;
  uint64_t rip;
  uint64_t rflags;
};

static_assert(offsetof(SleepContext, rsp) == 48);
static_assert(offsetof(SleepContext, rip) == 56);
static_assert(offsetof(SleepContext, rflags) == 64);

// Returns false when saving and true when restoreSleepContext later continues from it, like setjmp.
[[gnu::returns_twice]] bool saveSleepContext(SleepContext *context);
[[noreturn]] void restoreSleepContext(const SleepContext *context);

namespace {
constexpr uint32_t kIA32FsBase = 0xc0000100;
constexpr uint32_t kIA32GsBase = 0xc0000101;
constexpr uint32_t kIA32KernelGsBase = 0xc0000102;

// Memory type range registers: the capability register's variable range count and fixed range
// flag, the default type register, and the eleven fixed range registers.
constexpr uint32_t kMtrrCapability = 0xfe;
constexpr uint32_t kMtrrDefaultType = 0x2ff;
constexpr uint32_t kMtrrVariableBase = 0x200;
constexpr uint32_t kMtrrFixed[] = {0x250, 0x258, 0x259, 0x268, 0x269, 0x26a,
                                   0x26b, 0x26c, 0x26d, 0x26e, 0x26f};
constexpr unsigned kMaxVariableMtrrs = 32;

// The TSS descriptor's busy bit, in the descriptor's second word: ltr sets it, and refuses a
// descriptor that already has it.
constexpr unsigned kTssDescriptorHigh = (kTssSelector / 4) + 1;
constexpr uint32_t kTssBusy = 0x200;

// Masks are 64 bits wide, as ipiCall's are.
constexpr unsigned kMaxProcessors = 64;

// How long to wait for every processor to stop, and for one to start again, in microseconds. A
// processor that never takes the sleep interrupt has interrupts off for longer than any kernel path
// keeps them off, so the suspend is abandoned.
constexpr uint64_t kGatherMicroseconds = 2000000;
constexpr uint64_t kStartMicroseconds = 1000000;

struct [[gnu::packed]] DescriptorRegister {
  uint16_t limit;
  uint64_t base;
};

// What one processor needs back to carry on. The trampoline sets the rest (long mode, the kernel's
// page tables, xsave, and default floating point control) as it does at boot.
struct SavedProcessor {
  SleepContext context;
  uint64_t cr0;
  uint64_t cr3;
  uint64_t cr4;
  Irql irql;
  DescriptorRegister gdtr;
  DescriptorRegister idtr;

  // Whatever user space and the interrupted entry left: fs is the running thread's, and which of
  // the two gs bases is the kernel's depends on whether the processor stopped before or after an
  // entry stub's swapgs.
  uint64_t fsBase;
  uint64_t gsBase;
  uint64_t kernelGsBase;
};

struct MemoryTypes {
  bool present;
  bool fixed;
  unsigned variableCount;
  uint64_t defaultType;
  uint64_t fixedRanges[sizeof(kMtrrFixed) / sizeof(kMtrrFixed[0])];
  uint64_t variableRanges[2 * kMaxVariableMtrrs];
};

enum class Phase : int {
  // No suspend in progress, or the last one has finished or been abandoned.
  kIdle,

  // The other processors are being asked to stop. Each that has counts itself in Gathered and
  // keeps answering ipiCalls, since another processor not yet stopped may be waiting on one.
  kGathering,

  // Every processor has stopped. Each saves its state, writes back its caches and spins until
  // the machine sleeps, or until the phase changes if it did not.
  kFreezing,

  // Suspending to idle: every processor but the boot one counts itself in Parked and waits in its
  // deepest idle state with interrupts off until Thawed. The boot processor waits for an interrupt.
  kParking,
};

SavedProcessor Saved[kMaxProcessors];
MemoryTypes SavedMemoryTypes;
std::atomic<Phase> SleepPhase{Phase::kIdle};
std::atomic<unsigned> Gathered;
std::atomic<unsigned> Frozen;
std::atomic<unsigned> Parked;

// Set by the boot processor once every processor is running again, which releases them all.
std::atomic<bool> Thawed;

// What the syscall thread hands to the boot processor's DPC: for suspending to RAM, `enter` and
// its context; for suspending to idle, the lines that may end it and where to say what did.
struct SleepRequest {
  void (*enter)(void *);
  void *context;
  const uint32_t *wakeLines;
  size_t wakeLineCount;
  SystemIdleWake *wake;
  SemaphoreRef done;
  SystemCallError status;
};

// "GenuineIntel", by its first four bytes in EBX.
constexpr uint32_t kIntel = 0x756e6547;

// PKG_CST_CONFIG_CONTROL, of which every core has its own despite the name, and its bit that lets
// the core enter C1 when it is asked for a deeper state, if it has been woken often. CORE_C6 and
// CORE_C7_RESIDENCY: how long the core has spent in each, at the time stamp counter's rate. They
// are particular to models, so read with readMsrSafe.
constexpr uint32_t kIdleControl = 0xe2;
constexpr uint64_t kDemoteToC1 = 1u << 26;
constexpr uint32_t kCoreResidencies[] = {0x3fd, 0x3fe};

// How long each processor's core was powered down during the last suspend to idle, in time stamp
// counter cycles, or kUncounted. Each writes its own before it leaves Parked.
constexpr uint64_t kUncounted = ~uint64_t{0};
uint64_t CoreAsleep[kMaxProcessors];

// How long this processor's core has been powered down, or kUncounted. A register that reads zero
// has never counted, which is how QEMU answers one it lacks.
uint64_t coreResidency() {
  uint64_t total = 0;
  for (auto reg : kCoreResidencies) {
    uint64_t value = 0;
    if (readMsrSafe(reg, value)) {
      total += value;
    }
  }
  return total ? total : kUncounted;
}

// Held by each processor while it is suspended to idle. It asks for its deepest state once and is
// then left there, so one that took C1 instead would stay in it, and keep the package up, for the
// whole sleep: an Intel processor that may do that is kept from it, as Linux does for s2idle. Then
// records how long its core was powered down.
class DeepestIdle {
public:
  DeepestIdle() {
    if (cpuid(0).ebx != kIntel) {
      return;
    }
    demotes_ = readMsrSafe(kIdleControl, control_) && (control_ & kDemoteToC1);
    if (demotes_) {
      writeMsr(kIdleControl, control_ & ~kDemoteToC1);
    }
    before_ = coreResidency();
  }

  ~DeepestIdle() {
    auto after = (before_ == kUncounted) ? kUncounted : coreResidency();
    CoreAsleep[currentPcb()->number] =
        ((after == kUncounted) || (after < before_)) ? kUncounted : after - before_;
    if (demotes_) {
      writeMsr(kIdleControl, control_);
    }
  }

  DeepestIdle(const DeepestIdle &) = delete;
  DeepestIdle &operator=(const DeepestIdle &) = delete;

private:
  uint64_t control_ = 0;
  uint64_t before_ = kUncounted;
  bool demotes_ = false;
};

SleepRequest *Request;
std::atomic<bool> Suspending;

void readControlRegisters(SavedProcessor &saved) {
  asm volatile("mov %%cr0, %0" : "=r"(saved.cr0));
  asm volatile("mov %%cr3, %0" : "=r"(saved.cr3));
  asm volatile("mov %%cr4, %0" : "=r"(saved.cr4));
  asm volatile("sgdt %0" : "=m"(saved.gdtr));
  asm volatile("sidt %0" : "=m"(saved.idtr));
  saved.irql = getIrql();
  saved.fsBase = readMsr(kIA32FsBase);
  saved.gsBase = readMsr(kIA32GsBase);
  saved.kernelGsBase = readMsr(kIA32KernelGsBase);
}

void saveMemoryTypes(MemoryTypes &types) {
  uint32_t eax, ebx, ecx, edx;
  asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
  types.present = (edx & (1u << 12)) != 0;
  if (!types.present) {
    return;
  }

  auto capability = readMsr(kMtrrCapability);
  types.fixed = (capability & (1u << 8)) != 0;
  types.variableCount = std::min(static_cast<unsigned>(capability & 0xff), kMaxVariableMtrrs);
  types.defaultType = readMsr(kMtrrDefaultType);
  if (types.fixed) {
    for (unsigned i = 0; i < countof(kMtrrFixed); ++i) {
      types.fixedRanges[i] = readMsr(kMtrrFixed[i]);
    }
  }
  for (unsigned i = 0; i < 2 * types.variableCount; ++i) {
    types.variableRanges[i] = readMsr(kMtrrVariableBase + i);
  }
}

bool sameMemoryTypes(const MemoryTypes &left, const MemoryTypes &right) {
  if ((left.defaultType != right.defaultType) || (left.fixed != right.fixed) ||
      (left.variableCount != right.variableCount)) {
    return false;
  }
  if (left.fixed &&
      !std::equal(std::begin(left.fixedRanges), std::end(left.fixedRanges), right.fixedRanges)) {
    return false;
  }
  return std::equal(left.variableRanges, left.variableRanges + 2 * left.variableCount,
                    right.variableRanges);
}

// Firmware programs the memory types again on waking, at least on the boot processor; a processor
// it left different from what the boot processor had before the suspend gets that copy, through
// the sequence the architecture requires: caching off and written back, the registers disabled
// while they change, then the TLB flushed. Returns whether anything was written.
bool restoreMemoryTypes() {
  const auto &saved = SavedMemoryTypes;
  if (!saved.present) {
    return false;
  }

  MemoryTypes now = {};
  saveMemoryTypes(now);
  if (sameMemoryTypes(now, saved)) {
    return false;
  }

  constexpr uint64_t kCacheDisable = 1u << 30;
  constexpr uint64_t kNotWriteThrough = 1u << 29;
  constexpr uint64_t kGlobalPages = 1u << 7;
  constexpr uint64_t kMtrrEnable = 1u << 11;

  uint64_t cr0, cr4;
  asm volatile("mov %%cr0, %0" : "=r"(cr0));
  asm volatile("mov %%cr4, %0" : "=r"(cr4));
  asm volatile("mov %0, %%cr0" ::"r"((cr0 | kCacheDisable) & ~kNotWriteThrough) : "memory");
  asm volatile("wbinvd" ::: "memory");
  asm volatile("mov %0, %%cr4" ::"r"(cr4 & ~kGlobalPages) : "memory");

  writeMsr(kMtrrDefaultType, saved.defaultType & ~kMtrrEnable);
  if (saved.fixed) {
    for (unsigned i = 0; i < countof(kMtrrFixed); ++i) {
      writeMsr(kMtrrFixed[i], saved.fixedRanges[i]);
    }
  }
  for (unsigned i = 0; i < 2 * saved.variableCount; ++i) {
    writeMsr(kMtrrVariableBase + i, saved.variableRanges[i]);
  }
  writeMsr(kMtrrDefaultType, saved.defaultType);

  asm volatile("wbinvd" ::: "memory");
  asm volatile("mov %0, %%cr4" ::"r"(cr4) : "memory");
  asm volatile("mov %0, %%cr0" ::"r"(cr0) : "memory");
  return true;
}

// The trampoline's data through the direct map. Its own address is identity-mapped only in the
// kernel's address space, and a suspend runs in whichever process the boot processor interrupted
// and resumes in whichever each processor stopped in.
boot::ApStartupData &startupData() {
  return *static_cast<boot::ApStartupData *>(
      physicalAddressToVirtual(reinterpret_cast<physaddr_t>(boot::StartApData)));
}

// Waits with a deadline. False if it passed first.
template <typename Done> bool waitFor(Done done, uint64_t microseconds) {
  auto start = getMonotonicTicks();
  while (!done()) {
    if (getMonotonicTicks() - start > microseconds) {
      return false;
    }
    _mm_pause();
  }
  return true;
}

// Entered by the trampoline on every processor that wakes, the boot processor from the firmware's
// waking vector and the others from the boot processor's INIT-SIPI. It is on the trampoline's
// stack, in the kernel's address space, with the descriptor tables of StartApData loaded; it puts
// back the rest and continues from the processor's saved context.
void resumeProcessor() {
  auto *pcb = startupData().pcb;
  auto &saved = Saved[pcb->number];

  // Everything that reads the processor control block goes through gs, including the debug output.
  writeMsr(kIA32GsBase, saved.gsBase);
  writeMsr(kIA32KernelGsBase, saved.kernelGsBase);
  writeMsr(kIA32FsBase, saved.fsBase);
  asm volatile("lidtq %0" ::"m"(saved.idtr));

  writeMsr(kIA32Pat, boot::kKernelPat);
  auto retyped = restoreMemoryTypes();

  // The features the processor had on, then the address space it stopped in. cr4 first: it takes
  // PCIDs only while cr3 names PCID zero, as the trampoline left it, and the saved cr3 may name
  // another. The trampoline ran under PCID zero, with memory types that may have been different, so
  // nothing is kept of what is there or under any other.
  asm volatile("mov %0, %%cr4" ::"r"(saved.cr4) : "memory");
  asm volatile("mov %0, %%cr3" ::"r"(saved.cr3) : "memory");
  asm volatile("mov %0, %%cr0" ::"r"(saved.cr0) : "memory");
  pcb->tags.forget();

  boot::initializeSystemCallRegisters();
  boot::initializeLocalApic();
  resumePerformanceState();
  Svm::resumeProcessor();
  swapIrql(saved.irql);
  initializeMachineChecks();

  DbgPrintf("Processor %u resumed%s", pcb->number, retyped ? "; memory types restored" : "");
  startupData().initFinished = true;
  restoreSleepContext(&saved.context);
}

// Points the trampoline at a processor's own descriptor tables and the resume path. Its GDT still
// marks its TSS busy from the ltr it ran at boot, and the trampoline's ltr would refuse that.
void prepareTrampoline(unsigned number) {
  auto &startup = startupData();
  auto *gdt = reinterpret_cast<uint32_t *>(Saved[number].gdtr.base);
  gdt[kTssDescriptorHigh] &= ~kTssBusy;

  startup.pcb = pcb(static_cast<int>(number));
  startup.gdt = gdt;
  startup.gdtr.base =
      reinterpret_cast<uintptr_t>(boot::StartApData) + offsetof(boot::ApStartupData, tempGdt);
  startup.initializeProcessor = resumeProcessor;
  startup.initFinished = false;
}

// Starts a processor that lost power at the resume path, as initializeProcessors starts it at boot.
bool startProcessor(unsigned number) {
  prepareTrampoline(number);

  auto apicId = static_cast<uint32_t>(pcb(static_cast<int>(number))->apicId);
  sendIpi(0, apicId, ApicDeliveryMode::kInit);
  sendIpi(static_cast<uint8_t>(reinterpret_cast<uintptr_t>(boot::StartApCode) / kPageSize), apicId,
          ApicDeliveryMode::kStartUp);

  return waitFor([] { return startupData().initFinished; }, kStartMicroseconds);
}

// The MWAIT hint of the deepest state the processor was given, or nothing if it was given no MWAIT
// state.
std::optional<uint32_t> deepestMwait(const ProcessorControlBlock &pcb) {
  for (auto state = pcb.idleStateCount; state-- > 0;) {
    if (pcb.idleStates[state].entry == IdleEntry::kMwait) {
      return pcb.idleStates[state].address;
    }
  }
  return std::nullopt;
}

// Whether a device raised `vector`: a wired line or a message interrupt, rather than the kernel's
// own timer and processor-to-processor vectors.
bool deviceVector(uint32_t vector) {
  return (vector >= kIrq0Vector) && (vector < kIrq0Vector + kInterruptLineCount);
}

// The vectors raised on this processor and not yet delivered: whether there are any, and the
// highest a device raised, or zero. Vectors below 32 are exceptions, never raised as interrupts, so
// the first word is not read.
bool pendingVectors(uint32_t &device) {
  device = 0;
  auto any = false;
  for (unsigned word = 7; word >= 1; --word) {
    auto bits = readApicRegister(static_cast<ApicRegister>(
        static_cast<uint32_t>(ApicRegister::kInterruptRequest) + 0x10 * word));
    any = any || bits;
    while (bits) {
      auto bit = 31 - static_cast<uint32_t>(__builtin_clz(bits));
      if (deviceVector(word * 32 + bit)) {
        device = word * 32 + bit;
        return true;
      }
      bits &= ~(1u << bit);
    }
  }
  return any;
}

// A processor other than the boot one, suspending to idle: waits with interrupts off in its deepest
// idle state until the boot processor sets Thawed. Without interrupt break events MWAIT ends only
// on the store to the line it watches, so an interrupt meant for this processor waits in its
// request register until it is thawed, and only the boot processor's interrupts end the sleep.
void park() {
  stopApicTimer();
  auto hint = deepestMwait(*currentPcb());
  {
    DeepestIdle deepest;
    ++Parked;
    while (!Thawed.load()) {
      if (hint) {
        asm volatile("monitor" ::"a"(&Thawed), "c"(0), "d"(0));
        if (!Thawed.load()) {
          asm volatile("mwait" ::"a"(*hint), "c"(0) : "memory");
        }
      } else {
        _mm_pause();
      }
    }
  }
  --Parked;
}

// Says in `wake` how deeply the machine slept, once every processor has left Parked: the package's
// idle states against `before`, and the processor whose core was powered down the least.
void reportDepth(SystemIdleWake &wake, const SystemPackageIdleState *before, size_t beforeCount,
                 const SystemPackageIdleState *after, size_t afterCount) {
  for (size_t i = 0; i < afterCount; ++i) {
    auto *earlier = std::find_if(before, before + beforeCount,
                                 [&](const auto &state) { return state.state == after[i].state; });
    auto base = (earlier == before + beforeCount) ? 0 : earlier->microseconds;
    wake.packageStates[wake.packageStateCount++] = {
        .state = after[i].state,
        .microseconds = (after[i].microseconds > base) ? after[i].microseconds - base : 0};
  }

  wake.shallowestProcessor = kNoProcessor;
  auto least = kUncounted;
  for (unsigned number = 0; number < NumProcessors; ++number) {
    if (CoreAsleep[number] == kUncounted) {
      wake.shallowestProcessor = kNoProcessor;
      return;
    }
    if (CoreAsleep[number] < least) {
      least = CoreAsleep[number];
      wake.shallowestProcessor = number;
    }
  }
  wake.shallowestMicroseconds = least / TscCyclesInOneMicrosecond;
}

// On the boot processor, with every other processor parked and interrupts off: masks every wired
// line but the wake lines, waits in its deepest idle state for an interrupt from a device, puts
// back what it changed and releases the others. The time asleep is left out of the monotonic clock,
// as for suspending to RAM, and added to the realtime clock, measured by the time stamp counter,
// which kept running.
void freezeOnBootProcessor(const SleepRequest &request) {
  // Interrupts already raised are taken now, before the lines' entries are saved: a wired line's
  // handler masks its line until the driver acknowledges it, and restoring would undo that. Then
  // the timer stops, since only a device may end the sleep.
  asm volatile("sti; nop; cli" ::: "memory");
  stopApicTimer();
  saveIoApics();
  maskIoApicsExcept(request.wakeLines, request.wakeLineCount);

  auto ticks = getMonotonicTicks();
  auto realtime = getRealtimeClock();
  SystemPackageIdleState before[kMaxPackageIdleStates] = {};
  auto beforeCount = readPackageIdleStates(before);
  std::optional<DeepestIdle> deepest(std::in_place);
  auto started = __rdtsc();
  DbgPrintf("FREEZE entered");

  // The line MWAIT watches. Nothing writes it, so only an interrupt ends the wait, which interrupt
  // break events let it do with interrupts off. A vector of the kernel's own, such as a timer
  // raised before it stopped, is taken above the devices' levels, so that no device's is taken with
  // it, and the timer its handler may have armed stopped again.
  alignas(64) volatile uint8_t monitored[64] = {};
  auto hint = deepestMwait(*currentPcb());
  uint32_t vector = 0;
  for (;;) {
    if (pendingVectors(vector)) {
      if (vector) {
        break;
      }
      {
        InterruptProtection::Region protection(Irql::kSync);
        asm volatile("sti; nop; cli" ::: "memory");
      }
      stopApicTimer();
      continue;
    }
    if (hint) {
      asm volatile("monitor" ::"a"(monitored), "c"(0), "d"(0));
      asm volatile("mwait" ::"a"(*hint), "c"(1) : "memory");
    } else {
      _mm_pause();
    }
  }

  auto slept = (__rdtsc() - started) / TscCyclesInOneMicrosecond;
  SystemPackageIdleState after[kMaxPackageIdleStates] = {};
  auto afterCount = readPackageIdleStates(after);
  deepest.reset();

  restoreIoApics();
  resumeMonotonicClock(ticks);
  setRealtimeClock(realtime + slept);

  // With the clocks right, the others are released. Each records its core's time as it leaves.
  SleepPhase = Phase::kIdle;
  Thawed = true;
  while (Parked.load()) {
    _mm_pause();
  }

  auto &wake = *request.wake;
  wake = {};
  reportDepth(wake, before, beforeCount, after, afterCount);
  wake.vector = vector;
  wake.line = (vector < kIrq0Vector + kWiredLineCount) ? (vector - kIrq0Vector) : kNoWakeLine;
  wake.sleptMicroseconds = slept;
  DbgPrintf("Thawed after %llu us, by vector %#x", static_cast<unsigned long long>(slept), vector);
}

// After waking, on the boot processor, back in the context it saved: puts back what is shared by
// every processor, then starts the others one at a time, since they share the trampoline's stack.
void resumeMachine(uint64_t ticks, uint64_t realtime, uint64_t cmos) {
  resumeMonotonicClock(ticks);

  // The CMOS clock kept running, at one-second resolution. Adding what it measured keeps any
  // correction made since boot, which reading it afresh would lose.
  auto now = boot::readCmosClock();
  auto slept = (now > cmos) ? (now - cmos) : 0;
  setRealtimeClock(realtime + slept * 1000000);

  // Firmware starts the PIT again on waking, as at boot.
  boot::stopLegacyTimer();
  restoreIoApics();

  // Before any device resumes, since a unit whose registers were lost lets DMA through
  // untranslated.
  iommu::resume();
  resumeEnergyCounters();

  for (unsigned number = 1; number < NumProcessors; ++number) {
    if (!startProcessor(number)) {
      panic("A processor did not start after waking from suspend");
    }
  }

  startupData().initializeProcessor = nullptr;
  DbgPrintf("Woke after %llu s", static_cast<unsigned long long>(slept));
}

// Runs on the boot processor as a DPC, so the stopped processors' contexts and the firmware's
// waking processor agree on which saved context is the boot processor's.
void sleepOnBootProcessor(void *) {
  auto &request = *Request;
  auto others = NumProcessors - 1;

  Gathered = 0;
  Frozen = 0;
  Thawed = false;
  SleepPhase = Phase::kGathering;
  for (unsigned number = 1; number < NumProcessors; ++number) {
    sendIpi(kSleepVector, static_cast<uint32_t>(pcb(static_cast<int>(number))->apicId));
  }

  // At dispatch level with interrupts on, so this processor keeps answering ipiCalls from the ones
  // not yet stopped.
  if (!waitFor([others] { return Gathered.load() == others; }, kGatherMicroseconds)) {
    SleepPhase = Phase::kIdle;
    Thawed = true;
    DbgPrintf("Suspend abandoned: %u of %u processors stopped", Gathered.load(), others);
    request.status = SystemCallError::kTimedOut;
    request.done->release();
    return;
  }

  // Every other processor is now spinning with nothing left to ask of this one.
  asm volatile("cli");
  if (request.wake) {
    Parked = 0;
    SleepPhase = Phase::kParking;
    while (Parked.load() != others) {
      _mm_pause();
    }
    freezeOnBootProcessor(request);
    request.status = SystemCallError::kSuccess;
    rearmLocalTimer();
    asm volatile("sti");
    request.done->release();
    return;
  }

  SleepPhase = Phase::kFreezing;
  while (Frozen.load() != others) {
    _mm_pause();
  }

  saveIoApics();
  saveMemoryTypes(SavedMemoryTypes);
  auto cmos = boot::readCmosClock();
  auto realtime = getRealtimeClock();
  auto ticks = getMonotonicTicks();

  auto &saved = Saved[0];
  readControlRegisters(saved);
  prepareTrampoline(0);
  if (!saveSleepContext(&saved.context)) {
    asm volatile("wbinvd" ::: "memory");
    request.enter(request.context);

    // Still running, so the machine did not sleep. The others never lost their state.
    startupData().initializeProcessor = nullptr;
    request.status = SystemCallError::kUnexpected;
  } else {
    resumeMachine(ticks, realtime, cmos);
    request.status = SystemCallError::kSuccess;
  }

  SleepPhase = Phase::kIdle;
  Thawed = true;
  rearmLocalTimer();
  asm volatile("sti");
  request.done->release();
}

Dpc SleepDpc(sleepOnBootProcessor);
} // namespace

// The sleep interrupt, on every processor but the boot one. The handler runs at the vector's level,
// which holds back the IPI vector, so ipiCalls are answered by polling until every processor has
// stopped.
void sleepHandler(TrapFrame *) {
  if (SleepPhase.load() != Phase::kGathering) {
    return;
  }

  ++Gathered;
  while (SleepPhase.load() == Phase::kGathering) {
    serviceIpiCalls();
    _mm_pause();
  }

  if (SleepPhase.load() == Phase::kParking) {
    park();
  }

  if (SleepPhase.load() == Phase::kFreezing) {
    asm volatile("cli");
    auto &saved = Saved[currentPcb()->number];
    readControlRegisters(saved);
    if (!saveSleepContext(&saved.context)) {
      asm volatile("wbinvd" ::: "memory");
      ++Frozen;

      // Waking resets this processor, which leaves the loop by starting at the trampoline. If the
      // machine did not sleep the phase changes instead.
      while (SleepPhase.load() == Phase::kFreezing) {
        _mm_pause();
      }
    }
  }

  while (!Thawed.load()) {
    _mm_pause();
  }

  rearmLocalTimer();
}

// Hands `request` to the boot processor's DPC and waits for it to finish.
SystemCallError runOnBootProcessor(SleepRequest &request) {
  if (NumProcessors > kMaxProcessors) {
    return SystemCallError::kNoCall;
  }

  if (Suspending.exchange(true)) {
    return SystemCallError::kBusy;
  }

  Request = &request;
  SleepDpc.queue(0);

  // Once queued, the DPC uses `request` and the caller's `context`, both on this thread's stack,
  // until it releases `done`, so this must not return before then however the wait ends. A thread
  // being terminated has every wait return at once (see Object::waitMultiple), so it spins here
  // instead until the DPC finishes. That is seconds at most of processor time: the gathering
  // timeout, then `enter`'s wait for the write to take, and a machine that does sleep, to RAM or to
  // idle, stops this processor along with the rest.
  while (!request.done->wait()) {
    cpuRelax();
  }
  Request = nullptr;

  Suspending = false;
  return request.status;
}

SystemCallError suspendProcessors(void (*enter)(void *), void *context) {
  SleepRequest request = {.enter = enter,
                          .context = context,
                          .wakeLines = nullptr,
                          .wakeLineCount = 0,
                          .wake = nullptr,
                          .done = Semaphore::create(0, 1),
                          .status = SystemCallError::kUnexpected};
  return runOnBootProcessor(request);
}

SystemCallError freezeProcessors(const uint32_t *wakeLines, size_t count, SystemIdleWake &wake) {
  SleepRequest request = {.enter = nullptr,
                          .context = nullptr,
                          .wakeLines = wakeLines,
                          .wakeLineCount = count,
                          .wake = &wake,
                          .done = Semaphore::create(0, 1),
                          .status = SystemCallError::kUnexpected};
  return runOnBootProcessor(request);
}
} // namespace desktop::kernel
