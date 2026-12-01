/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Xe3 GTs
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "gt_registers.h"
#include "gt_setup.h"
#include "registers.h"

#include <array>
#include <base/async.h>
#include <base/executor.h>
#include <chrono>
#include <cstdint>

namespace desktop::intel_gpu {

// One of the GPU's two GTs, as xe has them on Xe3: the primary GT, with the render, copy and
// compute engines, and the media GT, with the video decode and enhancement engines and the GSC.
// Each has its own copy of the GT registers (the media GT's kGsiOffset further into BAR 0), its own
// forcewake and its own GuC. This is the part of xe_gt, xe_force_wake, xe_gt_mcr and xe_pat the
// driver uses.
class Gt {
public:
  enum class Kind { kPrimary, kMedia };

  // Forcewake domains, as bits.
  enum Domain : uint32_t {
    kDomainGt = gt::kDomainGt,
    kDomainRender = gt::kDomainRender,
    kDomainVdbox0 = gt::kDomainVdbox0,
    kDomainVebox0 = gt::kDomainVebox0,
    kDomainGsc = gt::kDomainGsc,
  };

  Gt(base::Executor &executor, const Mmio &mmio, Kind kind)
      : executor_(executor), mmio_(mmio), kind_(kind) {}

  Kind kind() const { return kind_; }
  bool media() const { return kind_ == Kind::kMedia; }
  // "GT0" or "GT1", as xe names them in its log.
  const char *name() const { return media() ? "GT1" : "GT0"; }

  // A register of this GT's: adjusted into the media GT's window where it has its own copy.
  uint32_t offset(uint32_t reg) const {
    return (media() && (reg < gt::kGsiLength)) ? reg + gt::kGsiOffset : reg;
  }
  uint32_t read(uint32_t reg) const { return mmio_.read(offset(reg)); }
  void write(uint32_t reg, uint32_t value) const { mmio_.write(offset(reg), value); }
  uint32_t modify(uint32_t reg, uint32_t clear, uint32_t set) const {
    return mmio_.modify(offset(reg), clear, set);
  }
  bool spin(uint32_t reg, uint32_t mask, uint32_t value, std::chrono::microseconds limit,
            uint32_t *last = nullptr) const {
    return mmio_.spin(offset(reg), mask, value, limit, last);
  }
  // Polls until the register's `mask` reads `value`, spinning for the first 100 microseconds and
  // then sleeping `period` between reads, up to `limit`. The last value read goes to `last`.
  base::Async<bool> poll(uint32_t reg, uint32_t mask, uint32_t value,
                         std::chrono::microseconds limit, std::chrono::microseconds period,
                         uint32_t *last = nullptr);
  base::Async<bool> sleep(std::chrono::microseconds time);

  // The IP version GMD_ID reports.
  uint32_t gmdId() const { return read(gt::kGmdId); }

  // Takes the forcewake domains in `domains` that are not already held, waiting up to 50 ms for
  // each acknowledgment as xe does, and counts a reference on each. False after logging which
  // domain did not wake, with nothing taken.
  bool wake(uint32_t domains);
  // Drops a reference on each, putting a domain to sleep with its last.
  void release(uint32_t domains);

  // Writes a multicast/replicated register's every instance, under the steering semaphore the GT's
  // firmware shares (xe_gt_mcr_multicast_write). The primary GT's PAT is one.
  void multicastWrite(uint32_t reg, uint32_t value);
  // Reads a multicast/replicated register's instance in group 0, instance 0, which every steering
  // range targets on the XPS 13's GTs (xe_gt_mcr_unicast_read_any).
  uint32_t unicastReadAny(uint32_t reg);
  // One save-restore setting, as xe's apply_one_mmio writes it: a masked register's selection,
  // a whole value, or a read-modify-write, multicast where the register is.
  void apply(const gt::Setting &setting);

  // The PAT, as xe_pat_init programs Xe3's: the 32 entries of xe3_lpg_pat_table, multicast on the
  // primary GT, and the ATS entry. Needs the GT domain awake.
  void programPat();

  // Invalidates the GuC's GGTT TLB through its descriptors, as xe does while the GuC is not
  // communicating (GGTT invalidation without the GuC's help).
  void invalidateGgtt();

private:
  struct Forcewake {
    uint32_t request;
    uint32_t ack;
    const char *name;
  };
  static Forcewake domain(unsigned bit);

  base::Executor &executor_;
  const Mmio &mmio_;
  Kind kind_;
  std::array<unsigned, 5> references_{};
};
} // namespace desktop::intel_gpu
