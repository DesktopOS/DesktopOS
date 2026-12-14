/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Lockup watchdog
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <base/system/system.h>
#include <cstdio>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/layout.h>
#include <kernel/lockup.h>
#include <kernel/power.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/sampling.h>
#include <kernel/timer.h>
#include <vector>

// See kernel/include/kernel/lockup.h and kernel/watchdog.md.
namespace desktop::kernel {
namespace {

// How often a processor running a thread checks itself and the others. Only a busy processor does:
// an idle one has no deadline for it, so the check costs a sleeping processor nothing.
constexpr uint64_t kCheckPeriod = 2'000'000;

// Checks in a row at dispatch level or above, with no switch, that make a soft lockup: at least
// nine periods, eighteen seconds, which nothing the kernel does at that level comes near. Counted
// rather than timed, so a machine that was paused, such as under a debugger, is not taken for one
// stuck.
constexpr unsigned kStuckChecks = 10;

// How long a processor running a thread may go without a check before another busy processor takes
// it for one that no longer takes interrupts: ten periods. Generous, since an emulator's processor
// can go unscheduled on a busy host for a while.
constexpr uint64_t kSilentLimit = 10 * kCheckPeriod;

// How often the watchdog thread looks at every processor and pets the hardware watchdog. A window
// rather than a time, so its wake can share an interrupt with another timer's.
constexpr uint64_t kWatchPeriod = 10'000'000;
constexpr uint64_t kWatchSlack = 5'000'000;

// Watches in a row that find a processor running a thread with neither a check nor a switch since
// the last: two, twenty seconds or more, since one alone can be a processor whose check was due but
// not yet taken when the machine resumed from a pause.
constexpr unsigned kStaleWatches = 2;

// How long the hardware watchdog waits for the next pet before resetting the machine, unless
// watchdog= says otherwise. Long enough that the checks above find a lockup first and say what it
// was, and a panic's report, on a screen that shows it (watchdog.md), stays there a while before
// the reset.
//
// Never less than the longest the thread can go between pets plus the longest a soft lockup takes
// to find, with margin: a soft lockup on the processor holding the timer queue's next look stops
// every timer, and with them the thread, so the last pet can come up to a watch period before the
// lockup began.
constexpr uint64_t kHardwareTimeout = 60;
constexpr uint64_t kShortestHardwareTimeout = 45;
static_assert(kShortestHardwareTimeout * 1'000'000 >
              kWatchPeriod + kWatchSlack + kStuckChecks * kCheckPeriod);

// How long a processor looks stuck or silent before a warning, well short of its panic: three
// checks in a row stuck, at least four seconds, or four periods silent. A warning goes through the
// debug port while the rest of the machine may still run, so a log kept on disk can hold it, and
// what the processor was running, where the panic's report is never seen (watchdog.md).
constexpr unsigned kWarnChecks = 3;
constexpr uint64_t kSilentWarning = 4 * kCheckPeriod;
static_assert((kWarnChecks < kStuckChecks) && (kSilentWarning < kSilentLimit));

// Processors a mask can name, for the warnings a check hands to SilenceDpc.
constexpr unsigned kMaskedProcessors = 64;

// Writes what snprintf made of `line`, which may have been cut to fit `size`.
void writeLine(const char *line, int length, size_t size) {
  if (length > 0) {
    debugWrite(line, std::min(static_cast<size_t>(length), size - 1));
  }
}

// What this processor runs, for a report it makes on itself at any level: its own thread cannot be
// destroyed under it, so the names are read without the locks a raised level rules out.
void describeSelf(char *into, size_t size) {
  const auto &block = *currentPcb();
  auto *thread = block.currentThread;
  if (!thread || (thread == block.idleThread.get())) {
    snprintf(into, size, "its idle thread");
    return;
  }

  char name[kThreadNameSize];
  thread->copyNameUnlocked(name);
  auto *process = thread->process();
  snprintf(into, size, "thread %llu (%s) of process %llu (%s)",
           static_cast<unsigned long long>(thread->getId()), name[0] ? name : "unnamed",
           static_cast<unsigned long long>(process->getId()), process->getImageName().c_str());
}

// What another processor runs: the process it publishes the ID of, named from the live list, since
// its thread and process could be destroyed while this read them. At dispatch level or below.
uint64_t describeOther(unsigned number, char *into, size_t size) {
  auto id = pcb(static_cast<int>(number))->runningProcessId.load(std::memory_order_relaxed);
  if (id == kIdleProcessor) {
    snprintf(into, size, "its idle thread");
    return id;
  }

  ProcessListEntry entry{};
  if (Process::list(id, &entry, 1) && (entry.id == id)) {
    snprintf(into, size, "process %llu (%.*s)", static_cast<unsigned long long>(id),
             static_cast<int>(entry.nameLength), entry.name);
  } else {
    snprintf(into, size, "process %llu", static_cast<unsigned long long>(id));
  }
  return id;
}

// What a warning found `number` running, if it still runs that process; else its process ID. Takes
// no lock, for a panic.
void describeRemembered(unsigned number, char *into, size_t size) {
  const auto &block = *pcb(static_cast<int>(number));
  auto id = block.runningProcessId.load(std::memory_order_relaxed);
  if (block.lockup.describedProcess.load(std::memory_order_acquire) == id) {
    snprintf(into, size, "%.*s", static_cast<int>(sizeof(block.lockup.described) - 1),
             block.lockup.described);
  } else if (id == kIdleProcessor) {
    snprintf(into, size, "its idle thread");
  } else {
    snprintf(into, size, "process %llu", static_cast<unsigned long long>(id));
  }
}

// Claims the warning about a silence since `checked`: true only for the first to notice it.
bool claimSilence(ProcessorLockup &lockup, uint64_t checked) {
  auto warned = lockup.silenceWarned.load(std::memory_order_relaxed);
  return (warned != checked) &&
         lockup.silenceWarned.compare_exchange_strong(warned, checked, std::memory_order_relaxed);
}

// Warns that `number` has taken no timer interrupt since the check its silence was claimed at,
// unless it has checked since, and keeps what it runs for the panic. At dispatch level or below.
void warnSilent(unsigned number) {
  auto &lockup = pcb(static_cast<int>(number))->lockup;
  auto checked = lockup.checkedAt.load(std::memory_order_relaxed);
  if (checked != lockup.silenceWarned.load(std::memory_order_relaxed)) {
    return;
  }

  lockup.describedProcess.store(ProcessorLockup::kNotDescribed, std::memory_order_relaxed);
  auto id = describeOther(number, lockup.described, sizeof(lockup.described));
  lockup.describedProcess.store(id, std::memory_order_release);

  auto now = getMonotonicTicks();
  char line[256];
  auto length = snprintf(
      line, sizeof(line),
      "Lockup watchdog: processor %u has taken no timer interrupt for %llu seconds, running "
      "%s; a hard lockup panics at %llu.\n",
      number, static_cast<unsigned long long>((now > checked ? now - checked : 0) / 1'000'000),
      lockup.described, static_cast<unsigned long long>(kSilentLimit / 1'000'000));
  writeLine(line, length, sizeof(line));
}

// Processors whose silence a check claimed at timer level, which cannot look up what they run, for
// SilenceDpc to warn about once the checking processor drops below dispatch level.
std::atomic_uint64_t SilentProcessors{0};

void warnSilentProcessors(void *) {
  auto pending = SilentProcessors.exchange(0, std::memory_order_acq_rel);
  for (unsigned number = 0; pending; ++number, pending >>= 1) {
    if (pending & 1) {
      warnSilent(number);
    }
  }
}

Dpc SilenceDpc(warnSilentProcessors);

// Warns, from this processor's own check, that it has run kWarnChecks checks stuck: where, and in
// what. At timer level, which the debug port takes writes from.
void warnStuck(unsigned number, Irql interrupted, const TrapFrame *frame) {
  char running[160];
  describeSelf(running, sizeof(running));
  char line[320];
  auto length = snprintf(
      line, sizeof(line),
      "Lockup watchdog: processor %u has run at protection level %llu for %llu seconds "
      "without switching, at %p in %s; a soft lockup panics at %llu.\n",
      number, static_cast<unsigned long long>(interrupted),
      static_cast<unsigned long long>((kWarnChecks - 1) * kCheckPeriod / 1'000'000),
      reinterpret_cast<void *>(frame ? kernelLinkAddress(locateFrame(*frame).pc) : 0), running,
      static_cast<unsigned long long>((kStuckChecks - 1) * kCheckPeriod / 1'000'000));
  writeLine(line, length, sizeof(line));
}

[[noreturn]] void reportHardLockup(unsigned self, unsigned number, uint64_t silent) {
  char running[sizeof(ProcessorLockup::described)];
  describeRemembered(number, running, sizeof(running));
  char message[256];
  snprintf(message, sizeof(message),
           "Processor %u has taken no timer interrupt for %llu seconds, running %s (hard lockup)",
           number, static_cast<unsigned long long>(silent / 1'000'000), running);
  requestPanicSnapshots(~(uint64_t{1} << self));
  panic(message, nullptr, PanicKind::kHardLockup, static_cast<int>(number));
}

// Starts checking this processor, recording a check first so the others do not take one that just
// woke for one that has been silent since it last ran. At timer level, so the check cannot run
// between reading the deadline and replacing it.
void watch(ProcessorLockup &lockup, uint64_t now) {
  lockup.stuck = 0;
  lockup.checkedAt.store(now, std::memory_order_relaxed);
  lockup.watched.store(true, std::memory_order_release);
  if (!lockup.due) {
    lockup.due = now + kCheckPeriod;
    requestPreemption(lockup.due);
  }
}

// Stops checking it, and takes back the interrupt the check would have woken it for.
void unwatch(ProcessorLockup &lockup) {
  lockup.stuck = 0;
  lockup.watched.store(false, std::memory_order_relaxed);
  if (lockup.due) {
    withdrawPreemption(lockup.due);
    lockup.due = 0;
  }
}

// A check's look at the other processors: one running a thread whose last check is more than
// kSilentLimit old has stopped taking interrupts. Its own checks do not depend on the timer queue,
// which a lockup on the processor holding its next look stops. One silent past kSilentWarning is
// warned about from SilenceDpc on this processor, since naming what it runs takes a lock this
// level cannot.
void checkOthers(unsigned self, uint64_t now) {
  for (unsigned number = 0; number < NumProcessors; ++number) {
    if (number == self) {
      continue;
    }

    auto &block = *pcb(static_cast<int>(number));
    if (!block.lockup.watched.load(std::memory_order_acquire)) {
      continue;
    }

    auto checked = block.lockup.checkedAt.load(std::memory_order_relaxed);
    if (now <= checked) {
      continue;
    }
    if (now - checked > kSilentLimit) {
      reportHardLockup(self, number, now - checked);
    }
    if ((now - checked > kSilentWarning) && (number < kMaskedProcessors) &&
        claimSilence(block.lockup, checked)) {
      SilentProcessors.fetch_or(uint64_t{1} << number, std::memory_order_relaxed);
      SilenceDpc.queue();
    }
  }
}

// When user space must next call watchUserSpace, in monotonic microseconds, or zero if it is not
// watched; and the process that called.
std::atomic_uint64_t UserDeadline{0};
std::atomic_uint64_t UserWatcher{0};

// Reports every thread and panics if user space was watched and has not called in. A look comes
// every ten to fifteen seconds, so the panic comes that much after the deadline at most.
void checkUserSpace() {
  auto deadline = UserDeadline.load(std::memory_order_acquire);
  if (!deadline || (getMonotonicTicks() < deadline)) {
    return;
  }

  // A watcher that ended, as one a person stopped does, stopped watching.
  auto watcher = UserWatcher.load(std::memory_order_relaxed);
  ProcessListEntry entry{};
  if (!Process::list(watcher, &entry, 1) || (entry.id != watcher)) {
    UserDeadline.compare_exchange_strong(deadline, 0, std::memory_order_relaxed);
    return;
  }

  Process::reportThreads();
  char message[96];
  snprintf(message, sizeof(message), "User space stopped calling in: nothing did for %llu seconds.",
           static_cast<unsigned long long>(kUserWatchSeconds));

  // What the others were running, which names the threads the report shows as running. At dispatch
  // level, so the processor left out is the one that panics.
  InterruptProtection::Region region(Irql::kDispatch);
  requestPanicSnapshots(~(uint64_t{1} << currentPcb()->number));
  panic(message, nullptr, PanicKind::kOther);
}

// Looks at every processor, which finds one that stopped while every other was idle, and pets the
// hardware watchdog.
int watchThread(void *) {
  struct Seen {
    uint64_t checks = 0;
    uint64_t switched = 0;
    unsigned stale = 0;
  };

  std::vector<Seen> seen(NumProcessors);
  auto timer = Timer::create();

  for (;;) {
    timer->set(Timer::Type::kRelative, kWatchPeriod, kWatchSlack);
    timer->wait();

    {
      // Kept on one processor for the look, since the processor it is on is skipped: it is plainly
      // running, though it may not have checked itself since it last woke.
      InterruptProtection::Region region(Irql::kDispatch);
      auto self = currentPcb()->number;
      for (unsigned number = 0; number < seen.size(); ++number) {
        auto &block = *pcb(static_cast<int>(number));
        auto running = block.lockup.watched.load(std::memory_order_acquire);
        auto checks = block.lockup.checks.load(std::memory_order_relaxed);
        auto switched = block.quantumStart.load(std::memory_order_relaxed);
        auto &last = seen[number];

        if ((number == self) || !running || (checks != last.checks) ||
            (switched != last.switched)) {
          last.stale = 0;
        } else if (++last.stale >= kStaleWatches) {
          reportHardLockup(self, number, kStaleWatches * kWatchPeriod);
        } else if (claimSilence(block.lockup,
                                block.lockup.checkedAt.load(std::memory_order_relaxed))) {
          warnSilent(number);
        }

        last.checks = checks;
        last.switched = switched;
      }
    }

    checkUserSpace();
    machineWatchdogPet();
  }
}
} // namespace

void lockupSwitch(bool toIdle, uint64_t now) {
  InterruptProtection::Region protection(Irql::kTimer);
  auto &lockup = currentPcb()->lockup;
  if (toIdle) {
    unwatch(lockup);
  } else {
    watch(lockup, now);
  }
}

bool lockupWake() {
  InterruptProtection::Region protection(std::max(getIrql(), Irql::kTimer));
  auto &lockup = currentPcb()->lockup;
  if (lockup.watched.load(std::memory_order_relaxed)) {
    return false;
  }

  watch(lockup, getMonotonicTicks());
  return true;
}

void lockupRest(bool woke) {
  if (!woke) {
    return;
  }

  InterruptProtection::Region protection(std::max(getIrql(), Irql::kTimer));
  unwatch(currentPcb()->lockup);
}

uint64_t lockupTimer(Irql interrupted, TrapFrame *frame, uint64_t now) {
  auto &block = *currentPcb();
  auto &lockup = block.lockup;
  if (!lockup.due) {
    return kNoDeadline;
  }

  if (now < lockup.due) {
    return lockup.due;
  }

  // A check that came long after it was due means this processor itself was held up, or the whole
  // machine paused; its view of the others' clocks is no better than theirs, so it does not judge
  // them this time.
  auto onTime = now - lockup.due < kCheckPeriod;
  lockup.checks.fetch_add(1, std::memory_order_relaxed);
  lockup.checkedAt.store(now, std::memory_order_relaxed);

  // Below dispatch level the scheduler can run here, whatever is running; a switch since the last
  // check shows that it did.
  auto switched = block.quantumStart.load(std::memory_order_relaxed);
  if ((interrupted < Irql::kDispatch) || (switched != lockup.switched)) {
    lockup.stuck = 0;
  } else if (++lockup.stuck >= kStuckChecks) {
    char running[160];
    describeSelf(running, sizeof(running));
    char message[320];
    snprintf(message, sizeof(message),
             "Processor %u has run at protection level %llu for %llu seconds without switching, "
             "in %s (soft lockup)",
             block.number, static_cast<unsigned long long>(interrupted),
             static_cast<unsigned long long>((kStuckChecks - 1) * kCheckPeriod / 1'000'000),
             running);
    requestPanicSnapshots(~(uint64_t{1} << block.number));
    panic(message, frame, PanicKind::kSoftLockup);
  } else if (lockup.stuck == kWarnChecks) {
    warnStuck(block.number, interrupted, frame);
  }
  lockup.switched = switched;

  if (onTime) {
    checkOthers(block.number, now);
  }

  lockup.due = now + kCheckPeriod;
  return lockup.due;
}

void watchUserSpace(bool watch, uint64_t process) {
  UserWatcher.store(process, std::memory_order_relaxed);
  UserDeadline.store(watch ? getMonotonicTicks() + kUserWatchSeconds * 1'000'000 : 0,
                     std::memory_order_release);
}

void startLockupWatchdog() {
  auto seconds = commandLineNumber("watchdog", kHardwareTimeout);
  if (seconds) {
    seconds = std::max(seconds, kShortestHardwareTimeout);
    bool fired = false;
    if (const auto *name = machineWatchdogStart(static_cast<unsigned>(seconds), fired)) {
      printf("Watchdog: %s restarts the machine after %llu seconds without a sign of life.\n", name,
             static_cast<unsigned long long>(seconds));
      if (fired) {
        printf("Watchdog: it restarted the machine the last time.\n");
      }
    } else {
      printf("Watchdog: there is none to restart the machine, so if it hangs it stays hung.\n");
    }
  }

  auto thread = Thread::create(watchThread);

  // Above everything else, so only a processor that cannot schedule keeps it from running.
  thread->setPriority(Thread::Priority::kCritical);
  thread->start();
}
} // namespace desktop::kernel
