/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Processor support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/context.h>
#include <arch/exception.h>
#include <arch/msr.h>
#include <arch/time.h>
#include <base/system/system.h>
#include <cstdio>
#include <emmintrin.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/layout.h>
#include <kernel/process.h>
#include <kernel/processor.h>

namespace desktop::kernel {

uint_fast32_t NumProcessors;
std::vector<ProcessorControlBlock *> *Processors;

ProcessorControlBlock *currentPcb() {
  ProcessorControlBlock *pcb;
  asm volatile("mov %%gs:0, %0" : "=r"(pcb));
  return pcb;
}

// Single-instruction reads, as described in internal/kernel.h. Interrupts are recognized between
// instructions, so the executing processor reads its own control block and field, and a migrating
// thread cannot land between the two.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"

Process *currentProcess() {
  Process *process;
  asm volatile("mov %%gs:%c1, %0"
               : "=r"(process)
               : "i"(offsetof(ProcessorControlBlock, currentProcess)));
  return process;
}

Thread *currentThread() {
  Thread *thread;
  asm volatile("mov %%gs:%c1, %0"
               : "=r"(thread)
               : "i"(offsetof(ProcessorControlBlock, currentThread)));
  return thread;
}

// The protection level lives in the control block and CR8 follows it only from kDevice, where
// device vectors start (kernel/interrupt-levels.md). Each read and write below is one instruction,
// so it reaches the control block of the processor executing it whatever a migration does between
// two of them; and an interrupt between them puts back both the level and CR8 as it found them.
Irql getIrql() {
  uint8_t irql;
  asm volatile("movb %%gs:%c1, %0" : "=r"(irql) : "i"(offsetof(ProcessorControlBlock, irql)));
  return static_cast<Irql>(irql);
}

Irql swapIrql(Irql irql) {
  uint8_t previous;
  asm volatile("movb %%gs:%c1, %0"
               : "=r"(previous)
               : "i"(offsetof(ProcessorControlBlock, irql))
               : "memory");

  // The level before CR8, raising or lowering: an interrupt between the two restores CR8 from the
  // level it saved, which is then already the new one.
  asm volatile("movb %0, %%gs:%c1" ::"r"(static_cast<uint8_t>(irql)),
               "i"(offsetof(ProcessorControlBlock, irql))
               : "memory");
  if ((previous >= static_cast<uint8_t>(Irql::kDevice)) || (irql >= Irql::kDevice)) {
    uint64_t mask = (irql >= Irql::kDevice) ? static_cast<uint64_t>(irql) : 0;
    asm volatile("mov %0, %%cr8" ::"r"(mask) : "memory");
  }

  if (irql < Irql::kDispatch) {
    uint8_t deferred;
    asm volatile("movb %%gs:%c1, %0"
                 : "=r"(deferred)
                 : "i"(offsetof(ProcessorControlBlock, deferredDispatch)));
    if (deferred) {
      deliverDeferredDispatch();
    }
  }

  return static_cast<Irql>(previous);
}

void deferDispatch(uint8_t bit) {
  asm volatile("orb %0, %%gs:%c1" ::"ri"(bit),
               "i"(offsetof(ProcessorControlBlock, deferredDispatch))
               : "memory");
}

// With interrupts off, so the bits taken are this processor's and the interrupts sent arrive once
// it turns them back on. A migration before this sends whatever the processor reached holds; the
// one left holds its own until its next return from an interrupt below kDispatch, which delivers
// them as this does.
void deliverDeferredDispatch() {
  uint64_t flags;
  asm volatile("pushfq; popq %0; cli" : "=r"(flags)::"memory");

  uint8_t deferred = 0;
  asm volatile("xchgb %0, %%gs:%c1"
               : "+r"(deferred)
               : "i"(offsetof(ProcessorControlBlock, deferredDispatch))
               : "memory");

  // The scheduler's vector outranks the DPC's within their class, so the controller delivers it
  // first, as it did when both were held by CR8.
  if (deferred & kDeferredScheduler) {
    sendSelfIpi(kSchedulerVector);
  }
  if (deferred & kDeferredDpc) {
    sendSelfIpi(kDpcVector);
  }

  if (flags & (1u << 9)) {
    asm volatile("sti" ::: "memory");
  }
}

#pragma clang diagnostic pop

int idleThread(void *context) {
  // Release the AP startup lock once this thread is running and the boot stack is no longer needed.
  *reinterpret_cast<bool *>(context) = true;

  idleForever();
}

// A processor at kDispatch or above asking itself holds the request rather than interrupting
// itself, which an interrupt arriving now would only do too (kernel/interrupt-levels.md).
void invokeScheduler(int number) {
  if (((number < 0) || (pcb(number) == currentPcb())) && (getIrql() >= Irql::kDispatch)) {
    deferDispatch(kDeferredScheduler);
    return;
  }
  sendIpi(kSchedulerVector, pcb(number)->apicId);
}

void invokeDpc(int number) {
  if (((number < 0) || (pcb(number) == currentPcb())) && (getIrql() >= Irql::kDispatch)) {
    deferDispatch(kDeferredDpc);
    return;
  }
  sendIpi(kDpcVector, pcb(number)->apicId);
}

void cpuRelax() { _mm_pause(); }

void haltForever() {
  for (;;) {
    asm volatile("cli; hlt");
  }
}

void completeWrites() { asm volatile("sfence" ::: "memory"); }

namespace {
// What a processor was running when a panic stopped it, for the panics that ask with
// requestPanicSnapshots.
struct PanicIpiSnapshot {
  std::atomic<bool> ready{false};
  TrapFrame frame;

