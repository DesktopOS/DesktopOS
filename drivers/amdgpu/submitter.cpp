/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU submissions
 *   Desktop Drivers
 **********************************************************/
#include "submitter.h"

#include <algorithm>
#include <iterator>

namespace desktop::amdgpu {
namespace {

// Where each of IdleTimes::lengths ends, in microseconds; the last has no end.
constexpr uint64_t kIdleLengthEnds[Submitter::kIdleLengths - 1] = {100,  500,   1000, 2000,
                                                                   5000, 10000, 20000};

uint64_t microseconds(std::chrono::steady_clock::duration duration) {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::microseconds>(duration).count());
}

// The entry for `key`, made if there is none, without making a string to look it up.
template <typename Map> typename Map::mapped_type &entry(Map &map, std::string_view key) {
  auto found = map.find(key);
  if (found == map.end()) {
    found = map.emplace(std::string(key), typename Map::mapped_type{}).first;
  }
  return found->second;
}
} // namespace

const char *Submitter::describe(Refused refused) {
  switch (refused) {
  case Refused::kNone:
    return "accepted";
  case Refused::kTimeline:
    return "its timeline is out of range";
  case Refused::kUnmapped:
    return "an indirect buffer lies outside the context's mappings";
  case Refused::kSize:
    return "it has no indirect buffers or too many, or one is empty, too large or unaligned";
  case Refused::kFull:
    return "the ring has no room";
  case Refused::kUnavailable:
    return "the context does not reach the ring's hub, or the ring's engine could not be woken";
  case Refused::kUnflushed:
    return "the hub did not acknowledge the processor's flush of the context's VMID";
  }
  return "unknown";
}

bool Submitter::hasRoom(size_t buffers) const {
  if (held_) {
    return false;
  }
  // Everything after the last retired submission may still be unread, so a new one must fit in
  // what that leaves of the ring.
  auto used = ring_.writePointer() - retiredPointer_;
  return used + ring_.submissionDwords(buffers) <= ring_.capacity();
}

Submitter::Submitted Submitter::submit(Context &context, uint32_t timeline,
                                       std::span<const IndirectBuffer> buffers,
                                       std::function<void()> retired) {
  if (!timeline || (timeline >= DESKTOP_GPU_MAX_TIMELINES)) {
    return {.refused = Refused::kTimeline};
  }
  if (buffers.empty() || (buffers.size() > kMaxIndirectBuffers)) {
    return {.refused = Refused::kSize};
  }
  for (const auto &buffer : buffers) {
    if (!buffer.dwords || (buffer.dwords > pm4::kIndirectBufferMaxDwords) || (buffer.address % 4)) {
      return {.refused = Refused::kSize};
    }
    if (!context.mapped(buffer.address, uint64_t{buffer.dwords} * 4)) {
      return {.refused = Refused::kUnmapped};
    }
  }
  if (!context.on(hub_)) {
    return {.refused = Refused::kUnavailable};
  }
  if (!hasRoom(buffers.size())) {
    return {.refused = Refused::kFull};
  }
  if (wake_ && !wake_()) {
    return {.refused = Refused::kUnavailable};
  }

  Submission submission{.vmid = context.vmid(), .buffers = buffers};
  auto &flushed = flushed_[context.vmid()];
  auto flushing = flushed != context.generation();
  if (flushing && processorFlushes_) {
    if (!hub_.flush(context.vmid())) {
      return {.refused = Refused::kUnflushed};
    }
  } else if (flushing) {
    submission.flush = hub_.ringFlush(context.vmid(), context.root(), engine_);
  }
  if (flushing) {
    flushed = context.generation();
  }

  auto now = std::chrono::steady_clock::now();
  if (pending_.empty() && idleSince_) {
    auto length = microseconds(now - *idleSince_);
    auto &times = entry(entry(idleTimes_, idleAfter_), context.owner());
    ++times.count;
    times.microseconds += length;
    auto bucket = static_cast<size_t>(
        std::upper_bound(std::begin(kIdleLengthEnds), std::end(kIdleLengthEnds), length) -
        std::begin(kIdleLengthEnds));
    ++times.lengths[bucket];
  }
  idleSince_.reset();

  auto sequence = context.nextSequence(timeline);
  auto fence = ring_.submit(submission);
  pending_.push_back({fence,
                      &context,
                      timeline,
                      sequence,
                      ring_.writePointer(),
                      std::move(retired),
                      now,
                      {buffers.begin(), buffers.end()}});
  if (submitted_) {
    submitted_();
  }
  return {.sequence = sequence, .flushed = flushing};
}

void Submitter::retire() {
  auto completed = ring_.completed();
  auto any = false;
  while (!pending_.empty() && (static_cast<int32_t>(completed - pending_.front().fence) >= 0)) {
    auto done = std::move(pending_.front());
    pending_.pop_front();
    any = true;
    retiredPointer_ = done.end;
    auto now = std::chrono::steady_clock::now();
    auto &work = entry(workTimes_, done.context->owner());
    ++work.submissions;
    work.microseconds += microseconds(now - std::max(done.submitted, lastRetired_));
    lastRetired_ = now;
    if (pending_.empty()) {
      idleSince_ = now;
      idleAfter_ = done.context->owner();
    }
    if (done.retired) {
      done.retired();
    }
    done.context->complete(done.timeline, done.sequence);
  }
  if (any && pending_.empty() && idle_) {
    idle_();
  }
}

std::optional<Submitter::IdleNow> Submitter::idleNow() const {
  if (!pending_.empty() || !idleSince_) {
    return std::nullopt;
  }
  return IdleNow{std::chrono::steady_clock::now() - *idleSince_, &idleAfter_};
}

std::chrono::steady_clock::duration Submitter::stalled() const {
  if (pending_.empty()) {
    return {};
  }
  auto since = std::max(pending_.front().submitted, lastRetired_);
  return std::chrono::steady_clock::now() - since;
}

size_t Submitter::abandon() {
  idleSince_.reset();
  auto lost = pending_.size();
  for (auto &entry : pending_) {
    entry.context->lose();
    entry.context->abandon(entry.timeline, entry.sequence);
  }
  pending_.clear();
  if (lost && idle_) {
    idle_();
  }
  return lost;
}

size_t Submitter::drop() {
  retire();
  return abandon();
}

size_t Submitter::restarted() {
  auto lost = abandon();
  retiredPointer_ = ring_.writePointer();
  flushed_.fill(0);
  reported_.reset();
  return lost;
}

std::optional<Submitter::Overdue> Submitter::overdue(std::chrono::steady_clock::duration limit) {
  if (pending_.empty()) {
    return std::nullopt;
  }
  const auto &oldest = pending_.front();
  auto waited = std::chrono::steady_clock::now() - oldest.submitted;
  if ((waited <= limit) || (reported_ == oldest.fence)) {
    return std::nullopt;
  }
  reported_ = oldest.fence;
  return Overdue{oldest.fence, ring_.completed(), oldest.timeline, oldest.sequence, pending_.size(),
                 waited,       oldest.context,    oldest.buffers};
}

size_t Submitter::pending(const Context &context) const {
  return static_cast<size_t>(
      std::count_if(pending_.begin(), pending_.end(),
                    [&](const Pending &entry) { return entry.context == &context; }));
}
} // namespace desktop::amdgpu
