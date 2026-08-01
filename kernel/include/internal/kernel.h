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
    Irql previous;
  };

  static void lower(Irql irql);
  static Irql raise(Irql irql);
};

struct ProcessorControlBlock {
  ProcessorControlBlock(unsigned number);

  ProcessorControlBlock *Self;
  Process *CurrentProcess;
  Thread *CurrentThread;
  Spinlock DpcLock;
  boost::intrusive::slist<Dpc> DpcQueue;
  std::atomic<uint64_t> HyperspaceFlushed;
  std::atomic<uint64_t> HyperspaceFree;
  ThreadRef IdleThread;
  void *IpiContext;
  IpiFunction IpiFunction;
  std::atomic_int IpiOutstandingProcessors;
  std::atomic_uint_fast64_t IpiRequesters;
  std::atomic_uint_fast64_t LastQuantumTick;
  physaddr_t PageDirectory;
  std::atomic_uint_fast64_t Quantum;
  void *Tss;
  unsigned Number;
  uint8_t ApicId;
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
