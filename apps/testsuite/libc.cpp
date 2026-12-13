/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <base/log.h>
#include <base/memory.h>
#include <base/system/object.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <execinfo.h>
#include <fcntl.h>
#include <getopt.h>
#include <locale.h>
#include <mutex>
#include <pthread.h>
#include <string>
#include <strings.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include <utility>
#include <vector>

// mimalloc's, which the C library exports, so measureHeapChurn can change how it purges. The
// options are mi_option_purge_decommits and mi_option_purge_delay, numbered as in mimalloc.h's
// mi_option_e; a forced collect runs the purges a delay scheduled.
extern "C" void mi_option_set(int option, long value);
extern "C" long mi_option_get(int option);
extern "C" void mi_collect(bool force);
constexpr int kPurgeDecommitsOption = 5;
constexpr int kPurgeDelayOption = 15;

// C library calls that language runtimes and browsers depend on and nothing else in the suite
// reaches: what each thread's stack bounds are, that ended threads' stacks and control blocks are
// released, that freed heap memory goes back to the system, resource limits, fdatasync, thread
// names, backtraces, calls whose results programs probe, option parsing, thread-specific values at
// thread exit, temporary names, and comparing strings ignoring case.
namespace desktop {
int useStackBounds();
int useStackRelease();
int useThreadRelease();
int useHeapRelease();
int measureHeapChurn();
int useResourceLimits();
int useThreadNames();
int useBacktrace();
int useProbedCalls();
int useOptionParsing();
int useKeyDestructors();
int useTemporaryNames();
int useCaseComparison();

namespace {

struct Checks {
  const char *topic;
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("%s: %s (errno %d).", topic, message, errno);
      ++failures;
    }
    return okay;
  }
};

constexpr size_t kPageSize = 0x1000;

struct StackBounds {
  uintptr_t low = 0;
  size_t size = 0;
  size_t guard = 0;
  int error = 0;
};

StackBounds stackOf(pthread_t thread) {
  StackBounds bounds;
  pthread_attr_t attributes;
  bounds.error = pthread_getattr_np(thread, &attributes);
  if (bounds.error) {
    return bounds;
  }

  void *low = nullptr;
  bounds.error = pthread_attr_getstack(&attributes, &low, &bounds.size);
  if (!bounds.error) {
    bounds.error = pthread_attr_getguardsize(&attributes, &bounds.guard);
  }
  pthread_attr_destroy(&attributes);
  bounds.low = reinterpret_cast<uintptr_t>(low);
  return bounds;
}

// Whether the caller's frame is inside `bounds` and near its top, which is where a thread that has
// only just started runs. A collector scans from the stack pointer to the top, so a top reported
// below the real one would miss the frames above it.
bool frameNearTop(const StackBounds &bounds, size_t within) {
  volatile char local = 0;
  auto at = reinterpret_cast<uintptr_t>(&local);
  auto top = bounds.low + bounds.size;
  return (at > bounds.low) && (at < top) && (top - at < within);
}

struct ThreadReport {
  pthread_t main;
  StackBounds own;
  StackBounds ofMain;
  bool nearTop = false;
};

void *reportStacks(void *argument) {
  auto *report = static_cast<ThreadReport *>(argument);
  report->own = stackOf(pthread_self());
  report->nearTop = !report->own.error && frameNearTop(report->own, 16 * kPageSize);
  report->ofMain = stackOf(report->main);
  return nullptr;
}
} // namespace

int useStackBounds() {
  Checks checks{"Stack bounds"};

  // The first thread's stack is the Loader's, at least 1 MB (library/loader.md).
  auto main = stackOf(pthread_self());
  checks.check(!main.error, "pthread_getattr_np failed on the main thread");
  if (!main.error) {
    checks.check(main.size >= 256 * kPageSize && !(main.size % kPageSize) &&
                     !(main.low % kPageSize),
                 "the main thread's stack is not whole pages of at least 1 MB");
    checks.check(frameNearTop(main, main.size), "the main thread runs outside its reported stack");
  }

  // A created thread's stack is reported above its guard and ending at its real top.
  ThreadReport report{pthread_self(), {}, {}, false};
  pthread_t thread;
  auto error = pthread_create(&thread, nullptr, reportStacks, &report);
  if (!checks.check(!error, "pthread_create failed")) {
    return checks.failures;
  }
  pthread_join(thread, nullptr);
  checks.check(!report.own.error, "pthread_getattr_np failed on a created thread");
  checks.check(report.own.guard == kPageSize, "a created thread's guard is not one page");
  checks.check(report.nearTop, "a created thread does not run near the top of its reported stack");

  // Asked from another thread, the main thread's stack is the same.
  checks.check(!report.ofMain.error && report.ofMain.low == main.low &&
                   report.ofMain.size == main.size,
               "another thread sees a different main thread stack");

  // A stack the program supplies is reported as given.
  constexpr size_t kSuppliedSize = 64 * kPageSize;
  alignas(16) static char supplied[kSuppliedSize];
  pthread_attr_t attributes;
  pthread_attr_init(&attributes);
  pthread_attr_setstack(&attributes, supplied, sizeof(supplied));
  ThreadReport suppliedReport{pthread_self(), {}, {}, false};
  error = pthread_create(&thread, &attributes, reportStacks, &suppliedReport);
  pthread_attr_destroy(&attributes);
  if (checks.check(!error, "pthread_create with a supplied stack failed")) {
    pthread_join(thread, nullptr);
    checks.check(suppliedReport.own.low == reinterpret_cast<uintptr_t>(supplied) &&
                     suppliedReport.own.size == sizeof(supplied) && !suppliedReport.own.guard,
                 "a supplied stack is not reported as given");
    checks.check(suppliedReport.nearTop, "a thread on a supplied stack runs outside it");
  }

  desktop::base::logInfo("The main thread's stack is %zu KB at %#lx.", main.size / 1024,
                         static_cast<unsigned long>(main.low));
  return checks.failures;
}

