/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <desktop/kernel.h>
#include <desktop/memory.h>
#include <desktop/object.h>
#include <memory>
#include <string>
#include <vector>

namespace desktop::kernel {
class Process;
class Thread;
struct WaitBlock;

typedef boost::intrusive_ptr<Process> ProcessRef;
typedef int (*ThreadFunction)(void *context);
typedef boost::intrusive_ptr<Thread> ThreadRef;

class Process : public Object {
public:
  enum class Priority : int_fast8_t { kIdle = 0, kLow = 2, kNormal = 4, kHigh = 6, kCritical = 8 };

  ~Process();

  //
  // Creates the system process, which owns no image and shares the kernel's address space. Only
  // the first process may be created this way.
  //
  static ProcessRef createSystemProcess();

  //
  // Creates a user process from an ELF image already in memory, in the manner of Driver::load.
  // There is no file system yet, so the image comes from the boot archive.
  //
  static ProcessRef create(const std::string &name, const void *image,
                           std::vector<std::string> args = std::vector<std::string>());

  handle getId();

  //
  // The name of the image this process was built from, for diagnostics. The object's own name is
  // the process id, which identifies it but does not say what it is running.
  //
  const std::string &getImageName() const;

  //
  // The physical address of this process's level 4 page table, which is what the scheduler loads
  // into cr3 when it switches to one of its threads.
  //
  physaddr_t getPageDirectory() const;

  //
  // Where a new thread of this process starts executing, and the top of the user stack the loader
  // set up for it. Both are zero in the system process, which has no user half.
  //
  void *getEntryPoint() const;
  void *getStackTop() const;

  Priority getPriority();
  bool isSystem();
  void setPriority(Priority priority);

private:
  Process(unsigned id, const std::string &name, const void *image, std::vector<std::string> &args);
  void initializePageDirectory();
  void load(const void *image);

  std::vector<std::string> args_;
  void *entryPoint_;
  unsigned id_;
  std::string imageName_;
  physaddr_t pageDirectory_;
  Priority priority_;
  void *stackTop_;
};

class ExportType Thread : public Object {
public:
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
  Export static ThreadRef create(ThreadFunction address, void *context = nullptr);

  //
  // Creates the initial thread of a user process. It begins at the process's entry point in ring
  // three rather than at a kernel function, so it takes no address of its own.
  //
  Export static ThreadRef create(ProcessRef process);

  Export static ThreadRef current();
  Export uint_fast8_t getAbsolutePriority();
  Export unsigned getId();
  Export Priority getPriority();
  Export ProcessRef getProcess();
  Export State getState();
  Export void setPriority(Priority priority);
  Export void start();

  friend void asmoffsets();
  friend void sleep(uint64_t minTime, uint64_t maxTime);
  friend void terminateCurrentThread();
  friend class Object;

private:
  Thread(unsigned id, Process *process, ThreadFunction address, void *context);
  void addToRunQueue();
  void *kernelStackTop() const;
  void prepareKernelStack();
  int processWaitBlocks(bool aborted);
  static void selectThread();
  void terminate();
  void terminateSelf();

  std::list<WaitBlockRef> awaiting_;
  void *context_;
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
  TimerRef timer_;
  void *userStackBase_;
  void *userStackPointer_;
  std::atomic<uint32_t> state_;
  bool terminate_;
};
} // namespace desktop::kernel
