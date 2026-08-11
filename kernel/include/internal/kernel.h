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
#include <desktop/kernel.h>
#include <desktop/memory.h>
#include <desktop/process.h>
#include <desktop/types.h>

namespace desktop::kernel {
typedef void (*IpiFunction)(void *);

// Segment selectors, matching the GDT built in arch/x86_64/descriptor.cpp. The kernel ones are also
// spelled numerically in boot.asm and startup.S, which run before any of this is reachable.
//
// The user selectors carry RPL 3 because the only thing that ever loads them is an iretq into ring
// three, which requires the requested privilege level to match the descriptor privilege level.
constexpr uint16_t kKernelCodeSelector = 0x08;
constexpr uint16_t kKernelDataSelector = 0x18;
constexpr uint16_t kTssSelector = 0x20;
constexpr uint16_t kUserDataSelector = 0x30 | 3;
constexpr uint16_t kUserCodeSelector = 0x38 | 3;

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
  ThreadRef idleThread;
  void *ipiContext;
  IpiFunction ipiFunction;
  std::atomic_int ipiOutstandingProcessors;
  std::atomic_uint_fast64_t ipiRequesters;
  physaddr_t pageDirectory;

  // The thread this processor has just switched off, which Thread::completeSwitch publishes once
  // the incoming stack pointer is loaded. Only this processor touches it, and it is null except
  // between those two points.
  Thread *previousThread;

  // When the thread this processor is running was switched in. How long it has had the processor is
  // the difference from now, which is one atomic store per switch and one read per question.
  //
  // A running total updated from outside cannot be kept straight against the reset a switch has to
  // do: the reset is two writes, and a total accumulated between them is charged to the incoming
  // thread rather than the outgoing one.
  std::atomic_uint_fast64_t quantumStart;

  void *tss;
  unsigned number;
  uint8_t apicId;
};

ProcessorControlBlock *currentPcb();

// Asks the scheduler to look again at what every processor is running. Called from the timer
// interrupt, which is what makes a quantum expiring mean something: without it a thread is only
// ever preempted at the moment another one becomes ready, so two threads of the same priority never
// take turns.
//
// It defers to a deferred procedure call rather than deciding on the spot. The timer interrupt runs
// at timer level and the scheduler's lock is a dispatch level lock, and raising from the one to the
// other is a panic rather than a wait.
void reschedule();

// The thread the caller is, and the process it belongs to. Both are read from the control block in
// a single instruction, which is what makes them the caller's own rather than some processor's.
//
// Spelling either as currentPcb()->currentThread is two steps -- fetch this processor's block, then
// read the field -- and a thread preempted between them resumes on another processor and finishes
// the read against the block it started on, which by then names whatever is running there. That is
// a wrong answer rather than a stale one, and every system call handler asks this question at
// passive level, where it can be preempted.
Process *currentProcess();
Thread *currentThread();

int idleThread(void *context);
void ipiCall(IpiFunction function, void *context = nullptr);
void invokeScheduler(int number);
void kernelThreadStart();
ProcessorControlBlock *pcb(int number);
void requestTimer(uint64_t microseconds);

// Records where a trap from user mode should land. The processor reads this out of the task state
// segment on the privilege change, so it has to name the incoming thread's kernel stack before that
// thread can run.
void setKernelStack(void *top);

// Destroys the running thread. Used by the fault handlers, which have no better way to unwind out
// of a thread that has done something the kernel cannot let it continue past, and by the trap
// return, which is where a thread that was asked to terminate finds out.
//
// It does not return. The thread is handed to the reaper and asks to be descheduled, and halts
// until the scheduler takes it: what is left of it is freed from a stack that is not this one.
[[noreturn]] void terminateCurrentThread();
} // namespace desktop::kernel