int useResourceLimits() {
  Checks checks{"Resource limits"};

  // The descriptor table's ceiling, which a process can lower but not raise.
  rlimit files{};
  checks.check(!getrlimit(RLIMIT_NOFILE, &files), "getrlimit(RLIMIT_NOFILE) failed");
  checks.check(files.rlim_cur == 4096 && files.rlim_max == 4096,
               "the descriptor limit is not 4096 and 4096");
  checks.check(sysconf(_SC_OPEN_MAX) == static_cast<long>(files.rlim_cur),
               "sysconf(_SC_OPEN_MAX) is not the soft descriptor limit");

  // With the soft limit at the lowest free number, nothing more can be opened. Every number below
  // it is in use, since dup takes the lowest free one.
  auto source = open("/tmp/limits-test", O_RDWR | O_CREAT | O_TRUNC, 0600);
  auto lowest = (source >= 0) ? dup(source) : -1;
  if (checks.check(lowest >= 0, "opening and duplicating a file in /tmp failed")) {
    close(lowest);
    rlimit lowered{static_cast<rlim_t>(lowest), files.rlim_max};
    checks.check(!setrlimit(RLIMIT_NOFILE, &lowered), "lowering the soft descriptor limit failed");
    errno = 0;
    checks.check(dup(source) < 0 && errno == EMFILE, "dup past the soft limit was not EMFILE");
    errno = 0;
    checks.check(dup2(source, lowest) < 0 && errno == EBADF,
                 "dup2 past the soft limit was not EBADF");
    errno = 0;
    checks.check(fcntl(source, F_DUPFD, lowest) < 0 && errno == EINVAL,
                 "F_DUPFD from the soft limit was not EINVAL");

    // Raised again to the hard limit, which is where it started.
    checks.check(!setrlimit(RLIMIT_NOFILE, &files), "raising the soft descriptor limit failed");
    auto again = dup(source);
    checks.check(again == lowest, "dup after raising the limit did not take the freed number");
    if (again >= 0) {
      close(again);
    }
  }
  if (source >= 0) {
    close(source);
    unlink("/tmp/limits-test");
  }

  rlimit higher{files.rlim_max, files.rlim_max * 2};
  errno = 0;
  checks.check(setrlimit(RLIMIT_NOFILE, &higher) < 0 && errno == EPERM,
               "raising the hard descriptor limit was not EPERM");

  // The first thread's stack is fixed, so its limit is its size.
  rlimit stack{};
  pthread_attr_t attributes;
  size_t mainSize = 0;
  void *mainLow = nullptr;
  if (!pthread_getattr_np(pthread_self(), &attributes)) {
    pthread_attr_getstack(&attributes, &mainLow, &mainSize);
    pthread_attr_destroy(&attributes);
  }
  checks.check(!getrlimit(RLIMIT_STACK, &stack) && stack.rlim_cur == mainSize &&
                   stack.rlim_max == mainSize,
               "RLIMIT_STACK is not the first thread's stack size");

  // Unenforced limits: unchanged requests pass, lowering one is refused rather than ignored.
  rlimit core{};
  checks.check(!getrlimit(RLIMIT_CORE, &core) && core.rlim_cur == 0 && core.rlim_max == 0,
               "RLIMIT_CORE is not zero");
  checks.check(!setrlimit(RLIMIT_CORE, &core), "setting RLIMIT_CORE to zero failed");
  rlimit someCore{1, 1};
  errno = 0;
  checks.check(setrlimit(RLIMIT_CORE, &someCore) < 0 && errno == EPERM,
               "raising RLIMIT_CORE was not EPERM");

  rlimit space{};
  checks.check(!getrlimit(RLIMIT_AS, &space) && space.rlim_cur == RLIM_INFINITY &&
                   space.rlim_max == RLIM_INFINITY,
               "RLIMIT_AS is not unlimited");
  checks.check(!setrlimit(RLIMIT_AS, &space), "leaving RLIMIT_AS unlimited failed");
  rlimit smaller{rlim_t{1} << 30, RLIM_INFINITY};
  errno = 0;
  checks.check(setrlimit(RLIMIT_AS, &smaller) < 0 && errno == EINVAL,
               "lowering RLIMIT_AS was not refused with EINVAL");

  rlimit inverted{2, 1};
  errno = 0;
  checks.check(setrlimit(RLIMIT_DATA, &inverted) < 0 && errno == EINVAL,
               "a soft limit above the hard one was not EINVAL");
  errno = 0;
  checks.check(getrlimit(99, &space) < 0 && errno == EINVAL, "an unknown resource was not EINVAL");

  // fdatasync reaches the same flush as fsync.
  auto file = open("/tmp/fdatasync-test", O_RDWR | O_CREAT | O_TRUNC, 0600);
  if (checks.check(file >= 0, "creating a file in /tmp failed")) {
    checks.check(write(file, "data", 4) == 4, "writing the file failed");
    checks.check(!fdatasync(file), "fdatasync failed");
    close(file);
    unlink("/tmp/fdatasync-test");
  }
  errno = 0;
  checks.check(fdatasync(-1) < 0 && errno == EBADF, "fdatasync of a bad descriptor was not EBADF");

  return checks.failures;
}

