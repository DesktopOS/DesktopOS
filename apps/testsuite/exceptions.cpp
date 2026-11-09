/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Exceptions
 *   Desktop Test Suite
 **********************************************************/
// For the X/Open and GNU parts of <signal.h> and <ucontext.h>: alternate stacks, the trap codes
// and the register names.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "children.h"
#include <atomic>
#include <base/clock.h>
#include <base/log.h>
#include <base/memory.h>
#include <base/system/channel.h>
#include <base/system/exception.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <chrono>
#include <execinfo.h>
#include <functional>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <ucontext.h>
#include <unistd.h>
#include <vector>

// How exceptions reach a process's own handler, a debugger and a supervisor, and the suspension
// and inspection calls those use. See kernel/exceptions.md.
//
// Every scenario runs in a child, so a handler installed for it cannot see the suite's own faults.
// Every function a child faults in is named Child, so tools/faults.py passes over the reports the
// fatal ones leave; see library/loader.md.
namespace desktop {
int exceptionChild(const char *mode);
int testExceptions();

namespace {

int report(const char *what) {
  base::logError("Exceptions: %s.", what);
  return 1;
}

int expect(SystemCallError error, SystemCallError wanted, const char *what) {
  if (error == wanted) {
    return 0;
  }

  base::logError("Exceptions: %s returned %d, not %d.", what, static_cast<int>(error),
                 static_cast<int>(wanted));
  return 1;
}

uint64_t deadlineIn(std::chrono::milliseconds delay) {
  return base::systemDeadline(base::deadlineAfter(delay));
}

// Waits up to `timeout` for any of `signals` on `object`.
bool awaitSignals(Handle object, uint32_t signals, std::chrono::milliseconds timeout) {
  PortHandle port;
  if (base::portCreate(&port) != SystemCallError::kSuccess) {
    return false;
  }

  auto ready = false;
  if (base::objectWaitAsync(object, port, 1, signals, kWaitOnce) == SystemCallError::kSuccess) {
    PortPacket packet{};
    size_t count = 1;
    ready =
        (base::portWait(port, &packet, &count, deadlineIn(timeout)) == SystemCallError::kSuccess) &&
        (packet.status == static_cast<int32_t>(SystemCallError::kSuccess));
  }

  base::handleClose(port);
  return ready;
}

// The next exception offered on `channel`, waiting up to `timeout` for it. A crash handler's
// message carries the process after the exception, which `process` receives.
bool receive(ChannelHandle channel, ExceptionReport &report, ExceptionHandle &exception,
             ProcessHandle *process = nullptr,
             std::chrono::milliseconds timeout = std::chrono::seconds(10)) {
  if (!awaitSignals(channel, kSignalReady, timeout)) {
    return false;
  }

  size_t size = sizeof(report);
  HandleInfo handles[2];
  size_t count = 2;
  if ((base::channelRead(channel, &report, &size, handles, &count) != SystemCallError::kSuccess) ||
      (size != sizeof(report)) || (count != (process ? 2u : 1u)) ||
      (handles[0].type != ObjectType::kException) ||
      (process && (handles[1].type != ObjectType::kProcess))) {
    return false;
  }

  exception = ExceptionHandle(static_cast<uint64_t>(handles[0].handle));
  if (process) {
    *process = ProcessHandle(static_cast<uint64_t>(handles[1].handle));
  }
  return true;
}

// The general state of the thread an exception stopped.
bool stateOf(ExceptionHandle exception, ThreadHandle &thread, ThreadGeneralState &state) {
  return (base::exceptionThread(exception, &thread) == SystemCallError::kSuccess) &&
         (base::threadReadState(thread, ThreadStateKind::kGeneral, &state, sizeof(state)) ==
          SystemCallError::kSuccess);
}

uint64_t &programCounter(ThreadGeneralState &state) {
#if defined(__x86_64__)
  return state.rip;
#elif defined(__aarch64__)
  return state.pc;
#endif
}

uint64_t &resultRegister(ThreadGeneralState &state) {
#if defined(__x86_64__)
  return state.rax;
#elif defined(__aarch64__)
  return state.x[0];
#endif
}

// The undefined instruction undefinedChild runs, whose length a handler skips.
#if defined(__x86_64__)
constexpr uint64_t kUndefinedLength = 2;
#elif defined(__aarch64__)
constexpr uint64_t kUndefinedLength = 4;
#endif

constexpr uint64_t kVectorPattern = 0x0123456789abcdefull;

// Runs an undefined instruction with the result register cleared and the first vector register
// holding kVectorPattern, and returns the result register. A handler that skips the instruction
// and sets the register decides what this returns.
[[gnu::noinline]] uint64_t undefinedChild() {
  uint64_t result;
#if defined(__x86_64__)
  asm volatile("movq %1, %%xmm0\n"
               "xor %%eax, %%eax\n"
               "ud2\n"
               : "=a"(result)
               : "r"(kVectorPattern)
               : "xmm0", "memory");
#elif defined(__aarch64__)
  asm volatile("fmov d0, %1\n"
               "mov x0, #0\n"
               "udf #0\n"
               "mov %0, x0\n"
               : "=r"(result)
               : "r"(kVectorPattern)
               : "x0", "v0", "memory");
#endif
  return result;
}

// The scenario's in-process handler: a thread that serves the process's exception stage and
// decides each exception with `decide`, until that returns false.
class InProcessHandler {
public:
  explicit InProcessHandler(std::function<bool(const ExceptionReport &, ExceptionHandle)> decide)
      : decide_(std::move(decide)), thread_([this] { serve(); }) {
    while (!ready_.load()) {
      std::this_thread::yield();
    }
  }

