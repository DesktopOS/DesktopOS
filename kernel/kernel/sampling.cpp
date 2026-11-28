/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Sampling profiler
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/context.h>
#include <kernel/address_space.h>
#include <kernel/kernel.h>
#include <kernel/layout.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/sampling.h>
#include <kernel/trace.h>
#include <kernel/user_walk.h>

// See kernel/include/kernel/sampling.h and library/trace.md#sampling.
namespace desktop::kernel {
namespace {

// Microseconds between samples of a busy processor: a thousand a second.
constexpr uint64_t kSamplePeriod = 1000;

// The furthest one frame record may lie above the one before it. Further is taken for a chain the
// walk has lost, such as a frame pointer some code used as an ordinary register, rather than a
// frame that large.
constexpr uintptr_t kMaxFrameBytes = 1024 * 1024;

// The physical page holding a page of the loaded user address space, read through the direct map,
// or null if it is not mapped readable to the program.
//
// At timer level, so it takes no lock and cannot fault. Another processor can unmap the page or
// free a table while this reads, since the lock that prevents it cannot be taken here, so what it
// returns can be a page now used for something else. That makes a sample wrong, never the kernel:
// every physical address is checked against the page database before it is read, so a read
// reaches only memory, never a device or a hole in the direct map.
const uint8_t *userPage(physaddr_t root, uintptr_t page) {
  auto table = root;

  for (int level = 4; level >= 1; --level) {
    if (!isPhysicalMemory(table)) {
      return nullptr;
    }

    const auto *entries = static_cast<const Pte *>(physicalAddressToVirtual(table));
    Pte entry;
    __atomic_load(&entries[(page / levelSpan(level)) % 512], &entry, __ATOMIC_RELAXED);

    if (level == 1) {
      if (!entry.present() || !entry.user() || !isPhysicalMemory(entry.physicalAddress())) {
        return nullptr;
      }

      return static_cast<const uint8_t *>(physicalAddressToVirtual(entry.physicalAddress()));
    }

    if (!entry.table()) {
      return nullptr;
    }

    table = entry.physicalAddress();
  }

  return nullptr;
}

// Reads words of the loaded user address space for a walk, keeping the last page it found, since a
// walk mostly stays within a page or two of stack.
class UserReader {
public:
  explicit UserReader(physaddr_t root) : root_(root) {}