namespace {

// Large enough that a stack kept after its thread ends would dwarf the control block mlibc keeps.
constexpr size_t kTouchedStack = 256 * kPageSize;

struct Finished {
  std::mutex lock;
  std::condition_variable changed;
  int count = 0;
};

// Writes to every page of its stack but the few its own frames and the C library's need, so each
// stack not released holds that many pages.
void *touchStack(void *argument) {
  volatile char pages[kTouchedStack - 8 * kPageSize];
  for (size_t at = 0; at < sizeof(pages); at += kPageSize) {
    pages[at] = 1;
  }
  if (auto *finished = static_cast<Finished *>(argument)) {
    std::lock_guard held(finished->lock);
    ++finished->count;
    finished->changed.notify_all();
  }
  return nullptr;
}

uint64_t privatePages() {
  ProcessMemoryInfo info{};
  base::processMemoryInfo(kCurrentProcess, &info);
  return info.privatePages;
}

uint64_t lazyPages() {
  ProcessMemoryInfo info{};
  base::processMemoryInfo(kCurrentProcess, &info);
  return info.lazyPages;
}
} // namespace

int useStackRelease() {
  Checks checks{"Stack release"};
  constexpr int kThreads = 32;

  pthread_attr_t joinable;
  pthread_attr_init(&joinable);
  pthread_attr_setstacksize(&joinable, kTouchedStack);
  pthread_attr_t detached;
  pthread_attr_init(&detached);
  pthread_attr_setstacksize(&detached, kTouchedStack);
  pthread_attr_setdetachstate(&detached, PTHREAD_CREATE_DETACHED);

  auto joinOne = [&] {
    pthread_t thread;
    if (!checks.check(!pthread_create(&thread, &joinable, touchStack, nullptr),
                      "pthread_create failed")) {
      return false;
    }
    pthread_join(thread, nullptr);
    return true;
  };

  // One first, so whatever the process sets up for its first created threads is counted before.
  auto okay = joinOne();
  auto before = privatePages();

  for (int i = 0; okay && i < kThreads; ++i) {
    okay = joinOne();
  }

  Finished finished;
  int started = 0;
  while (okay && started < kThreads) {
    pthread_t thread;
    okay = checks.check(!pthread_create(&thread, &detached, touchStack, &finished),
                        "pthread_create of a detached thread failed");
    started += okay;
  }
  {
    std::unique_lock held(finished.lock);
    finished.changed.wait(held, [&] { return finished.count == started; });
  }

  // The last threads to end may still be queued: each creation releases those that have stopped.
  for (int i = 0; okay && i < 4; ++i) {
    okay = joinOne();
  }

  // Each stack kept would hold about 248 pages. Allow a few, for threads that had not yet stopped
  // when the queue was last drained.
  auto grown = privatePages() - before;
  if (okay && !checks.check(grown < 4 * (kTouchedStack / kPageSize),
                            "ended threads' stacks were not released")) {
    base::logError("Stack release: %llu pages kept after %d threads.",
                   static_cast<unsigned long long>(grown), 2 * kThreads + 4);
  }

  pthread_attr_destroy(&joinable);
  pthread_attr_destroy(&detached);
  return checks.failures;
}

namespace {

void *returnAtOnce(void *) { return nullptr; }

// Ends once released, then reports it has.
struct Gate {
  std::mutex lock;
  std::condition_variable changed;
  bool open = false;
  int ended = 0;
};

void *endWhenOpened(void *argument) {
  auto *gate = static_cast<Gate *>(argument);
  std::unique_lock held(gate->lock);
  gate->changed.wait(held, [gate] { return gate->open; });
  ++gate->ended;
  gate->changed.notify_all();
  return nullptr;
}
} // namespace

