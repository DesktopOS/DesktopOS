/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Setting up the XPS 13's GTs
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "gt_registers.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

// What xe programs into Xe3 LPG 30.03 and Xe3 LPM 30.02 before the GuC's full load: the
// save-restore lists its rule tables (xe_wa.c, xe_tuning.c, xe_hw_engine.c's defaults and the
// register whitelists) produce for these steppings, the engines and their fuses, the MOCS, and the
// sizes of their contexts. The lists are the ones xe's debugfs printed on the laptop on 2026-11-30
// (register-save-restore), kept as data rather than ported as rules, since this driver serves this
// one GPU; gt_test.cpp checks them against the register writes in xe's probe trace.
namespace desktop::intel_gpu::gt {

// One register setting, as xe_reg_sr holds it: the bits to clear and set, whether the register is
// masked (its upper half selects the lower half's bits) and whether it is multicast/replicated.
struct Setting {
  uint32_t reg;
  uint32_t clear;
  uint32_t set;
  bool masked = false;
  bool mcr = false;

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

struct EngineInfo {
  const char *name;
  unsigned engineClass;
  unsigned gucClass;
  unsigned instance;
  unsigned logicalInstance;
  uint32_t base;
  // The forcewake domain its registers need (Gt::Domain).
  uint32_t domain;
  std::span<const Setting> settings;
};

// The engines each GT has on the XPS 13, in xe's hw engine order, which the GuC's register lists
// follow. The fuses below are checked against them.
std::span<const EngineInfo> engines(bool media);
// The GT's own save-restore list.
std::span<const Setting> gtSettings(bool media);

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

// The global MOCS (GLOB_MOCS, 16 entries from 0x4000), as xe_mocs_init writes Xe2's table.
inline constexpr uint32_t kGlobalMocs = 0x4000;
inline constexpr std::array<uint32_t, 16> kMocs = {0xc,   0x10c, 0x130, 0x13c, 0x100, 0x100,
                                                   0x100, 0x100, 0x100, 0x100, 0x100, 0x100,
                                                   0x100, 0x100, 0x100, 0x100};

// Power gating as xe_gt_idle_enable_pg enables it: render on the primary GT, media and VDBOX0's
// HCP and MFX on the media GT.
inline constexpr uint32_t kPowergateEnable = 0xa210;
inline constexpr uint32_t kPrimaryPowergates = 1u << 0;
inline constexpr uint32_t kMediaPowergates = (1u << 1) | (1u << 3) | (1u << 4);

// Compression's one-way coherence, as xe_gt_enable_comp_1wcoh turns it on from graphics 30.
inline constexpr uint32_t kGamReqStreamControl = 0x4194; // XE2_GAMREQSTRM_CTRL, multicast
inline constexpr uint32_t kCompressionOneWayCoherent = 1u << 15;
inline constexpr uint32_t kGamWalkControl = 0x47e4; // multicast on the primary GT only
inline constexpr uint32_t kCompressionOneWayCoherentWalk = 1u << 14;

// Fuses, read as xe_gt_topology and xe_hw_engine read them.
inline constexpr uint32_t kGeometryDssEnable = 0x913c;
inline constexpr uint32_t kComputeDssEnable = 0x9144;
inline constexpr uint32_t kEuEnable = 0x9134;
inline constexpr uint32_t kMirrorFuse3 = 0x9118;
inline constexpr uint32_t kL3BankEnable = 0x9130;
inline constexpr uint32_t kFuse4 = 0x9114; // XEHP_FUSE4
constexpr uint32_t computeEngines(uint32_t fuse4) { return (fuse4 >> 16) & 0xf; }
inline constexpr uint32_t kMediaEngineFuses = 0x9140; // present engines, inverted, on Xe_HP+
constexpr uint32_t decodeEngines(uint32_t fuse) { return ~fuse & 0xff; }
constexpr uint32_t enhanceEngines(uint32_t fuse) { return (~fuse >> 16) & 0xf; }

// The size of an engine class's context image and its engine state, as xe_gt_lrc_size and
// xe_lrc_engine_state_size give them for graphics 30.03 and media 30.02, which have no indirect
// ring state.
size_t contextSize(unsigned engineClass);
size_t engineStateSize(unsigned engineClass);

// RING_FORCE_TO_NONPRIV's encoding, for the test.
constexpr uint32_t nonPrivileged(uint32_t reg, uint32_t access, uint32_t range, bool deny) {
  return (deny ? 1u << 30 : 0) | (access << 28) | reg | range;
}
} // namespace desktop::intel_gpu::gt
