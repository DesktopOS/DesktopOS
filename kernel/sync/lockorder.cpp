/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Lock order checker, for kernels built with DBG
 *   Desktop Kernel Core Component
 *
 *   See kernel/lock-order.md.
 **********************************************************/
#ifdef DBG

#include "sync_int.h"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/sampling.h>

namespace desktop::kernel {

class LockOrder {
public:
  static void checkLevel(const Spinlock &lock);
  static void acquired(Spinlock &lock, Spinlock::Access access);
  static void released(const Spinlock &lock, Irql previous);
  static void selfTest();

private:
  static uint16_t classOf(Spinlock &lock);
};

namespace {

// Each is several times what the kernel uses; when one fills, the machine says which rather than
// letting the checker quietly stop checking.
constexpr unsigned kMaxClasses = 256;
constexpr unsigned kMaxEdges = 1024;
constexpr unsigned kClassWords = kMaxClasses / 64;

// Sized so that a name's first pointers find an empty slot within a few probes.
constexpr unsigned kNameSlots = 1021;

// How many return addresses to keep with an order the first time it is seen.
constexpr unsigned kEdgeFrames = 6;

// Set once a control block can be read.
std::atomic<bool> Started;

// Classes by number, from one: zero means a lock has not been given one yet.
const char *ClassNames[kMaxClasses];
unsigned ClassCount = 1;

// Each name pointer's class, so that finding the class of a freshly made lock is one hash, not a
// string comparison per class. Two copies of one literal have two pointers and share a class. A
// writer stores the value before publishing the key.
std::atomic<const char *> NameKeys[kNameSlots];
uint16_t NameValues[kNameSlots];

// Bit j of row i: class i has been held while class j was taken. Read without the lock, since a
// known order is the common case and needs nothing more done about it.
std::atomic<uint64_t> Follows[kMaxClasses][kClassWords];

// Where each order was first seen, for the report.
struct Edge {
  uint16_t from;
  uint16_t to;
  uint64_t frames[kEdgeFrames];
};
Edge Edges[kMaxEdges];
unsigned EdgeCount;

// Guards everything above that is not read lock-free.
//
// Not a Spinlock, which would report on itself. Taken at kHigh so that nothing can interrupt the
// holder: the checker runs inside every lock acquisition, at every level.
std::atomic<bool> GraphBusy;

class GraphRegion {
public:
  GraphRegion() : previous_(InterruptProtection::raise(Irql::kHigh)) {
    bool idle = false;
    while (!GraphBusy.compare_exchange_weak(idle, true, std::memory_order_acquire,
                                            std::memory_order_relaxed)) {
      idle = false;
      cpuRelax();
    }
  }