// Each way a thread is released: joined or detached after it has stopped, which frees its control
// block at once; detached while it runs, or at creation, which leaves it to the drain after it
// stops; and detached as it ends, which races the two. Whatever the order, the block must be freed
// exactly once, so the process neither grows nor faults.
int useThreadRelease() {
  Checks checks{"Thread release"};
  constexpr int kRounds = 64;

  pthread_attr_t detached;
  pthread_attr_init(&detached);
  pthread_attr_setdetachstate(&detached, PTHREAD_CREATE_DETACHED);

  // Outlives the rounds, since a thread may still be leaving its lock when the round ends.
  Gate gate;
  auto round = [&] {
    {
      std::lock_guard held(gate.lock);
      gate.open = false;
      gate.ended = 0;
    }
    pthread_t joined, detachedLater, running, racing, atCreation;
    if (!checks.check(!pthread_create(&joined, nullptr, endWhenOpened, &gate) &&
                          !pthread_create(&detachedLater, nullptr, endWhenOpened, &gate) &&
                          !pthread_create(&running, nullptr, endWhenOpened, &gate),
                      "pthread_create failed")) {
      return false;
    }

    // Detached before it can have ended: the gate is closed.
    checks.check(!pthread_detach(running), "detaching a running thread failed");
    checks.check(pthread_detach(running) == EINVAL, "detaching a thread twice was not EINVAL");

    // Then long enough for the others to reach threadExit, so the creations below find them
    // stopped.
    {
      std::unique_lock held(gate.lock);
      gate.open = true;
      gate.changed.notify_all();
      gate.changed.wait(held, [&] { return gate.ended == 3; });
    }
    usleep(1000);
    auto okay = checks.check(!pthread_create(&racing, nullptr, returnAtOnce, nullptr) &&
                                 !pthread_create(&atCreation, &detached, returnAtOnce, nullptr),
                             "pthread_create failed");
    if (okay) {
      checks.check(!pthread_detach(racing), "detaching an ending thread failed");
    }
    void *result = &gate;
    checks.check(!pthread_join(joined, &result) && !result, "joining a stopped thread failed");
    checks.check(!pthread_detach(detachedLater), "detaching a stopped thread failed");
    return okay;
  };

  // One first, so whatever the process sets up for its first created threads is counted before.
  auto okay = round();
  auto before = privatePages();
  for (int i = 0; okay && i < kRounds; ++i) {
    okay = round();
  }

  // Drains the queue of all but the threads that end in these rounds.
  for (int i = 0; okay && i < 4; ++i) {
    okay = round();
  }

  // Each control block kept would hold three or so pages, so a leak would be about a thousand; the
  // allocator's own growth varies by a few dozen. Signed, since the process can end smaller than it
  // started.
  auto grown = static_cast<int64_t>(privatePages() - before);
  if (okay && !checks.check(grown < 64, "ended threads' control blocks were not released")) {
    base::logError("Thread release: %lld pages kept after %d threads.",
                   static_cast<long long>(grown), 5 * (kRounds + 4));
  }

  pthread_attr_destroy(&detached);
  return checks.failures;
}

// Freed heap memory goes back to the system as it is freed, large blocks and pages of small ones
// alike, lazily (vmarLazyFree). Each phase touches every page it allocates, frees it all, and
// checks the process's private pages fall back to within a few of where they started, and that
// freeing counted the pages as lazily freed. Allocating can take back pages an earlier free gave,
// so the count is read once the blocks are touched, and the system could take some meanwhile, so
// the check asks for only half.
int useHeapRelease() {
  Checks checks{"Heap release"};
  constexpr size_t kLargeBlock = 4 << 20;
  constexpr int kLargeBlocks = 8;
  constexpr size_t kSmallBlock = 256;
  constexpr size_t kSmallBytes = 32 << 20;
  constexpr uint64_t kTouched = kLargeBlocks * kLargeBlock / kPageSize;
  // The allocator's own bookkeeping, and whatever else the process does meanwhile, varies by a few
  // dozen pages; a kept phase would be thousands.
  constexpr int64_t kSlack = 128;

  auto touch = [](void *block, size_t size) {
    auto *bytes = static_cast<volatile char *>(block);
    for (size_t at = 0; at < size; at += kPageSize) {
      bytes[at] = 1;
    }
  };

  auto before = privatePages();
  std::vector<void *> blocks;
  for (int i = 0; i < kLargeBlocks; ++i) {
    auto *block = malloc(kLargeBlock);
    if (!checks.check(block != nullptr, "malloc of a large block failed")) {
      break;
    }
    touch(block, kLargeBlock);
    blocks.push_back(block);
  }
  auto grown = static_cast<int64_t>(privatePages() - before);
  checks.check(grown >= static_cast<int64_t>(kTouched) - kSlack,
               "touching large blocks did not add private pages");
  auto lazyBefore = lazyPages();
  for (auto *block : blocks) {
    free(block);
  }
  blocks.clear();
  auto kept = static_cast<int64_t>(privatePages() - before);
  if (!checks.check(kept < kSlack, "freed large blocks were not returned at once")) {
    base::logError("Heap release: %lld of %lld pages kept after freeing large blocks.",
                   static_cast<long long>(kept), static_cast<long long>(grown));
  }
  auto freed = static_cast<int64_t>(lazyPages() - lazyBefore);
  if (!checks.check(freed >= grown / 2, "freed large blocks were not lazily freed")) {
    base::logError("Heap release: %lld of %lld pages lazily freed after freeing large blocks.",
                   static_cast<long long>(freed), static_cast<long long>(grown));
  }

  before = privatePages();
  blocks.reserve(kSmallBytes / kSmallBlock);
  for (size_t i = 0; i < kSmallBytes / kSmallBlock; ++i) {
    auto *block = malloc(kSmallBlock);
    if (!checks.check(block != nullptr, "malloc of a small block failed")) {
      break;
    }
    memset(block, 1, kSmallBlock);
    blocks.push_back(block);
  }
  grown = static_cast<int64_t>(privatePages() - before);
  lazyBefore = lazyPages();
  for (auto *block : blocks) {
    free(block);
  }
  std::vector<void *>().swap(blocks);
  kept = static_cast<int64_t>(privatePages() - before);
  if (!checks.check(kept < kSlack, "freed small blocks were not returned at once")) {
    base::logError("Heap release: %lld of %lld pages kept after freeing small blocks.",
                   static_cast<long long>(kept), static_cast<long long>(grown));
  }
  freed = static_cast<int64_t>(lazyPages() - lazyBefore);
  if (!checks.check(freed >= grown / 2, "freed small blocks were not lazily freed")) {
    base::logError("Heap release: %lld of %lld pages lazily freed after freeing small blocks.",
                   static_cast<long long>(freed), static_cast<long long>(grown));
  }
  return checks.failures;
}

