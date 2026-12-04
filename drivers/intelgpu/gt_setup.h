/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What xe's rules program into an Xe3 GT
 *   Desktop Drivers
 **********************************************************/
/*
 * Copyright © 2021-2023 Intel Corporation
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include "gt_registers.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The part of xe's rule tables (xe_rtp) that can apply to the IP versions this driver accepts,
// graphics 30.03 and media 30.02, ported entry by entry with xe's names and rules, and evaluated
// against what a GT reports of itself: its IP version and stepping, its fuses and the platform's
// properties. From that come its engines, the save-restore lists the hardware and the GuC are given
// (xe_wa.c's gt_was and engine_was, xe_tuning.c, xe_hw_engine.c's engine defaults, and
// xe_reg_whitelist.c), each engine's context list (lrc_was, lrc_tunings, lrc_setup), the steering
// of multicast registers (xe_gt_mcr.c), and the out-of-band workarounds the code consults
// (xe_wa_oob.rules). Kept pure, so gt_test.cpp can check its result for the XPS 13 against the
// lists xe's debugfs printed there. The port follows Linux 7.4-rc5.
namespace desktop::intel_gpu::gt {

// What a GT reports of itself.
struct Facts {
  bool media = false;
  // The IP version as major * 100 + minor (GMD_ID), and its revision, from which xe numbers the
  // stepping (revision 0 is A0, 1 A1, 4 B0).
  unsigned version = 0;
  unsigned revision = 0;
  // The primary GT's fuses: its DSS (three registers each of geometry and compute), MIRROR_FUSE3,
  // XEHP_FUSE4 and MIRROR_L3BANK_ENABLE. The media GT's: GT_VEBOX_VDBOX_DISABLE, which from Xe_HP
  // names the engines present.
  std::array<uint32_t, 3> geometryDss{};
  std::array<uint32_t, 3> computeDss{};
  uint32_t fuse3 = 0;
  uint32_t fuse4 = 0;
  uint32_t l3BankEnable = 0;
  uint32_t mediaFuse = 0;
  // DSS per steering group, from the GuC's hardware configuration table (maximum subslices over
  // maximum slices); zero where the table gave none.
  unsigned dssPerGroup = 0;
  // Whether the GSC's firmware is loaded, without which xe leaves out the GSC's engine.
  bool gscFirmware = false;
};

// One register setting, as xe_reg_sr holds it: the bits to clear and set, whether the register is
// masked (its upper half selects the lower half's bits), multicast/replicated, and if so the group
// and instance a read of it is steered to.
struct Setting {
  uint32_t reg = 0;
  uint32_t clear = 0;
  uint32_t set = 0;
  bool masked = false;
  bool mcr = false;
  uint8_t group = 0;
  uint8_t instance = 0;

  // apply_one_mmio's value: a masked register's selection and bits; otherwise `set`, over what
  // the register held where only some bits are cleared (`current`, read first).
  bool needsRead() const { return !masked && (clear != ~0u); }
  uint32_t value(uint32_t current) const {
    if (masked) {
      return (clear << 16) | set;
    }
    return (needsRead() ? current & ~clear : 0) | set;
  }
};

// xe's engine classes, as interrupts name them, and the GuC's.
inline constexpr unsigned kClassRender = 0;
inline constexpr unsigned kClassVideoDecode = 1;
inline constexpr unsigned kClassVideoEnhance = 2;
inline constexpr unsigned kClassCopy = 3;
inline constexpr unsigned kClassOther = 4;
inline constexpr unsigned kClassCompute = 5;

struct Engine {
  const char *name = nullptr;
  unsigned engineClass = 0;
  unsigned gucClass = 0;
  unsigned instance = 0;
  // Its number among the present engines of its class, as the GuC numbers them.
  unsigned logicalInstance = 0;
  uint32_t base = 0;
  // The forcewake domain its registers need (gt::kDomain*).
  uint32_t domain = 0;
  // Its save-restore list, ascending, and the registers its context image sets.
  std::vector<Setting> settings;
  std::vector<Setting> contextSettings;
};

// Everything xe's rules give a GT: its engines in xe's order, its own save-restore list, and
// its power gates. `problem` says why there is nothing, where the facts are not ones the driver
// knows.
struct Setup {
  std::vector<Engine> engines;
  std::vector<Setting> settings;
  uint32_t powergates = 0;
  std::string problem;

  // The engines of one class, as a mask of instances.
  uint32_t mask(unsigned engineClass) const;
  const Engine *find(unsigned engineClass, unsigned instance) const;
};
Setup setUp(const Facts &facts);

// Where a multicast/replicated register's reads are steered, as
// xe_gt_mcr_get_nonterminated_steering finds it: the target of the first steering type whose ranges
// hold the register, or group 0, instance 0 where none does.
struct Steering {
  uint8_t group = 0;
  uint8_t instance = 0;
};
Steering steering(const Facts &facts, uint32_t reg);

// The out-of-band workarounds the driver's code consults, by xe's number, as xe_wa_oob.rules
// decides them for this GT.
bool workaround(const Facts &facts, uint64_t number);

// The GuC's workaround parameter for this GT, as guc_ctl_wa_flags chooses it.
uint32_t gucWorkarounds(const Facts &facts, const Setup &setup);

// The workaround and feature KLVs xe's guc_waklv_init gives this GT's GuC on firmware `version`
// (major << 16 | minor << 8 | patch): key and length in the first dword, then the data.
std::vector<uint32_t> workaroundKlvs(const Facts &facts, uint32_t version);

// Engine registers, from an engine's base.
constexpr uint32_t ringHwsPga(uint32_t base) { return base + 0x80; }
constexpr uint32_t ringImr(uint32_t base) { return base + 0xa8; }
constexpr uint32_t ringPowerContextMaxCount(uint32_t base) { return base + 0x54; }
constexpr uint32_t ringIdleDelay(uint32_t base) { return base + 0x23c; }
inline constexpr uint32_t kIdleDelayMask = 0x1fffff;
inline constexpr uint32_t kInhibitSwitchUntilPreempted = 1u << 31;
inline constexpr uint32_t kIdleWaitTimeMask = 0xfffff;

// RING_IDLEDLY as adjust_idledly sets it for Wa_14025941587 and Wa_16023105232: at least 5 us, and
// below RING_PWRCTX_MAXCNT's idle wait (in 640 ns units). Units of the idle delay are eight
// timestamp ticks of `timestampPicoseconds`. Nothing when the register needs no change.
struct IdleDelay {
  uint32_t value;
  uint32_t nanoseconds;
  uint32_t maximum;
};
bool idleDelay(uint32_t current, uint32_t maxCount, uint32_t timestampPicoseconds, IdleDelay &out);

// The crystal clock RPM_CONFIG0 names, as the timestamp's period in picoseconds (xe_gt_clock).
inline constexpr uint32_t kRpmConfig0 = 0xd00;
uint32_t timestampPicoseconds(uint32_t rpmConfig0);
// The same as a frequency in Hz, which xe reports as a GT's reference clock.
uint32_t timestampHz(uint32_t rpmConfig0);

// An engine's timestamp (RING_TIMESTAMP and its upper half), from its base.
constexpr uint32_t ringTimestamp(uint32_t base) { return base + 0x358; }
constexpr uint32_t ringTimestampUpper(uint32_t base) { return base + 0x35c; }
// RING_CTX_TIMESTAMP: the running context's time, at the reference clock.
constexpr uint32_t ringContextTimestamp(uint32_t base) { return base + 0x3a8; }

// The global MOCS (GLOB_MOCS, 16 entries from 0x4000), as xe_mocs_init writes Xe2's table, and
// the index its uncached entry has, which the GuC and the engines' defaults use.
inline constexpr uint32_t kGlobalMocs = 0x4000;
inline constexpr std::array<uint32_t, 16> kMocs = {0xc,   0x10c, 0x130, 0x13c, 0x100, 0x100,
                                                   0x100, 0x100, 0x100, 0x100, 0x100, 0x100,
                                                   0x100, 0x100, 0x100, 0x100};
inline constexpr unsigned kMocsUncached = 3;

inline constexpr uint32_t kPowergateEnable = 0xa210;

// Compression's one-way coherence, as xe_gt_enable_comp_1wcoh turns it on from graphics 30 where
// the platform has flat CCS, as Panther Lake's do.
inline constexpr uint32_t kGamReqStreamControl = 0x4194; // XE2_GAMREQSTRM_CTRL, multicast
inline constexpr uint32_t kCompressionOneWayCoherent = 1u << 15;
inline constexpr uint32_t kGamWalkControl = 0x47e4; // multicast on the primary GT only
inline constexpr uint32_t kCompressionOneWayCoherentWalk = 1u << 14;
// Whether firmware set aside the memory flat CCS keeps compression's metadata in, as
// probe_has_flat_ccs reads it; steered to group 0, instance 0.
inline constexpr uint32_t kFlatCcsBaseLower = 0x8800; // XE2_FLAT_CCS_BASE_RANGE_LOWER, multicast
inline constexpr uint32_t kFlatCcsEnable = 1u << 0;

// Fuses, read as xe_gt_topology and xe_hw_engine read them.
constexpr uint32_t geometryDssEnable(unsigned n) {
  return n ? 0x9150 + (n - 1) * 4 : 0x913c; // XELP_GT_GEOMETRY_DSS_ENABLE, XE2_GT_GEOMETRY_DSS_*
}
constexpr uint32_t computeDssEnable(unsigned n) { return 0x9144 + n * 4; }
inline constexpr uint32_t kMirrorFuse3 = 0x9118;
inline constexpr uint32_t kL3BankEnable = 0x9130;
inline constexpr uint32_t kFuse4 = 0x9114; // XEHP_FUSE4
// XELP_EU_ENABLE: the EUs each DSS has, a SIMD16 EU a bit from Xe2 (load_eu_mask).
inline constexpr uint32_t kEuEnable = 0x9134;
inline constexpr uint32_t kMediaEngineFuses = 0x9140;
// The engines present, as masks of instances.
uint32_t computeEngines(const Facts &facts);
uint32_t decodeEngines(const Facts &facts);
uint32_t enhanceEngines(const Facts &facts);

// The size of an engine class's context image and its engine state, as xe_gt_lrc_size and
// xe_lrc_engine_state_size give them for graphics 30.03 and media 30.02, which have no indirect
// ring state.
size_t contextSize(unsigned engineClass);
size_t engineStateSize(unsigned engineClass);

// RING_FORCE_TO_NONPRIV's encoding.
constexpr uint32_t nonPrivileged(uint32_t reg, uint32_t access, uint32_t range, bool deny) {
  return (deny ? 1u << 30 : 0) | (access << 28) | reg | range;
}
} // namespace desktop::intel_gpu::gt
