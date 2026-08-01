/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Core kernel support (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <cstdint>
#include <muon/kernel.h>
#include <muon/memory.h>
#include <muon/process.h>
#include <muon/types.h>

namespace desktop::kernel {
typedef void (*IpiFunction)(void *);

class InterruptProtection {
public:
  class Region : private boost::noncopyable {
  public:
    explicit Region(Irql irql);
    ~Region();
    void lower();

  private:
    Irql previous_;
  };

  static void lower(Irql irql);
  static Irql raise(Irql irql);
};

struct ProcessorControlBlock {
  ProcessorControlBlock(unsigned number);

  ProcessorControlBlock *self;
  Process *currentProcess;
  Thread *currentThread;
  Spinlock dpcLock;
  boost::intrusive::slist<Dpc> dpcQueue;
  std::atomic<uint64_t> hyperspaceFlushed;
  std::atomic<uint64_t> hyperspaceFree;
  ThreadRef idleThread;
  void *ipiContext;
  IpiFunction ipiFunction;
  std::atomic_int ipiOutstandingProcessors;
  std::atomic_uint_fast64_t ipiRequesters;
  std::atomic_uint_fast64_t lastQuantumTick;
  physaddr_t pageDirectory;
  std::atomic_uint_fast64_t quantum;
  void *tss;
  unsigned number;
  uint8_t apicId;
};

ProcessorControlBlock *currentPcb();
int idleThread(void *context);
void ipiCall(IpiFunction function, void *context = nullptr);
void invokeScheduler(int number);
void kernelThreadStart();
ProcessorControlBlock *pcb(int number);
void requestTimer(uint64_t microseconds);
void updateQuantum(ProcessorControlBlock *pcb);
} // namespace desktop::kernel