  // The protection level, from the control block. The frame's level is CR8's, which the NMI stub
  // saves, and which holds only kDevice and above.
  uint8_t irql;
  uint64_t requesters;
  uint64_t process;
  int outstanding;
  uint32_t requests[8];
  uint32_t inService[8];
};
PanicIpiSnapshot PanicIpiSnapshots[64];
std::atomic<uint64_t> PanicIpiTargets{0};
} // namespace

void capturePanicIpiState(TrapFrame *frame) {
  auto targets = PanicIpiTargets.load(std::memory_order_acquire);
  if (!targets) {
    return;
  }

  // An NMI can interrupt the entry window before SWAPGS. Use the APIC identity, not GS.
  auto apicId = localApicId();
  for (unsigned i = 0; i < NumProcessors && i < 64; ++i) {
    if (!(targets & (uint64_t{1} << i)) || pcb(i)->apicId != apicId) {
      continue;
    }
    auto &snapshot = PanicIpiSnapshots[i];
    snapshot.frame = *frame;
    snapshot.irql = pcb(i)->irql;
    snapshot.requesters = pcb(i)->ipiRequesters.load(std::memory_order_relaxed);
    snapshot.outstanding = pcb(i)->ipiOutstandingProcessors.load(std::memory_order_relaxed);
    snapshot.process = pcb(i)->runningProcessId.load(std::memory_order_relaxed);
    for (unsigned word = 0; word < 8; ++word) {
      snapshot.requests[word] = readApicRegister(static_cast<ApicRegister>(
          static_cast<unsigned>(ApicRegister::kInterruptRequest) + word * 16));
      snapshot.inService[word] = readApicRegister(
          static_cast<ApicRegister>(static_cast<unsigned>(ApicRegister::kInService) + word * 16));
    }
    snapshot.ready.store(true, std::memory_order_release);
    return;
  }
}

void requestPanicSnapshots(uint64_t processors) {
  PanicIpiTargets.store(processors, std::memory_order_release);
}

bool stopOtherProcessors() {
  sendNmi();
  auto targets = PanicIpiTargets.load(std::memory_order_acquire);
  if (!targets) {
    return true;
  }

  // Up to a second, since what else the panic does depends on whether they all answer, and a busy
  // host can keep an emulator's processor from running for a while.
  constexpr uint64_t kAnswerLimit = 1'000'000;
  bool complete = false;
  auto started = getMonotonicTicks();
  for (unsigned spins = 0; spins < (1u << 26); ++spins) {
    complete = true;
    for (unsigned i = 0; i < NumProcessors && i < 64; ++i) {
      if ((targets & (uint64_t{1} << i)) &&
          !PanicIpiSnapshots[i].ready.load(std::memory_order_acquire)) {
        complete = false;
      }
    }
    if (complete || getMonotonicTicks() - started >= kAnswerLimit) {
      break;
    }
    cpuRelax();
  }

  char line[256];
  for (unsigned i = 0; i < NumProcessors && i < 64; ++i) {
    if (!(targets & (uint64_t{1} << i))) {
      continue;
    }
    const auto &snapshot = PanicIpiSnapshots[i];
    if (!snapshot.ready.load(std::memory_order_acquire)) {
      // Its thread is still on it and every other processor has stopped, so nothing frees the
      // thread while this names it.
      char name[kThreadNameSize] = "";
      auto *thread = pcb(static_cast<int>(i))->currentThread;
      if (thread) {
        thread->copyNameUnlocked(name);
      }
      snprintf(line, sizeof(line), "CPU %u: no NMI snapshot, process %llu thread %llu (%s)\n", i,
               static_cast<unsigned long long>(
                   pcb(static_cast<int>(i))->runningProcessId.load(std::memory_order_relaxed)),
               static_cast<unsigned long long>(thread ? thread->getId() : 0),
               name[0] ? name : "unnamed");
      panicWrite(line);
      continue;
    }
    // RIP as Kernel.dbg names it (kernelLinkAddress), as the panic's own is.
    const auto &frame = snapshot.frame;
    snprintf(line, sizeof(line), "CPU %u: RIP %lx CS %lx FLAGS %lx IRQL %u CR8 %lu RSP %lx\n", i,
             kernelLinkAddress(frame.rip), frame.cs, frame.rflags, snapshot.irql,
             frame.previousIrql, frame.rsp);
    panicWrite(line);
    snprintf(line, sizeof(line), "  process %llu requesters %llx outstanding %d\n",
             static_cast<unsigned long long>(snapshot.process),
             static_cast<unsigned long long>(snapshot.requesters), snapshot.outstanding);
    panicWrite(line);
    snprintf(line, sizeof(line), "  AX %lx CX %lx DX %lx SI %lx DI %lx\n", frame.rax, frame.rcx,
             frame.rdx, frame.rsi, frame.rdi);
    panicWrite(line);
    for (const auto *words : {snapshot.requests, snapshot.inService}) {
      snprintf(line, sizeof(line), "  %s %08x %08x %08x %08x %08x %08x %08x %08x\n",
               words == snapshot.requests ? "IRR" : "ISR", words[0], words[1], words[2], words[3],
               words[4], words[5], words[6], words[7]);
      panicWrite(line);
    }
  }
  return complete;
}

void writeThreadPointer(void *address) {
  writeMsr(kIA32FsBase, reinterpret_cast<uint64_t>(address));
}

namespace {
// Intel's guidance for underflow: retry a few times, then give up.
constexpr unsigned kRandomAttempts = 10;

enum RandomInstructions : uint8_t {
  kRandomUnknown = 0,
  kRandomChecked = 1 << 0,
  kRandomRdrand = 1 << 1,
  kRandomRdseed = 1 << 2,
};

std::atomic<uint8_t> RandomSupport;

uint8_t randomSupport() {
  auto support = RandomSupport.load(std::memory_order_relaxed);
  if (support != kRandomUnknown) {
    return support;
  }

  uint32_t maximum, eax, ebx, ecx, edx;
  asm volatile("cpuid" : "=a"(maximum), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0));

