/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU submissions
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "context.h"
#include "ring.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::amdgpu {

// Runs contexts' indirect buffers on one kernel ring and reports their completion on each context's
// progress page. A submission flushes its VMID's translations first if the context's page tables
// changed since this ring last flushed that VMID; each ring tracks this for itself, so a change is
// never missed by a ring whose work may run before another ring's flush. Completion comes from the
// ring's own fence, which the ring writes to the carve-out; retire() reads it when the ring's
// end-of-pipe interrupt arrives.
//
// The ring holds only so much: a submission is refused with kFull until retire() has freed the
// space it needs, and the caller waits for that.
class Submitter {
public:
  // `hub` is the memory hub the ring reaches memory through, and `engine` the invalidation engine
  // its flushes use there. Everything the ring holds when this is made has already run.
  Submitter(CommandRing &ring, MemoryHub &hub, uint32_t engine)
      : ring_(ring), hub_(hub), engine_(engine), retiredPointer_(ring.writePointer()) {}

  // kUnavailable: the context's VMID does not translate through the ring's hub, or the ring's
  // engine could not be woken. kUnflushed: the hub did not acknowledge the processor's flush of
  // the VMID (see flushFromProcessor).
  enum class Refused { kNone, kTimeline, kUnmapped, kSize, kFull, kUnavailable, kUnflushed };

  // What a refusal means, for the log.
  static const char *describe(Refused refused);

  struct Submitted {
    Refused refused = Refused::kNone;
    // The submission's sequence on its timeline, when not refused.
    uint32_t sequence = 0;
    // Whether the ring flushed the VMID's translations first.
    bool flushed = false;
  };

  // Whether a submission of `buffers` indirect buffers would fit now.
  bool hasRoom(size_t buffers) const;

  // Runs `buffers` in order in `context`'s VMID, reporting completion as the next sequence on
  // `timeline`, and calls `retired`, if given, when it completes, before the progress page says so.
  // Refused if the timeline is out of range, there are no buffers or more than
  // kMaxIndirectBuffers, one is empty, too large or unaligned or lies outside every one of the
  // context's mappings, or the ring has no room.
  Submitted submit(Context &context, uint32_t timeline, std::span<const IndirectBuffer> buffers,
                   std::function<void()> retired = {});

  // While the device is suspended or being reset: hasRoom answers false, so callers wait, until
  // release(). The ring is not counted idle meanwhile.
  void hold() {
    held_ = true;
    idleSince_.reset();
  }
  void release() { held_ = false; }
  bool held() const { return held_; }

  // The ring has stopped and will be started again from empty, as for a suspend or a reset: what
  // its fence says has completed is retired, and the rest will never run. Their contexts are lost,
  // and the submissions count as finished (Context::abandon), so their memory can go. Call before
  // the ring restarts, whose fence then reads as if everything handed out had completed. Returns
  // how many were dropped.
  size_t drop();

  // The ring was started again from empty, as after waking or a reset: all of it is free, and each
  // VMID is flushed before its next submission. Anything still pending is dropped as by drop, less
  // the retiring. Returns how many there were.
  size_t restarted();

  // Called after each accepted submission, such as to start watching for one that never completes.
  void onSubmit(std::function<void()> submitted) { submitted_ = std::move(submitted); }

  // Called once a submission has been accepted and before the ring is given it, to make sure the
  // ring's engine is running. If it returns false, the submission is refused (kUnavailable).
  void onWake(std::function<bool()> wake) { wake_ = std::move(wake); }

  // Called when the last pending submission retires or is dropped, leaving the ring with nothing
  // outstanding.
  void onIdle(std::function<void()> idle) { idle_ = std::move(idle); }

  // Has the processor flush a VMID's translations, through the hub's registers, before giving the
  // ring a submission that needs it, rather than the ring itself. For a ring whose engine cannot
  // write the hub's registers: the video engine's never finished a register command on the
  // laptop. A flush the hub does not acknowledge refuses the submission (kUnflushed).
  void flushFromProcessor() { processorFlushes_ = true; }

