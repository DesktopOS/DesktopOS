/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Process manager
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <memory>
#include <muon/object.h>
#include <set>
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
  enum class PageDirectoryType : int_fast8_t { kPhysical, kVirtual };

  enum class Priority : int_fast8_t { kIdle = 0, kLow = 2, kNormal = 4, kHigh = 6, kCritical = 8 };

  ~Process();
  static ProcessRef Create(const std::string &name,
                           std::vector<std::string> args = std::vector<std::string>());

  handle getId();
  volatile unsigned *getPageDirectory(PageDirectoryType type = PageDirectoryType::kVirtual);
  Priority getPriority();
  bool isSystem();
  void setPriority(Priority priority);

private:
  Process(unsigned id, const std::string &path, std::vector<std::string> &args);
  void load(const std::string &path);
  void initializePageDirectory();

  std::vector<std::string> m_args;
  unsigned m_id;
  Priority m_priority;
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
  Export static ThreadRef Create(ThreadFunction address, void *context = nullptr);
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
  friend class Object;

private:
  Thread(unsigned id, ThreadFunction address, void *context);
  void addToRunQueue();
  void prepareKernelStack();
  int processWaitBlocks(bool aborted);
  static void selectThread();
  void terminate();
  void terminateSelf();

  std::list<WaitBlockRef> m_awaiting;
  void *m_context;
  ThreadFunction m_function;
  unsigned m_id;
  uintptr_t *m_kernelStackBase;
  uintptr_t *m_kernelStackPointer;
  static constexpr unsigned kMKernelStackPages = 4;
  std::shared_ptr<NvContext> m_nvContext;
  Priority m_priority;
  ProcessRef m_process;
  int m_queuedPriority;
  int m_returnCode;
  TimerRef m_timer;
  void *m_userStackBase;
  void *m_userStackPointer;
  std::atomic<uint32_t> m_state;
  bool m_terminate;
};
} // namespace desktop::kernel