// What churning the heap costs: rounds that allocate blocks, touching every page of them, and then
// free them all, timed apart, under three purges: the one the C library sets, at once and lazily,
// so a reused page costs a fault that takes it back; at once by decommitting, so a reused page
// costs a fault and a zeroed page; and none between rounds, with a purge delay of a second. Small
// blocks fill and empty mimalloc's pages; large ones are a range each. measure=heap.
int measureHeapChurn() {
  struct Load {
    const char *name;
    size_t block;
  };
  struct Purge {
    const char *name;
    long delay;
    long decommits;
  };
  constexpr Load kLoads[] = {{"256-byte blocks", 256}, {"1 MB blocks", 1 << 20}};
  constexpr Purge kPurges[] = {
      {"lazily at once", 0, 0}, {"decommitted at once", 0, 1}, {"delayed a second", 1000, 0}};
  constexpr size_t kBytes = 16 << 20;
  constexpr int kRounds = 32;
  using Clock = std::chrono::steady_clock;
  auto microseconds = [](Clock::duration duration) {
    return static_cast<long long>(
        std::chrono::duration_cast<std::chrono::microseconds>(duration).count());
  };

  std::vector<void *> blocks;
  blocks.reserve(kBytes / kLoads[0].block);
  Clock::duration allocating{};
  Clock::duration freeing{};
  auto round = [&](size_t block) {
    auto start = Clock::now();
    for (size_t i = 0; i < kBytes / block; ++i) {
      auto *bytes = static_cast<volatile char *>(malloc(block));
      for (size_t at = 0; at < block; at += std::min<size_t>(block, kPageSize)) {
        bytes[at] = 1;
      }
      blocks.push_back(const_cast<char *>(bytes));
    }
    auto allocated = Clock::now();
    for (auto *allocation : blocks) {
      free(allocation);
    }
    blocks.clear();
    allocating += allocated - start;
    freeing += Clock::now() - allocated;
  };

  // The kernel's part, without the allocator: giving a range back and writing every page of it
  // again, which takes back each page lazily freed and faults in a zero page for each decommitted.
  uintptr_t range = 0;
  if (base::allocate(0, kBytes, MemoryPermissions::kReadWrite, &range) ==
      SystemCallError::kSuccess) {
    auto *bytes = reinterpret_cast<volatile char *>(range);
    for (auto lazily : {true, false}) {
      Clock::duration giving{};
      Clock::duration writing{};
      for (int i = 0; i <= kRounds; ++i) {
        auto start = Clock::now();
        for (size_t at = 0; at < kBytes; at += kPageSize) {
          bytes[at] = 1;
        }
        auto written = Clock::now();
        lazily ? base::lazyFree(range, kBytes) : base::decommit(range, kBytes);
        if (i) {
          writing += written - start;
          giving += Clock::now() - written;
        }
      }
      base::logInfo("Heap churn: a range %s: %lld us writing it and %lld us giving it back, %zu MB",
                    lazily ? "lazily freed" : "decommitted", microseconds(writing) / kRounds,
                    microseconds(giving) / kRounds, kBytes >> 20);
    }
    base::release(range, kBytes);
  }

  auto delay = mi_option_get(kPurgeDelayOption);
  auto decommits = mi_option_get(kPurgeDecommitsOption);
  for (const auto &load : kLoads) {
    for (const auto &purge : kPurges) {
      mi_option_set(kPurgeDelayOption, purge.delay);
      mi_option_set(kPurgeDecommitsOption, purge.decommits);
      round(load.block);
      allocating = freeing = {};
      for (int i = 0; i < kRounds; ++i) {
        round(load.block);
      }
      base::logInfo("Heap churn: %s, purged %s: %lld us allocating and %lld us freeing a round of "
                    "%zu MB",
                    load.name, purge.name, microseconds(allocating) / kRounds,
                    microseconds(freeing) / kRounds, kBytes >> 20);

      // Purges a delay scheduled, which no longer run once the delay is zero again.
      mi_collect(true);
    }
  }
  mi_option_set(kPurgeDelayOption, delay);
  mi_option_set(kPurgeDecommitsOption, decommits);
  return 0;
}

