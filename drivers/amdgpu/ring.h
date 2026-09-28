/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU command rings
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "pm4.h"

#include <cstdint>
#include <optional>

namespace desktop::amdgpu {

// One indirect buffer for a kernel ring to run in a process VMID, as amdgpu_ib_schedule appends a
// job: first, if `flush` is set, a wait for the ring's earlier work and the VMID's translations
// invalidated; then the indirect buffer; then a fence with an end-of-pipe interrupt.
struct Submission {
  uint32_t vmid = 0;
  std::optional<pm4::VmFlush> flush;
  uint64_t address = 0;
  uint32_t dwords = 0;
};

// A kernel ring, running in VMID 0, that runs submissions: the graphics ring or a compute queue.
// Its fences are written in order, each a number one greater than the last.
class CommandRing {
public:
  // Appends `submission` and tells the CP. Returns the value its fence will write.
  virtual uint32_t submit(const Submission &submission) = 0;

  // The last fence the ring wrote.
  virtual uint32_t completed() const = 0;

protected:
  ~CommandRing() = default;
};
} // namespace desktop::amdgpu