  support = kRandomChecked;
  asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
  if (ecx & (1u << 30)) {
    support |= kRandomRdrand;
  }

  if (maximum >= 7) {
    asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(7), "c"(0));
    if (ebx & (1u << 18)) {
      support |= kRandomRdseed;
    }
  }

  RandomSupport.store(support, std::memory_order_relaxed);
  return support;
}

// All zeroes and all ones are refused even with carry set: AMD processors have returned each with a
// success indication (RDRAND all ones on Zen 2 before a firmware update, RDSEED zero on Zen 5,
// AMD-SB-7055).
bool plausible(uint64_t value) { return value && (value != ~uint64_t{0}); }
} // namespace

void processorCapabilities(uint64_t &hwcap, uint64_t &hwcap2) {
  uint32_t eax, ebx, ecx, edx;
  asm volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1), "c"(0));
  hwcap = edx;
  hwcap2 = 0;
}

bool processorRandom(uint64_t &value) {
  auto support = randomSupport();

  // RDSEED reads the conditioned source directly; RDRAND is a generator reseeded from it, used when
  // the source is briefly exhausted.
  if (support & kRandomRdseed) {
    for (unsigned attempt = 0; attempt < kRandomAttempts; ++attempt) {
      uint8_t carry;
      asm volatile("rdseed %0\n"
                   "setc %1"
                   : "=r"(value), "=r"(carry));
      if (carry && plausible(value)) {
        return true;
      }
    }
  }

  if (support & kRandomRdrand) {
    for (unsigned attempt = 0; attempt < kRandomAttempts; ++attempt) {
      uint8_t carry;
      asm volatile("rdrand %0\n"
                   "setc %1"
                   : "=r"(value), "=r"(carry));
      if (carry && plausible(value)) {
        return true;
      }
    }
  }

  return false;
}

