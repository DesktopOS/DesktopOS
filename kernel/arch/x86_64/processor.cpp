/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Processor support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/apic.h>
#include <arch/context.h>
#include <arch/msr.h>
#include <emmintrin.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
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

// The single instruction the declarations in internal/kernel.h describe. The processor recognises
// an interrupt between instructions and not inside one, so whichever processor executes this reads
// its own control block and its own field, and a thread that moves cannot land between the two.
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

#pragma clang diagnostic pop

int idleThread(void *context) {
  // Release the AP startup lock once this thread is running and the boot stack is no longer
  // needed by this processor.
  *reinterpret_cast<bool *>(context) = true;

  idleForever();
}

void invokeScheduler(int number) { sendIpi(kSchedulerVector, pcb(number)->apicId); }

void invokeDpc(int number) { sendIpi(kDpcVector, pcb(number)->apicId); }

void cpuRelax() { _mm_pause(); }

// CR8 is the local APIC's task priority class, which is what makes the Irql values in
// <kernel/processor.h> the numbers they are. The processor compares an arriving interrupt's vector
// against it and holds anything that does not outrank it.
Irql getIrql() {
  Irql irql;
  asm volatile("mov %%cr8, %0" : "=r"(irql));
  return irql;
}

void setIrql(Irql irql) { asm volatile("mov %0, %%cr8" ::"r"(irql)); }

void haltForever() {
  for (;;) {
    asm volatile("cli; hlt");
  }
}

void completeWrites() { asm volatile("sfence" ::: "memory"); }

void idleForever() {
  for (;;) {
    asm volatile("sti; hlt");
  }
}

void stopOtherProcessors() { sendNmi(); }

void writeThreadPointer(void *address) {
  writeMsr(kIA32FsBase, reinterpret_cast<uint64_t>(address));
}

namespace {
// Intel's guidance for an instruction that reports underflow: retry a few times, then give up.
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

// All zeroes and all ones are refused even with the carry flag set. AMD processors have returned
// each with a success indication: RDRAND all ones on Zen 2 before a firmware update, and RDSEED
// zero on Zen 5 (AMD-SB-7055).
bool plausible(uint64_t value) { return value && (value != ~uint64_t{0}); }
} // namespace

bool processorRandom(uint64_t &value) {
  auto support = randomSupport();

  // RDSEED is the conditioned source itself; RDRAND is a generator reseeded from it, and is what is
  // left when the source is briefly exhausted.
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
  DbgPrintf("Instruction pointer: %p", reinterpret_cast<void *>(frame->rip));
  // The same qword the interrupt stubs store the protection level they interrupted in. Nothing in
  // the frame says which of the two it is holding.
  DbgPrintf("Error code or previous level: %lx", frame->errorCode);
  DbgPrintf("Code segment: %lx", frame->cs);
  DbgPrintf("Flags: %lx", frame->rflags);
  DbgPrintf("Stack pointer: %p", reinterpret_cast<void *>(frame->rsp));
}

ProcessorControlBlock *pcb(int number) {
  if (number == -1) {
    return currentPcb();
  } else {
    return Processors->at(number);
  }
}

void ipiCall(IpiFunction function, void *context) {
  // When only one processor is active, call the IPI routine directly.
  if (NumProcessors <= 1) {
    InterruptProtection::Region ipr(Irql::kIpi);
    (*function)(context);
    return;
  }

  InterruptProtection::Region ipr(Irql::kSync);

  currentPcb()->ipiContext = context;
  currentPcb()->ipiFunction = function;
  currentPcb()->ipiOutstandingProcessors = 0;

  // The bit is this processor's number, not the target's. Each target reads the index of a set bit
  // as the number of the processor that is asking, and goes to that processor's control block for
  // the function and the context; naming the target instead would send every one of them to its
  // own.
  auto requester = uint_fast64_t{1} << currentPcb()->number;

  for (uint_fast32_t i = 0; i < NumProcessors; ++i) {
    ++currentPcb()->ipiOutstandingProcessors;

    // Inform the target processor that this processor is requesting an IPI.
    pcb(i)->ipiRequesters.fetch_or(requester, std::memory_order_release);
  }

  sendIpiToAll(kIpiVector);

  // Wait until all processors have finished processing the IPI.
  while (currentPcb()->ipiOutstandingProcessors.load(std::memory_order_acquire) != 0) {
    _mm_pause();
  }

  currentPcb()->ipiContext = nullptr;
  currentPcb()->ipiFunction = nullptr;
}

void ipiHandler(TrapFrame *frame) {
  // Taken all at once rather than read back each time round. The set is only ever added to, so a
  // request that arrives during the loop below is either in this batch or in the next one, and the
  // outer loop is what makes sure there is a next one: two requesters can coalesce into a single
  // interrupt at the local APIC, so returning on an empty batch is the only safe place to stop.
  for (;;) {
    auto requesters = currentPcb()->ipiRequesters.exchange(0, std::memory_order_acquire);
    if (!requesters) {
      return;
    }

    // The index of each set bit is the number of a requesting processor.
    for (; requesters; requesters &= requesters - 1) {
      auto i = __builtin_ctzl(requesters);

      // Call the IPI function and then notify the requesting processor that we are done.
      (*pcb(i)->ipiFunction)(pcb(i)->ipiContext);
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

// Every field, including the ones boot fills in a moment later. An interprocessor interrupt reaches
// a processor's control block from another processor, which can happen before that processor has
// finished starting, so a member left holding whatever the allocation returned is one an early
// shootdown would call through.
ProcessorControlBlock::ProcessorControlBlock(unsigned number)
    : self(this), currentProcess(nullptr), currentThread(nullptr), dpcLock(Irql::kHigh),
      ipiContext(nullptr), ipiFunction(nullptr), ipiOutstandingProcessors(0), ipiRequesters(0),
      pageDirectory(0), previousThread(nullptr), quantumStart(0), idleMicroseconds(0),
      runningProcessId(desktop::kIdleProcessor), pageMagazineCount(0), tss(nullptr), ioPortRanges{},
      ioPortRangeCount(0), kernelStack(nullptr), userStack(nullptr), number(number), apicId(0) {}
} // namespace desktop::kernel
