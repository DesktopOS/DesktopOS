/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Xe3 GT and GuC registers
 *   Desktop Drivers
 **********************************************************/
/*
 * Copyright © 2023 Intel Corporation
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
#include <array>
#include <cstdint>

// The GT registers IntelGpu touches, at their offsets in BAR 0 as the primary GT sees them. The
// media GT's own copy of each below kGsiLength sits kGsiOffset further in (GtMmio adds it). Names
// follow Linux's xe regs/ headers (MIT), where the bit meanings are described.
namespace desktop::intel_gpu::gt {
// The media GT's window: xe's MEDIA_GT_GSI_OFFSET and MEDIA_GT_GSI_LENGTH.
inline constexpr uint32_t kGsiOffset = 0x380000;
inline constexpr uint32_t kGsiLength = 0x40000;

// A masked register's write: the upper half says which of the lower half's bits to change.
constexpr uint32_t maskedEnable(uint32_t bits) { return (bits << 16) | bits; }
constexpr uint32_t maskedDisable(uint32_t bits) { return bits << 16; }

// GMD_ID: the IP version each GT reports, as architecture.release and a revision.
inline constexpr uint32_t kGmdId = 0xd8c;
constexpr unsigned gmdArch(uint32_t id) { return id >> 22; }
constexpr unsigned gmdRelease(uint32_t id) { return (id >> 14) & 0xff; }
constexpr unsigned gmdRevision(uint32_t id) { return id & 0x3f; }

// Forcewake: a request register and its acknowledgment per domain, the driver's request being
// bit 0 (FORCEWAKE_KERNEL) as a masked write.
inline constexpr uint32_t kForcewakeGt = 0xa188;
inline constexpr uint32_t kForcewakeAckGt = 0xdfc; // FORCEWAKE_ACK_GT_MTL
inline constexpr uint32_t kForcewakeRender = 0xa278;
inline constexpr uint32_t kForcewakeAckRender = 0xd84;
constexpr uint32_t forcewakeVdbox(unsigned n) { return 0xa540 + n * 4; }
constexpr uint32_t forcewakeAckVdbox(unsigned n) { return 0xd50 + n * 4; }
constexpr uint32_t forcewakeVebox(unsigned n) { return 0xa560 + n * 4; }
constexpr uint32_t forcewakeAckVebox(unsigned n) { return 0xd70 + n * 4; }
inline constexpr uint32_t kForcewakeGsc = 0xa618;
inline constexpr uint32_t kForcewakeAckGsc = 0xdf8;
inline constexpr uint32_t kForcewakeKernel = 1u << 0;
// The domains, as bits of a set: the GT's, render's, each decode and enhancement engine's, and
// the GSC's.
inline constexpr uint32_t kDomainGt = 1u << 0;
inline constexpr uint32_t kDomainRender = 1u << 1;
constexpr uint32_t domainVdbox(unsigned n) { return 1u << (2 + n); }
constexpr uint32_t domainVebox(unsigned n) { return 1u << (10 + n); }
inline constexpr uint32_t kDomainGsc = 1u << 14;
inline constexpr unsigned kDomains = 15;

// Multicast/replicated registers: the semaphore shared with firmware, taken by a read returning 1
// and given back by writing 1, and the selector that steers a unicast access.
inline constexpr uint32_t kSteerSemaphore = 0xfd0;
inline constexpr uint32_t kMcrSelector = 0xfd4; // MTL_MCR_SELECTOR
inline constexpr uint32_t kMcrMulticast = 1u << 31;
constexpr uint32_t mcrSteer(unsigned group, unsigned instance) {
  return ((group & 0x1f) << 8) | (instance & 0xf);
}

// The PAT: 32 entries, the first eight at 0x4800 and the rest from 0x4848, and the entries for
// PCIe ATS and page table walks.
constexpr uint32_t patIndex(unsigned index) {
  return (index < 8) ? 0x4800 + index * 4 : 0x4848 + (index - 8) * 4;
}
inline constexpr uint32_t kPatAts = 0x47fc;
inline constexpr uint32_t kPatPta = 0x4820;

// XE2_PAT's fields.
constexpr uint32_t pat(unsigned noPromote, unsigned compression, unsigned l3Clos, unsigned l3Policy,
                       unsigned l4Policy, unsigned coherency) {
  return (noPromote << 10) | (compression << 9) | (l3Clos << 6) | (l3Policy << 4) |
         (l4Policy << 2) | coherency;
}

// xe3_lpg_pat_table. Index 2 is xe's write-back (coherent both ways), 3 its uncached, 15 the
// display's compressed write-through; 17 to 19 are reserved and left zero.
inline constexpr std::array<uint32_t, 32> kPat = {
    pat(0, 0, 0, 0, 3, 0),
    pat(0, 0, 0, 0, 3, 2),
    pat(0, 0, 0, 0, 3, 3),
    pat(0, 0, 0, 3, 3, 0),
    pat(0, 0, 0, 3, 0, 2),
    pat(0, 0, 0, 3, 3, 2),
    pat(1, 0, 0, 1, 3, 0),
    pat(0, 0, 0, 3, 0, 3),
    pat(0, 0, 0, 3, 0, 0),
    pat(0, 1, 0, 0, 3, 0),
    pat(0, 1, 0, 3, 0, 0),
    pat(1, 1, 0, 1, 3, 0),
    pat(0, 1, 0, 3, 3, 0),
    pat(0, 0, 0, 0, 0, 0),
    pat(0, 1, 0, 0, 0, 0),
    pat(1, 1, 0, 1, 1, 0),
    pat(0, 1, 0, 0, 3, 2),
    0,
    0,
    0,
    pat(0, 0, 1, 0, 3, 0),
    pat(0, 1, 1, 0, 3, 0),
    pat(0, 0, 1, 0, 3, 2),
    pat(0, 0, 1, 0, 3, 3),
    pat(0, 0, 2, 0, 3, 0),
    pat(0, 1, 2, 0, 3, 0),
    pat(0, 0, 2, 0, 3, 2),
    pat(0, 0, 2, 0, 3, 3),
    pat(0, 0, 3, 0, 3, 0),
    pat(0, 1, 3, 0, 3, 0),
    pat(0, 0, 3, 0, 3, 2),
    pat(0, 0, 3, 0, 3, 3),
};
inline constexpr uint32_t kPatAtsValue = pat(0, 0, 0, 0, 3, 3);
// The compressed entries the driver names: 12, uncached and not coherent, through which the copy
// engine clears flat CCS (XE_CACHE_NONE_COMPRESSION, as xe_migrate_clear maps what it clears);
// and 16, write-back and coherent one way (XE_CACHE_WB_COMPRESSION), the one clients compress
// through.
inline constexpr unsigned kPatCompressedUncached = 12;
inline constexpr unsigned kPatCompressedCoherent = 16;

// Frequency: the software request (in units of 50/3 MHz), the GT's own control, the fused range of
// each GT, and the frequency it runs at.
inline constexpr uint32_t kRpnSwReq = 0xa008;
constexpr uint32_t requestRatio(uint32_t ratio) { return ratio << 23; }
inline constexpr uint32_t kRpControl = 0xa024;
inline constexpr uint32_t kRpSwControlEnable = 2u << 9;
inline constexpr uint32_t kRpStateCap = 0x138000;      // MTL_RP_STATE_CAP
inline constexpr uint32_t kMediaRpStateCap = 0x138020; // MTL_MEDIAP_STATE_CAP
constexpr unsigned rp0(uint32_t cap) { return cap & 0x1ff; }
constexpr unsigned rpn(uint32_t cap) { return (cap >> 16) & 0x1ff; }
inline constexpr uint32_t kActualFrequency = 0xc60; // MTL_MIRROR_TARGET_WP1
constexpr unsigned actualRatio(uint32_t value) { return value & 0x1ff; }
// A frequency ratio in MHz, rounded as xe's decode_freq rounds it.
constexpr unsigned ratioMhz(unsigned ratio) { return (ratio * 50 + 1) / 3; }
// The GT's C-state, in the same register (MTL_CC_MASK): C0 running, C6 asleep, and the reset
// value in the deeper states only reached from C6, which xe_guc_pc_c_status counts as C6.
constexpr unsigned coreState(uint32_t value) { return (value >> 9) & 0xf; }
inline constexpr unsigned kCoreStateC0 = 0;
inline constexpr unsigned kCoreStateC6 = 3;
inline constexpr unsigned kCoreStateReset = 0xf;

// How long each GT has slept, in 1.28 µs units, wrapping at 32 bits (GT_GFX_RC6, MTL_MEDIA_MC6),
// and what limits its frequency now (GT0_PERF_LIMIT_REASONS, MTL_MEDIA_PERF_LIMIT_REASONS). None
// is in the media GT's window: each GT has its own address.
inline constexpr uint32_t kRc6Residency = 0x138108;
inline constexpr uint32_t kMediaMc6Residency = 0x138048;
inline constexpr unsigned kResidencyNanoseconds = 1280;
inline constexpr uint32_t kPerfLimitReasons = 0x1381a8;
inline constexpr uint32_t kMediaPerfLimitReasons = 0x138030;
inline constexpr uint32_t kPerfLimitReasonsMask = 0xde3;

inline constexpr uint32_t kPmInterruptMask = 0xa168; // PMINTRMSK
inline constexpr uint32_t kAratExpiredMask = 1u << 9;
inline constexpr uint32_t kGtPmConfig = 0x13816c; // not in the media GT's window
inline constexpr uint32_t kGtDoorbellEnable = 1u << 0;

// GuC.
inline constexpr uint32_t kGucStatus = 0xc000;
constexpr unsigned gucBootrom(uint32_t status) { return (status >> 1) & 0x7f; }
constexpr unsigned gucUkernel(uint32_t status) { return (status >> 8) & 0xff; }
constexpr unsigned gucMia(uint32_t status) { return (status >> 16) & 0x7; }
constexpr unsigned gucAuth(uint32_t status) { return status >> 30; }
inline constexpr uint32_t kGucHeaderInfo = 0xc014;
inline constexpr uint32_t kGucWopcmSize = 0xc050;
inline constexpr uint32_t kGucWopcmSizeMask = 0xfffff000;
inline constexpr uint32_t kGucWopcmLocked = 1u << 0;
inline constexpr uint32_t kGucShimControl = 0xc064;
inline constexpr uint32_t kGucEnableReadCacheLogic = 1u << 1;
inline constexpr uint32_t kGucEnableReadCacheForSram = 1u << 9;
inline constexpr uint32_t kGucEnableReadCacheForWopcm = 1u << 10;
inline constexpr uint32_t kGucEnableMiaClockGating = 1u << 15;
constexpr uint32_t gucMocsIndex(unsigned index) { return (index & 0xf) << 24; }
constexpr uint32_t softScratch(unsigned n) { return 0xc180 + n * 4; }
inline constexpr unsigned kSoftScratchCount = 16;
constexpr uint32_t uosRsaScratch(unsigned n) { return 0xc200 + n * 4; }
inline constexpr uint32_t kHucKernelLoadInfo = 0xc1dc; // HUC_KERNEL_LOAD_INFO
inline constexpr uint32_t kHucLoadSuccessful = 1u << 0;
inline constexpr uint32_t kDmaAddress0Low = 0xc300;
inline constexpr uint32_t kDmaAddress0High = 0xc304;
inline constexpr uint32_t kDmaAddress1Low = 0xc308;
inline constexpr uint32_t kDmaAddress1High = 0xc30c;
inline constexpr uint32_t kDmaSpaceWopcm = 7u << 16;
inline constexpr uint32_t kDmaSpaceGgtt = 8u << 16;
inline constexpr uint32_t kDmaCopySize = 0xc310;
inline constexpr uint32_t kDmaControl = 0xc314;
inline constexpr uint32_t kDmaUosMove = 1u << 4;
inline constexpr uint32_t kDmaHucKernel = 1u << 9;
inline constexpr uint32_t kDmaStart = 1u << 0;
inline constexpr uint32_t kGucWopcmOffset = 0xc340; // DMA_GUC_WOPCM_OFFSET
inline constexpr uint32_t kGucWopcmOffsetMask = 0xffffc000;
inline constexpr uint32_t kGucWopcmOffsetValid = 1u << 0;
inline constexpr uint32_t kGucSramStatus = 0xc398;
inline constexpr uint32_t kGucSramHandling = 3u << 7;
inline constexpr uint32_t kBootHashCheck = 0xc010;
inline constexpr uint32_t kGucBootUkernelValid = 1u << 31;
inline constexpr uint32_t kGucMaxIdleCount = 0xc3e4;
inline constexpr uint32_t kGucIdleFlowDisable = 1u << 31;
inline constexpr uint32_t kGdrst = 0x941c;
inline constexpr uint32_t kGdrstFull = 1u << 0;
inline constexpr uint32_t kGdrstGuc = 1u << 3;
inline constexpr uint32_t kGucMiaInReset = 1u << 0;
inline constexpr uint32_t kCcsMode = 0x14804;
inline constexpr uint32_t kDistDoorbellsPopulated = 0xd08; // DIST_DBS_POPULATED
constexpr unsigned doorbellsPerSqidi(uint32_t value) { return (value >> 16) & 0xff; }

// The GuC's own GGTT TLB, invalidated through its descriptors while the GuC does not run.
inline constexpr uint32_t kGucTlbInvalidateDescriptor0 = 0xcf7c;
inline constexpr uint32_t kGucTlbInvalidateValid = 1u << 0;
inline constexpr uint32_t kGucTlbInvalidateDescriptor1 = 0xcf80;
inline constexpr uint32_t kGucTlbInvalidateGgtt = 1u << 6;

// Messages to the GuC over registers, which lie outside the media GT's window: each GT has its own
// four message registers and its own doorbell.
inline constexpr uint32_t kGucHostInterrupt = 0x1901f0;
constexpr uint32_t swFlag(unsigned n) { return 0x190240 + n * 4; } // VF_SW_FLAG
inline constexpr uint32_t kMediaGucHostInterrupt = 0x190304;
constexpr uint32_t mediaSwFlag(unsigned n) { return 0x190310 + n * 4; } // MED_VF_SW_FLAG
inline constexpr unsigned kSwFlagCount = 4;

// Interrupts, in BAR 0 once for both GTs (xe_irq_regs.h).
inline constexpr uint32_t kMasterTileInterrupt = 0x190008; // DG1_MSTR_TILE_INTR
inline constexpr uint32_t kMasterTileEnable = 1u << 31;
inline constexpr uint32_t kGraphicsMaster = 0x190010; // GFX_MSTR_IRQ
// The graphics master's bit for the display, whose own tree the display engine walks from
// kDisplayInterruptControl (registers.h).
inline constexpr uint32_t kDisplayInterrupt = 1u << 16; // DISPLAY_IRQ
constexpr uint32_t gtInterruptDword(unsigned bank) { return 0x190018 + bank * 4; }
inline constexpr uint32_t kRenderCopyInterruptEnable = 0x190030;
inline constexpr uint32_t kVcsVecsInterruptEnable = 0x190034;
inline constexpr uint32_t kGucInterruptEnable = 0x190038; // GUC_SG_INTR_ENABLE
inline constexpr uint32_t kGpmInterruptEnable = 0x19003c;
inline constexpr uint32_t kCryptoInterruptEnable = 0x190040;
inline constexpr uint32_t kGscInterruptEnable = 0x190044;
inline constexpr uint32_t kCcsInterruptEnable = 0x190048;
constexpr uint32_t interruptIdentity(unsigned bank) { return 0x190060 + bank * 4; }
inline constexpr uint32_t kIdentityValid = 1u << 31;
constexpr uint32_t iirSelector(unsigned bank) { return 0x190070 + bank * 4; }
inline constexpr uint32_t kRcs0InterruptMask = 0x190090;
inline constexpr uint32_t kBcsInterruptMask = 0x1900a0;
inline constexpr uint32_t kVcs01InterruptMask = 0x1900a8;
inline constexpr uint32_t kVcs23InterruptMask = 0x1900ac;
inline constexpr uint32_t kVcs45InterruptMask = 0x1900b0;
inline constexpr uint32_t kVcs67InterruptMask = 0x1900b4;
inline constexpr uint32_t kVecs01InterruptMask = 0x1900d0;
inline constexpr uint32_t kVecs23InterruptMask = 0x1900d4;
inline constexpr uint32_t kHeci2InterruptMask = 0x1900e4;
inline constexpr uint32_t kGucInterruptMask = 0x1900e8; // GUC_SG_INTR_MASK
inline constexpr uint32_t kGpmInterruptMask = 0x1900ec;
inline constexpr uint32_t kCryptoInterruptMask = 0x1900f0;
inline constexpr uint32_t kGscInterruptMask = 0x1900f4;
inline constexpr uint32_t kCcs01InterruptMask = 0x190100;
inline constexpr uint32_t kCcs23InterruptMask = 0x190104;
inline constexpr uint32_t kBcs12InterruptMask = 0x190110;
inline constexpr uint32_t kBcs34InterruptMask = 0x190114;
inline constexpr uint32_t kBcs56InterruptMask = 0x190118;
inline constexpr uint32_t kBcs78InterruptMask = 0x19011c;
// The two engines' halves of an enable or mask register, and what an engine raises.
constexpr uint32_t engine1(uint32_t bits) { return bits << 16; }
constexpr uint32_t engine0(uint32_t bits) { return bits & 0xffff; }
inline constexpr uint32_t kUserInterrupt = 1u << 0; // GT_MI_USER_INTERRUPT
inline constexpr uint32_t kFlushComplete = 1u << 4; // GT_FLUSH_COMPLETE_INTERRUPT
// The GuC's interrupt bits: messages for the driver, and its first software interrupt, which asks
// the driver to read SOFT_SCRATCH(15).
inline constexpr uint16_t kGucToHost = 1u << 15;
inline constexpr uint16_t kGucSoftware0 = 1u << 0;
// The PCU's and GU_MISC's interrupt blocks: ISR, IMR, IIR, IER from each base.
inline constexpr uint32_t kPcuInterrupts = 0x444e0;
inline constexpr uint32_t kGuMiscInterrupts = 0x444f0;
} // namespace desktop::intel_gpu::gt