  bool operator()(uintptr_t address, uint64_t &value) {
    if ((address % sizeof(uint64_t)) || (address >= kUserAddressLimit)) {
      return false;
    }

    auto page = address & ~uintptr_t{kPageSize - 1};
    if (page != page_) {
      page_ = page;
      mapped_ = userPage(root_, page);
    }

    if (!mapped_) {
      return false;
    }

    value = __atomic_load_n(reinterpret_cast<const uint64_t *>(mapped_ + (address - page)),
                            __ATOMIC_RELAXED);
    return true;
  }

private:
  physaddr_t root_;
  uintptr_t page_ = 1;
  const uint8_t *mapped_ = nullptr;
};

// Reads words of a kernel stack the walk has already bounded, which is committed throughout.
bool readKernel(uintptr_t address, uint64_t &value) {
  value = *reinterpret_cast<const uint64_t *>(address);
  return true;
}

// Follows the chain of frame records from `framePointer`, appending each return address to `into`,
// and returns how many it appended. With `repeats`, a return address the same as the last appended
// is counted there instead of appended, so a recursion takes one entry however deep it went, and
// the walk goes on to the callers that began it.
//
// Both ports keep the same record, the caller's frame pointer and then the return address, since
// every function has one (library/trace.md#frame-records). The walk stops where the chain ends with
// a zero, or where it stops climbing or leaves [low, high): a record below the stack pointer, past
// the stack's top, or implausibly far above the last is not one.
template <typename Read>
size_t walk(uintptr_t framePointer, uintptr_t low, uintptr_t high, Read &&read, uint64_t *into,
            size_t room, uint32_t *repeats = nullptr) {
  size_t count = 0;
  auto floor = low;

  while (room) {
    if ((framePointer < floor) || (framePointer - floor > kMaxFrameBytes) ||
        (framePointer % sizeof(uint64_t)) || (high - 2 * sizeof(uint64_t) < framePointer)) {
      break;
    }

    uint64_t caller = 0;
    uint64_t returnAddress = 0;
    if (!read(framePointer, caller) || !read(framePointer + sizeof(uint64_t), returnAddress) ||
        !returnAddress) {
      break;
    }

    if (repeats && count && (into[count - 1] == returnAddress)) {
      ++repeats[count - 1];
    } else if (count == room) {
      break;
    } else {
      if (repeats) {
        repeats[count] = 1;
      }
      into[count++] = returnAddress;
    }

    // The caller's record lies above this one, so the next must be strictly higher.
    floor = framePointer + 2 * sizeof(uint64_t);
    framePointer = caller;
  }

  return count;
}

// Records a sample of `thread` from the frames in `stack`, which holds `count`, followed by the
// program's frames from `user` if it is given: the walk of the program's stack, whose program
// counter the caller has already put in `stack`. The loaded address space is the thread's, since
// the processor is on its stack.
//
// The kernel's frames are recorded as Kernel.dbg names them (kernelLinkAddress), so a trace reads
// against it whatever the slide and gives it away to nothing that reads the trace.
void record(Thread &thread, uint64_t now, uint64_t *stack, size_t count, const TrapFrame *user) {
  for (size_t index = 0; index < count; ++index) {
    stack[index] = kernelLinkAddress(stack[index]);
  }

  if (user) {
    auto at = locateFrame(*user);
    count += walk(at.framePointer, at.stackPointer, kUserAddressLimit,
                  UserReader(currentPcb()->pageDirectory), stack + count, kMaxTraceValues - count);
  }

  traceRecord(TraceKind::kSample, TraceCategory::kSample, nullptr, thread.getId(),
              thread.process()->getId(), now, stack, count);
}

// Records what `frame` interrupted on this processor, which is running `thread`.
void sample(const TrapFrame &frame, Thread &thread, uint64_t now) {
  uint64_t stack[kMaxTraceValues];
  size_t count = 0;

  auto where = locateFrame(frame);
  stack[count++] = where.pc;

  const TrapFrame *user = where.user ? &frame : nullptr;

  if (!where.user) {
    // The kernel's frames are on the thread's kernel stack, above the trap frame. Between the
    // scheduler choosing a thread and changing stacks, the processor is still on the stack of the
    // one it is leaving, and nothing past the program counter can be attributed to either.
    auto top = reinterpret_cast<uintptr_t>(thread.kernelStackTop());
    auto trap = reinterpret_cast<uintptr_t>(&frame);
    if ((trap >= top - Thread::kernelStackBytes()) && (trap < top)) {
      count += walk(where.framePointer, where.stackPointer, top, readKernel, stack + count,
                    kMaxTraceValues - count);

      // Then the program's frames, for a thread in a system call or fault. A kernel thread has
      // none.
      user = thread.userFrame();
      if (user && (count < kMaxTraceValues)) {
        stack[count++] = locateFrame(*user).pc;
      }
    }
  }

  record(thread, now, stack, count, user);
}

// Records `thread`, which is giving up this processor, as it switches: the kernel's frames from the
// frame record at `framePointer`, which is samplingSwitch's, so the innermost is the scheduler that
// called it, then the program's for a thread in a system call or fault. Nothing is recorded if the
// processor is not on the thread's kernel stack, since none of what it is on is the thread's.
void sampleSwitching(Thread &thread, uintptr_t framePointer, uint64_t now) {
  auto top = reinterpret_cast<uintptr_t>(thread.kernelStackTop());
  if ((framePointer < top - Thread::kernelStackBytes()) || (framePointer >= top)) {
    return;
  }

  uint64_t stack[kMaxTraceValues];
  auto count = walk(framePointer, framePointer, top, readKernel, stack, kMaxTraceValues);
  if (!count) {
    return;
  }

  const auto *user = thread.userFrame();
  if (user && (count < kMaxTraceValues)) {
    stack[count++] = locateFrame(*user).pc;
  }

  record(thread, now, stack, count, user);
}

// Run on every processor when sampling starts. A processor running a thread starts sampling now,
// since one that never idles would otherwise not start until it did.
void arm(void *) {
  auto *pcb = currentPcb();
  if ((pcb->currentThread == pcb->idleThread.get()) || pcb->sampleDue) {
    return;
  }

  pcb->sampleDue = getMonotonicTicks() + kSamplePeriod;
  requestPreemption(pcb->sampleDue);
}
} // namespace

size_t walkKernelFrames(uintptr_t framePointer, uintptr_t low, uintptr_t high, uint64_t *into,
                        size_t room, uint32_t *repeats) {
  return walk(framePointer, low, high, readKernel, into, room, repeats);
}

void startSampling() {
  ipiCall(arm);

  // The objects already placed. Those placed from now on are recorded as they are labelled.
  uint64_t id = 0;
  while (auto space = Process::nextRunningSpace(id, id)) {
    space->traceImages();
  }
}

// Not inlined, so its frame record is its own and a sample taken here starts at its caller.
[[gnu::noinline]] void samplingSwitch(bool wasIdle, bool toIdle, uint64_t now) {
  auto *pcb = currentPcb();
  auto overdue = [pcb, now] { return pcb->sampleDue && (now >= pcb->sampleDue); };

  // A switch between threads with no sample owed, nearly every switch, has nothing to do. Read
  // below timer level, so the timer may take the sample before the region below begins, which the
  // second look then finds.
  if ((wasIdle == toIdle) && !overdue()) {
    return;
  }

  // Above timer level, so neither the timer nor arm can run on this processor partway through.
  InterruptProtection::Region protection(Irql::kIpi);

  // A sample belongs to the thread running when it came due. One whose interrupt has not arrived by
  // the time that thread gives up the processor, held off by the thread's own masked path into the
  // switch or by a late timer, is taken here for it, with the switch's stack; left for the
  // interrupt, it would land on the next thread, or be lost if the processor went idle.
  if (!wasIdle && overdue()) {
    withdrawPreemption(pcb->sampleDue);
    pcb->sampleDue = 0;
    if (traceEnabled(TraceCategory::kSample)) {
      sampleSwitching(*pcb->currentThread, reinterpret_cast<uintptr_t>(__builtin_frame_address(0)),
                      now);
    }
  }

  // The period counts busy time, carried across idle, so a thread that runs briefly and sleeps is
  // sampled in proportion to its running time: one that runs for 50 µs at a time is sampled in one
  // run of twenty. A deadline reset on each wake would never come due within a run shorter than the
  // period.
  if (toIdle) {
    if (pcb->sampleDue) {
      withdrawPreemption(pcb->sampleDue);
      pcb->sampleLeft = pcb->sampleDue - now;
      pcb->sampleDue = 0;
    }
    return;
  }

  if (!pcb->sampleDue && traceEnabled(TraceCategory::kSample)) {
    pcb->sampleDue = now + (pcb->sampleLeft ? pcb->sampleLeft : kSamplePeriod);
    pcb->sampleLeft = 0;
    requestPreemption(pcb->sampleDue);
  }
}

uint64_t samplingTimer(const TrapFrame &frame, uint64_t now) {
  auto *pcb = currentPcb();
  auto *thread = pcb->currentThread;

  // Turned off, or a timer that fired for something else while idle.
  if (!traceEnabled(TraceCategory::kSample) || !thread || (thread == pcb->idleThread.get())) {
    pcb->sampleDue = 0;
    return kNoDeadline;
  }

  if (!pcb->sampleDue) {
    pcb->sampleDue = now + kSamplePeriod;
  } else if (now >= pcb->sampleDue) {
    sample(frame, *thread, now);

    // From now rather than from when it was due, so a processor that held interrupts off for a
    // while takes one late sample rather than several at once.
    pcb->sampleDue = now + kSamplePeriod;
  }

  return pcb->sampleDue;
}
} // namespace desktop::kernel