namespace {

// A thread that waits to be named, then reads its own name.
struct Named {
  std::mutex lock;
  std::condition_variable changed;
  bool named = false;
  bool read = false;
  int error = -1;
  char name[desktop::kThreadNameSize] = {};
};

void *readOwnName(void *argument) {
  auto *named = static_cast<Named *>(argument);
  std::unique_lock held(named->lock);
  named->changed.wait(held, [named] { return named->named; });
  named->error = pthread_getname_np(pthread_self(), named->name, sizeof(named->name));
  named->read = true;
  named->changed.notify_all();
  return nullptr;
}

// The name threadList reports for one of this process's threads.
std::string listedName(uint64_t thread) {
  ObjectInfo self{};
  if (base::objectInfo(kCurrentProcess, &self) != SystemCallError::kSuccess) {
    return "(no process)";
  }
  ThreadListEntry entry{};
  size_t count = 1;
  if ((base::threadList(self.id, thread, &entry, &count) != SystemCallError::kSuccess) ||
      (count != 1) || (entry.id != thread)) {
    return "(not listed)";
  }
  return entry.name;
}
} // namespace

int useThreadNames() {
  Checks checks{"Thread names"};

  char name[kThreadNameSize];
  checks.check(!pthread_getname_np(pthread_self(), name, sizeof(name)) && !name[0],
               "an unnamed thread's name is not empty");
  checks.check(!pthread_setname_np(pthread_self(), "suite main"), "naming this thread failed");
  checks.check(!pthread_getname_np(pthread_self(), name, sizeof(name)) &&
                   !strcmp(name, "suite main"),
               "this thread's name did not read back");
  ObjectInfo self{};
  base::objectInfo(kCurrentThread, &self);
  checks.check(listedName(self.id) == "suite main",
               "threadList does not report this thread's name");
  checks.check(pthread_getname_np(pthread_self(), name, 5) == ERANGE,
               "reading a name into too small a buffer was not ERANGE");

  // A name that does not fit is refused rather than cut short, and leaves the old one.
  char tooLong[kThreadNameSize + 1];
  memset(tooLong, 'x', kThreadNameSize);
  tooLong[kThreadNameSize] = '\0';
  checks.check(pthread_setname_np(pthread_self(), tooLong) == ERANGE,
               "a name of kThreadNameSize bytes was not ERANGE");
  tooLong[kThreadNameSize - 1] = '\0';
  checks.check(!pthread_setname_np(pthread_self(), tooLong), "the longest name was refused");

  // A control character cannot reach a log line.
  checks.check(!pthread_setname_np(pthread_self(), "line\nbreak") &&
                   !pthread_getname_np(pthread_self(), name, sizeof(name)) &&
                   !strcmp(name, "line?break"),
               "a control character was kept in a name");

  // Another thread, named from this one, sees its own name.
  Named named;
  pthread_t thread;
  if (checks.check(!pthread_create(&thread, nullptr, readOwnName, &named),
                   "pthread_create failed")) {
    checks.check(!pthread_setname_np(thread, "named worker"), "naming another thread failed");
    char other[kThreadNameSize];
    checks.check(!pthread_getname_np(thread, other, sizeof(other)) &&
                     !strcmp(other, "named worker"),
                 "another thread's name did not read back");
    {
      std::unique_lock held(named.lock);
      named.named = true;
      named.changed.notify_all();
      named.changed.wait(held, [&named] { return named.read; });
    }
    pthread_join(thread, nullptr);
    checks.check(!named.error && !strcmp(named.name, "named worker"),
                 "a thread did not see the name another gave it");
  }

  checks.check(!pthread_setname_np(pthread_self(), ""), "removing this thread's name failed");
  return checks.failures;
}

namespace {
// Not inlined, so it is a frame of its own whose caller is useBacktrace.
[[gnu::noinline]] int traceFromHere(void **frames, int capacity) {
  return backtrace(frames, capacity);
}
} // namespace

int useBacktrace() {
  Checks checks{"Backtraces"};

  void *frames[64];
  int count = traceFromHere(frames, 64);
  checks.check(count >= 3, "backtrace found fewer than three frames");
  checks.check(backtrace(frames, 1) == 1, "backtrace did not stop at its buffer's size");
  checks.check(!backtrace(frames, 0), "backtrace into no room was not empty");

  // The frames are named by the objects holding them: this program's image and, below main, the
  // base library's start.
  count = traceFromHere(frames, 64);
  char **lines = backtrace_symbols(frames, count);
  if (checks.check(lines, "backtrace_symbols failed")) {
    bool program = false;
    for (int index = 0; index < count; ++index) {
      program = program || strstr(lines[index], "TestSuite");
    }
    checks.check(program, "no frame was named by the program's image");
    free(lines);
  }
  return checks.failures;
}