  // Publishes every submission whose fence the ring has written. The context of each still waiting
  // must outlive it.
  void retire();

  // Submissions not yet retired, in all or of one context.
  size_t pending() const { return pending_.size(); }
  size_t pending(const Context &context) const;

  // How long the ring has had submissions pending without retiring any: since the oldest was
  // submitted, or since the last retirement if that was later. Zero with none pending.
  std::chrono::steady_clock::duration stalled() const;

  // The context of the oldest submission still pending, or null.
  Context *oldest() const { return pending_.empty() ? nullptr : pending_.front().context; }

  // The oldest submission still pending, once it has waited longer than `limit`. Each submission
  // is reported once, so a stuck ring is described when it stops rather than every time it is
  // looked at.
  struct Overdue {
    uint32_t fence;
    uint32_t completed;
    uint32_t timeline;
    uint32_t sequence;
    size_t pending;
    std::chrono::steady_clock::duration waited;
    const Context *context;
    std::vector<IndirectBuffer> buffers;
  };
  std::optional<Overdue> overdue(std::chrono::steady_clock::duration limit);

  // How many stretches the ring sat empty, in total and by length: under 0.1, 0.5, 1, 2, 5, 10 and
  // 20 ms, and longer.
  static constexpr size_t kIdleLengths = 8;
  struct IdleTimes {
    uint64_t count = 0;
    uint64_t microseconds = 0;
    std::array<uint64_t, kIdleLengths> lengths{};
  };
  // How many submissions a program made and how long they held the ring, each from reaching its
  // head to retiring.
  struct WorkTimes {
    uint64_t submissions = 0;
    uint64_t microseconds = 0;
  };

  // Since the ring was made: the stretches it sat empty, by the owner (Context::owner) of the work
  // that ran last and then of the submission that ended the stretch, and each owner's work. A
  // stretch is counted when it ends; one spanning a hold() is not counted.
  using Idle = std::map<std::string, std::map<std::string, IdleTimes, std::less<>>, std::less<>>;
  const Idle &idle() const { return idleTimes_; }
  const std::map<std::string, WorkTimes, std::less<>> &work() const { return workTimes_; }

  // How long the ring has been empty, and the owner of the work that ran last, or nothing while it
  // holds work or has not run any since it was made or held.
  struct IdleNow {
    std::chrono::steady_clock::duration since;
    const std::string *after;
  };
  std::optional<IdleNow> idleNow() const;

private:
  // Loses and abandons every pending submission, as drop and restarted do.
  size_t abandon();

  struct Pending {
    uint32_t fence;
    Context *context;
    uint32_t timeline;
    uint32_t sequence;
    // The ring's write pointer after the submission, which the CP has consumed once it completes.
    uint64_t end;
    std::function<void()> retired;
    std::chrono::steady_clock::time_point submitted;
    std::vector<IndirectBuffer> buffers;
  };

  CommandRing &ring_;
  MemoryHub &hub_;
  uint32_t engine_;
  // The context generation this ring last flushed each VMID at; zero is never a generation.
  std::array<uint64_t, 16> flushed_{};
  bool processorFlushes_ = false;
  std::deque<Pending> pending_;
  // Where the CP has certainly read up to: the end of the last retired submission.
  uint64_t retiredPointer_;
  // When a submission last retired.
  std::chrono::steady_clock::time_point lastRetired_;
  std::optional<uint32_t> reported_;
  std::function<void()> submitted_;
  std::function<bool()> wake_;
  std::function<void()> idle_;
  bool held_ = false;

  // What idle() and work() give, and when the ring last emptied, after whose work.
  Idle idleTimes_;
  std::map<std::string, WorkTimes, std::less<>> workTimes_;
  std::optional<std::chrono::steady_clock::time_point> idleSince_;
  std::string idleAfter_;
};
} // namespace desktop::amdgpu
