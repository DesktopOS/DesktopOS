/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU command rings
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "pm4.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace desktop::amdgpu {

// `dwords` dwords at `address`, dword-aligned, in a process VMID's address space.
struct IndirectBuffer {
  uint64_t address = 0;
  uint32_t dwords = 0;
};

// Indirect buffers for a kernel ring to run in a process VMID, as amdgpu_ib_schedule appends a job:
// first, if `flush` is set, a wait for the ring's earlier work and the VMID's translations
// invalidated; then the indirect buffers in order; then a fence with an end-of-pipe interrupt.
struct Submission {
  uint32_t vmid = 0;
  std::optional<pm4::VmFlush> flush;
  std::span<const IndirectBuffer> buffers;
};

// The most indirect buffers one submission carries.
inline constexpr size_t kMaxIndirectBuffers = 64;

// The most ring space a submission of `buffers` indirect buffers takes on the CP's rings, in
// dwords: the pipeline sync, VM flush and fence (34 dwords in all), four for each buffer, padded to
// the ring's alignment.
inline uint64_t pm4SubmissionDwords(size_t buffers) {
  constexpr uint64_t kFrame = 34;
  auto dwords = kFrame + 4 * uint64_t{buffers};
  return (dwords + pm4::kRingAlignment - 1) & ~(pm4::kRingAlignment - 1);
}

// A kernel ring, running in VMID 0, that runs submissions: the graphics ring, a compute queue or
// one of the video engine's rings. Its fences are written in order, each a number one greater than
// the last.
class CommandRing {
public:
  // Appends `submission` and tells the CP. Returns the value its fence will write. The caller
  // makes sure the ring has room; see Submitter.
  virtual uint32_t submit(const Submission &submission) = 0;

  // The last fence the ring wrote.
  virtual uint32_t completed() const = 0;

  // Dwords written since the ring started, which only grows, and the ring's size in dwords.
  virtual uint64_t writePointer() const = 0;
  virtual uint64_t capacity() const = 0;

  // The most ring space a submission of `buffers` indirect buffers takes, in dwords.
  virtual uint64_t submissionDwords(size_t buffers) const = 0;

protected:
  ~CommandRing() = default;
};
} // namespace desktop::amdgpu