  ~InProcessHandler() { thread_.join(); }

  // Whether the channel was created and every exception went as the scenario expected.
  bool succeeded() const { return created_.load() && !failed_.load(); }

private:
  void serve() {
    // This thread serves the stage, so its own exceptions skip it.
    ChannelHandle channel;
    auto created = base::exceptionChannelCreate(kCurrentProcess, ExceptionStage::kProcess, 0,
                                                kCurrentThread, &channel);
    created_ = created == SystemCallError::kSuccess;
    ready_ = true;
    if (!created_) {
      return;
    }

    for (;;) {
      ExceptionReport report{};
      ExceptionHandle exception;
      if (!receive(channel, report, exception)) {
        failed_ = true;
        break;
      }

      if (!decide_(report, exception)) {
        break;
      }
    }

    base::handleClose(channel);
  }

  std::function<bool(const ExceptionReport &, ExceptionHandle)> decide_;
  std::atomic<bool> ready_ = false;
  std::atomic<bool> created_ = false;
  std::atomic<bool> failed_ = false;
  std::thread thread_;
};

// A page made read-only and written: the handler makes it writable and resumes the thread, which
// writes again and succeeds.
int resumeChild() {
  constexpr size_t kPageSize = 0x1000;
  uintptr_t page = 0;
  if ((base::allocate(0, kPageSize, MemoryPermissions::kReadWrite, &page) !=
       SystemCallError::kSuccess)) {
    return 1;
  }
  reinterpret_cast<volatile uint64_t *>(page)[0] = 1;
  if (base::protect(page, kPageSize, MemoryPermissions::kRead) != SystemCallError::kSuccess) {
    return 1;
  }

  std::atomic<bool> wrong = false;
  {
    InProcessHandler handler([&](const ExceptionReport &report, ExceptionHandle exception) {
      wrong = (report.type != ExceptionType::kPageFault) ||
              (report.access != ExceptionAccess::kWrite) || (report.address != page + 8);
      base::protect(page, kPageSize, MemoryPermissions::kReadWrite);
      base::exceptionResolve(exception, ExceptionResolution::kResume);
      return false;
    });

    reinterpret_cast<volatile uint64_t *>(page)[1] = 0x5eed;
    if (!handler.succeeded() || wrong) {
      return 2;
    }
  }

  return (reinterpret_cast<volatile uint64_t *>(page)[1] == 0x5eed) ? 0 : 3;
}

// An undefined instruction: the handler reads the thread's registers, checks the vector state,
// skips the instruction and sets the result register.
int skipChild() {
  std::atomic<bool> wrong = false;
  uint64_t result;
  {
    InProcessHandler handler([&](const ExceptionReport &report, ExceptionHandle exception) {
      ThreadHandle thread;
      ThreadGeneralState state;
      ThreadVectorState vector;
      if ((report.type != ExceptionType::kUndefinedInstruction) ||
          !stateOf(exception, thread, state) ||
          (base::threadReadState(thread, ThreadStateKind::kVector, &vector, sizeof(vector)) !=
           SystemCallError::kSuccess)) {
        wrong = true;
        base::handleClose(exception);
        return false;
      }

#if defined(__x86_64__)
      wrong = vector.xmm[0][0] != kVectorPattern;
#elif defined(__aarch64__)
      wrong = vector.q[0][0] != kVectorPattern;
#endif
      wrong = wrong || (programCounter(state) != report.pc);

      programCounter(state) += kUndefinedLength;
      resultRegister(state) = 42;
      if (base::threadWriteState(thread, ThreadStateKind::kGeneral, &state, sizeof(state)) !=
          SystemCallError::kSuccess) {
        wrong = true;
      }

      base::handleClose(thread);
      base::exceptionResolve(exception, ExceptionResolution::kResume);
      return false;
    });

    result = undefinedChild();
    if (!handler.succeeded() || wrong) {
      return 2;
    }
  }

  return (result == 42) ? 0 : 3;
}

// A null write the handler passes on, with nothing after it, so the process ends.
[[gnu::noinline]] int passChild() {
  InProcessHandler handler([](const ExceptionReport &, ExceptionHandle exception) {
    base::handleClose(exception);
    return false;
  });

  *reinterpret_cast<volatile int *>(uintptr_t{0}) = 1;
  return 2;
}

// A null write the handler ends the process for.
[[gnu::noinline]] int terminateChild() {
  InProcessHandler handler([](const ExceptionReport &, ExceptionHandle exception) {
    base::exceptionResolve(exception, ExceptionResolution::kTerminate);
    return false;
  });

  *reinterpret_cast<volatile int *>(uintptr_t{0}) = 1;
  return 2;
}

// A software exception the handler resumes, then one it passes, which ends the process with the
// exit code the raise named.
int raiseChild() {
  std::atomic<int> seen = 0;
  InProcessHandler handler([&](const ExceptionReport &report, ExceptionHandle exception) {
    if (++seen == 1) {
      if ((report.type == ExceptionType::kSoftware) && (report.code == 7) &&
          (report.data[0] == 11) && (report.data[1] == 13)) {
        base::exceptionResolve(exception, ExceptionResolution::kResume);
      } else {
        base::handleClose(exception);
      }
      return true;
    }

    base::handleClose(exception);
    return false;
  });

  const uint64_t data[] = {11, 13};
  if (base::exceptionRaise(7, data, 98) != SystemCallError::kSuccess) {
    return 2;
  }

  base::logInfo("Raising software exception 8; the kernel should end this process.");
  base::exceptionRaise(8, nullptr, 99);
  return 3;
}

// The serving thread faulting itself: its exception skips the stage it would decide, so the
// process ends rather than waiting for itself.
[[gnu::noinline]] void servingFaultChild() {
  ChannelHandle channel;
  if (base::exceptionChannelCreate(kCurrentProcess, ExceptionStage::kProcess, 0, kCurrentThread,
                                   &channel) != SystemCallError::kSuccess) {
    return;
  }

  *reinterpret_cast<volatile int *>(uintptr_t{0}) = 1;
}

int servingFault() {
  std::thread serving(servingFaultChild);
  serving.join();
  return 2;
}

// Shared with the parent through processWriteMemory and processReadMemory, at the address the
// parent computes from the regions both list.
volatile uint64_t SpinCount = 0;
volatile uint32_t Go = 0;

// Counts until told to stop, with a second thread blocked in a wait, so a suspension catches one
// thread running and one blocked.
int spinChild() {
  PortHandle port;
  base::portCreate(&port);
  std::thread blocked([port] {
    PortPacket packet{};
    size_t count = 1;
    base::portWait(port, &packet, &count, kDeadlineNever);
  });
  blocked.detach();

  while (!Go) {
    SpinCount = SpinCount + 1;
  }
  return 0;
}

// Waits to be told to go, then runs an undefined instruction a debugger skips and sets the result
// of, and a breakpoint the debugger single-steps past.
[[gnu::noinline]] int debuggedChild() {
  while (!Go) {
    std::this_thread::yield();
  }

  if (undefinedChild() != 42) {
    return 2;
  }

  __builtin_debugtrap();
  asm volatile("nop\nnop\n");
  return 0;
}

// Waits to be told to go, with a second thread spinning, then writes through null for its
// supervisor to see.
[[gnu::noinline]] int supervisedChild() {
  std::thread spinner([] {
    for (;;) {
      SpinCount = SpinCount + 1;
    }
  });
  spinner.detach();

  while (!Go) {
    std::this_thread::yield();
  }

  *reinterpret_cast<volatile int *>(uintptr_t{0}) = 1;
  return 2;
}

// The C library's sigaction for exceptions: handlers run on the faulting thread with Linux's
// siginfo_t and ucontext_t, and returning resumes the thread with the context as the handler left
// it.

uintptr_t ProtectedPage = 0;
std::atomic<int> HandlerFailures = 0;

// A write to a read-only page, which the handler makes writable, as a write barrier would. A stack
// trace the handler takes walks on into the code that faulted.
int sigsegvChild() {
  constexpr size_t kPageSize = 0x1000;
  if ((base::allocate(0, kPageSize, MemoryPermissions::kReadWrite, &ProtectedPage) !=
       SystemCallError::kSuccess) ||
      (base::protect(ProtectedPage, kPageSize, MemoryPermissions::kRead) !=
       SystemCallError::kSuccess)) {
    return 1;
  }

  struct sigaction action = {};
  action.sa_flags = SA_SIGINFO;
  action.sa_sigaction = [](int signal, siginfo_t *info, void *context) {
    if ((signal != SIGSEGV) || (info->si_code != SEGV_ACCERR) ||
        (info->si_addr != reinterpret_cast<void *>(ProtectedPage + 16))) {
      ++HandlerFailures;
    }

    auto *machine = &static_cast<ucontext_t *>(context)->uc_mcontext;
#if defined(__x86_64__)
    auto *faulted = reinterpret_cast<void *>(machine->gregs[REG_RIP]);
#elif defined(__aarch64__)
    auto *faulted = reinterpret_cast<void *>(machine->pc);
#endif
    void *frames[16];
    auto count = backtrace(frames, 16);
    auto walked = false;
    for (int index = 0; index < count; ++index) {
      walked = walked || (frames[index] == faulted);
    }
    if (!walked) {
      ++HandlerFailures;
    }

    base::protect(ProtectedPage, 0x1000, MemoryPermissions::kReadWrite);
  };
  if (sigaction(SIGSEGV, &action, nullptr)) {
    return 1;
  }

  reinterpret_cast<volatile uint64_t *>(ProtectedPage)[2] = 7;
  if (HandlerFailures || (reinterpret_cast<volatile uint64_t *>(ProtectedPage)[2] != 7)) {
    return 2;
  }
  return 0;
}

// An undefined instruction the SIGILL handler steps over through its ucontext_t, setting the
// result register as it goes: what V8's trap handler does with a landing pad.
int sigillChild() {
  struct sigaction action = {};
  action.sa_flags = SA_SIGINFO;
  action.sa_sigaction = [](int signal, siginfo_t *info, void *context) {
    auto *machine = &static_cast<ucontext_t *>(context)->uc_mcontext;
#if defined(__x86_64__)
    if ((signal != SIGILL) || (info->si_code != ILL_ILLOPC) ||
        (info->si_addr != reinterpret_cast<void *>(machine->gregs[REG_RIP]))) {
      ++HandlerFailures;
    }
    machine->gregs[REG_RIP] += kUndefinedLength;
    machine->gregs[REG_RAX] = 42;
#elif defined(__aarch64__)
    if ((signal != SIGILL) || (info->si_code != ILL_ILLOPC) ||
        (info->si_addr != reinterpret_cast<void *>(machine->pc))) {
      ++HandlerFailures;
    }
    machine->pc += kUndefinedLength;
    machine->regs[0] = 42;
#endif
  };
  if (sigaction(SIGILL, &action, nullptr)) {
    return 1;
  }

  if (undefinedChild() != 42) {
    return 2;
  }
  return HandlerFailures ? 3 : 0;
}

// A breakpoint the SIGTRAP handler continues past, once and then again with the handler reset by
// SA_RESETHAND, which ends the process.
[[gnu::noinline]] int sigtrapChild() {
  struct sigaction action = {};
  action.sa_flags = SA_SIGINFO | SA_RESETHAND;
  action.sa_sigaction = [](int, siginfo_t *info, void *context) {
    if (info->si_code != TRAP_BRKPT) {
      ++HandlerFailures;
    }
#if defined(__aarch64__)
    // brk leaves the program counter at itself.
    static_cast<ucontext_t *>(context)->uc_mcontext.pc += 4;
#else
    (void)context;
#endif
  };
  if (sigaction(SIGTRAP, &action, nullptr)) {
    return 1;
  }

  __builtin_debugtrap();
  if (HandlerFailures) {
    return 3;
  }

  __builtin_debugtrap();
  return 2;
}

uintptr_t AlternateLow = 0;
constexpr size_t kAlternateSize = 64 * 1024;
volatile bool StopRecursing = false;

[[gnu::noinline]] int recurseChild(int depth) {
  if (StopRecursing) {
    return depth;
  }
  volatile char frame[512];
  frame[0] = static_cast<char>(depth);
  return recurseChild(depth + 1) + frame[0];
}

// A thread that overflows its stack with an alternate stack set: the SIGSEGV handler runs there,
// which it checks, and ends the process, since returning would only overflow again.
int alternateStackChild() {
  struct sigaction action = {};
  action.sa_flags = SA_SIGINFO | SA_ONSTACK;
  action.sa_sigaction = [](int, siginfo_t *, void *) {
    volatile char local = 0;
    auto at = reinterpret_cast<uintptr_t>(&local);
    _exit(((at > AlternateLow) && (at <= AlternateLow + kAlternateSize)) ? 0 : 3);
  };
  if (sigaction(SIGSEGV, &action, nullptr)) {
    return 1;
  }

  pthread_attr_t attributes;
  pthread_attr_init(&attributes);
  pthread_attr_setstacksize(&attributes, 64 * 1024);
  pthread_attr_setguardsize(&attributes, 4096);

  pthread_t thread;
  if (pthread_create(
          &thread, &attributes,
          [](void *) -> void * {
            auto *memory = malloc(kAlternateSize);
            AlternateLow = reinterpret_cast<uintptr_t>(memory);
            stack_t stack = {memory, 0, kAlternateSize};
            if (sigaltstack(&stack, nullptr)) {
              _exit(4);
            }
            return reinterpret_cast<void *>(recurseChild(0));
          },
          nullptr)) {
    return 1;
  }

  pthread_join(thread, nullptr);
  return 2;
}

// A fault with the dispatcher running but no handler for its signal, which goes on and ends the
// process.
[[gnu::noinline]] int unhandledSignalChild() {
  struct sigaction action = {};
  action.sa_handler = [](int) {};
  if (sigaction(SIGILL, &action, nullptr)) {
    return 1;
  }

  *reinterpret_cast<volatile int *>(uintptr_t{0}) = 1;
  return 2;
}

// A SIGSEGV handler that raises the signal again with the default action, as Chromium's does once
// it has printed a stack trace. The software exception carries where the fault was.
[[gnu::noinline]] int reraisedFaultChild() {
  struct sigaction action = {};
  action.sa_handler = [](int signal) {
    ::signal(signal, SIG_DFL);
    raise(signal);
  };
  if (sigaction(SIGSEGV, &action, nullptr)) {
    return 1;
  }

  *reinterpret_cast<volatile int *>(uintptr_t{16}) = 1;
  return 2;
}

// abort(), raised as a software exception and then ending the process as SIGABRT ends one.
int abortChild() {
  base::logInfo("Raising software exception %d; the kernel should end this process.", SIGABRT);
  abort();
}

// A breakpoint instruction: int3 on x86_64, brk on aarch64.
[[gnu::noinline]] int breakpointChild() {
  __builtin_debugtrap();
  return 2;
}

// Signed overflow, which this program's test build turns into a trap; see trap_sanitizer_flags in
// meson.build. Through a volatile so that nothing can see it coming when compiling.
[[gnu::noinline]] int undefinedBehaviorChild() {
  volatile int largest = INT_MAX;
  return largest + 1;
}

#if defined(__x86_64__)
// Sets the trap flag, which ring three may: the next instruction raises a single-step trap.
[[gnu::noinline]] int trapFlagChild() {
  asm volatile("pushfq\n"
               "orq $0x100, (%%rsp)\n"
               "popfq\n"
               "nop\n" ::
                   : "memory", "cc");
  return 2;
}
#endif

// The address of `local`, one of this image's variables, in `child`, which runs the same image:
// found by the image's label in both processes' regions, so the test does not assume where it was
// placed.
uintptr_t addressIn(ProcessHandle child, const volatile void *local) {
  auto find = [](ProcessHandle process, uintptr_t address, uintptr_t &base) {
    RegionEntry entries[kMaxRegionBatch];
    uintptr_t after = 0;
    for (;;) {
      size_t count = kMaxRegionBatch;
      if (base::processRegions(process, after, entries, &count) != SystemCallError::kSuccess) {
        return false;
      }

      for (size_t i = 0; i < count; ++i) {
        if ((address >= entries[i].start) && (address < entries[i].start + entries[i].size)) {
          base = entries[i].start;
          return !strcmp(entries[i].label, "TestSuite");
        }
      }

      if (count < kMaxRegionBatch) {
        return false;
      }
      after = entries[count - 1].start + entries[count - 1].size;
    }
  };

  // The child's reservation for the image is found by label, since its address is not known yet.
  auto mine = reinterpret_cast<uintptr_t>(local);
  uintptr_t myBase = 0;
  if (!find(kCurrentProcess, mine, myBase)) {
    return 0;
  }

  RegionEntry entries[kMaxRegionBatch];
  uintptr_t after = 0;
  for (;;) {
    size_t count = kMaxRegionBatch;
    if (base::processRegions(child, after, entries, &count) != SystemCallError::kSuccess) {
      return 0;
    }
    for (size_t i = 0; i < count; ++i) {
      if (!strcmp(entries[i].label, "TestSuite")) {
        return entries[i].start + (mine - myBase);
      }
    }
    if (count < kMaxRegionBatch) {
      return 0;
    }
    after = entries[count - 1].start + entries[count - 1].size;
  }
}

template <typename T> bool readFrom(ProcessHandle child, uintptr_t address, T &value) {
  size_t size = sizeof(value);
  return (base::processReadMemory(child, address, &value, &size) == SystemCallError::kSuccess) &&
         (size == sizeof(value));
}

template <typename T> bool writeTo(ProcessHandle child, uintptr_t address, const T &value) {
  size_t size = sizeof(value);
  return (base::processWriteMemory(child, address, &value, &size) == SystemCallError::kSuccess) &&
         (size == sizeof(value));
}

// The IDs of a process's threads.
std::vector<uint64_t> threadsOf(ProcessHandle process) {
  ObjectInfo info{};
  base::objectInfo(process, &info);

  std::vector<uint64_t> ids;
  ThreadListEntry entries[8];
  size_t count = 8;
  if (base::threadList(info.id, 0, entries, &count) == SystemCallError::kSuccess) {
    for (size_t i = 0; i < count; ++i) {
      ids.push_back(entries[i].id);
    }
  }
  return ids;
}

// Suspends the spinning child, finds both its threads stopped with their registers readable, sees
// its counter stand still and then move again once resumed, and tells it to stop through its
// memory.
int watchSuspended(LaunchedChild &launched) {
  auto child = launched.process;
  base::handleClose(launched.suspension);
  launched.suspension = {};

  int failures = 0;
  auto count = addressIn(child, &SpinCount);
  auto go = addressIn(child, &Go);
  if (!count || !go) {
    return report("the child's image was not found in its regions");
  }

  // Let the second thread reach its wait.
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  // A handle that may inspect but not change the process is refused what would change it.
  ProcessHandle inspector;
  if (base::handleDuplicate(child, ProcessRights::kInspect | ProcessRights::kObserve, &inspector) !=
      SystemCallError::kSuccess) {
    return report("duplicating an inspecting handle failed");
  }

  SuspendHandle suspension;
  failures += expect(base::processSuspend(inspector, &suspension), SystemCallError::kSuccess,
                     "processSuspend");

  auto ids = threadsOf(child);
  if (ids.size() != 2) {
    failures += report("the child does not have two threads");
  }

  for (auto id : ids) {
    ThreadHandle thread;
    failures += expect(base::processThread(inspector, id, ThreadRights::kWriteState, &thread),
                       SystemCallError::kAccessDenied, "processThread for writing, inspecting");
    if (base::processThread(inspector, id, ThreadRights::kObserve | ThreadRights::kReadState,
                            &thread) != SystemCallError::kSuccess) {
      failures += report("processThread failed");
      continue;
    }

    if (!awaitSignals(thread, kSignalSuspended, std::chrono::seconds(5))) {
      failures += report("a suspended thread never stopped");
    }

    ThreadGeneralState state;
    failures +=
        expect(base::threadReadState(thread, ThreadStateKind::kGeneral, &state, sizeof(state)),
               SystemCallError::kSuccess, "threadReadState on a suspended thread");
    if (!programCounter(state)) {
      failures += report("a suspended thread has no program counter");
    }
    base::handleClose(thread);
  }

  ChannelHandle refused;
  failures +=
      expect(base::exceptionChannelCreate(inspector, ExceptionStage::kDebugger, 0, {}, &refused),
             SystemCallError::kAccessDenied, "a debugger channel through kInspect");

  uint64_t first = 0;
  uint64_t second = 0;
  readFrom(child, count, first);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  readFrom(child, count, second);
  if (!first || (first != second)) {
    failures += report("a suspended process kept counting");
  }

  base::handleClose(suspension);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  readFrom(child, count, second);
  if (second == first) {
    failures += report("a resumed process did not count");
  }

  // Writing needs kControl, which the inspecting handle lacks.
  uint32_t stop = 1;
  size_t size = sizeof(stop);
  failures += expect(base::processWriteMemory(inspector, go, &stop, &size),
                     SystemCallError::kAccessDenied, "processWriteMemory through kInspect");
  if (!writeTo(child, go, stop)) {
    failures += report("processWriteMemory failed");
  }

  base::handleClose(inspector);
  return failures;
}

// Acts as the child's debugger, attached before it starts: skips its undefined instruction and sets
// the result, then steps once past its breakpoint.
int watchDebugged(LaunchedChild &launched) {
  auto child = launched.process;
  int failures = 0;
  auto go = addressIn(child, &Go);
  if (!go) {
    return report("the child's image was not found in its regions");
  }

  ChannelHandle debugger;
  if (base::exceptionChannelCreate(child, ExceptionStage::kDebugger, 0, {}, &debugger) !=
      SystemCallError::kSuccess) {
    return report("creating a debugger channel failed");
  }

  base::handleClose(launched.suspension);
  launched.suspension = {};

  ChannelHandle second;
  failures += expect(base::exceptionChannelCreate(child, ExceptionStage::kDebugger, 0, {}, &second),
                     SystemCallError::kExists, "a second debugger channel");

  if (!writeTo(child, go, uint32_t{1})) {
    base::handleClose(debugger);
    return failures + report("processWriteMemory failed");
  }

  ExceptionReport event{};
  ExceptionHandle exception;
  ThreadHandle thread;
  ThreadGeneralState state;

  // The undefined instruction.
  if (!receive(debugger, event, exception) ||
      (event.type != ExceptionType::kUndefinedInstruction) || !stateOf(exception, thread, state)) {
    base::handleClose(debugger);
    return failures + report("the debugger was not offered the undefined instruction");
  }
  programCounter(state) += kUndefinedLength;
  resultRegister(state) = 42;
  failures +=
      expect(base::threadWriteState(thread, ThreadStateKind::kGeneral, &state, sizeof(state)),
             SystemCallError::kSuccess, "threadWriteState from a debugger");
  base::handleClose(thread);
  failures += expect(base::exceptionResolve(exception, ExceptionResolution::kResume),
                     SystemCallError::kSuccess, "resuming the undefined instruction");

  // The breakpoint, stepped past with one single step.
  if (!receive(debugger, event, exception) || (event.type != ExceptionType::kBreakpoint) ||
      !stateOf(exception, thread, state)) {
    base::handleClose(debugger);
    return failures + report("the debugger was not offered the breakpoint");
  }

#if defined(__aarch64__)
  // brk leaves the program counter at itself.
  programCounter(state) += 4;
  base::threadWriteState(thread, ThreadStateKind::kGeneral, &state, sizeof(state));
#endif
  auto stoppedAt = programCounter(state);
  uint32_t step = 1;
  failures +=
      expect(base::threadWriteState(thread, ThreadStateKind::kSingleStep, &step, sizeof(step)),
             SystemCallError::kSuccess, "enabling single step");
  base::handleClose(thread);
  base::exceptionResolve(exception, ExceptionResolution::kResume);

  if (!receive(debugger, event, exception) || (event.type != ExceptionType::kSingleStep) ||
      !stateOf(exception, thread, state)) {
    base::handleClose(debugger);
    return failures + report("the debugger was not offered a single step");
  }
  if (programCounter(state) <= stoppedAt) {
    failures += report("a single step did not advance the program counter");
  }

  step = 0;
  base::threadWriteState(thread, ThreadStateKind::kSingleStep, &step, sizeof(step));
  base::handleClose(thread);
  base::exceptionResolve(exception, ExceptionResolution::kResume);

  base::handleClose(debugger);
  return failures;
}

// The child's crash handler: the Loader, its supervisor, forwards its null write with its other
// thread suspended and a process handle that can inspect it but not change it, and the handler ends
// it.
int watchCrashHandler(LaunchedChild &launched) {
  auto child = launched.process;
  base::handleClose(launched.suspension);
  launched.suspension = {};

  int failures = 0;
  auto go = addressIn(child, &Go);
  if (!go) {
    return report("the child's image was not found in its regions");
  }

  // The Loader already supervises it.
  ChannelHandle supervisor;
  failures +=
      expect(base::exceptionChannelCreate(child, ExceptionStage::kSupervisor, 0, {}, &supervisor),
             SystemCallError::kExists, "a second supervisor channel");

  writeTo(child, go, uint32_t{1});

  ExceptionReport event{};
  ExceptionHandle exception;
  ProcessHandle forwarded;
  if (!receive(launched.crashes, event, exception, &forwarded) ||
      (event.type != ExceptionType::kPageFault) || (event.access != ExceptionAccess::kWrite) ||
      event.address) {
    return failures + report("the crash handler was not given the null write");
  }

  ObjectInfo info{};
  base::objectInfo(forwarded, &info);
  auto rights = info.rights.as<ProcessRights>();
  if (!hasRights(rights, ProcessRights::kInspect) || hasRights(rights, ProcessRights::kControl)) {
    failures += report("the crash handler's process handle has the wrong rights");
  }
  base::handleClose(forwarded);

  failures += expect(base::exceptionResolve(exception, ExceptionResolution::kResume),
                     SystemCallError::kAccessDenied, "resuming from a crash handler");

  for (auto id : threadsOf(child)) {
    if (id == event.threadId) {
      continue;
    }

    ThreadHandle thread;
    if ((base::processThread(child, id, ThreadRights::kObserve, &thread) !=
         SystemCallError::kSuccess) ||
        !awaitSignals(thread, kSignalSuspended, std::chrono::seconds(5))) {
      failures += report("the faulting process's other thread was not suspended");
    }
    base::handleClose(thread);
  }

  failures += expect(base::exceptionResolve(exception, ExceptionResolution::kTerminate),
                     SystemCallError::kSuccess, "ending the process from its crash handler");
  return failures;
}

// The crash handler of reraisedFaultChild: its raise names the fault its handler was running for.
int watchReraisedFault(LaunchedChild &launched) {
  base::handleClose(launched.suspension);
  launched.suspension = {};

  ExceptionReport event{};
  ExceptionHandle exception;
  ProcessHandle forwarded;
  if (!receive(launched.crashes, event, exception, &forwarded)) {
    return report("the crash handler was not given the raise");
  }
  base::handleClose(forwarded);

  auto failures = 0;
  if ((event.type != ExceptionType::kSoftware) || (event.code != SIGSEGV) || !event.data[0] ||
      (event.data[1] != 16)) {
    failures += report("a raise from a fault's handler did not carry the fault");
  }
  failures += expect(base::exceptionResolve(exception, ExceptionResolution::kTerminate),
                     SystemCallError::kSuccess, "ending the process from its crash handler");
  return failures;
}

// A launcher that did not ask to debug its child can wait for it and end it, but not look inside.
int watchRights(LaunchedChild &launched) {
  ObjectInfo info{};
  base::objectInfo(launched.process, &info);
  auto rights = info.rights.as<ProcessRights>();
  if (!hasRights(rights, ProcessRights::kObserve | ProcessRights::kTerminate) ||
      hasRights(rights, ProcessRights::kInspect) || hasRights(rights, ProcessRights::kControl)) {
    return report("a launcher's process handle has the wrong rights");
  }
  return 0;
}
} // namespace

// Runs the child `mode` names; see testExceptions for what each should exit with.
int exceptionChild(const char *mode) {
  if (!strcmp(mode, "breakpoint")) {
    return breakpointChild();
  }
  if (!strcmp(mode, "undefined-behavior")) {
    return undefinedBehaviorChild();
  }
#if defined(__x86_64__)
  if (!strcmp(mode, "trap-flag")) {
    return trapFlagChild();
  }
#endif
  if (!strcmp(mode, "resume")) {
    return resumeChild();
  }
  if (!strcmp(mode, "skip")) {
    return skipChild();
  }
  if (!strcmp(mode, "pass")) {
    return passChild();
  }
  if (!strcmp(mode, "terminate")) {
    return terminateChild();
  }
  if (!strcmp(mode, "raise")) {
    return raiseChild();
  }
  if (!strcmp(mode, "serving-fault")) {
    return servingFault();
  }
  if (!strcmp(mode, "spin")) {
    return spinChild();
  }
  if (!strcmp(mode, "debugged")) {
    return debuggedChild();
  }
  if (!strcmp(mode, "supervised")) {
    return supervisedChild();
  }
  if (!strcmp(mode, "sigsegv")) {
    return sigsegvChild();
  }
  if (!strcmp(mode, "sigill")) {
    return sigillChild();
  }
  if (!strcmp(mode, "sigtrap")) {
    return sigtrapChild();
  }
  if (!strcmp(mode, "alternate-stack")) {
    return alternateStackChild();
  }
  if (!strcmp(mode, "unhandled-signal")) {
    return unhandledSignalChild();
  }
  if (!strcmp(mode, "abort")) {
    return abortChild();
  }
  if (!strcmp(mode, "reraised-fault")) {
    return reraisedFaultChild();
  }

  base::logError("No exception child is called %s.", mode);
  return 1;
}

int testExceptions() {
  int failures = 0;

  // In-process handling: resumed after fixing the cause, after changing registers, passed on,
  // ended, raised by software, and a fault in the serving thread.
  failures += runTestSuiteChild("--exception=resume", 0, {}, {});
  failures += runTestSuiteChild("--exception=skip", 0, {}, {});
  // A fault nothing resumes ends the process as SIGSEGV would.
  const auto segmentation = signalledExitCode(SIGSEGV);
  failures += runTestSuiteChild("--exception=pass", segmentation, {}, watchRights);
  failures += runTestSuiteChild("--exception=terminate", segmentation, {}, {});
  failures += runTestSuiteChild("--exception=raise", 99, {}, {});
  failures += runTestSuiteChild("--exception=serving-fault", segmentation, {}, {});

  // From another process: suspension and inspection, a debugger attached before the child starts,
  // and a crash handler the Loader forwards to.
  failures += runTestSuiteChild("--exception=spin", 0, {.debug = true}, watchSuspended);
  failures += runTestSuiteChild("--exception=debugged", 0, {.debug = true}, watchDebugged);
  failures += runTestSuiteChild("--exception=supervised", segmentation,
                                {.debug = true, .crashHandler = true}, watchCrashHandler);

  // sigaction, built on the process stage by the C library.
  failures += runTestSuiteChild("--exception=sigsegv", 0, {}, {});
  failures += runTestSuiteChild("--exception=sigill", 0, {}, {});
  failures += runTestSuiteChild("--exception=sigtrap", signalledExitCode(SIGTRAP), {}, {});
  failures += runTestSuiteChild("--exception=alternate-stack", 0, {}, {});
  failures += runTestSuiteChild("--exception=unhandled-signal", segmentation, {}, {});
  failures += runTestSuiteChild("--exception=abort", signalledExitCode(SIGABRT), {}, {});
  failures += runTestSuiteChild("--exception=reraised-fault", segmentation, {.crashHandler = true},
                                watchReraisedFault);
  return failures;
}
} // namespace desktop