// Calls whose results programs probe, as Chromium's base and ANGLE's tests do: Linux's coarse
// clocks and its raw monotonic clock read the clocks they stand for; F_GETFD and F_SETFD, which
// keep nothing, still refuse a descriptor that is not open; and a failed fseek() on a pipe leaves
// the stream readable to its end without an error.
int useProbedCalls() {
  Checks checks{"Clocks and descriptor flags"};

  for (auto [alias, fine] : {std::pair{CLOCK_MONOTONIC_COARSE, CLOCK_MONOTONIC},
                             std::pair{CLOCK_REALTIME_COARSE, CLOCK_REALTIME},
                             std::pair{CLOCK_MONOTONIC_RAW, CLOCK_MONOTONIC}}) {
    timespec before{};
    timespec read{};
    timespec after{};
    timespec resolution{};
    checks.check((clock_gettime(fine, &before) == 0) && (clock_gettime(alias, &read) == 0) &&
                     (clock_gettime(fine, &after) == 0),
                 "a Linux clock could not be read");
    auto order = [](const timespec &a, const timespec &b) {
      return (a.tv_sec < b.tv_sec) || ((a.tv_sec == b.tv_sec) && (a.tv_nsec <= b.tv_nsec));
    };
    checks.check(order(before, read) && order(read, after),
                 "a Linux clock is not the clock it stands for");
    checks.check(clock_getres(alias, &resolution) == 0, "a Linux clock has no resolution");
  }

  int null = open("/dev/null", O_RDONLY);
  checks.check((null >= 0) && (fcntl(null, F_GETFD) >= 0) &&
                   (fcntl(null, F_SETFD, FD_CLOEXEC) == 0),
               "F_GETFD or F_SETFD failed on an open descriptor");
  if (null >= 0) {
    close(null);
  }
  errno = 0;
  checks.check((fcntl(99999, F_GETFD) == -1) && (errno == EBADF),
               "F_GETFD on a descriptor that is not open did not fail with EBADF");
  errno = 0;
  checks.check((fcntl(99999, F_SETFD, FD_CLOEXEC) == -1) && (errno == EBADF),
               "F_SETFD on a descriptor that is not open did not fail with EBADF");

  errno = 0;
  checks.check(!fdopen(99999, "r") && (errno == EBADF),
               "fdopen of a descriptor that is not open did not fail with EBADF");

  int ends[2];
  if (checks.check(pipe(ends) == 0, "no pipe")) {
    checks.check(write(ends[1], "ab", 2) == 2, "writing the pipe failed");
    close(ends[1]);
    FILE *stream = fdopen(ends[0], "r");
    if (checks.check(stream, "fdopen of a pipe failed")) {
      checks.check(fseek(stream, 0, SEEK_SET) == -1, "fseek on a pipe succeeded");
      char bytes[4] = {};
      checks.check(fread(bytes, 1, sizeof(bytes), stream) == 2, "the pipe read short");
      checks.check(feof(stream) && !ferror(stream), "a failed fseek left a read error behind");
      fclose(stream);
    } else {
      close(ends[0]);
    }
  }
  return checks.failures;
}

// Short options after a word of several, or one with its argument attached, are read from their
// own first letter, as openrsync's `-av -e ssh` needs; an unknown letter is optopt.
int useOptionParsing() {
  Checks checks{"Option parsing"};

  // Each run starts over: optind 0 is a full reset.
  auto parse = [](std::initializer_list<const char *> words, const char *options, bool longForm) {
    static char storage[8][16];
    static char *argv[9];
    int argc = 0;
    for (auto word : words) {
      snprintf(storage[argc], sizeof(storage[argc]), "%s", word);
      argv[argc] = storage[argc];
      ++argc;
    }
    argv[argc] = nullptr;

    static const option none[] = {{nullptr, 0, nullptr, 0}};
    std::string seen;
    optind = 0;
    opterr = 0;
    for (int found; (found = longForm ? getopt_long(argc, argv, options, none, nullptr)
                                      : getopt(argc, argv, options)) != -1;) {
      seen += static_cast<char>(found);
      // optarg means something only for an option that takes an argument.
      const char *spec = (found != '?') ? strchr(options, found) : nullptr;
      if (found == '?') {
        seen += static_cast<char>(optopt);
      } else if (spec && (spec[1] == ':') && optarg) {
        seen += std::string("=") + optarg + ";";
      }
    }
    return seen + "@" + std::to_string(optind);
  };

  checks.check(parse({"rsync", "-av", "-e", "ssh", "from", "to"}, "ave:", true) == "ave=ssh;@4",
               "an option after a word of two was misread");
  checks.check(parse({"rsync", "-aB1024", "-v", "from"}, "aB:v", false) == "aB=1024;v@3",
               "an option after an attached argument was misread");
  checks.check(parse({"rsync", "-ax", "-v"}, "av", false) == "a?xv@3",
               "an unknown letter was not optopt, or the next word was misread");
  return checks.failures;
}