  ~GraphRegion() {
    GraphBusy.store(false, std::memory_order_release);
    InterruptProtection::lower(previous_);
  }

private:
  Irql previous_;
};

// While the self test runs, reports are counted instead of stopping the machine. A static buffer is
// enough for what panic prints, since the first report ends the machine.
unsigned Captured;
bool Capturing;
char Report[4096];
size_t ReportUsed;

void beginReport() {
  ReportUsed = 0;
  Report[0] = 0;
}

__attribute__((format(printf, 1, 2))) void append(const char *format, ...) {
  va_list arguments;
  va_start(arguments, format);
  auto written = vsnprintf(Report + ReportUsed, sizeof(Report) - ReportUsed, format, arguments);
  va_end(arguments);
  if (written > 0) {
    ReportUsed += std::min(static_cast<size_t>(written), sizeof(Report) - ReportUsed - 1);
  }
}

void appendHeld(const HeldLocks &held) {
  append("Held on this processor, oldest first:");
  for (unsigned index = 0; index < held.count; ++index) {
    auto classIndex = held.entries[index].classIndex;
    append(" \"%s\"", classIndex ? ClassNames[classIndex] : "?");
  }
  append(held.count ? "\n" : " nothing\n");
}

void finishReport() {
  if (Capturing) {
    ++Captured;
    return;
  }

  panic(Report);
}

void appendFrames(const uint64_t *frames, unsigned count) {
  for (unsigned index = 0; index < count && frames[index]; ++index) {
    append(" %p", reinterpret_cast<void *>(frames[index]));
  }
  append("\n");
}

// The return addresses of the calling code, from a walk of its frame records if it is on a thread's
// stack and otherwise only the nearest.
void captureFrames(uint64_t *frames, unsigned room) {
  auto framePointer = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
  if (auto *thread = currentThread()) {
    auto top = reinterpret_cast<uintptr_t>(thread->kernelStackTop());
    if ((framePointer >= top - Thread::kernelStackBytes()) && (framePointer < top)) {
      walkKernelFrames(framePointer, framePointer, top, frames, room);
      return;
    }
  }

  frames[0] = reinterpret_cast<uint64_t>(__builtin_return_address(0));
}

bool follows(unsigned from, unsigned to) {
  return Follows[from][to / 64].load(std::memory_order_relaxed) & (uint64_t{1} << (to % 64));
}

// Finds a chain of known orders from `start` to `goal`, filling `path` from `start` on and
// returning its length, or zero if there is none. Under the graph lock.
unsigned findPath(unsigned start, unsigned goal, uint16_t *path, unsigned room) {
  static uint16_t queue[kMaxClasses];
  static uint16_t parent[kMaxClasses];
  static uint64_t seen[kClassWords];

  memset(seen, 0, sizeof(seen));
  seen[start / 64] |= uint64_t{1} << (start % 64);
  parent[start] = 0;

  unsigned head = 0;
  unsigned tail = 0;
  queue[tail++] = static_cast<uint16_t>(start);
  while (head < tail) {
    auto at = queue[head++];
    for (unsigned word = 0; word < kClassWords; ++word) {
      auto next = Follows[at][word].load(std::memory_order_relaxed) & ~seen[word];
      seen[word] |= next;
      for (; next; next &= next - 1) {
        auto reached = word * 64 + static_cast<unsigned>(__builtin_ctzll(next));
        parent[reached] = at;
        if (reached == goal) {
          unsigned length = 0;
          for (auto step = reached; step != start; step = parent[step]) {
            ++length;
          }
          ++length;
          if (length > room) {
            return 0;
          }
          auto index = length;
          for (auto step = reached;; step = parent[step]) {
            path[--index] = static_cast<uint16_t>(step);
            if (step == start) {
              break;
            }
          }
          return length;
        }
        queue[tail++] = static_cast<uint16_t>(reached);
      }
    }
  }

  return 0;
}

const Edge *edgeBetween(unsigned from, unsigned to) {
  for (unsigned index = 0; index < EdgeCount; ++index) {
    if ((Edges[index].from == from) && (Edges[index].to == to)) {
      return &Edges[index];
    }
  }
  return nullptr;
}

// Reports `from` taken before `to` when a chain of orders already seen says the opposite.
void reportInversion(unsigned from, unsigned to, const uint16_t *path, unsigned length,
                     const HeldLocks &held) {
  beginReport();
  append("Lock order inversion on processor %u: taking \"%s\" while holding \"%s\"\n",
         currentPcb()->number, ClassNames[to], ClassNames[from]);
  append("The opposite order, as first seen:\n");
  for (unsigned step = 0; step + 1 < length; ++step) {
    append("  \"%s\" then \"%s\", at", ClassNames[path[step]], ClassNames[path[step + 1]]);
    if (auto *edge = edgeBetween(path[step], path[step + 1])) {
      appendFrames(edge->frames, kEdgeFrames);
    } else {
      append("\n");
    }
  }
  appendHeld(held);
  finishReport();
}

// Records that `from` was held while `to` was taken, reporting it if that closes a cycle.
void recordOrder(unsigned from, unsigned to, const HeldLocks &held) {
  GraphRegion region;
  if (follows(from, to)) {
    return;
  }

  uint16_t path[kMaxClasses];
  auto length = findPath(to, from, path, kMaxClasses);
  if (length) {
    reportInversion(from, to, path, length, held);
  }

  if (EdgeCount == kMaxEdges) {
    panic("Lock order checker: more orders than kMaxEdges");
  }

  auto &edge = Edges[EdgeCount++];
  edge.from = static_cast<uint16_t>(from);
  edge.to = static_cast<uint16_t>(to);
  captureFrames(edge.frames, kEdgeFrames);
  Follows[from][to / 64].fetch_or(uint64_t{1} << (to % 64), std::memory_order_relaxed);
}

void reportNested(const Spinlock &lock, const char *name, bool same, const HeldLocks &held) {
  beginReport();
  append("%s \"%s\" (%p) on processor %u, which holds %s\n",
         same ? "Recursive acquisition of" : "Nested acquisition of two locks of class", name,
         static_cast<const void *>(&lock), currentPcb()->number,
         same ? "it already" : "another of that class");
  appendHeld(held);
  finishReport();
}
} // namespace

uint16_t LockOrder::classOf(Spinlock &lock) {
  if (lock.classIndex_) {
    return lock.classIndex_;
  }

  // Lock-free for a name seen before, which is all but the first of each.
  auto key = reinterpret_cast<uintptr_t>(lock.className_);
  auto start = static_cast<unsigned>((key >> 3) % kNameSlots);
  for (unsigned probe = 0; probe < kNameSlots; ++probe) {
    auto slot = (start + probe) % kNameSlots;
    auto *seen = NameKeys[slot].load(std::memory_order_acquire);
    if (seen == lock.className_) {
      lock.classIndex_ = NameValues[slot];
      return lock.classIndex_;
    }
    if (!seen) {
      break;
    }
  }

  GraphRegion region;

  unsigned classIndex = 0;
  for (unsigned index = 1; index < ClassCount; ++index) {
    if (!strcmp(ClassNames[index], lock.className_)) {
      classIndex = index;
      break;
    }
  }

  if (!classIndex) {
    if (ClassCount == kMaxClasses) {
      panic("Lock order checker: more lock classes than kMaxClasses");
    }
    classIndex = ClassCount++;
    ClassNames[classIndex] = lock.className_;
  }

  for (unsigned probe = 0; probe < kNameSlots; ++probe) {
    auto slot = (start + probe) % kNameSlots;
    auto *seen = NameKeys[slot].load(std::memory_order_relaxed);
    if (seen == lock.className_) {
      break;
    }
    if (!seen) {
      NameValues[slot] = static_cast<uint16_t>(classIndex);
      NameKeys[slot].store(lock.className_, std::memory_order_release);
      break;
    }
  }

  lock.classIndex_ = static_cast<uint16_t>(classIndex);
  return lock.classIndex_;
}

// Before the raise, whose panic could not say which lock it was.
void LockOrder::checkLevel(const Spinlock &lock) {
  if (!Started.load(std::memory_order_relaxed)) {
    return;
  }

  auto current = getIrql();
  if (lock.requiredIrql_ >= current) {
    return;
  }

  beginReport();
  append("Taking lock \"%s\" of level %u at level %u, which it cannot protect against\n",
         lock.className_, static_cast<unsigned>(lock.requiredIrql_),
         static_cast<unsigned>(current));
  appendHeld(currentPcb()->heldLocks);
  // Not capturable: the raise that follows would panic anyway.
  panic(Report);
}

void LockOrder::acquired(Spinlock &lock, Spinlock::Access access) {
  if (!Started.load(std::memory_order_relaxed)) {
    return;
  }

  auto &held = currentPcb()->heldLocks;
  auto classIndex = classOf(lock);

  // From the newest down, and only at this lock's own level. Lower-level locks cannot be part of an
  // inversion with it: taking them back while holding it would fall in level, which never happens.
  // That is also why an interrupt, whose level is above everything it interrupted, sees nothing of
  // what it interrupted here.
  auto count = held.count;
  for (unsigned index = count; index-- > 0;) {
    const auto &entry = held.entries[index];
    if (entry.level < lock.requiredIrql_) {
      break;
    }

    if (entry.lock == &lock) {
      // Readers do not exclude one another, and this lock does not hold back a reader for a waiting
      // writer, so a shared hold taken twice cannot wait on itself.
      if (!entry.shared || (access != Spinlock::Access::kShared)) {
        reportNested(lock, lock.className_, true, held);
      }
    } else if (entry.classIndex == classIndex) {
      reportNested(lock, lock.className_, false, held);
    } else if (!follows(entry.classIndex, classIndex)) {
      recordOrder(entry.classIndex, classIndex, held);
    }
  }

  if (count == HeldLocks::kCapacity) {
    panic("Lock order checker: more locks held than HeldLocks::kCapacity");
  }

  // Written before and after the count. An interrupt landing between the first write and the count
  // uses this same slot, and zeroes it on leaving; one landing after the count finds either this
  // entry or zero, and zero ends its walk.
  HeldLock entry{&lock, classIndex, lock.requiredIrql_, access == Spinlock::Access::kShared};
  held.entries[count] = entry;
  __atomic_signal_fence(__ATOMIC_SEQ_CST);
  held.count = count + 1;
  __atomic_signal_fence(__ATOMIC_SEQ_CST);
  held.entries[count] = entry;
}

void LockOrder::released(const Spinlock &lock, Irql previous) {
  if (!Started.load(std::memory_order_relaxed)) {
    return;
  }

  auto &held = currentPcb()->heldLocks;
  auto count = held.count;

  unsigned found = count;
  for (unsigned index = count; index-- > 0;) {
    if (held.entries[index].lock == &lock) {
      found = index;
      break;
    }
  }

  if (found == count) {
    beginReport();
    append("Releasing lock \"%s\" (%p), which processor %u does not hold\n", lock.className_,
           static_cast<const void *>(&lock), currentPcb()->number);
    appendHeld(held);
    finishReport();
    return;
  }

  // Everything above slides down over the released entry. The top slot is cleared before the count
  // falls, so that nothing an interrupt can read past the count is ever stale.
  for (unsigned index = found; index + 1 < count; ++index) {
    held.entries[index] = held.entries[index + 1];
  }
  held.entries[count - 1] = HeldLock{};
  __atomic_signal_fence(__ATOMIC_SEQ_CST);
  held.count = count - 1;

  if ((held.count > 0) && (previous < held.entries[held.count - 1].level)) {
    beginReport();
    append("Releasing lock \"%s\" lowers this processor to level %u while it holds a lock of level "
           "%u\n",
           lock.className_, static_cast<unsigned>(previous),
           static_cast<unsigned>(held.entries[held.count - 1].level));
    appendHeld(held);
    finishReport();
  }
}

void lockOrderStart() { Started.store(true, std::memory_order_relaxed); }

void lockOrderCheckLevel(const Spinlock &lock) { LockOrder::checkLevel(lock); }
void lockOrderAcquired(Spinlock &lock, Spinlock::Access access) {
  LockOrder::acquired(lock, access);
}
void lockOrderReleased(const Spinlock &lock, Irql previous) { LockOrder::released(lock, previous); }

void LockOrder::selfTest() {
  auto expect = [](unsigned reports, const char *what) {
    if (Captured != reports) {
      panic(what);
    }
    Captured = 0;
  };

  Capturing = true;
  Captured = 0;

  Spinlock first{"lock order test: first"};
  Spinlock second{"lock order test: second"};
  Spinlock third{"lock order test: third"};
  Spinlock independent{"lock order test: independent"};

  // Establishes first -> second -> third.
  {
    Spinlock::Region one(first);
    Spinlock::Region two(second);
  }
  {
    Spinlock::Region two(second);
    Spinlock::Region three(third);
  }
  expect(0, "Lock order checker reported a consistent order");

  // Taking them again the same way, and alongside an unrelated class, says nothing new.
  {
    Spinlock::Region one(first);
    Spinlock::Region two(second);
    Spinlock::Region other(independent);
  }
  expect(0, "Lock order checker reported an order it had seen");

  // The direct inversion, and only the first time.
  {
    Spinlock::Region two(second);
    Spinlock::Region one(first);
  }
  expect(1, "Lock order checker missed a direct inversion");
  {
    Spinlock::Region two(second);
    Spinlock::Region one(first);
  }
  expect(0, "Lock order checker reported one inversion twice");

  // Through a chain: first -> second -> third, against third -> first. Fresh classes, since the
  // inversion above is now a known order and joins the graph.
  Spinlock a{"lock order test: a"};
  Spinlock b{"lock order test: b"};
  Spinlock c{"lock order test: c"};
  {
    Spinlock::Region one(a);
    Spinlock::Region two(b);
  }
  {
    Spinlock::Region one(b);
    Spinlock::Region two(c);
  }
  expect(0, "Lock order checker reported a consistent chain");
  {
    Spinlock::Region one(c);
    Spinlock::Region two(a);
  }
  expect(1, "Lock order checker missed an inversion through a chain");

  // Two locks of one class, nested with no order to say which is first.
  Spinlock left{"lock order test: paired"};
  Spinlock right{"lock order test: paired"};
  {
    Spinlock::Region one(left);
    Spinlock::Region two(right);
  }
  expect(1, "Lock order checker missed a nesting within a class");

  // A level above: the order against a lower-level lock never counts, whichever comes first, since
  // falling in level panics by itself and rising in level cannot deadlock.
  Spinlock low{"lock order test: low", Irql::kDispatch};
  Spinlock high{"lock order test: high", Irql::kDevice};
  {
    Spinlock::Region one(low);
    Spinlock::Region two(high);
  }
  expect(0, "Lock order checker recorded an order across levels");

  // Releasing out of order drops the level below a lock still held.
  {
    auto outer = low.acquire();
    auto inner = high.acquire();
    low.release(inner);
    expect(1, "Lock order checker missed a release that dropped the level");
    high.release(outer);
  }

  Capturing = false;
}

void lockOrderSelfTest() { LockOrder::selfTest(); }
} // namespace desktop::kernel
#endif
