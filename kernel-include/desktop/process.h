/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <desktop/kernel.h>
#include <desktop/memory.h>
#include <desktop/object.h>
#include <memory>
#include <string>

namespace desktop::kernel {
class HandleTable;
class Process;
class Thread;
struct WaitBlock;

typedef boost::intrusive_ptr<Process> ProcessRef;
typedef int (*ThreadFunction)(void *context);
typedef boost::intrusive_ptr<Thread> ThreadRef;

class Process : public Object {
public:
  // What a handle to one of these permits. HandleTable::lookup reads it off this, so a handler that
  // resolved a process can only check a process's rights.
  using Rights = ProcessRights;

  enum class Priority : int_fast8_t { kIdle = 0, kLow = 2, kNormal = 4, kHigh = 6, kCritical = 8 };

  ~Process();

  // Creates the system process, which owns no image and shares the kernel's address space. Only
  // the first process may be created this way.
  static ProcessRef createSystemProcess();

  // Creates an empty process: an address space with nothing in it, a handle table of its own, and
  // no threads. An image, a stack and a thread go in afterwards, through the address space and
  // through Thread::create, so that what the kernel does to start the first program and what a
  // loader will do to start every other one are the same steps.
  static ProcessRef create(const std::string &name);

  // The memory this process runs in. Every process has one from the moment it is created, including
  // the system process, whose address space is the one boot built.
  AddressSpace &addressSpace() const;

  unsigned getId();

  // The name of the image this process was built from, for diagnostics. The object's own name is
  // the process id, which identifies it but does not say what it is running.
  const std::string &getImageName() const;

  // The physical address of this process's level 4 page table, which is what the scheduler loads
  // into cr3 when it switches to one of its threads.
  physaddr_t getPageDirectory() const;

  // This process's handles. A handle holds a reference to the object it names, so this is what
  // keeps a kernel object alive on a process's behalf, and every entry is released when the
  // process is. It is reached through a pointer because the table is internal to the kernel and
  // this header is one drivers include.
  HandleTable &handles();

  Priority getPriority();
  bool isSystem();
  void setPriority(Priority priority);

private:
  // The address space and the handle table are built by the caller and moved in, so that a process
  // that cannot be given either is one that was never created rather than one that has to be taken
  // apart again.
  Process(unsigned id, const std::string &name, AddressSpaceRef addressSpace,
          std::unique_ptr<HandleTable> handles);

  AddressSpaceRef addressSpace_;
  std::unique_ptr<HandleTable> handles_;
  unsigned id_;
  std::string imageName_;
  Priority priority_;
};

class ExportType Thread : public Object {
public:
  // What a handle to one of these permits. HandleTable::lookup reads it off this, so a handler that
  // resolved a thread can only check a thread's rights.
  using Rights = ThreadRights;

  enum class Priority { kIdle = -8, kLow = -3, kNormal = 0, kHigh = 3, kCritical = 8 };

  enum State {
    kWaitCommitted = 0, // Referenced in asm
    kWaiting = 1,       // Referenced in asm
    kCreating,
    kReady,
    kRunning,
    kSuspended,
    kTerminated,
    kWaitAborted,
    kWaitProcessing,
  };

  Export ~Thread();

  // Creates a kernel thread of the process the caller is running in, beginning at `address` with
  // `context` in its first argument.
  Export static ThreadRef create(ThreadFunction address, void *context = nullptr);

  // Creates a thread of `process`, beginning at `entryPoint` in ring three with `stackTop` in the
  // stack pointer and `argument` in the first argument register.
  //
  // The kernel allocates no stack. A thread's stack is memory in the address space like any other,
  // which whoever creates the thread has already placed and knows the extent of; the kernel would
  // have to guess at both the size and the address.
  Export static ThreadRef create(ProcessRef process, void *entryPoint, void *stackTop,
                                 void *argument = nullptr);

  Export static ThreadRef current();
  Export uint_fast8_t getAbsolutePriority();
  Export unsigned getId();
  Export Priority getPriority();
  Export ProcessRef getProcess();
  Export State getState();
  Export void setPriority(Priority priority);

  // The base of fs while this thread is in ring three, which is where the C library keeps its
  // thread control block and everything reached through it -- errno, the stack guard, and every
  // thread local. It is set once from a system call and restored on every switch to this thread,
  // because fs is per processor and the scheduler is what moves a thread between them.
  Export void setThreadPointer(void *address);
  Export void start();

  friend void asmoffsets();
  friend void sleep(uint64_t minTime, uint64_t maxTime);
  friend void terminateCurrentThread();
  friend class Object;

private:
  Thread(unsigned id, Process *process, ThreadFunction address, void *context, void *entryPoint,
         void *stackTop);
  void addToRunQueue();
  void *kernelStackTop() const;
  void prepareKernelStack();
  int processWaitBlocks(bool aborted);
  static void selectThread();
  void terminate();
  void terminateSelf();

  std::list<WaitBlockRef> awaiting_;

  // The first argument the thread begins with, in rdi. A kernel thread is handed it by the entry
  // trampoline; a user thread finds it already in the register the trap return restores.
  void *context_;

  // Where the thread begins executing in ring three, and the stack pointer it begins with. Both are
  // null in a kernel thread, which starts at function_ instead.
  void *entryPoint_;

  ThreadFunction function_;
  unsigned id_;
  uintptr_t *kernelStackBase_;
  uintptr_t *kernelStackPointer_;
  static constexpr unsigned kMKernelStackPages = 4;
  std::shared_ptr<NvContext> nvContext_;
  Priority priority_;
  ProcessRef process_;
  int queuedPriority_;
  int returnCode_;
  void *threadPointer_;
  TimerRef timer_;
  void *userStackTop_;
  std::atomic<uint32_t> state_;
  bool terminate_;
};
} // namespace desktop::kernel