namespace {
pthread_key_t first;
pthread_key_t second;
int firstCalls = 0;
bool firstClearedBeforeCall = false;
bool firstValueSeenBySecond = false;

void firstDestructor(void *value) {
  firstClearedBeforeCall = !pthread_getspecific(first);
  // A value set here stays for the next pass, which calls this again.
  if (++firstCalls == 1) {
    pthread_setspecific(first, value);
  }
}

void secondDestructor(void *) { firstValueSeenBySecond = pthread_getspecific(first) != nullptr; }

void *setBoth(void *) {
  static int value;
  pthread_setspecific(first, &value);
  pthread_setspecific(second, &value);
  return nullptr;
}
} // namespace

// At thread exit a key's value is cleared before its destructor is called, and a value the
// destructor sets stays, so the keys after it see it and the next pass calls it again. Chromium's
// thread-local storage marks itself destroyed that way.
int useKeyDestructors() {
  Checks checks{"Key destructors"};
  if (!checks.check((pthread_key_create(&first, firstDestructor) == 0) &&
                        (pthread_key_create(&second, secondDestructor) == 0),
                    "no keys")) {
    return checks.failures;
  }
  pthread_t thread;
  if (checks.check(pthread_create(&thread, nullptr, setBoth, nullptr) == 0, "no thread")) {
    pthread_join(thread, nullptr);
    checks.check(firstClearedBeforeCall, "a key's value was not cleared before its destructor ran");
    checks.check(firstValueSeenBySecond, "a value a destructor set was not kept");
    checks.check(firstCalls == 2, "a destructor that set its value was not called again");
  }
  pthread_key_delete(first);
  pthread_key_delete(second);
  return checks.failures;
}

// mkstemp and mkdtemp give each name random letters, so names made one after another in a
// directory take one try each and do not follow each other, and refuse a template without its six
// X's.
int useTemporaryNames() {
  Checks checks{"Temporary names"};
  char directory[] = "/tmp/names-XXXXXX";
  if (!checks.check(mkdtemp(directory) != nullptr, "mkdtemp failed")) {
    return checks.failures;
  }
  checks.check(strcmp(directory + 11, "000000") != 0, "mkdtemp counted rather than chose");

  constexpr int kNames = 64;
  std::string names[kNames];
  for (auto &name : names) {
    std::string pattern = std::string(directory) + "/file-XXXXXX.txt";
    int file = mkstemps(pattern.data(), 4);
    if (!checks.check(file >= 0, "mkstemps failed")) {
      break;
    }
    close(file);
    name = pattern;
  }
  for (int i = 0; i < kNames; ++i) {
    checks.check(names[i].ends_with(".txt"), "mkstemps lost the suffix");
    for (int j = 0; j < i; ++j) {
      checks.check(names[i] != names[j], "mkstemps gave a name twice");
    }
    unlink(names[i].c_str());
  }
  checks.check(rmdir(directory) == 0, "the directory could not be removed");

  char tooShort[] = "XXXXX";
  errno = 0;
  checks.check(!mkdtemp(tooShort) && (errno == EINVAL), "mkdtemp took a short template");
  errno = 0;
  checks.check((mkstemp(tooShort) == -1) && (errno == EINVAL), "mkstemp took a short template");
  return checks.failures;
}

// A byte that is not a whole character in the locale, as every byte above 0x7f is in UTF-8, is its
// own lower and upper case, so comparing strings ignoring case orders it by its value as strcmp
// does, and two such bytes are not the end of the strings.
int useCaseComparison() {
  Checks checks{"Case comparison"};
  checks.check(strncasecmp("SS", "\xc3\x9f", 2) < 0, "\"SS\" did not sort before a UTF-8 \"ß\"");
  checks.check(strcasecmp("\xc3\xa9", "\xc3\xbc") < 0, "UTF-8 \"é\" and \"ü\" compared equal");
  checks.check(strcasecmp("ABC\xc3\xa9", "abc\xc3\xa9") == 0, "case was not ignored before UTF-8");

  locale_t locale = newlocale(LC_ALL_MASK, "C", nullptr);
  if (checks.check(locale != nullptr, "no C locale")) {
    checks.check((tolower_l(0xc3, locale) == 0xc3) && (toupper_l(0xc3, locale) == 0xc3) &&
                     (tolower_l('A', locale) == 'a') && (toupper_l('a', locale) == 'A'),
                 "tolower_l or toupper_l changed a byte that is not a letter");
    checks.check(strcasecmp_l("\xc3\xa9", "\xc3\xbc", locale) < 0,
                 "strcasecmp_l compared UTF-8 \"é\" and \"ü\" equal");
    freelocale(locale);
  }
  return checks.failures;
}
} // namespace desktop