void dumpTrapFrame(const TrapFrame *frame) {
  char text[256];
  // The same qword the interrupt stubs use for the interrupted protection level; the frame does not
  // say which it holds.
  // The instruction pointer as Kernel.dbg names it (kernelLinkAddress).
  snprintf(text, sizeof(text),
           "Instruction pointer: %p\nError code or previous level: %lx\n"
           "Code segment: %lx\nFlags: %lx\nStack pointer: %p\n",
           reinterpret_cast<void *>(kernelLinkAddress(frame->rip)), frame->errorCode, frame->cs,
           frame->rflags, reinterpret_cast<void *>(frame->rsp));
  panicWrite(text);
}

ProcessorControlBlock *pcb(int number) {
  if (number == -1) {
    return currentPcb();
  } else {
    return Processors->at(number);
  }
}

// Every started processor, as a mask of processor numbers.
static uint64_t allProcessors() {
  return (NumProcessors >= 64) ? ~uint64_t{0} : ((uint64_t{1} << NumProcessors) - 1);
}

// Runs `function` on each processor in `targets`, a mask of processor numbers, and waits for all of
// them. Every processor is sent the interrupt with the all-processors shorthand; a subset is sent
// one at a time.
static void ipiCallOn(uint64_t targets, IpiFunction function, void *context) {
  auto self = uint64_t{1} << currentPcb()->number;
  if (!targets) {
    return;
  }

  // Only this processor: call the routine directly, at the level the interrupt would run at.
  if (targets == self) {
    InterruptProtection::Region ipr(Irql::kIpi);
    (*function)(context);
    return;
  }

  InterruptProtection::Region ipr(Irql::kSync);

  currentPcb()->ipiContext = context;
  currentPcb()->ipiFunction = function;
  currentPcb()->ipiOutstandingProcessors = 0;

  // The bit is this processor's number, not the target's. Each target treats a set bit's index as
  // the requesting processor's number and reads that processor's control block for the function and
  // context.
  auto requester = uint_fast64_t{1} << currentPcb()->number;

  auto everyone = targets == allProcessors();
  for (auto remaining = targets; remaining; remaining &= remaining - 1) {
    ++currentPcb()->ipiOutstandingProcessors;

    // Inform the target processor that this processor is requesting an IPI.
    pcb(__builtin_ctzll(remaining))->ipiRequesters.fetch_or(requester, std::memory_order_release);
  }

  if (everyone) {
    sendIpiToAll(kIpiVector);
  } else {
    for (auto remaining = targets; remaining; remaining &= remaining - 1) {
      sendIpi(kIpiVector, pcb(__builtin_ctzll(remaining))->apicId);
    }
  }

#ifdef DBG
  // Poll the clock because this wait blocks dispatch-level timers.
  // A timeout must stop the system: outstanding CPUs may still reference the caller's context.
  const bool watch = TscCyclesInOneMicrosecond != 0;
  const auto started = watch ? getMonotonicTicks() : 0;
  unsigned spins = 0;
#endif
  // Wait until all processors have finished processing the IPI.
  while (currentPcb()->ipiOutstandingProcessors.load(std::memory_order_acquire) != 0) {
    _mm_pause();
#ifdef DBG
    if (watch && (++spins % 65536 == 0) && (getMonotonicTicks() - started > 10000000)) {
      uint64_t targets = 0;
      for (uint_fast32_t i = 0; i < NumProcessors; ++i) {
        if (pcb(i)->ipiRequesters.load(std::memory_order_acquire) & requester) {
          targets |= uint64_t{1} << i;
        }
      }
      auto captureTargets = targets & ~(uint64_t{1} << currentPcb()->number);
      if (!captureTargets) {
        for (unsigned i = 0; i < NumProcessors && i < 64; ++i) {
          if (i != currentPcb()->number) {
            captureTargets |= uint64_t{1} << i;
          }
        }
      }
      requestPanicSnapshots(captureTargets);
      char message[192];
      snprintf(message, sizeof(message),
               "IPI wait: CPU %u, outstanding %u, queued targets %llx, callback %p, context %p",
               currentPcb()->number,
               static_cast<unsigned>(currentPcb()->ipiOutstandingProcessors.load()),
               static_cast<unsigned long long>(targets), reinterpret_cast<void *>(function),
               context);
      panic(message);
    }
#endif
  }

  currentPcb()->ipiContext = nullptr;
  currentPcb()->ipiFunction = nullptr;
}

void ipiCall(IpiFunction function, void *context) { ipiCallOn(allProcessors(), function, context); }

void ipiCallProcessors(uint64_t targets, IpiFunction function, void *context) {
  ipiCallOn(targets & allProcessors(), function, context);
}

void ipiHandler(TrapFrame *frame) { serviceIpiCalls(); }

