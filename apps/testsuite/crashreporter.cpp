/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Crash reporter tests
 *   Desktop Test Suite
 **********************************************************/
#include "children.h"
#include <atomic>
#include <base/log.h>
#include <base/registry.h>
#include <base/system/object.h>
#include <base/system/process.h>
#include <crashreporter.rpc.h>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <string>
#include <thread>
#include <unistd.h>

// The crash reporter, given a child that faults two calls deep with a second thread waiting: what
// it lists of the crash names both threads' frames and the objects loaded. See
// services/crashreporter.md.
//
// The functions the child faults in are named Child, so tools/faults.py passes over the report
// the kernel leaves; see library/loader.md.
namespace desktop {
int crashChild();
int testCrashReporter();
int guardedUseAfterFreeChild();
int testGuardedHeap();

namespace {

int report(const char *what) {
  base::logError("Crash reporter: %s.", what);
  return 1;
}

// Where the child writes, read at run time so the compiler cannot see the write is to null.
volatile uintptr_t faultAddress = 0;

[[gnu::noinline]] void faultingChild() {
  *reinterpret_cast<volatile int *>(faultAddress) = 1;
  asm volatile("" ::: "memory");
}

// The barrier keeps the call from being a tail call, which would leave no frame of this function.
[[gnu::noinline]] void callingChild() {
  faultingChild();
  asm volatile("" ::: "memory");
}

[[gnu::noinline]] void waitingChild(std::atomic<bool> *waiting) {
  waiting->store(true);
  for (;;) {
    sleep(3600);
  }
}

// Whether any frame of `thread` names a function containing `name`.
bool names(::CrashReporter::Thread::Reader thread, const char *name) {
  for (auto frame : thread.getFrames()) {
    if (strstr(frame.getFunction().cStr(), name)) {
      return true;
    }
  }
  return false;
}

// A file's contents, or nothing if it cannot be read.
std::string contents(const char *path) {
  std::string text;
  auto descriptor = open(path, O_RDONLY | O_CLOEXEC);
  if (descriptor >= 0) {
    char buffer[4096];
    ssize_t got;
    while ((got = read(descriptor, buffer, sizeof(buffer))) > 0) {
      text.append(buffer, static_cast<size_t>(got));
    }
    close(descriptor);
  }
  return text;
}

// The crash of process `processId` the service lists, checked.
int checkCrash(::CrashReporter::Crash::Reader crash) {
  int failures = 0;
  auto summary = crash.getSummary();
  if (!strstr(summary.getDescription().cStr(), "writing 0x0")) {
    failures += report("the crash's summary does not say it wrote to null");
  }

  auto raiser = false;
  auto waiter = false;
  for (auto thread : crash.getThreads()) {
    if (!thread.getStopped()) {
      failures += report("a thread of the crashed child was not stopped");
      continue;
    }
    if (thread.getId() == summary.getThreadId()) {
      raiser = true;
      auto frames = thread.getFrames();
      if (!frames.size() || !strstr(frames[0].getFunction().cStr(), "faultingChild") ||
          strcmp(frames[0].getModule().cStr(), "TestSuite")) {
        failures += report("the faulting thread's first frame is not faultingChild in TestSuite");
      }
      if (!names(thread, "callingChild") || !names(thread, "crashChild")) {
        failures += report("the faulting thread's frames do not reach its callers");
      }
    } else if (names(thread, "waitingChild")) {
      waiter = true;
    }
  }
  if (!raiser || !waiter) {
    failures += report("the crash does not list both the faulting and the waiting thread");
  }

  auto program = false;
  auto library = false;
  for (auto module : crash.getModules()) {
    std::string name = module.getName().cStr();
    std::string path = module.getPath().cStr();
    auto identified = module.getBuildId().size() == 20;
    if ((name == "TestSuite") && (path == "/Desktop/Apps/TestSuite") && identified) {
      program = true;
    }
    if ((name == "libbase.so") && (path == "/Desktop/Libraries/libbase.so") && identified) {
      library = true;
    }
  }
  if (!program || !library) {
    failures += report("the crash does not list the program and libbase with their build IDs");
  }

  // The text report has every frame.
  auto text = contents(summary.getText().cStr());
  if ((text.find("faultingChild") == std::string::npos) ||
      (text.find("waitingChild") == std::string::npos)) {
    failures += report("the text report does not name both threads' functions");
  }

  // What is in a minidump is checked on the build machine (`crash reporter` in meson test), and
  // that lldb reads one by hand (services/crashreporter.md#reading-a-minidump).
  auto dump = contents(summary.getDump().cStr());
  if ((dump.size() < 32) || dump.compare(0, 4, "MDMP")) {
    failures += report("no minidump was written");
  }
  return failures;
}
} // namespace

// Faults two calls deep with a second thread waiting in a function of its own.
int crashChild() {
  std::atomic<bool> waiting = false;
  std::thread(waitingChild, &waiting).detach();
  while (!waiting.load()) {
    std::this_thread::yield();
  }
  callingChild();
  return 0;
}

// Allocates, frees and writes the freed memory, which faults because the allocation is guarded.
int guardedUseAfterFreeChild() {
  auto *volatile memory = static_cast<char *>(malloc(64));
  if (!memory) {
    return 1;
  }
  free(memory);

  // Reloaded through the volatile, so the compiler cannot see this use follows the free.
  char *writing = memory;
  *writing = 1;
  return 2;
}

// A child of the suite run with every allocation sampled, so its next allocation is guarded. The
// pool is sized to hold what starting a program allocates and keeps; a smaller one could be full by
// the time the child allocates, and the memory would come from the regular heap. Fails if it
// doesn't crash with the fault it should: the crash reporter is told it was a use after free, and
// where the memory was allocated and freed. See library/guarded-allocation.md.
int testGuardedHeap() {
  uint64_t processId = 0;
  ChildOptions options;
  options.environment = "GWP_ASAN_OPTIONS=SampleRate=1:MaxSimultaneousAllocations=8192";
  auto failures = runTestSuiteChild("--guarded-use-after-free", signalledExitCode(SIGSEGV), options,
                                    [&processId](LaunchedChild &launched) {
                                      ObjectInfo info{};
                                      base::objectInfo(launched.process, &info);
                                      processId = info.id;
                                      return 0;
                                    });

  auto opened = base::openService("crashreporter");
  if (!opened.ok()) {
    return failures + report("the crash reporter could not be opened");
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::CrashReporter::kInterfaceId);
  rpc::CrashReporter::Client crashes(transport);

  auto recent = crashes.recentRequest().send().wait();
  if (!recent.ok()) {
    return failures + report("the crash reporter did not list its crashes");
  }
  for (auto summary : recent.results().getCrashes()) {
    if (summary.getProcessId() != processId) {
      continue;
    }

    if (!strstr(summary.getDescription().cStr(), "use after free")) {
      failures += report("the crash's summary does not say it was a use after free");
    }

    auto text = contents(summary.getText().cStr());
    auto freed = text.find("freed by thread");
    if ((text.find("allocated by thread") == std::string::npos) || (freed == std::string::npos) ||
        (text.find("guardedUseAfterFreeChild", freed) == std::string::npos)) {
      failures += report("the text report does not say where the memory was allocated and freed");
    }
    return failures;
  }
  return failures + report("the crash reporter does not list the child's crash");
}

int testCrashReporter() {
  uint64_t processId = 0;
  auto failures = runTestSuiteChild("--crash", signalledExitCode(SIGSEGV), {},
                                    [&processId](LaunchedChild &launched) {
                                      ObjectInfo info{};
                                      base::objectInfo(launched.process, &info);
                                      processId = info.id;
                                      return 0;
                                    });

  auto opened = base::openService("crashreporter");
  if (!opened.ok()) {
    return failures + report("the crash reporter could not be opened");
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::CrashReporter::kInterfaceId);
  rpc::CrashReporter::Client crashes(transport);

  // Only the Loader gives crashes.
  if (crashes.crashedRequest().send().wait().status() != SystemCallError::kAccessDenied) {
    failures += report("a program other than the Loader was let give a crash");
  }
  // Only the compositor says whether the GPU failed.
  if (crashes.gpuFailedRequest().send().wait().status() != SystemCallError::kAccessDenied) {
    failures += report("a program other than the compositor was let say that the GPU failed");
  }

  auto recent = crashes.recentRequest().send().wait();
  if (!recent.ok()) {
    return failures + report("the crash reporter did not list its crashes");
  }
  for (auto summary : recent.results().getCrashes()) {
    if (summary.getProcessId() != processId) {
      continue;
    }
    auto request = crashes.crashRequest();
    request.setIdentifier(summary.getIdentifier());
    auto crash = request.send().wait();
    if (!crash.ok()) {
      return failures + report("the crash reporter did not give the child's crash");
    }
    return failures + checkCrash(crash.results().getCrash());
  }
  return failures + report("the crash reporter does not list the child's crash");
}
} // namespace desktop
