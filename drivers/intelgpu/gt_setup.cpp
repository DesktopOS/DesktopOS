/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Setting up the XPS 13's GTs
 *   Desktop Drivers
 **********************************************************/
#include "gt_setup.h"

namespace desktop::intel_gpu::gt {
namespace {
constexpr uint32_t kAll = ~0u;

// RING_FORCE_TO_NONPRIV's access field: read and write, or read only.
constexpr uint32_t kAccessRw = 0;
constexpr uint32_t kAccessRead = 1;
// Its range: one register, or four.
constexpr uint32_t kRange1 = 0;
constexpr uint32_t kRange4 = 1;

// The primary GT's (xe's "GT" list on GT0): STATELESS_COMPRESSION_CTRL, CCCHKNREG1, L3SQCREG2,
// L3SQCREG3 and XEHP_L3SQCREG5 (all multicast), and GUC_INTR_CHICKEN.
constexpr Setting kPrimaryGt[] = {
    {0x4148, 0xf, 0x0, false, true},           {0x8828, 0x840000, 0x800000, false, true},
    {0xb104, 0x100000, 0x100000, false, true}, {0xb108, 0x10000000, 0x10000000, false, true},
    {0xb158, 0x3ff, 0x7f, false, true},        {0xc50c, 0x2, 0x2},
};

// The media GT's: the same, with XE2LPM_CCCHKNREG1 not multicast and the media GT's own L3
// registers, and VDBOX0's VDBOX_CGCTL3F10 and VDBOX_CGCTL3F1C clock gating controls.
constexpr Setting kMediaGt[] = {
    {0x4148, 0xf, 0x0, false, true},
    {0x82a8, 0x840000, 0x800000},
    {0xb604, 0x100000, 0x100000, false, true},
    {0xb608, 0x10000000, 0x10000000, false, true},
    {0xb658, 0x3ff, 0x7f, false, true},
    {0xc50c, 0x2, 0x2},
    {0x1c3f10, 0x400000, 0x400000},
    {0x1c3f1c, 0x8, 0x8},
};

// Every engine's: RING_HWSTAM all masked, RING_CMD_CCTL's MOCS indexes (0x306 within 0x3f7e),
// CS chicken bits and RING_MODE's disable of legacy mode.
#define ENGINE_COMMON(base) {(base) + 0x98, kAll, kAll}, {(base) + 0xc4, 0x3f7e, 0x306, true},
#define ENGINE_MODE(base) {(base) + 0x29c, 0x8, 0x8, true},
#define ENGINE_CHICKEN(base) {(base) + 0xd4, 0x80, 0x80, true},

// rcs0: the common settings, five RING_FORCE_TO_NONPRIV entries (FF_MODE and 0x62a8 opened
// read-write; reads of 0xdafc and 0xdb00-0xdb0f and all access to 0xdb1c denied), then
// HALF_SLICE_CHICKEN7, TDL_TSL_CHICKEN, RT_CTRL, TDL_CHICKEN and RCU_MODE.
constexpr Setting kRcs0[] = {
    ENGINE_COMMON(0x2000) ENGINE_CHICKEN(0x2000) ENGINE_MODE(0x2000){0x24d0, kAll, 0x6210},
    {0x24d4, kAll, 0x62a8},
    {0x24d8, kAll, nonPrivileged(0xdafc, kAccessRead, kRange1, true)},
    {0x24dc, kAll, nonPrivileged(0xdb00, kAccessRead, kRange4, true)},
    {0x24e0, kAll, nonPrivileged(0xdb1c, kAccessRw, kRange1, true)},
    {0xe194, 0x40, 0x40, true, true},
    {0xe4c4, 0x40, 0x40, true, true},
    {0xe530, 0x400, 0x400, false, true},
    {0xe5f4, 0x1000, 0x1000, true, true},
    {0x14800, 0x1, 0x1, true},
};
constexpr Setting kBcs0[] = {ENGINE_COMMON(0x22000) ENGINE_CHICKEN(0x22000) ENGINE_MODE(0x22000)};
constexpr Setting kBcs8[] = {ENGINE_COMMON(0x3ee000) ENGINE_CHICKEN(0x3ee000)
                                 ENGINE_MODE(0x3ee000)};
constexpr Setting kCcs0[] = {
    ENGINE_COMMON(0x1a000) ENGINE_CHICKEN(0x1a000)
        ENGINE_MODE(0x1a000){0x1a4d0, kAll, nonPrivileged(0xdafc, kAccessRead, kRange1, true)},
    {0x1a4d4, kAll, nonPrivileged(0xdb00, kAccessRead, kRange4, true)},
    {0x1a4d8, kAll, nonPrivileged(0xdb1c, kAccessRw, kRange1, true)},
};

// The media engines deny reads of three ranges in each of the media GT's three register blocks
// at 0x39319c, 0x39419c and 0x39499c.
#define MEDIA_DENIED(base)                                                                         \
  {(base) + 0x4d0, kAll, nonPrivileged(0x39319c, kAccessRead, kRange1, true)},                     \
      {(base) + 0x4d4, kAll, nonPrivileged(0x3931a0, kAccessRead, kRange4, true)},                 \
      {(base) + 0x4d8, kAll, nonPrivileged(0x3931d0, kAccessRw, kRange1, true)},                   \
      {(base) + 0x4dc, kAll, nonPrivileged(0x39419c, kAccessRead, kRange1, true)},                 \
      {(base) + 0x4e0, kAll, nonPrivileged(0x3941a0, kAccessRead, kRange4, true)},                 \
      {(base) + 0x4e4, kAll, nonPrivileged(0x3941d0, kAccessRw, kRange1, true)},                   \
      {(base) + 0x4e8, kAll, nonPrivileged(0x39499c, kAccessRead, kRange1, true)},                 \
      {(base) + 0x4ec, kAll, nonPrivileged(0x3949a0, kAccessRead, kRange4, true)},                 \
      {(base) + 0x4f0, kAll, nonPrivileged(0x3949d0, kAccessRw, kRange1, true)},
constexpr Setting kVcs0[] = {ENGINE_COMMON(0x1c0000) ENGINE_MODE(0x1c0000) MEDIA_DENIED(0x1c0000)};
constexpr Setting kVecs0[] = {ENGINE_COMMON(0x1c8000) ENGINE_MODE(0x1c8000) MEDIA_DENIED(0x1c8000)};
constexpr Setting kGsccs0[] = {ENGINE_COMMON(0x11a000) ENGINE_MODE(0x11a000)};
#undef ENGINE_COMMON
#undef ENGINE_CHICKEN
#undef ENGINE_MODE
#undef MEDIA_DENIED

constexpr EngineInfo kPrimaryEngines[] = {
    {"rcs0", kClassRender, 0, 0, 0, 0x2000, kDomainRender, kRcs0},
    {"bcs0", kClassCopy, 3, 0, 0, 0x22000, kDomainGt, kBcs0},
    {"bcs8", kClassCopy, 3, 8, 1, 0x3ee000, kDomainGt, kBcs8},
    {"ccs0", kClassCompute, 4, 0, 0, 0x1a000, kDomainRender, kCcs0},
};
constexpr EngineInfo kMediaEngines[] = {
    {"vcs0", kClassVideoDecode, 1, 0, 0, 0x1c0000, kDomainVdbox0, kVcs0},
    {"vecs0", kClassVideoEnhance, 2, 0, 0, 0x1c8000, kDomainVebox0, kVecs0},
    {"gsccs0", kClassOther, 5, 0, 0, 0x11a000, kDomainGsc, kGsccs0},
};

constexpr size_t kPage = 4096;
// xe_lrc_reg_size from graphics 12.50: the LRC's execlists registers.
constexpr size_t kLrcRegisters = 96 * 4;
} // namespace

std::span<const EngineInfo> engines(bool media) {
  return media ? std::span<const EngineInfo>(kMediaEngines)
               : std::span<const EngineInfo>(kPrimaryEngines);
}

std::span<const Setting> gtSettings(bool media) {
  return media ? std::span<const Setting>(kMediaGt) : std::span<const Setting>(kPrimaryGt);
}

bool idleDelay(uint32_t current, uint32_t maxCount, uint32_t timestampPicoseconds, IdleDelay &out) {
  constexpr uint32_t kMinimumNanoseconds = 5000;
  constexpr uint32_t kMaxCountUnitNanoseconds = 640;
  uint64_t unit = uint64_t{8} * timestampPicoseconds;
  if (!unit) {
    return false;
  }
  bool inhibit = current & kInhibitSwitchUntilPreempted;
  auto ticks = current & kIdleDelayMask;
  uint64_t nanoseconds = (ticks * unit + 500) / 1000;
  uint64_t maximum = uint64_t{maxCount & kIdleWaitTimeMask} * kMaxCountUnitNanoseconds;
  bool applied = false;
  bool clamped = false;
  if (nanoseconds < kMinimumNanoseconds) {
    nanoseconds = kMinimumNanoseconds;
    applied = true;
  }
  if (inhibit) {
    current &= ~kInhibitSwitchUntilPreempted;
    applied = true;
  }
  if (nanoseconds >= maximum) {
    nanoseconds = maximum ? maximum - 1 : 0;
    clamped = true;
    applied = true;
  }
  if (!applied) {
    return false;
  }
  uint64_t newTicks =
      clamped ? (nanoseconds * 1000) / unit : (nanoseconds * 1000 + unit - 1) / unit;
  if (!clamped && (newTicks * unit >= maximum * 1000)) {
    nanoseconds = maximum ? maximum - 1 : 0;
    newTicks = (nanoseconds * 1000) / unit;
  }
  out.value = (current & ~kIdleDelayMask) | (static_cast<uint32_t>(newTicks) & kIdleDelayMask);
  out.nanoseconds = static_cast<uint32_t>(nanoseconds);
  out.maximum = static_cast<uint32_t>(maximum);
  return true;
}

uint32_t timestampPicoseconds(uint32_t rpmConfig0) {
  switch ((rpmConfig0 >> 3) & 0x7) {
  case 0: // 24 MHz
    return 83333;
  case 1: // 19.2 MHz
  case 2: // 38.4 MHz
    return 52083;
  case 3: // 25 MHz
    return 80000;
  default:
    return 0;
  }
}

size_t contextSize(unsigned engineClass) {
  switch (engineClass) {
  case kClassRender:
    return 4 * kPage;
  case kClassCompute:
    return 3 * kPage;
  default:
    return 2 * kPage;
  }
}

size_t engineStateSize(unsigned engineClass) {
  return contextSize(engineClass) - kPage - kLrcRegisters;
}
} // namespace desktop::intel_gpu::gt
