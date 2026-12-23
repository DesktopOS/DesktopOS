/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Giving the file cache back
 *   Desktop Kernel Core Component
 **********************************************************/
#include "memory_int.h"

#include <algorithm>
#include <atomic>
#include <kernel/address_space.h>
#include <kernel/compress.h>
#include <kernel/kernel.h>
#include <kernel/pageset.h>
#include <kernel/pressure.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/semaphore.h>
#include <kernel/trace.h>
#include <vector>

// Background pressure handling frees lazily freed pages, then drops the file cache down to a floor,
// then compresses, then drops the rest of the cache. Fault-time allocation failure frees lazily
// freed pages and drops cache, then ends a process. Fixed physical pagesets are excluded. See
// memory.md and compression.md.
namespace desktop::kernel {

// Declared here rather than in a header, since only this file should reach pageset.cpp's list.
size_t reclaimableCopy(std::vector<PagesetRef> &into);
void reclaimableRotate(Pageset &pageset);
size_t compressibleCopy(std::vector<PagesetRef> &into);
void compressibleRotate(Pageset &pageset);

namespace {

// Sweep interval while memory is short, in microseconds. While it is plentiful the sweep waits for
// the allocator to say otherwise instead; see waitForShortage.
constexpr uint64_t kSweepInterval = 250000;

// The low-water mark is 1/16 of the memory free when the sweep starts, about 128 MB of a 2 GB QEMU
// guest: enough for the sweep to act before allocations fail, but low enough that a machine with
// spare memory never pays for a large cache.
constexpr uint64_t kLowWaterFraction = 16;

// The low-water mark in pages. A sweep asks for the whole shortfall below it, so a machine just
// under the mark gives back very little.
uint64_t LowWater = 0;

// The file cache a sweep leaves before it compresses anything, in pages: as much as it keeps free.
// Beyond this, the cache is mostly files a program read or wrote once, which cost nothing to drop.
// Within it are the files programs run from, which are read back from the disk as soon as they are
// dropped, while a compressed page is restored in microseconds. See memory.md#reclamation.
uint64_t cacheFloor() { return LowWater; }

// Page table entries one sweep examines for compression, compressed or not, across every address
// space it walks. Counts entries, not addresses: the walk skips absent tables whole, so the bound
// means the same for a process holding 16 MB low in its address space as for one holding it 512 MB
// up.
constexpr size_t kSweepLook = 32768;

// Number of faults that had to reclaim from the file cache before they could be satisfied.
//
// Otherwise invisible: a fault that reclaims and continues looks exactly like one that never lacked
// memory, and the sweep would have freed the same pages moments later.
std::atomic<uint64_t> FaultReclaims;

// File pages dropped since boot, and waits for one within kQuickSeconds of its being dropped.
std::atomic<uint64_t> Drops;
std::atomic<uint64_t> QuickRefetches;
constexpr uint16_t kQuickSeconds = 10;

// The file pages dropped last, to recognize one wanted back: a hash of the page in the high half of
// an entry and the second it was dropped, modulo 65536, in the low half. A later drop replaces an
// earlier one that hashes alike, so a machine dropping more than 256 MB in kQuickSeconds counts
// fewer refetches than there were.
constexpr size_t kRecentDrops = 65536;
std::atomic<uint32_t> RecentDrops[kRecentDrops];

// The second the last page was dropped, as an entry has it.
std::atomic<uint32_t> LastDrop;

// Where RecentDrops keeps a page, and what its entry holds for one dropped at second zero.
struct DropKey {
  size_t at;
  uint32_t tag;
};

DropKey dropKey(const Pageset &pageset, size_t index) {
  auto hash = (reinterpret_cast<uintptr_t>(&pageset) >> 4) + index * 0x9e3779b97f4a7c15;
  hash = (hash ^ (hash >> 32)) * 0xd6e8feb86659fd93;
  return {static_cast<size_t>(hash >> 48), static_cast<uint32_t>(hash >> 16) & 0xffff0000};
}

uint16_t secondsNow() { return static_cast<uint16_t>(sweepClock() / 1000000); }

// Pressure level thresholds, as divisors of total memory.
//
// Each level has separate enter and leave thresholds to avoid flapping: with a single threshold, a
// machine sitting on it would report a change at every sweep, and a program that frees memory in
// response would be told to do so again immediately. The gap gives the program's response room to
// land.
constexpr uint64_t kWarningEnter = 8;
constexpr uint64_t kWarningLeave = 6;
constexpr uint64_t kCriticalEnter = 32;
constexpr uint64_t kCriticalLeave = 16;

// How long a fault waits for the process it ended to exit, in microseconds. Long enough for the
// reaper to be scheduled, short enough that a stuck victim does not hold the faulting thread
// forever; the fault then fails as it would have otherwise.
constexpr int64_t kKillTimeout = 2000000;

std::atomic<MemoryPressure> Level = MemoryPressure::kNormal;

// Whether the sweep is waiting for memory to run short. Whoever clears it owns the wake: the
// allocator, which then releases Shortage, or the sweep itself, which then does not wait.
std::atomic_bool Waiting;

// Released once for each wake the allocator owns.
SemaphoreRef Shortage;

// Releases Shortage from a deferred call. The allocator runs under its callers' locks, which may
// include the scheduler's or the one guarding the semaphore, so it cannot wake a thread directly.
// Queueing takes only the processor's queue lock, which nothing else nests inside.
void releaseShortage(void *) { Shortage->release(); }
Dpc ShortageDpc(releaseShortage);

// Pages to pretend are unavailable; see setSimulatedShortage in memory.h.
//
// Subtracted wherever a shortage is measured, so it moves the pressure level and drives the sweep
// without refusing any allocation. Always zero in production: only the system call sets it, and
// that call is not built into production kernels.
std::atomic<uint64_t> SimulatedShortage;

// Free pages minus the simulated shortage, floored at zero.
uint64_t shortOf(uint64_t pages) {
  auto pretended = SimulatedShortage.load(std::memory_order_relaxed);
  return (pages > pretended) ? (pages - pretended) : 0;
}

const char *pressureName(MemoryPressure level) {
  switch (level) {
  case MemoryPressure::kWarning:
    return "warning";

  case MemoryPressure::kCritical:
    return "critical";

  default:
    return "normal";
  }
}

// Pages the machine has or can have back at once: free pages, the cache, and lazily freed pages.
uint64_t availablePages() { return freePageCount() + cachedPageCount() + lazyPageCount(); }

// Computes the pressure level given the current one.
//
// Uses free memory plus the cache and lazily freed pages, since both can be taken back and a
// machine whose memory is all cache is not short. This is an upper bound (dirty pages are counted
// but cannot be reclaimed until collected), which is why the thresholds are set early. Rising is
// immediate; falling must clear the current level's leave threshold, but a level that clears both
// thresholds at once falls all the way. Memory comes back in large chunks, and stepping down one
// level at a time would report pressure a quarter second after it ended and notify every watcher
// twice.
MemoryPressure levelFor(MemoryPressure current, uint64_t available, uint64_t total) {
  if (available < total / kCriticalEnter) {
    return MemoryPressure::kCritical;
  }

  if ((current == MemoryPressure::kCritical) && (available <= total / kCriticalLeave)) {
    return MemoryPressure::kCritical;
  }

  if (available < total / kWarningEnter) {
    return MemoryPressure::kWarning;
  }

  if ((current != MemoryPressure::kNormal) && (available <= total / kWarningLeave)) {
    return MemoryPressure::kWarning;
  }

  return MemoryPressure::kNormal;
}

// Whether the sweep has work: free pages below the low-water mark, or what is available below
// where the level would leave normal.
bool memoryShort() {
  return (shortOf(freePageCount()) < LowWater) ||
         (shortOf(availablePages()) < totalPageCount() / kWarningEnter);
}

// Waits until memory is short, or returns at once if it already is.
//
// The flag is set before memory is checked, and the allocator checks the flag after changing the
// free count, each with a full barrier between, so at least one of them sees the other's change and
// a shortage arriving now is not missed.
void waitForShortage() {
  Waiting.store(true, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (memoryShort() && Waiting.exchange(false, std::memory_order_relaxed)) {
    return;
  }

  Shortage->wait();
}

// Updates the level if it changed, and reports it once.
//
// Called from the sweep and from faults that had to reclaim, neither holding any lock, so it can
// read three counts and write one without ordering against anything.
void evaluatePressure() {
  auto total = totalPageCount();
  if (!total) {
    return;
  }

  auto available = shortOf(availablePages());
  auto current = Level.load(std::memory_order_relaxed);
  auto next = levelFor(current, available, total);
  if (next == current) {
    return;
  }

  // Whoever wins the exchange reports the change. A loser was overtaken by a more recent level.
  if (Level.compare_exchange_strong(current, next, std::memory_order_relaxed)) {
    DbgPrintf("Memory pressure is %s: %llu of %llu page(s) available", pressureName(next),
              static_cast<unsigned long long>(available), static_cast<unsigned long long>(total));

    // Notify after writing the level, so woken watchers read the new level.
    Pressure::moved();
  }
}

int reclaimThread(void *) {
#ifdef DBG
  memoryReserveSelfTest();

  // Runs here because this thread uses the answer, and early so it is the largest thing on the
  // machine while it checks.
  processLargestSelfTest();
#endif

  // Whether the last wait was for a shortage. The sweep then runs at its interval at least once
  // before waiting for another, so allocations that keep crossing the mark wake it no more often
  // than polling would.
  bool woken = false;

  for (;;) {
    // Waits only while nothing needs doing: the level is normal and the free pages are above the
    // mark. The level falls back only when a sweep reevaluates it, so a raised one keeps the
    // interval. So does tracing compression, whose counters are written every sweep.
    if (!woken && (Level.load(std::memory_order_relaxed) == MemoryPressure::kNormal) &&
        (shortOf(freePageCount()) >= LowWater) && !traceEnabled(TraceCategory::kCompress)) {
      waitForShortage();
      woken = true;
    } else {
      sleep(kSweepInterval);
      woken = false;
    }

    evaluatePressure();

    // Counters rather than spans, since they show trends rather than durations. Emitted every sweep
    // so runs can be compared with --mode compare.
    traceCounter(TraceCategory::kCompress, "compressedPages", compressedPageCount());
    traceCounter(TraceCategory::kCompress, "storePages", compressedStorePages());
    traceCounter(TraceCategory::kCompress, "quickDecompressions", quickDecompressionCount());
    traceCounter(TraceCategory::kCompress, "incompressible", incompressibleCount());
    traceCounter(TraceCategory::kCompress, "drops", dropCount());
    traceCounter(TraceCategory::kCompress, "quickRefetches", quickRefetchCount());

    auto free = shortOf(freePageCount());
    if (free >= LowWater) {
      continue;
    }

    auto wanted = static_cast<size_t>(LowWater - free);

    // Lazily freed pages first, since nothing needs them; then the cache beyond its floor, then
    // compression, then the cache again for what is left of the shortfall. All share one target
    // rather than each deciding how much to free.
    auto dropped = dropLazyPages(wanted);
    auto cached = cachedPageCount();
    auto spare = (cached > cacheFloor()) ? static_cast<size_t>(cached - cacheFloor()) : 0;
    auto freed = reclaimPages(std::min(wanted - dropped, spare));
    size_t shared = 0;
    auto refused = incompressibleCount();
    auto squeezed = compressPages(wanted - dropped - freed, shared);
    refused = incompressibleCount() - refused;
    freed += reclaimPages(wanted - dropped - freed - squeezed);
    if (dropped || squeezed || refused || freed) {
      DbgPrintf("Freed %llu lazily freed page(s), compressed %llu anonymous page(s) and %llu "
                "pageset page(s) (%llu would not compress), reclaimed %llu cache page(s); %llu "
                "free, low-water mark %llu",
                static_cast<unsigned long long>(dropped),
                static_cast<unsigned long long>(squeezed - shared),
                static_cast<unsigned long long>(shared), static_cast<unsigned long long>(refused),
                static_cast<unsigned long long>(freed), static_cast<unsigned long long>(free),
                static_cast<unsigned long long>(LowWater));
    }
  }
}
} // namespace

void wakeReclaimIfShort() {
  std::atomic_thread_fence(std::memory_order_seq_cst);
  if (Waiting.load(std::memory_order_relaxed) && memoryShort() &&
      Waiting.exchange(false, std::memory_order_relaxed)) {
    ShortageDpc.queue();
  }
}

std::atomic_bool RoomShort;

static bool reclaimNow(size_t wanted) {
  auto freed = dropLazyPages(wanted);
  if (freed < wanted) {
    freed += reclaimPages(wanted - freed);
  }
  if (!freed) {
    return false;
  }

  FaultReclaims.fetch_add(1, std::memory_order_relaxed);

  // A thread that had to reclaim is the earliest and clearest sign of a shortage, and holds no
  // lock. The sweep runs at low priority, so leaving it to the sweep could report the shortage
  // after a burst is over.
  evaluatePressure();
  return true;
}

bool reclaimForAllocation() {
  // Enough to cover a fault's run and the ones right behind it, so a burst sweeps once rather than
  // once per page.
  return reclaimNow(64);
}

void reclaimForCall() {
  // Cleared first, so that the allocator can set it again meanwhile. Set again when nothing could
  // be had, for the next call to try.
  RoomShort.store(false, std::memory_order_relaxed);
  auto wanted = roomWanted();
  if (wanted && !reclaimNow(wanted)) {
    RoomShort.store(true, std::memory_order_relaxed);
  }
}

uint64_t dropCount() { return Drops.load(std::memory_order_relaxed); }

uint64_t quickRefetchCount() { return QuickRefetches.load(std::memory_order_relaxed); }

void countDrop(const Pageset &pageset, size_t index) {
  Drops.fetch_add(1, std::memory_order_relaxed);

  // The mark is set once the clock runs.
  if (LowWater) {
    auto now = secondsNow();
    auto key = dropKey(pageset, index);
    RecentDrops[key.at].store(key.tag | now, std::memory_order_relaxed);
    if (LastDrop.load(std::memory_order_relaxed) != now) {
      LastDrop.store(now, std::memory_order_relaxed);
    }
  }
}

static bool droppedLately(const DropKey &key) {
  auto now = secondsNow();
  auto recent = [now](uint32_t when) {
    return static_cast<uint16_t>(now - static_cast<uint16_t>(when)) < kQuickSeconds;
  };

  // Most pages are read while nothing is being dropped, which one shared read finds out.
  if (!recent(LastDrop.load(std::memory_order_relaxed))) {
    return false;
  }

  auto entry = RecentDrops[key.at].load(std::memory_order_relaxed);
  return entry && ((entry & 0xffff0000) == key.tag) && recent(entry);
}

void countRefetch(const Pageset &pageset, size_t index) {
  if (droppedLately(dropKey(pageset, index))) {
    QuickRefetches.fetch_add(1, std::memory_order_relaxed);
  }
}

uint64_t faultReclaimCount() { return FaultReclaims.load(std::memory_order_relaxed); }

uint64_t setSimulatedShortage(uint64_t pages) {
  auto previous = SimulatedShortage.exchange(pages, std::memory_order_relaxed);

  // Evaluate now rather than waiting for the next sweep, since the caller is about to wait for the
  // level to change. No allocation reports a pretended shortage, so the sweep is woken here.
  evaluatePressure();
  wakeReclaimIfShort();
  return previous;
}

MemoryPressure memoryPressure() { return Level.load(std::memory_order_relaxed); }

bool endOverLimitProcess() {
  // The same reserve as killLargestProcess, for the same reason: this runs from a fault, the
  // teardown allocates, and an allocation failing inside a destructor terminates. See memory.md.
  MemoryReserve::Region reserve;

  auto process = currentProcess();

  // Already exiting, and its faults on the way to its trap return are no reason to end it again or
  // refuse them. exit() would be harmless, but the log line would repeat for every fault.
  if (process->getState() != Process::State::kRunning) {
    return false;
  }

  auto &space = process->addressSpace();
  DbgPrintf("Over its limit: ending process %llu (%s), which owns %llu page(s) against a limit "
            "of %llu",
            static_cast<unsigned long long>(process->getId()), process->getImageName().c_str(),
            static_cast<unsigned long long>(space.ownedPages()),
            static_cast<unsigned long long>(space.pageLimit()));

  // Not waited for: it is the faulting process itself. The fault fails, the handler ends the
  // thread, and the reaper does the rest.
  process->exit(signalledExitCode(kSignalNumberKill));
  return true;
}

bool killLargestProcess() {
  // Ending a process needs memory (the snapshot in Process::exit, the wait blocks below, and every
  // destructor in teardown), and this only runs after a fault was refused memory, so it needs the
  // reserve.
  MemoryReserve::Region reserve;

  // A process that is already exiting will not use freed memory. Its threads still fault on the way
  // out (the previous kill's victim often faults on its own code page), and without this check each
  // such fault would reach largest(), which skips the exiting victim and picks the next process.
  // That is how a runaway's dying faults used to end an unrelated service.
  if (currentProcess()->getState() != Process::State::kRunning) {
    return false;
  }

  auto victim = Process::largest();
  if (!victim) {
    return false;
  }

  // Chosen while running, but it may have ended since on another processor, and its teardown would
  // free the address space under a plain reference. Ending it again below does nothing then. The
  // reference is dropped before the wait, since the pages come back with the last one.
  uint64_t held = 0;
  if (auto space = victim->addressSpaceRef()) {
    held = space->ownedPages();
  }
  reportPrintf("Out of memory: ending process %llu (%s), which owns %llu page(s)",
               static_cast<unsigned long long>(victim->getId()), victim->getImageName().c_str(),
               static_cast<unsigned long long>(held));

  victim->exit(signalledExitCode(kSignalNumberKill));

  // The faulting process itself cannot wait for its own exit. The caller rethrows and the fault
  // handler ends it.
  if (victim.get() == currentProcess()) {
    return false;
  }

  // exit() only asks the threads to unwind; the pages come back once the reaper tears down the
  // address space, and retrying earlier would find the machine just as short. Bounded so a victim
  // that cannot finish does not take the faulting thread with it.
  victim->wait(kKillTimeout);
  return true;
}

size_t dropLazyPages(size_t wanted) {
  // Every process, from the first, with no cursor kept between calls: these pages are worth nothing
  // to any of them, so it does not matter whose go first, and a process with none costs one read.
  size_t freed = 0;
  uint64_t after = 0;
  while ((freed < wanted) && lazyPageCount()) {
    uint64_t next = 0;
    auto space = Process::nextRunningSpace(after, next);
    if (!space) {
      break;
    }

    after = next;
    if (space->lazyPages()) {
      freed += space->dropLazy(wanted - freed);
    }
  }

  return freed;
}

size_t compressPages(size_t wanted, size_t &fromPagesets) {
  fromPagesets = 0;
  if (!wanted) {
    return 0;
  }

  // Keep headroom for allocating compression-store pages and restoring compressed pages.
  // Severe shortages must use reclamation or process termination.
  if (shortOf(freePageCount()) < (LowWater / 2)) {
    return 0;
  }

  auto now = getMonotonicTicks();

  // The address spaces processors have loaded, whose processes count as running now. Read without
  // a lock: one changing meanwhile only makes the order a moment old.
  std::vector<physaddr_t> loaded;
  loaded.reserve(processorCount());
  for (unsigned number = 0; number < processorCount(); ++number) {
    loaded.push_back(__atomic_load_n(&pcb(number)->pageDirectory, __ATOMIC_RELAXED));
  }

  auto running = [&loaded, now](AddressSpace &space) {
    return (std::ranges::find(loaded, space.root()) != loaded.end()) ? now : space.lastRan();
  };

  // Every process's private memory and every anonymous pageset, in one order: the lowest band
  // first, the longest idle within it, and a process's own memory before a pageset ranked the
  // same. One with nothing new to take is left out. See kernel/memory/memory.md#process-bands.
  struct Candidate {
    AddressSpaceRef space;
    PagesetRef pageset;
    unsigned rank;
    uint64_t ran;
  };

  std::vector<AddressSpaceRef> spaces;
  Process::sweepSpaces(spaces);

  // Copied and the list's lock released, as in reclaimPages, because compressSome takes address
  // space locks to unmap pages.
  std::vector<PagesetRef> anonymous;
  compressibleCopy(anonymous);

  std::vector<Candidate> order;
  order.reserve(spaces.size() + anonymous.size());
  for (auto &space : spaces) {
    auto ran = running(*space);
    if (!space->spent(ran)) {
      auto rank = bandRank(space->band());
      order.push_back({std::move(space), nullptr, rank, ran});
    }
  }

  for (auto &pageset : anonymous) {
    unsigned rank = 0;
    uint64_t ran = 0;
    pageset->sweepOrder(loaded, now, rank, ran);
    if (!pageset->spent(ran)) {
      order.push_back({nullptr, std::move(pageset), rank, ran});
    }
  }

  std::ranges::stable_sort(order, [](const Candidate &left, const Candidate &right) {
    if (left.rank != right.rank) {
      return left.rank < right.rank;
    }

    if (left.ran != right.ran) {
      return left.ran < right.ran;
    }

    return left.space && !right.space;
  });

  size_t freed = 0;
  size_t budget = kSweepLook;
  for (const auto &candidate : order) {
    if (freed >= wanted) {
      break;
    }

    if (candidate.space) {
      if (budget) {
        freed += candidate.space->compressSome(wanted - freed, budget, now);
      }
      continue;
    }

    auto took = candidate.pageset->compressSome(wanted - freed, now);
    if (!took) {
      continue;
    }

    freed += took;
    fromPagesets += took;

    // Moved to the back, so that the next sweep starts with another pageset ranked the same.
    compressibleRotate(*candidate.pageset);
  }

  return freed;
}

uint64_t cacheLevel(std::span<const CachedFile> files, uint64_t wanted) {
  uint64_t total = 0;
  for (size_t count = 1; count <= files.size(); ++count) {
    total += files[count - 1].pages;
    auto next = (count < files.size()) ? files[count].pages : 0;
    if (total - count * next >= wanted) {
      return (total - wanted) / count;
    }
  }

  return 0;
}

uint64_t sweepClock() { return LowWater ? getMonotonicTicks() : 0; }

size_t reclaimPages(size_t wanted) {
  if (!wanted) {
    return 0;
  }

  // The step before killing, so memory is short here too: the vectors below are allocations
  // standing between the machine and a sweep that would free thousands of pages.
  MemoryReserve::Region reserve;

  // Copied and the lock released, because reclaimSome takes address space locks. Sized outside the
  // lock since a spinlock allows no allocation.
  std::vector<PagesetRef> cached;
  reclaimableCopy(cached);

  size_t freed = 0;
  auto take = [&freed, wanted](Pageset &pageset, uint64_t most) {
    auto took = pageset.reclaimSome(std::min<uint64_t>(wanted - freed, most));
    if (!took) {
      return;
    }

    freed += took;

    // Move it to the back so the next sweep starts elsewhere. A sweep stops once satisfied, so
    // otherwise only the front of the list would ever be reclaimed.
    reclaimableRotate(pageset);
  };

  // Memory a program offered first, since the program allowed it to be taken, whereas the kernel
  // filled the file cache on its own. Then files nothing maps, which no program has open.
  for (const auto &pageset : cached) {
    if (freed >= wanted) {
      return freed;
    }

    if (pageset->offered()) {
      take(*pageset, wanted);
    }
  }

  std::vector<CachedFile> files;
  files.reserve(cached.size());
  for (const auto &pageset : cached) {
    if (freed >= wanted) {
      return freed;
    }

    auto pages = pageset->cachedPages();
    if (pageset->offered() || !pages) {
      continue;
    }

    if (pageset->mapped()) {
      files.push_back({pages, pageset.get()});
    } else {
      take(*pageset, wanted);
    }
  }

  // Then the files holding the most, brought level with each other. A file read or written once
  // from end to end, such as one being copied or a virtual machine's disk, soon holds more than any
  // program or library, so it gives up its pages before they lose the ones they run from. Nothing
  // here knows which pages were used lately. A heap sort, for its stack; see createScatter.
  auto more = [](const CachedFile &left, const CachedFile &right) {
    return left.pages > right.pages;
  };
  std::ranges::make_heap(files, more);
  std::ranges::sort_heap(files, more);

  auto level = cacheLevel(files, wanted - freed);
  for (const auto &file : files) {
    if ((freed >= wanted) || (file.pages <= level)) {
      break;
    }

    take(*file.pageset, file.pages - level);
  }

  // Dirty pages count and cannot be taken, so that may have fallen short.
  for (const auto &file : files) {
    if (freed >= wanted) {
      break;
    }

    take(*file.pageset, wanted);
  }

  return freed;
}

void createReclaimer() {
  startCompressionClock();
  LowWater = freePageCount() / kLowWaterFraction;
  Shortage = Semaphore::create(0, 1);

  auto sweep = Thread::create(reclaimThread);

  // Below all request-driven work: reclaiming is background work, and a sweep that preempted a
  // fault would steal time from the thread it is trying to help.
  sweep->setPriority(Thread::Priority::kLow);
  sweep->start();
}
} // namespace desktop::kernel
