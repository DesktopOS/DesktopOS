/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Attention objects
 *   Desktop Test Suite
 **********************************************************/
#include "children.h"
#include <base/clock.h>
#include <base/log.h>
#include <base/system/attention.h>
#include <base/system/handle.h>
#include <base/system/object.h>
#include <base/system/port.h>
#include <chrono>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <thread>
#include <unistd.h>

// A process's attention object: what each action does with a posted event, taking events, watching
// the object, and posting from another process. Every scenario runs in a child, since the default
// actions end the process and the suite's own C library keeps actions of its own. See
// kernel/attention.md.
namespace desktop {
int testAttention();
int attentionChild(const char *scenario);

namespace {

int report(const char *what) {
  base::logError("Attention: %s.", what);
  return 1;
}

int expect(SystemCallError error, SystemCallError wanted, const char *what) {
  if (error == wanted) {
    return 0;
  }

  base::logError("Attention: %s returned %d, not %d.", what, static_cast<int>(error),
                 static_cast<int>(wanted));
  return 1;
}

int expectBits(uint32_t found, uint32_t wanted, const char *what) {
  if (found == wanted) {
    return 0;
  }

  base::logError("Attention: %s gave %#x, not %#x.", what, found, wanted);
  return 1;
}

uint64_t deadlineIn(std::chrono::milliseconds delay) {
  return base::systemDeadline(base::deadlineAfter(delay));
}

// Where a child says it has chosen its actions, so its parent posts only after: the file's name
// holds the child's process ID, which the parent reads from its handle.
void readyPath(uint64_t id, char *path, size_t size) {
  snprintf(path, size, "/tmp/attention-ready-%llu", static_cast<unsigned long long>(id));
}

bool markReady() {
  char path[64];
  readyPath(static_cast<uint64_t>(getpid()), path, sizeof(path));
  auto *file = fopen(path, "w");
  if (!file) {
    return false;
  }
  fclose(file);
  return true;
}

bool awaitReady(ProcessHandle child) {
  ObjectInfo info{};
  if (base::objectInfo(child, &info) != SystemCallError::kSuccess) {
    return false;
  }

  char path[64];
  readyPath(info.id, path, sizeof(path));
  auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (std::chrono::steady_clock::now() < until) {
    if (!access(path, F_OK)) {
      unlink(path);
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

// Waits up to `timeout` for one of `signals` on the calling process's attention object, and
// returns what the packet reported, or zero.
uint32_t awaitAttention(uint32_t signals, std::chrono::milliseconds timeout) {
  AttentionHandle attention;
  if (base::attentionOpen(&attention) != SystemCallError::kSuccess) {
    return 0;
  }

  PortHandle port;
  uint32_t trigger = 0;
  if (base::portCreate(&port) == SystemCallError::kSuccess) {
    if (base::objectWaitAsync(attention, port, 1, signals, kWaitOnce) ==
        SystemCallError::kSuccess) {
      PortPacket packet{};
      size_t count = 1;
      if ((base::portWait(port, &packet, &count, deadlineIn(timeout)) ==
           SystemCallError::kSuccess) &&
          (packet.status == static_cast<int32_t>(SystemCallError::kSuccess))) {
        trigger = packet.signal.trigger;
      }
    }
    base::handleClose(port);
  }
  base::handleClose(attention);
  return trigger;
}

// Takes, watches and refuses, all in one process with every event caught.
int caughtChild() {
  int failures = 0;

  failures +=
      expect(base::attentionPost(kCurrentProcess, 0), SystemCallError::kInvalid, "posting nothing");
  failures += expect(base::attentionPost(kCurrentProcess, kSignalReady), SystemCallError::kInvalid,
                     "posting a bit that is not an event");
  uint32_t taken = 0;
  failures += expect(base::attentionTake(0, &taken), SystemCallError::kInvalid, "taking no events");
  failures += expect(base::attentionSetAction(kSignalInterrupt, static_cast<AttentionAction>(7)),
                     SystemCallError::kInvalid, "an action that does not exist");

  failures += expect(base::attentionSetAction(kSignalAttention, AttentionAction::kCatch),
                     SystemCallError::kSuccess, "catching every event");

  AttentionHandle attention;
  if (base::attentionOpen(&attention) != SystemCallError::kSuccess) {
    return failures + report("attentionOpen failed");
  }

  ObjectInfo info{};
  if ((base::objectInfo(attention, &info) != SystemCallError::kSuccess) ||
      (info.type != ObjectType::kAttention)) {
    failures += report("the handle does not name an attention object");
  }

  // Bound before the post, so the packet is the post's rather than a level report of it.
  PortHandle port;
  if (base::portCreate(&port) != SystemCallError::kSuccess) {
    return failures + report("portCreate failed");
  }
  failures += expect(base::objectWaitAsync(attention, port, 1, kSignalAttention, kWaitEdge),
                     SystemCallError::kSuccess, "watching the attention object");

  failures += expect(base::attentionPost(kCurrentProcess, kSignalInterrupt | kSignalWindowChange),
                     SystemCallError::kSuccess, "posting an interrupt and a window change");

  // Posting again before anything is taken adds nothing.
  failures += expect(base::attentionPost(kCurrentProcess, kSignalInterrupt),
                     SystemCallError::kSuccess, "posting the interrupt again");

  PortPacket packet{};
  size_t count = 1;
  if (base::portWait(port, &packet, &count, deadlineIn(std::chrono::seconds(5))) !=
      SystemCallError::kSuccess) {
    failures += report("no packet reported the posted events");
  } else {
    failures += expectBits(packet.signal.trigger, kSignalInterrupt | kSignalWindowChange,
                           "the packet's trigger");
  }

  uint32_t signals = 0;
  (void)base::objectSignals(attention, &signals);
  failures += expectBits(signals, kSignalInterrupt | kSignalWindowChange, "objectSignals");

  failures += expect(base::attentionTake(kSignalInterrupt | kSignalTerminate, &taken),
                     SystemCallError::kSuccess, "taking the interrupt");
  failures += expectBits(taken, kSignalInterrupt, "the first take");
  (void)base::attentionTake(kSignalAttention, &taken);
  failures += expectBits(taken, kSignalWindowChange, "the second take");
  (void)base::attentionTake(kSignalAttention, &taken);
  failures += expectBits(taken, 0, "a take with nothing waiting");

  // Ignoring a waiting event drops it.
  (void)base::attentionPost(kCurrentProcess, kSignalTerminate);
  failures += expect(base::attentionSetAction(kSignalTerminate, AttentionAction::kIgnore),
                     SystemCallError::kSuccess, "ignoring a waiting request to terminate");
  (void)base::attentionTake(kSignalAttention, &taken);
  failures += expectBits(taken, 0, "a take after ignoring");

  base::handleClose(port);
  base::handleClose(attention);
  return failures;
}

int ignoredChild() {
  if (base::attentionSetAction(kSignalInterrupt | kSignalTerminate | kSignalHangUp,
                               AttentionAction::kIgnore) != SystemCallError::kSuccess) {
    return report("ignoring failed");
  }

  // Each would end the process by default.
  (void)base::attentionPost(kCurrentProcess, kSignalInterrupt | kSignalTerminate | kSignalHangUp);

  uint32_t taken = 0;
  (void)base::attentionTake(kSignalAttention, &taken);
  return expectBits(taken, 0, "a take after ignored posts");
}

// Waits for the parent's request to terminate, and reports it in the exit code.
int waitingChild() {
  if (base::attentionSetAction(kSignalTerminate, AttentionAction::kCatch) !=
      SystemCallError::kSuccess) {
    return report("catching failed");
  }
  if (!markReady()) {
    return report("marking the child ready failed");
  }

  if (!(awaitAttention(kSignalTerminate, std::chrono::seconds(30)) & kSignalTerminate)) {
    return report("no request to terminate arrived");
  }

  uint32_t taken = 0;
  (void)base::attentionTake(kSignalTerminate, &taken);
  return (taken == kSignalTerminate) ? 7 : report("the request could not be taken");
}

// Posted to from the parent: refused through a handle without kAttention, then a request to
// terminate the child catches.
int watchWaiting(LaunchedChild &launched) {
  if (!awaitReady(launched.process)) {
    return report("the child never became ready");
  }

  int failures = 0;
  ProcessHandle observer;
  if (base::handleDuplicate(launched.process,
                            HandleRights(ProcessRights::kObserve | ProcessRights::kTerminate),
                            &observer) == SystemCallError::kSuccess) {
    failures += expect(base::attentionPost(observer, kSignalTerminate),
                       SystemCallError::kAccessDenied, "posting without kAttention");
    base::handleClose(observer);
  } else {
    failures += report("duplicating the child's handle failed");
  }

  failures += expect(base::attentionPost(launched.process, kSignalTerminate),
                     SystemCallError::kSuccess, "posting a request to terminate");
  return failures;
}

// Waits for the parent's interrupt, which the default action turns into the end of the process.
int defaultChild() {
  if (!markReady()) {
    return report("marking the child ready failed");
  }
  std::this_thread::sleep_for(std::chrono::seconds(30));
  return report("the interrupt did not end the child");
}

int watchDefault(LaunchedChild &launched) {
  if (!awaitReady(launched.process)) {
    return report("the child never became ready");
  }
  return expect(base::attentionPost(launched.process, kSignalInterrupt), SystemCallError::kSuccess,
                "posting an interrupt");
}
} // namespace

int attentionChild(const char *scenario) {
  if (!strcmp(scenario, "interrupt")) {
    (void)base::attentionPost(kCurrentProcess, kSignalInterrupt);
    return report("an interrupt did not end the process");
  }
  if (!strcmp(scenario, "terminate")) {
    (void)base::attentionPost(kCurrentProcess, kSignalTerminate);
    return report("a request to terminate did not end the process");
  }
  if (!strcmp(scenario, "hang-up")) {
    (void)base::attentionPost(kCurrentProcess, kSignalHangUp);
    return report("a hang-up did not end the process");
  }
  if (!strcmp(scenario, "window")) {
    // Dropped by default, so nothing waits to be taken either.
    (void)base::attentionPost(kCurrentProcess, kSignalWindowChange);
    uint32_t taken = 0;
    (void)base::attentionTake(kSignalAttention, &taken);
    return expectBits(taken, 0, "a take after a default window change");
  }
  if (!strcmp(scenario, "reset")) {
    // A caught interrupt not yet taken takes the default once the default is restored.
    (void)base::attentionSetAction(kSignalInterrupt, AttentionAction::kCatch);
    (void)base::attentionPost(kCurrentProcess, kSignalInterrupt);
    (void)base::attentionSetAction(kSignalInterrupt, AttentionAction::kDefault);
    return report("restoring the default left a waiting interrupt");
  }
  if (!strcmp(scenario, "caught")) {
    return caughtChild();
  }
  if (!strcmp(scenario, "ignored")) {
    return ignoredChild();
  }
  if (!strcmp(scenario, "waiting")) {
    return waitingChild();
  }
  if (!strcmp(scenario, "default")) {
    return defaultChild();
  }

  return report("unknown scenario");
}

int testAttention() {
  int failures = 0;
  failures += runTestSuiteChild("--attention=interrupt", kInterruptExitCode, {}, {});
  failures += runTestSuiteChild("--attention=terminate", kTerminateExitCode, {}, {});
  failures += runTestSuiteChild("--attention=hang-up", kHangUpExitCode, {}, {});
  failures += runTestSuiteChild("--attention=window", 0, {}, {});
  failures += runTestSuiteChild("--attention=reset", kInterruptExitCode, {}, {});
  failures += runTestSuiteChild("--attention=caught", 0, {}, {});
  failures += runTestSuiteChild("--attention=ignored", 0, {}, {});
  failures += runTestSuiteChild("--attention=waiting", 7, {}, watchWaiting);
  failures += runTestSuiteChild("--attention=default", kInterruptExitCode, {}, watchDefault);
  return failures;
}
} // namespace desktop
