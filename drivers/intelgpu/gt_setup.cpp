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
#include "gt_setup.h"

#include "guc_abi.h"

#include <algorithm>
#include <bit>

namespace desktop::intel_gpu::gt {
namespace {
// XE_RTP_END_VERSION_UNDEFINED: a range open at its end.
constexpr unsigned kEnd = 9999;
// xe's steppings, numbered as GMD_ID's revision numbers them: majors four apart.
constexpr unsigned kStepA0 = 0;
constexpr unsigned kStepB0 = 4;

// Panther Lake's (and so Wildcat Lake's) platform properties the rules ask about: it has flat CCS,
// and its GPU offers MSI rather than MSI-X.
constexpr bool kFlatCcs = true;
constexpr bool kMsix = false;

// What a rule sees, with xe_rtp's meanings: a graphics version matches only on the primary GT and
// a media version only on the media GT, since Xe3 has a standalone media GT.
struct Match {
  const Facts &facts;
  const Setup &setup;
  const Engine *engine;

  bool graphics(unsigned version) const { return !facts.media && (facts.version == version); }
  bool graphics(unsigned from, unsigned to) const {
    return !facts.media && (facts.version >= from) && (facts.version <= to);
  }
  bool graphicsStep(unsigned from, unsigned to) const {
    return !facts.media && (facts.revision >= from) && (facts.revision < to);
  }
  bool media(unsigned version) const { return facts.media && (facts.version == version); }
  bool media(unsigned from, unsigned to) const {
    return facts.media && (facts.version >= from) && (facts.version <= to);
  }
  bool mediaStep(unsigned from, unsigned to) const {
    return facts.media && (facts.revision >= from) && (facts.revision < to);
  }
  bool engineClass(unsigned engineClass) const {
    return engine && (engine->engineClass == engineClass);
  }
  // xe_rtp_match_first_render_or_compute: the first of the render and compute engines.
  bool firstRenderOrCompute() const {
    if (!engine) {
      return false;
    }
    for (const auto &candidate : setup.engines) {
      if ((candidate.engineClass == kClassRender) || (candidate.engineClass == kClassCompute)) {
        return &candidate == engine;
      }
    }
    return false;
  }
};

// One action: SET (clear and set the same bits), CLR (clear only), FIELD_SET (clear a field, set a
// value), on a register relative to the engine's base where `engineBase` says so.
struct Action {
  uint32_t reg = 0;
  uint32_t clear = 0;
  uint32_t set = 0;
  bool masked = false;
  bool mcr = false;
  bool engineBase = false;
};
constexpr Action set(uint32_t reg, uint32_t bits, bool masked = false, bool mcr = false) {
  return {reg, bits, bits, masked, mcr, false};
}
constexpr Action clr(uint32_t reg, uint32_t bits, bool masked = false, bool mcr = false) {
  return {reg, bits, 0, masked, mcr, false};
}
constexpr Action field(uint32_t reg, uint32_t mask, uint32_t value, bool masked = false,
                       bool mcr = false) {
  return {reg, mask, value, masked, mcr, false};
}
constexpr Action relative(Action action) {
  action.engineBase = true;
  return action;
}

struct Entry {
  const char *name;
  bool (*rule)(const Match &);
  std::array<Action, 2> actions;
  unsigned count = 1;
  // A GT entry applied once for each engine its rule matches (XE_RTP_ENTRY_FLAG(FOREACH_ENGINE)).
  bool foreachEngine = false;
};

// Registers the entries name.
constexpr uint32_t kGucInterruptChicken = 0xc50c;  // GUC_INTR_CHICKEN
constexpr uint32_t kStatelessCompression = 0x4148; // STATELESS_COMPRESSION_CTRL
constexpr uint32_t kCcChickenReg1 = 0x8828;        // CCCHKNREG1
constexpr uint32_t kMediaCcChickenReg1 = 0x82a8;   // XE2LPM_CCCHKNREG1
constexpr uint32_t kL3SqcReg2 = 0xb104;
constexpr uint32_t kL3SqcReg3 = 0xb108;
constexpr uint32_t kL3SqcReg5 = 0xb158; // XEHP_L3SQCREG5
constexpr uint32_t kMediaL3SqcReg2 = 0xb604;
constexpr uint32_t kMediaL3SqcReg3 = 0xb608;
constexpr uint32_t kMediaL3SqcReg5 = 0xb658;
constexpr uint32_t kVdboxCgctl3f10 = 0x3f10; // from a decode engine's base
constexpr uint32_t kVdboxCgctl3f1c = 0x3f1c;
constexpr uint32_t kFfSliceCsChicken1 = 0x20e0; // FF_SLICE_CS_CHICKEN1(RENDER_RING_BASE)
constexpr uint32_t kHalfSliceChicken7 = 0xe194;
constexpr uint32_t kTdlTslChicken = 0xe4c4;
constexpr uint32_t kTdlChicken = 0xe5f4;
constexpr uint32_t kRtControl = 0xe530;
constexpr uint32_t kRcuMode = 0x14800;
constexpr uint32_t kFfMode = 0x6210;
constexpr uint32_t kVflSkpd = 0x62a8;
constexpr uint32_t kChickenRaster2 = 0x6208;
constexpr uint32_t kCommonSliceChicken4 = 0x7300; // XEHP_COMMON_SLICE_CHICKEN4
constexpr uint32_t kSliceCommonEcoChicken1 = 0x731c;
// Engine registers, from its base.
constexpr uint32_t kRingPsmiControl = 0x50;
constexpr uint32_t kRingHwstam = 0x98;
constexpr uint32_t kRingCmdControl = 0xc4; // RING_CMD_CCTL
constexpr uint32_t kCsfeChicken1 = 0xd4;
constexpr uint32_t kGfxMode = 0x29c;
constexpr uint32_t kCsChicken1 = 0x580;
constexpr uint32_t kForceToNonPrivileged = 0x4d0;
// OA's registers, whose MMIO triggers the whitelists deny: the global unit's, and each media OA
// unit's (SAG, SCMI 0 and 1) in the media GT's window.
constexpr uint32_t kOagMmioTrigger = 0xdb1c;
constexpr uint32_t kOagStatus = 0xdafc;
constexpr uint32_t kOagHeadPointer = 0xdb00;
constexpr uint32_t kOamBases[] = {kGsiOffset + 0x13000, kGsiOffset + 0x14000, kGsiOffset + 0x14800};
constexpr uint32_t kOamMmioTrigger = 0x1d0;
constexpr uint32_t kOamStatus = 0x19c;
constexpr uint32_t kOamHeadPointer = 0x1a0;

// RING_FORCE_TO_NONPRIV's fields.
constexpr uint32_t kDeny = 1u << 30;
constexpr uint32_t kAccessRw = 0;
constexpr uint32_t kAccessRead = 1u << 28;
constexpr uint32_t kRange4 = 1;
constexpr unsigned kNonPrivilegedSlots = 12; // RING_MAX_NONPRIV_SLOTS

// RING_CMD_CCTL's write and read MOCS overrides: the uncached entry for both.
constexpr uint32_t kCmdControlMask = (0x3fu << 8) | (0x3fu << 1);
constexpr uint32_t kCmdControlUncached = (kMocsUncached << 8) | (kMocsUncached << 1);

// xe_wa.c's gt_was and xe_tuning.c's gt_tunings: the entries that can match graphics 30.03 or
// media 30.02 at any stepping. Entries for other IP versions are not ported.
const Entry kGtEntries[] = {
    {"16021867713",
     [](const Match &m) { return m.media(1300, 3002) && m.engineClass(kClassVideoDecode); },
     {relative(set(kVdboxCgctl3f1c, 1u << 3))},
     1,
     true},
    {"16028005424",
     [](const Match &m) { return m.graphics(3000, 3005) || m.media(1301, 3500); },
     {set(kGucInterruptChicken, 1u << 1)}},
    {"16021865536",
     [](const Match &m) { return m.media(3000, 3002) && m.engineClass(kClassVideoDecode); },
     {relative(set(kVdboxCgctl3f10, 1u << 22))},
     1,
     true},
    {"14021486841",
     [](const Match &m) {
       return m.media(3000) && m.mediaStep(kStepA0, kStepB0) && m.engineClass(kClassVideoDecode);
     },
     {relative(set(kVdboxCgctl3f10, 1u << 21))},
     1,
     true},
    {"Tuning: L3 cache",
     [](const Match &m) { return m.graphics(2001, 3499); },
     {field(kL3SqcReg5, 0x3ff, 0x7f, false, true)}},
    {"Tuning: L3 cache - media",
     [](const Match &m) { return m.media(2000, 3499); },
     {field(kMediaL3SqcReg5, 0x3ff, 0x7f, false, true)}},
    {"Tuning: Compression Overfetch",
     [](const Match &m) { return m.graphics(2001, 3499) && kFlatCcs; },
     {clr(kCcChickenReg1, 1u << 18, false, true), set(kCcChickenReg1, 1u << 23, false, true)},
     2},
    {"Tuning: Compression Overfetch - media",
     [](const Match &m) { return m.media(2000, kEnd); },
     {clr(kMediaCcChickenReg1, 1u << 18), set(kMediaCcChickenReg1, 1u << 23)},
     2},
    {"Tuning: Enable compressible partial write overfetch in L3",
     [](const Match &m) { return m.graphics(2001, 3499); },
     {set(kL3SqcReg3, 1u << 28, false, true)}},
    {"Tuning: Enable compressible partial write overfetch in L3 - media",
     [](const Match &m) { return m.media(2000, kEnd); },
     {set(kMediaL3SqcReg3, 1u << 28, false, true)}},
    {"Tuning: L2 Overfetch Compressible Only",
     [](const Match &m) { return m.graphics(2001, kEnd) && kFlatCcs; },
     {set(kL3SqcReg2, 1u << 20, false, true)}},
    {"Tuning: L2 Overfetch Compressible Only - media",
     [](const Match &m) { return m.media(2000, kEnd) && kFlatCcs; },
     {set(kMediaL3SqcReg2, 1u << 20, false, true)}},
    {"Tuning: Stateless compression control",
     [](const Match &m) { return m.graphics(2001, kEnd); },
     {field(kStatelessCompression, 0xf, 0, false, true)}},
    {"Tuning: Stateless compression control - media",
     [](const Match &m) { return m.media(1301, kEnd); },
     {field(kStatelessCompression, 0xf, 0, false, true)}},
};

// xe_wa.c's engine_was, xe_tuning.c's engine_tunings and xe_hw_engine.c's engine_sr, in that
// order, as xe applies them to each engine.
const Entry kEngineEntries[] = {
    {"FtrPerCtxtPreemptionGranularityControl",
     [](const Match &m) {
       return (m.graphics(1200, 1250) && m.engineClass(kClassRender)) ||
              (m.graphics(2000, kEnd) && m.engineClass(kClassRender));
     },
     {set(kFfSliceCsChicken1, 1u << 14, true)}},
    {"14021402888",
     [](const Match &m) { return m.graphics(2001, 3005) && m.engineClass(kClassRender); },
     {set(kHalfSliceChicken7, 1u << 6, true, true)}},
    {"13012615864",
     [](const Match &m) { return m.graphics(2001, 3005) && m.firstRenderOrCompute(); },
     {set(kTdlTslChicken, 1u << 6, true, true)}},
    {"14023061436",
     [](const Match &m) { return m.graphics(3000, 3005) && m.firstRenderOrCompute(); },
     {set(kTdlChicken, 1u << 12, true, true)}},
    {"16023105232",
     [](const Match &m) { return m.media(1301, 3002) || m.graphics(2001, 3005); },
     {relative(set(kRingPsmiControl, 1u << 12, true))}},
    {"Tuning: Disable NULL query for Anyhit Shader",
     [](const Match &m) { return m.graphics(2000, kEnd) && m.engineClass(kClassRender); },
     {set(kRtControl, 1u << 10, false, true)}},
    {"RING_CMD_CCTL_default_MOCS",
     [](const Match &) { return true; },
     {relative(field(kRingCmdControl, kCmdControlMask, kCmdControlUncached, true))}},
    {"Disable HW status page updates for interrupts",
     [](const Match &) { return true; },
     {relative(set(kRingHwstam, ~0u))}},
    {"Disable engine 'legacy' mode",
     [](const Match &) { return true; },
     {relative(set(kGfxMode, 1u << 3, true))}},
    {"Priority_Mem_Read",
     [](const Match &m) { return m.graphics(2001, kEnd); },
     {relative(set(kCsfeChicken1, 1u << 7, true))}},
    {"Enable CCS Engine(s)",
     [](const Match &m) { return m.graphics(1255, kEnd) && m.firstRenderOrCompute(); },
     {set(kRcuMode, 1u << 0, true)}},
    {"RCU_MODE_FIXED_SLICE_CCS_MODE",
     [](const Match &m) {
       return !m.facts.media && (m.facts.version < 3500) &&
              (std::popcount(m.setup.mask(kClassCompute)) > 1) && m.firstRenderOrCompute();
     },
     {field(kRcuMode, 1u << 1, 1u << 1, true)}},
    {"Enable MSI-X interrupt support",
     [](const Match &) { return kMsix; },
     {relative(set(kGfxMode, 1u << 13, true))}},
};

// xe_wa.c's lrc_was, xe_hw_engine.c's lrc_setup and xe_tuning.c's lrc_tunings: what each engine's
// context image sets.
const Entry kContextEntries[] = {
    {"14026781792",
     [](const Match &m) { return m.graphics(3000, 3510) && m.engineClass(kClassRender); },
     {set(kFfMode, 1u << 4, false, true)}},
    {"14021567978",
     [](const Match &m) { return m.graphics(2001, kEnd) && m.engineClass(kClassRender); },
     {set(kChickenRaster2, 1u << 5, true, true)}},
    {"22021007897",
     [](const Match &m) { return m.graphics(3000, 3005) && m.engineClass(kClassRender); },
     {set(kCommonSliceChicken4, 1u << 12, true, true)}},
    {"14024681466",
     [](const Match &m) { return m.graphics(3000, 3005) && m.engineClass(kClassRender); },
     {set(kSliceCommonEcoChicken1, 1u << 13, true, true)}},
    {"DISABLE_WMTP_ON_UNSUPPORTED_HW",
     [](const Match &m) {
       // xe_rtp_cfeg_wmtp_disabled: XEHP_FUSE4's CFEG_WMTP_DISABLE, on render and compute.
       return !m.facts.media && (m.facts.version >= 2000) &&
              (m.engineClass(kClassRender) || m.engineClass(kClassCompute)) &&
              (m.facts.fuse4 & (1u << 20));
     },
     {relative(field(kCsChicken1, 0x6, 0x2, true))}},
    {"Tuning: Windower HW Filtering",
     [](const Match &m) { return m.graphics(3000, 3599) && m.engineClass(kClassRender); },
     {set(kCommonSliceChicken4, 1u << 5, true, true)}},
};

// One RING_FORCE_TO_NONPRIV entry a whitelist asks for: the register and its access flags.
struct Allowed {
  uint32_t reg;
  uint32_t flags;
};
// The register whitelists (xe_reg_whitelist.c's register_whitelist, then oa_whitelist) for an
// engine, in the order xe assigns them slots: each table's entries by ascending register.
std::vector<Allowed> whitelist(const Match &m) {
  std::vector<Allowed> registers;
  if (m.graphics(2001, 3005) && m.engineClass(kClassRender)) { // 14024997852
    registers.push_back({kFfMode, kAccessRw});
    registers.push_back({kVflSkpd, kAccessRw});
  }
  std::vector<Allowed> oa;
  auto denyTriggers = [&oa](uint32_t trigger, uint32_t status, uint32_t head) {
    oa.push_back({trigger, kDeny | kAccessRw});
    oa.push_back({status, kDeny | kAccessRead});
    oa.push_back({head, kDeny | kAccessRead | kRange4});
  };
  if (m.graphics(1200, kEnd) &&
      (m.engineClass(kClassRender) || m.engineClass(kClassCompute))) { // oag_mmio_trg_rcs, _ccs
    denyTriggers(kOagMmioTrigger, kOagStatus, kOagHeadPointer);
  }
  if (m.media(1300, kEnd) && (m.engineClass(kClassVideoDecode) ||
                              m.engineClass(kClassVideoEnhance))) { // oam_mmio_trg_vcs, _vecs
    for (auto base : kOamBases) {
      denyTriggers(base + kOamMmioTrigger, base + kOamStatus, base + kOamHeadPointer);
    }
  }
  auto byRegister = [](const Allowed &a, const Allowed &b) { return a.reg < b.reg; };
  std::sort(registers.begin(), registers.end(), byRegister);
  std::sort(oa.begin(), oa.end(), byRegister);
  registers.insert(registers.end(), oa.begin(), oa.end());
  return registers;
}

// xe_reg_sr_add: a register's entries merge, their bits ORed.
void add(std::vector<Setting> &list, const Action &action, uint32_t base, const Facts &facts) {
  auto reg = action.reg + (action.engineBase ? base : 0);
  for (auto &setting : list) {
    if (setting.reg == reg) {
      setting.clear |= action.clear;
      setting.set |= action.set;
      return;
    }
  }
  Setting setting{.reg = reg,
                  .clear = action.clear,
                  .set = action.set,
                  .masked = action.masked,
                  .mcr = action.mcr};
  if (action.mcr) {
    auto target = steering(facts, reg);
    setting.group = target.group;
    setting.instance = target.instance;
  }
  list.push_back(setting);
}

void process(std::span<const Entry> entries, const Match &match, uint32_t base,
             std::vector<Setting> &list) {
  for (const auto &entry : entries) {
    if (!entry.rule(match)) {
      continue;
    }
    for (unsigned index = 0; index < entry.count; ++index) {
      add(list, entry.actions[index], base, match.facts);
    }
  }
}

void sortByRegister(std::vector<Setting> &list) {
  std::sort(list.begin(), list.end(),
            [](const Setting &a, const Setting &b) { return a.reg < b.reg; });
}

// The engines xe's descriptions give these IP versions (graphics_xe2: RCS0, BCS0, BCS8, CCS0-3;
// media_xelpmp: VCS0-7, VECS0-3, GSCCS0), with xe_hw_engine.c's engine_infos for each, in xe's hw
// engine order, which its lists follow.
struct Candidate {
  const char *name;
  unsigned engineClass;
  unsigned gucClass;
  unsigned instance;
  uint32_t base;
  uint32_t domain;
};
constexpr Candidate kPrimaryCandidates[] = {
    {"rcs0", kClassRender, 0, 0, 0x2000, kDomainRender},
    {"bcs0", kClassCopy, 3, 0, 0x22000, kDomainGt},
    {"bcs8", kClassCopy, 3, 8, 0x3ee000, kDomainGt},
    {"ccs0", kClassCompute, 4, 0, 0x1a000, kDomainRender},
    {"ccs1", kClassCompute, 4, 1, 0x1c000, kDomainRender},
    {"ccs2", kClassCompute, 4, 2, 0x1e000, kDomainRender},
    {"ccs3", kClassCompute, 4, 3, 0x26000, kDomainRender},
};
constexpr Candidate kMediaCandidates[] = {
    {"vcs0", kClassVideoDecode, 1, 0, 0x1c0000, domainVdbox(0)},
    {"vcs1", kClassVideoDecode, 1, 1, 0x1c4000, domainVdbox(1)},
    {"vcs2", kClassVideoDecode, 1, 2, 0x1d0000, domainVdbox(2)},
    {"vcs3", kClassVideoDecode, 1, 3, 0x1d4000, domainVdbox(3)},
    {"vcs4", kClassVideoDecode, 1, 4, 0x1e0000, domainVdbox(4)},
    {"vcs5", kClassVideoDecode, 1, 5, 0x1e4000, domainVdbox(5)},
    {"vcs6", kClassVideoDecode, 1, 6, 0x1f0000, domainVdbox(6)},
    {"vcs7", kClassVideoDecode, 1, 7, 0x1f4000, domainVdbox(7)},
    {"vecs0", kClassVideoEnhance, 2, 0, 0x1c8000, domainVebox(0)},
    {"vecs1", kClassVideoEnhance, 2, 1, 0x1d8000, domainVebox(1)},
    {"vecs2", kClassVideoEnhance, 2, 2, 0x1e8000, domainVebox(2)},
    {"vecs3", kClassVideoEnhance, 2, 3, 0x1f8000, domainVebox(3)},
    {"gsccs0", kClassOther, 5, 0, 0x11a000, kDomainGsc},
};

bool present(const Facts &facts, const Candidate &candidate) {
  switch (candidate.engineClass) {
  case kClassCompute:
    return computeEngines(facts) & (1u << candidate.instance);
  case kClassVideoDecode:
    return decodeEngines(facts) & (1u << candidate.instance);
  case kClassVideoEnhance:
    return enhanceEngines(facts) & (1u << candidate.instance);
  case kClassOther:
    // check_gsc_availability: the GSC's engine only talks to the GSC's firmware.
    return facts.gscFirmware;
  default:
    return true; // xe reads no fuse for the render and copy engines of these versions
  }
}

// The first set bit of a mask spanning several 32-bit words, or past the last for none.
unsigned firstBit(std::span<const uint32_t> words) {
  for (size_t word = 0; word < words.size(); ++word) {
    if (words[word]) {
      return static_cast<unsigned>(word * 32 + std::countr_zero(words[word]));
    }
  }
  return static_cast<unsigned>(words.size() * 32);
}

struct Range {
  uint32_t first;
  uint32_t last;
};
// xe_gt_mcr.c's steering tables for graphics 20 up to 35.10 and for media from 30.
constexpr Range kXe2DssRanges[] = {
    {0x5200, 0x52ff}, {0x5500, 0x7fff}, {0x8140, 0x815f}, {0x94d0, 0x955f}, {0x9680, 0x96ff},
    {0xd800, 0xd87f}, {0xdc00, 0xdcff}, {0xde00, 0xe8ff}, {0xe980, 0xe9ff}, {0x13000, 0x133ff}};
constexpr Range kXe2SqidiPsmiRanges[] = {{0xb00, 0xbff}, {0x1000, 0x1fff}};
constexpr Range kXelpgL3BankRanges[] = {{0xb100, 0xb3ff}};
constexpr Range kXe2NodeRanges[] = {{0xb000, 0xb0ff}, {0xd880, 0xd8ff}};
constexpr Range kXe2LpmGpmxmtRanges[] = {{0x388160, 0x38817f}, {0x389480, 0x3894cf}};
// The INSTANCE0 tables (xe2lpg_instance0 and xe3lpm_instance0) and registers in no table are all
// steered to group 0, instance 0, so they are not listed.

bool within(std::span<const Range> ranges, uint32_t reg) {
  return std::any_of(ranges.begin(), ranges.end(), [reg](const Range &range) {
    return (reg >= range.first) && (reg <= range.last);
  });
}

// The OOB workarounds' rules (xe_wa_oob.rules) the driver consults, where the GuC's parameters, its
// ADS's workaround KLVs, the idle delay and the GuC's reset ask for them. Rules naming DG2, PVC or
// PSMI never match here.
struct Oob {
  uint64_t number;
  bool (*rule)(const Match &);
};
const Oob kOob[] = {
    {13011645652, [](const Match &m) { return m.graphics(2004, 3005); }},
    {14014475959, [](const Match &) { return false; }}, // DG2
    {14018913170, [](const Match &m) { return m.graphics(1270, 1274) || m.media(1300); }},
    {14020001231, [](const Match &) { return false; }}, // with PSMI only
    {14022293748, [](const Match &m) { return m.graphics(2001, 3005); }},
    {14022866841,
     [](const Match &m) {
       return (m.graphics(3000) && m.graphicsStep(kStepA0, kStepB0)) ||
              (m.media(3000) && m.mediaStep(kStepA0, kStepB0));
     }},
    {14025515070,
     [](const Match &m) {
       return m.graphics(2004) || m.media(1301, 3000) || m.media(3002) || m.graphics(3000, 3001) ||
              m.graphics(3003, 3005) || m.media(3500) ||
              (m.graphics(3510) && m.graphicsStep(kStepA0, kStepB0));
     }},
    {14025883347, [](const Match &m) { return m.media(1301, 3500) || m.graphics(2004, 3005); }},
    {14025941587, [](const Match &m) { return m.graphics(2001, 3511) || m.media(1301, 3503); }},
    {16021333562, [](const Match &m) { return m.graphics(1200, 1274) || m.media(1300); }},
    {16022287689, [](const Match &m) { return m.graphics(2001) || m.graphics(2004); }},
    {16023105232, [](const Match &m) { return m.graphics(2001, 3005) || m.media(1301, 3002); }},
    {16023683509, [](const Match &) { return false; }}, // with PSMI only
    {16026007364, [](const Match &m) { return m.media(3000); }},
    {16026508708, [](const Match &m) { return m.graphics(1200, 3005) || m.media(1300, 3002); }},
    {16029897822, [](const Match &m) { return m.media(3500) || m.graphics(3510); }},
    {16030224309, [](const Match &m) { return m.graphics(3510); }},
    {18020744125, [](const Match &) { return false; }}, // PVC
    {18024947630,
     [](const Match &m) { return m.graphics(2001) || m.graphics(2004) || m.media(2000); }},
    {22011391025, [](const Match &) { return false; }}, // DG2
    {22012727170, [](const Match &) { return false; }}, // DG2's G11
    {22012727685, [](const Match &) { return false; }}, // DG2's G11
    {22012773006, [](const Match &m) { return m.graphics(1200, 1250); }},
    {22016122933, [](const Match &m) { return m.media(1300); }},
    {22019794406, [](const Match &m) { return m.graphics(2001, 3005); }},
    {22022079272, [](const Match &m) { return m.media(3503) || m.graphics(3510, 3511); }},
};

constexpr uint32_t firmwareVersion(unsigned major, unsigned minor) {
  return (major << 16) | (minor << 8);
}
constexpr uint32_t klv(uint16_t key, uint16_t length) { return (uint32_t{key} << 16) | length; }

constexpr size_t kPage = 4096;
// xe_lrc_reg_size from graphics 12.50: the LRC's execlists registers.
constexpr size_t kLrcRegisters = 96 * 4;
} // namespace

uint32_t computeEngines(const Facts &facts) { return (facts.fuse4 >> 16) & 0xf; } // CCS_EN_MASK
uint32_t decodeEngines(const Facts &facts) { return facts.mediaFuse & 0xff; }
uint32_t enhanceEngines(const Facts &facts) { return (facts.mediaFuse >> 16) & 0xf; }

uint32_t Setup::mask(unsigned engineClass) const {
  uint32_t mask = 0;
  for (const auto &engine : engines) {
    if (engine.engineClass == engineClass) {
      mask |= 1u << engine.instance;
    }
  }
  return mask;
}

const Engine *Setup::find(unsigned engineClass, unsigned instance) const {
  for (const auto &engine : engines) {
    if ((engine.engineClass == engineClass) && (engine.instance == instance)) {
      return &engine;
    }
  }
  return nullptr;
}

Steering steering(const Facts &facts, uint32_t reg) {
  if (facts.media) {
    auto absolute = (reg < kGsiLength) ? reg + kGsiOffset : reg;
    if (within(kXe2LpmGpmxmtRanges, absolute)) {
      // init_steering_oaddrm: the first media slice's unless it has no engines. xe 7.4 tests
      // engine IDs rather than their bits there, and so steers to group 1 on the XPS 13; no
      // register the driver touches is in these ranges.
      bool firstSlice = (decodeEngines(facts) & 1) || (enhanceEngines(facts) & 1);
      return {static_cast<uint8_t>(firstSlice ? 0 : 1), 0};
    }
    return {};
  }
  // init_steering_l3bank from graphics 20: the first L3 bank, four to a node, from the nodes
  // MIRROR_FUSE3 enables and the banks MIRROR_L3BANK_ENABLE gives each, as load_l3_bank_mask
  // reads them for graphics 30.
  auto nodes = (facts.fuse3 >> 16) & 0xffff;
  unsigned firstBank = (nodes && facts.l3BankEnable)
                           ? 32 * std::countr_zero(nodes) + std::countr_zero(facts.l3BankEnable)
                           : 0;
  unsigned node = firstBank / 4;
  if (within(kXelpgL3BankRanges, reg)) {
    return {static_cast<uint8_t>(node), static_cast<uint8_t>(firstBank % 4)};
  }
  if (within(kXe2NodeRanges, reg)) {
    return {static_cast<uint8_t>(node >> 1), static_cast<uint8_t>(node & 1)};
  }
  if (within(kXe2DssRanges, reg)) {
    // init_steering_dss: the first DSS either kind has, in groups the hwconfig table sizes (four
    // where it gives none).
    auto perGroup = facts.dssPerGroup ? facts.dssPerGroup : 4;
    auto dss = std::min(firstBit(facts.geometryDss), firstBit(facts.computeDss));
    return {static_cast<uint8_t>(dss / perGroup), static_cast<uint8_t>(dss % perGroup)};
  }
  if (within(kXe2SqidiPsmiRanges, reg)) {
    unsigned select = nodes ? std::countr_zero(nodes) : 0;
    return {static_cast<uint8_t>(select >> 1), static_cast<uint8_t>(select & 1)};
  }
  return {};
}

bool workaround(const Facts &facts, uint64_t number) {
  Setup none;
  Match match{facts, none, nullptr};
  for (const auto &oob : kOob) {
    if (oob.number == number) {
      return oob.rule(match);
    }
  }
  return false;
}

uint32_t gucWorkarounds(const Facts &facts, const Setup &setup) {
  auto has = [&facts](uint64_t number) { return workaround(facts, number); };
  uint32_t flags = 0;
  if (has(22012773006)) {
    flags |= guc::kWorkaroundPollCs;
  }
  if (has(14014475959)) {
    flags |= guc::kWorkaroundHoldCcsSwitchout;
  }
  // needs_wa_dual_queue: from graphics 12.70, any GT with compute engines. GUC_WA_PRE_PARSER is
  // for graphics before 12.70 only.
  if (has(22011391025) || setup.mask(kClassCompute)) {
    flags |= guc::kWorkaroundDualQueue;
  }
  if (has(22012727170) || has(22012727685)) {
    flags |= guc::kWorkaroundContextIsolation;
  }
  if (has(18020744125) && !setup.mask(kClassRender)) {
    flags |= guc::kWorkaroundRcsRegistersInCcsList;
  }
  if (has(14018913170)) {
    flags |= guc::kWorkaroundTscCheckOnRc6;
  }
  if (has(16023683509)) {
    flags |= guc::kWorkaroundSaveRestoreMcfgAtMc6;
  }
  return flags;
}

std::vector<uint32_t> workaroundKlvs(const Facts &facts, uint32_t firmware) {
  std::vector<uint32_t> klvs;
  auto has = [&facts](uint64_t number) { return workaround(facts, number); };
  if (has(16021333562)) {
    klvs.push_back(klv(0x9002, 0)); // BLOCK_INTERRUPTS_WHEN_MGSR_BLOCKED
  }
  if (has(18024947630)) {
    klvs.push_back(klv(0x9005, 0)); // GAM_PFQ_SHADOW_TAIL_POLLING
  }
  if (has(16022287689)) {
    klvs.push_back(klv(0x9007, 0)); // DISABLE_MTP_DURING_ASYNC_COMPUTE
  }
  if (has(14022866841)) {
    klvs.push_back(klv(0x900a, 0)); // WAKE_POWER_DOMAINS_FOR_OUTBOUND_MMIO
  }
  if (has(13011645652)) {
    // NP_RD_WRITE_TO_CLEAR_RCSM_AT_CGP_LATE_RESTORE: what the GuC writes to 0xb04 at RC6 exit.
    klvs.insert(klvs.end(), {klv(0x9008, 1), 0xc40});
  }
  if (has(14022293748) || has(22019794406)) {
    klvs.push_back(klv(0x9009, 0)); // BACK_TO_BACK_RCS_ENGINE_RESET
  }
  if ((firmware >= firmwareVersion(70, 44)) && has(16026508708)) {
    klvs.push_back(klv(0x900b, 0)); // RESET_BB_STACK_PTR_ON_VF_SWITCH
  }
  if ((firmware >= firmwareVersion(70, 47)) && has(16026007364)) {
    klvs.insert(klvs.end(), {klv(0x900c, 2), 0x0, 0xf}); // RESTORE_UNSAVED_MEDIA_CONTROL_REG
  }
  if (has(14020001231)) {
    klvs.push_back(klv(0x9004, 0)); // DISABLE_PSMI_INTERRUPTS_AT_C6_ENTRY_RESTORE_AT_EXIT
  }
  if (has(14025515070) && (firmware >= firmwareVersion(70, 53))) {
    klvs.push_back(klv(0x900e, 0)); // CLR_CS_INDIRECT_RING_STATE_IF_IDLE_AT_CTX_REG
  }
  if (has(22022079272) && (firmware >= firmwareVersion(70, 62))) {
    klvs.push_back(klv(0x900f, 0)); // REMAP_RANGED_TLB_INV
  }
  if (has(16029897822) && (firmware >= firmwareVersion(70, 69))) {
    klvs.push_back(klv(0x9010, 0)); // IGNORE_MMIO_READ_SEM_TOKEN_64 (not on Nova Lake S)
  }
  if (has(16030224309) && (firmware >= firmwareVersion(70, 73))) {
    klvs.push_back(klv(0x9011, 0)); // IGNORE_MULTIQ_CTX_COMPLETE_WITH_PREEMPT_IN_CSB
  }
  // GUC_FEATURE_KLV_DISABLE_MULTI_QUEUE goes only where configfs turns multiple queues off, and
  // xe's default leaves them on.
  return klvs;
}

Setup setUp(const Facts &facts) {
  Setup setup;
  auto expected = facts.media ? 3002u : 3003u;
  if (facts.version != expected) {
    setup.problem = "the driver has xe's rules for graphics 30.03 and media 30.02 only";
    return setup;
  }

  // The engines present, numbered within their class as the GuC numbers them.
  std::array<unsigned, 6> logical{};
  for (const auto &candidate : facts.media ? std::span<const Candidate>(kMediaCandidates)
                                           : std::span<const Candidate>(kPrimaryCandidates)) {
    if (!present(facts, candidate)) {
      continue;
    }
    Engine engine;
    engine.name = candidate.name;
    engine.engineClass = candidate.engineClass;
    engine.gucClass = candidate.gucClass;
    engine.instance = candidate.instance;
    engine.logicalInstance = logical[candidate.engineClass]++;
    engine.base = candidate.base;
    engine.domain = candidate.domain;
    setup.engines.push_back(std::move(engine));
  }
  if (setup.engines.empty()) {
    setup.problem = "the fuses leave no engines";
    return setup;
  }

  Match gtMatch{facts, setup, nullptr};
  for (const auto &entry : kGtEntries) {
    if (!entry.foreachEngine) {
      if (entry.rule(gtMatch)) {
        for (unsigned index = 0; index < entry.count; ++index) {
          add(setup.settings, entry.actions[index], 0, facts);
        }
      }
      continue;
    }
    for (const auto &engine : setup.engines) {
      Match match{facts, setup, &engine};
      if (entry.rule(match)) {
        for (unsigned index = 0; index < entry.count; ++index) {
          add(setup.settings, entry.actions[index], engine.base, facts);
        }
      }
    }
  }
  sortByRegister(setup.settings);

  for (auto &engine : setup.engines) {
    Match match{facts, setup, &engine};
    process(kEngineEntries, match, engine.base, engine.settings);
    auto allowed = whitelist(match);
    for (size_t slot = 0; (slot < allowed.size()) && (slot < kNonPrivilegedSlots); ++slot) {
      add(engine.settings,
          {static_cast<uint32_t>(engine.base + kForceToNonPrivileged + slot * 4), ~0u,
           allowed[slot].reg | allowed[slot].flags},
          0, facts);
    }
    sortByRegister(engine.settings);
    process(kContextEntries, match, engine.base, engine.contextSettings);
    sortByRegister(engine.contextSettings);
  }

  // xe_gt_idle_enable_pg: render on the primary GT; media, and each decode engine's HCP and MFX,
  // on the media GT.
  if (!facts.media) {
    setup.powergates = 1u << 0;
  } else {
    if (setup.mask(kClassVideoDecode) || setup.mask(kClassVideoEnhance)) {
      setup.powergates |= 1u << 1;
    }
    for (unsigned instance = 0; instance < 8; ++instance) {
      if (setup.mask(kClassVideoDecode) & (1u << instance)) {
        setup.powergates |= (1u << (3 + 2 * instance)) | (1u << (4 + 2 * instance));
      }
    }
  }
  return setup;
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

uint32_t timestampHz(uint32_t rpmConfig0) {
  switch ((rpmConfig0 >> 3) & 0x7) {
  case 0:
    return 12000000;
  case 1:
  case 2:
    return 19200000;
  case 3:
    return 12500000;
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
