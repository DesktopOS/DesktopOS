/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Processor support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/kernel.h>

namespace desktop::kernel {

uint_fast32_t NumProcessors;
std::vector<ProcessorControlBlock *> *Processors;

ProcessorControlBlock *currentPcb() {
  ProcessorControlBlock *pcb;
  asm volatile("mov %%gs:0, %0" : "=r"(pcb));
  return pcb;
}

int idleThread(void *context) {
  //
  // Release the AP startup lock once this thread is running and the boot stack is no longer
  // needed by this processor.
  //
  *reinterpret_cast<bool *>(context) = true;

  for (;;) {
    asm volatile("hlt");
  }
}

void invokeScheduler(int number) { sendIpi(kSchedulerVector, pcb(number)->ApicId); }

ProcessorControlBlock *pcb(int number) {
  if (number == -1) {
    return currentPcb();
  } else {
    return Processors->at(number);
  }
}

void ipiCall(IpiFunction function, void *context) {
  //
  // When only one processor is active, call the IPI routine directly.
  //
  if (NumProcessors <= 1) {
    InterruptProtection::Region ipr(Irql::kIpi);
    (*function)(context);
    return;
  }

  InterruptProtection::Region ipr(Irql::kSync);

  currentPcb()->IpiContext = context;
  currentPcb()->IpiFunction = function;
  currentPcb()->IpiOutstandingProcessors = 0;

  for (int i = 0; i < NumProcessors; ++i) {
    ++currentPcb()->IpiOutstandingProcessors;

    //
    // Inform the target processor that this processor is requesting an IPI.
    //
    pcb(i)->IpiRequesters.fetch_or(1L << i, std::memory_order_relaxed);
  }

  sendIpiToAll(kIpiVector);

  //
  // Wait until all processors have finished processing the IPI.
  //
  while (currentPcb()->IpiOutstandingProcessors.load(std::memory_order_acquire) != 0) {
    _mm_pause();
  }

  currentPcb()->IpiContext = nullptr;
  currentPcb()->IpiFunction = nullptr;
}

void ipiHandler(TrapFrame *frame) {
  while (currentPcb()->IpiRequesters) {
    //
    // Find the first set bit. The index of each set bit represents a requesting processor.
    //
    auto i = __builtin_ctzl(currentPcb()->IpiRequesters);

    //
    // Clear the requesting bit.
    //
    currentPcb()->IpiRequesters.fetch_xor(1L << i, std::memory_order_relaxed);

    //
    // Call the IPI function and then notify the requesting processor that we are done.
    //
    (*pcb(i)->IpiFunction)(pcb(i)->IpiContext);
    --pcb(i)->IpiOutstandingProcessors;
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

ProcessorControlBlock::ProcessorControlBlock(unsigned number)
    : Self(this), CurrentProcess(nullptr), CurrentThread(nullptr), DpcLock(Irql::kHigh),
      HyperspaceFlushed(UINT64_MAX), HyperspaceFree(UINT64_MAX), IpiRequesters(0), Number(number) {}
} // namespace desktop::kernel