void serviceIpiCalls() {
  // The requester set is taken all at once rather than rechecked each iteration: it only grows, so
  // a request arriving during the loop is in this batch or the next. Two requesters can coalesce
  // into one interrupt at the local APIC, so the outer loop only stops on an empty batch.
  for (;;) {
    auto requesters = currentPcb()->ipiRequesters.exchange(0, std::memory_order_acquire);
    if (!requesters) {
      return;
    }

    // Each set bit's index is a requesting processor's number.
    for (; requesters; requesters &= requesters - 1) {
      auto i = __builtin_ctzl(requesters);

      // Call the function, then tell the requesting processor it is done.
      (*pcb(i)->ipiFunction)(pcb(i)->ipiContext);
      currentPcb()->ipiCalls.fetch_add(1, std::memory_order_relaxed);
      --pcb(i)->ipiOutstandingProcessors;
    }
  }
}

uint_fast32_t processorCount() { return NumProcessors; }

uint64_t readMsr(uint32_t reg) {
  union {
    struct {
      uint32_t lo;
      uint32_t hi;
    };

    uint64_t value;
  } u;

  asm volatile("rdmsr" : "=d"(u.hi), "=a"(u.lo) : "c"(reg));
  return u.value;
}

void writeMsr(uint32_t reg, uint64_t value) {
  uint32_t hi = value >> 32;
  uint32_t lo = value & 0xffffffff;
  asm volatile("wrmsr" ::"c"(reg), "d"(hi), "a"(lo));
}

// The checked read is in assembly so its rdmsr has one known address: readMsrCheckedAccess. A
// fault there resumes at readMsrCheckedFailed, which returns false.
extern "C" bool readMsrChecked(uint32_t reg, uint64_t *value);
extern "C" const char readMsrCheckedAccess[];
extern "C" const char readMsrCheckedFailed[];

asm(R"(
.pushsection .text
.intel_syntax noprefix
.global readMsrChecked
.type readMsrChecked, @function
readMsrChecked:
    mov ecx, edi
.global readMsrCheckedAccess
readMsrCheckedAccess:
    rdmsr
    shl rdx, 32
    or rax, rdx
    mov qword ptr [rsi], rax
    mov eax, 1
    ret
.global readMsrCheckedFailed
readMsrCheckedFailed:
    xor eax, eax
    ret
.size readMsrChecked, . - readMsrChecked
.att_syntax prefix
.popsection
)");

bool readMsrSafe(uint32_t reg, uint64_t &value) { return readMsrChecked(reg, &value); }

bool recoverMsrRead(TrapFrame *frame) {
  if ((frame->cs & 3) || (frame->rip != reinterpret_cast<uintptr_t>(readMsrCheckedAccess))) {
    return false;
  }
  frame->rip = reinterpret_cast<uintptr_t>(readMsrCheckedFailed);
  return true;
}

void msrSelfTest() {
  // 0x801 is a reserved x2APIC register, which faults in either APIC mode and on a processor
  // without x2APIC. IA32_APIC_BASE (0x1b) exists on every x86-64 processor and holds the local
  // APIC's address, so it is never zero, which not every register can promise: QEMU's TCG answers
  // the time stamp counter's with zero.
  uint64_t value = 0;
  if (readMsrSafe(0x801, value)) {
    panic("readMsrSafe read the reserved register 0x801");
  }
  if (!readMsrSafe(0x1b, value) || !value) {
    panic("readMsrSafe could not read IA32_APIC_BASE");
  }
}

// Initialize every field, including those boot fills in shortly after. Another processor's IPI can
// reach this control block before this processor has finished starting, so an uninitialized member
// could be called through.
ProcessorControlBlock::ProcessorControlBlock(unsigned number)
    : self(this), currentProcess(nullptr), currentThread(nullptr),
      dpcLock("processor dpc queue", Irql::kHigh), ipiContext(nullptr), ipiFunction(nullptr),
      ipiOutstandingProcessors(0), ipiRequesters(0), pageDirectory(0), previousThread(nullptr),
      quantumStart(0), schedulerDeadline(kNoDeadline), timerQueueDue(kNoDeadline),
      timerQueueDpc(processTimers), sliceExpiredDpc(sliceExpired), idleMicroseconds(0),
      idleStates{}, idleStateCount(0), idleHistory(), idleStateEntries{}, idleStateMicroseconds{},
      ipiCalls(0), runningProcessId(desktop::kIdleProcessor), pageMagazineCount(0), tss(nullptr),
      ioPortRanges{}, ioPortRangeCount(0), kernelStack(nullptr), userStack(nullptr), number(number),
      apicId(0) {}
} // namespace desktop::kernel
