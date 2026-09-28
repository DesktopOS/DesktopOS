/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU submissions
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "context.h"
#include "ring.h"

#include <array>
#include <cstdint>
#include <deque>

namespace desktop::amdgpu {

// Runs contexts' indirect buffers on one kernel ring and reports their completion on each context's
// progress page, as drivers/gpu-proposal.md's submission step describes. A submission flushes its
// VMID's translations first if the context's page tables changed since this ring last flushed that
// VMID; each ring tracks this for itself, so a change is never missed by a ring whose work may run
// before another ring's flush. Completion comes from the ring's own fence, which the ring writes to
// the carve-out; retire() reads it when the ring's end-of-pipe interrupt arrives.
class Submitter {
public:
  // `engine` is the invalidation engine this ring's flushes use on the contexts' hub.
  Submitter(CommandRing &ring, uint32_t engine) : ring_(ring), engine_(engine) {}

  enum class Refused { kNone, kTimeline, kUnmapped, kSize };

  struct Submitted {
    Refused refused = Refused::kNone;
    // The submission's sequence on its timeline, when not refused.
    uint32_t sequence = 0;
    // Whether the ring flushed the VMID's translations first.
    bool flushed = false;
  };

  // Runs the `dwords` dwords at `address` in `context`'s VMID, reporting completion as the next
  // sequence on `timeline`. Refused if the timeline is out of range, the buffer is empty, too large
  // or unaligned, or it is not within one of the context's mappings.
  Submitted submit(Context &context, uint32_t timeline, uint64_t address, uint32_t dwords);

  // Publishes every submission whose fence the ring has written. The context of each still waiting
  // must outlive it.
  void retire();

  // Has the next submission in `vmid` flush it whether or not its tables changed.
  void forget(uint32_t vmid) { flushed_[vmid] = 0; }

  // Submissions not yet retired.
  size_t pending() const { return pending_.size(); }

private:
  struct Pending {
    uint32_t fence;
    Context *context;
    uint32_t timeline;
    uint32_t sequence;
  };

  CommandRing &ring_;
  uint32_t engine_;
  // The context generation this ring last flushed each VMID at; zero is never a generation.
  std::array<uint64_t, 16> flushed_{};
  std::deque<Pending> pending_;
};
} // namespace desktop::amdgpu
