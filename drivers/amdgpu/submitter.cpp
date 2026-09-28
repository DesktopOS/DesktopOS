/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU submissions
 *   Desktop Drivers
 **********************************************************/
#include "submitter.h"

namespace desktop::amdgpu {

Submitter::Submitted Submitter::submit(Context &context, uint32_t timeline, uint64_t address,
                                       uint32_t dwords) {
  if (!timeline || (timeline >= DESKTOP_GPU_MAX_TIMELINES)) {
    return {.refused = Refused::kTimeline};
  }
  if (!dwords || (dwords > pm4::kIndirectBufferMaxDwords) || (address % 4)) {
    return {.refused = Refused::kSize};
  }
  if (!context.mapped(address, uint64_t{dwords} * 4)) {
    return {.refused = Refused::kUnmapped};
  }

  Submission submission{.vmid = context.vmid(), .address = address, .dwords = dwords};
  auto &flushed = flushed_[context.vmid()];
  if (flushed != context.generation()) {
    submission.flush = context.hub().ringFlush(context.vmid(), context.root(), engine_);
    flushed = context.generation();
  }

  auto sequence = context.nextSequence(timeline);
  auto fence = ring_.submit(submission);
  pending_.push_back({fence, &context, timeline, sequence});
  return {.sequence = sequence, .flushed = submission.flush.has_value()};
}

void Submitter::retire() {
  auto completed = ring_.completed();
  while (!pending_.empty() && (static_cast<int32_t>(completed - pending_.front().fence) >= 0)) {
    const auto &done = pending_.front();
    done.context->complete(done.timeline, done.sequence);
    pending_.pop_front();
  }
}
} // namespace desktop::amdgpu
