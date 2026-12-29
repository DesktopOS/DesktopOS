/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Xe3 display registers
 *   Desktop Drivers
 **********************************************************/
/*
 * Copyright © 2023-2025 Intel Corporation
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
#include "mmio.h"

#include <array>
#include <cstddef>
#include <cstdint>

// The display engine registers IntelGpu touches, at their offsets in BAR 0: transcoder A's and pipe
// A's, which onPipe turns into another's, and each port's by where its block is (Port). Names
// follow Linux's i915 and xe display headers (MIT), where the bit meanings are described; values
// the driver writes whole are composed from those fields beside the code that writes them.
namespace desktop::intel_gpu {

namespace reg {
// The pipes this engine has, each with a transcoder of its own.
inline constexpr unsigned kPipes = 3;

// Pipe `pipe`'s register, or its transcoder's, from pipe A's at `offset`: each block of them comes
// again at a step of its own.
constexpr uint32_t onPipe(uint32_t offset, unsigned pipe) {
  auto step = ((offset & ~0xfffu) == 0x60000) || ((offset & ~0xfffu) == 0x70000) ? 0x1000u
              : (offset & ~0xffu) == 0x49000                                     ? 0x100u // color
              : (offset & ~0x7ffu) == 0x4a000 ? 0x800u // its LUTs
              : (offset & ~0x7ffu) == 0x68000 ? 0x800u // scalers
              : (offset & ~0xffu) == 0x78000  ? 0x200u // DSS
              : (offset & ~0x3ffu) == 0x5f000 ? 0x400u // the DMC
              : (offset & ~0xfu) == 0x44400   ? 0x10u  // interrupts
                                              : 0x4u;  // WM_LINETIME and TRANS_CLK_SEL
  return offset + step * pipe;
}

// A port of the display engine: its DDI's registers, its block in the PICA, which holds its PHY's
// and AUX channel's, and how a transcoder names it. A Type-C port's PHY is the display's only while
// the display owns it (TypeCPort).
struct Port {
  uint32_t buffer;         // DDI_BUF_CTL
  uint32_t clockFrequency; // DDI_CLK_VALFREQ
  uint32_t block;          // XELPDP_PORT_BUF_CTL1
  uint32_t function;       // TRANS_DDI_FUNC_CTL's TGL_TRANS_DDI_SELECT_PORT
  uint32_t clockSelect;    // TRANS_CLK_SEL's TGL_TRANS_CLK_SEL_PORT, which names its PHY
};
// Port A, the panel's, on PHY A; and ports TC1 and TC2, which Linux also calls D and E, on PHYs F
// and G.
inline constexpr Port kPortA = {0x64000, 0x64030, 0x16fa00, 1u << 27, 1u << 28};
inline constexpr std::array<Port, 2> kTypeCPorts = {{
    {0x64300, 0x64330, 0x16f200, 4u << 27, 6u << 28},
    {0x64400, 0x64430, 0x16f400, 5u << 27, 7u << 28},
}};
inline constexpr unsigned kTypeC = kTypeCPorts.size();
// A port's registers in its block: XELPDP_PORT_BUF_CTL1 to 3, the AUX channel's control and data
// (XELPDP_DP_AUX_CH_CTL, _DATA1 to 5), the PHY's message bus (XELPDP_PORT_M2P_MSGBUS_CTL,
// _P2M_MSGBUS_STATUS and _MSGBUS_TIMER, lane 1 four bytes on), its clocks
// (XELPDP_PORT_CLOCK_CTL), and a Type-C port's hot plug (XELPDP_PORT_HOTPLUG_CTL).
inline constexpr uint32_t kPortBuffer1 = 0x00;
inline constexpr uint32_t kPortBuffer2 = 0x04;
inline constexpr uint32_t kPortBuffer3 = 0x08;
inline constexpr uint32_t kAuxControl = 0x10;
inline constexpr uint32_t kAuxData = 0x14;
inline constexpr uint32_t kMessageControl = 0x40;
inline constexpr uint32_t kMessageStatus = 0x48;
inline constexpr uint32_t kMessageTimer = 0x58;
inline constexpr uint32_t kPortClock = 0x60;
inline constexpr uint32_t kPortHotplug = 0x70;

// XELPDP_PORT_BUF_CTL1's bits for a Type-C port: its data from Thunderbolt's tunnel, the display
// owning its PHY, and the Type-C subsystem's power, asked for and on.
inline constexpr uint32_t kIoSelectThunderbolt = 1u << 11;
inline constexpr uint32_t kPhyOwnership = 1u << 6;
inline constexpr uint32_t kTypeCPowerRequest = 1u << 5;
inline constexpr uint32_t kTypeCPowerState = 1u << 4;
// XELPDP_PORT_HOTPLUG_CTL: detection in DisplayPort's alternate mode, and the pulses seen, cleared
// by writing them back.
inline constexpr uint32_t kHotplugAltEnable = 1u << 2;
inline constexpr uint32_t kHotplugAltLong = 1u << 1;
inline constexpr uint32_t kHotplugAltShort = 1u << 0;

// TCSS_DDI_STATUS, a Type-C port's state in the Type-C subsystem, the next port's four bytes on:
// ready for the display, and the pin assignment its cable was given.
inline constexpr uint32_t kTypeCStatus = 0x161500;
inline constexpr uint32_t kTypeCReady = 1u << 2;
inline constexpr uint32_t kPinAssignmentShift = 25;
inline constexpr uint32_t kPinAssignmentMask = 0xf;
// The mailbox that tells the subsystem of a power request first (Wa_14020908590, display 30.x).
inline constexpr uint32_t kTypeCMailboxCommand = 0x161300; // TCSS_DISP_MAILBOX_IN_CMD
inline constexpr uint32_t kTypeCMailboxData = 0x161304;    // TCSS_DISP_MAILBOX_IN_DATA
inline constexpr uint32_t kTypeCMailboxBusy = 1u << 31;
inline constexpr uint32_t kTypeCMailboxPower = 1;

// The GGTT, eight megabytes into BAR 0, and its entries.
inline constexpr uint32_t kGgtt = 0x800000;
inline constexpr uint64_t kPtePresent = 1u << 0;
// On graphics 12.70 and later, an address in BAR 2 rather than a physical one (xe's
// detect_bar2_integrated: stolen memory sits eight megabytes into BAR 2, after the GGTT).
inline constexpr uint64_t kPteDeviceMemory = 1u << 1;
inline constexpr uint64_t kPteAddress = ((uint64_t{1} << 52) - 1) & ~uint64_t{0xfff};

// Power wells and DC states.
inline constexpr uint32_t kPowerWellControl1 = 0x45400; // HSW_PWR_WELL_CTL1, the BIOS's requests
inline constexpr uint32_t kPowerWellControl2 = 0x45404; // HSW_PWR_WELL_CTL2, the driver's
inline constexpr uint32_t kFuseStatus = 0x42000;        // SKL_FUSE_STATUS
inline constexpr uint32_t kFusePg0 = 1u << 27;
inline constexpr uint32_t kPicaPowerControl = 0x16fe04; // XE2LPD_PICA_PW_CTL
inline constexpr uint32_t kPicaPowerRequest = 1u << 31;
inline constexpr uint32_t kPicaPowerStatus = 1u << 30;
inline constexpr uint32_t kDcStateEnable = 0x45504; // DC_STATE_EN
inline constexpr uint32_t kDcStateDebug = 0x45520;  // DC_STATE_DEBUG
inline constexpr uint32_t kDmcDc5Count = 0x134154;  // DG1_DMC_DEBUG_DC5_COUNT
inline constexpr uint32_t kResetWarning = 0x46408;  // HSW_NDE_RSTWRN_OPT
inline constexpr uint32_t kResetHandshake = 1u << 4;

// Clocks, buffers and arbitration.
inline constexpr uint32_t kCdclkControl = 0x46000;   // CDCLK_CTL
inline constexpr uint32_t kCdclkPllEnable = 0x46070; // BXT_DE_PLL_ENABLE
inline constexpr uint32_t kCdclkSquash = 0x46008;    // CDCLK_SQUASH_CTL
// What the display asks of the power controller for what it drives
// (XELPDP_INITIATE_PMDEMAND_REQUEST), and a request of it on its way (GEN12_DCPR_STATUS_1).
inline constexpr uint32_t kDemand0 = 0x45230;
inline constexpr uint32_t kDemand1 = 0x45234;
inline constexpr uint32_t kDemandRequest = 1u << 31;
inline constexpr uint32_t kDemandStatus = 0x46440;
inline constexpr uint32_t kDemandInFlight = 1u << 26;
inline constexpr uint32_t kDbufControl[] = {0x45008, 0x44fe8, 0x44300, 0x44304}; // DBUF_CTL_S0..3
inline constexpr uint32_t kDbufPowerRequest = 1u << 31;
inline constexpr uint32_t kDbufPowerState = 1u << 30;
inline constexpr uint32_t kMbusControl = 0x4438c;      // MBUS_CTL
inline constexpr uint32_t kMbusDboxControl = 0x7003c;  // PIPE_MBUS_DBOX_CTL(A)
inline constexpr uint32_t kPackageCLatency = 0x46460;  // LNL_PKG_C_LATENCY
inline constexpr uint32_t kNoPackageCLatency = 0x1fff; // no line time or latency to keep to
inline constexpr uint32_t kLatencyLp01 = 0x45780;      // MTL_LATENCY_LP0_LP1
inline constexpr uint32_t kLatencyLp23 = 0x45784;
inline constexpr uint32_t kLatencyLp45 = 0x45788;
inline constexpr uint32_t kLatencySagv = 0x4578c; // MTL_LATENCY_SAGV
inline constexpr uint32_t kMemoryInfo = 0x45700;  // MTL_MEM_SS_INFO_GLOBAL
inline constexpr uint32_t kLinetime = 0x45270;    // WM_LINETIME(A)

// Pipe A.
inline constexpr uint32_t kPipeSource = 0x6001c;  // PIPESRC
inline constexpr uint32_t kPipeMisc = 0x70030;    // PIPE_MISC
inline constexpr uint32_t kPipeChicken = 0x70038; // PIPE_CHICKEN
inline constexpr uint32_t kBottomColor = 0x70034; // SKL_BOTTOM_COLOR
inline constexpr uint32_t kGammaMode = 0x4a480;   // GAMMA_MODE
inline constexpr uint32_t kCscMode = 0x49028;     // PIPE_CSC_MODE
// The pipe's color (color.h): the CSC's pre-offsets, coefficients (RY_GY, BY, RU_GU, BU, RV_GV,
// BV) and post-offsets, each a register apart; the pre-CSC LUT's index and data; and the post-CSC
// LUT's, with the maxima of its two extended ranges, a channel a register.
inline constexpr uint32_t kCscPreOffset = 0x49030;    // PIPE_CSC_PREOFF_HI
inline constexpr uint32_t kCscCoefficients = 0x49010; // PIPE_CSC_COEFF_RY_GY
inline constexpr uint32_t kCscPostOffset = 0x49040;   // PIPE_CSC_POSTOFF_HI
inline constexpr uint32_t kDegammaIndex = 0x4a484;    // PRE_CSC_GAMC_INDEX
inline constexpr uint32_t kDegammaData = 0x4a488;     // PRE_CSC_GAMC_DATA
inline constexpr uint32_t kDegammaAutoIncrement = 1u << 10;
inline constexpr uint32_t kPaletteIndex = 0x4a400; // PREC_PAL_INDEX
inline constexpr uint32_t kPaletteData = 0x4a404;  // PREC_PAL_DATA
inline constexpr uint32_t kPaletteAutoIncrement = 1u << 15;
inline constexpr uint32_t kPaletteMaximum = 0x4a410;          // PREC_PAL_GC_MAX
inline constexpr uint32_t kPaletteExtendedMaximum = 0x4a420;  // PREC_PAL_EXT_GC_MAX
inline constexpr uint32_t kPaletteExtended2Maximum = 0x4a430; // PREC_PAL_EXT2_GC_MAX
inline constexpr uint32_t kLut3dControl = 0x490a4;            // LUT_3D_CTL
inline constexpr uint32_t kScalerControl = 0x68180;           // PS_CTRL(A, 0)
inline constexpr uint32_t kScalerPosition = 0x68170;
inline constexpr uint32_t kScalerSize = 0x68174;
inline constexpr uint32_t kScanline = 0x70000; // PIPEDSL
inline constexpr uint32_t kScanlineMask = 0xfffff;
inline constexpr uint32_t kFrameCount = 0x70040; // PIPE_FRMCOUNT
// Pipe A's interrupts (GEN8_DE_PIPE_IRQ_REGS): what is raised now, what may latch into the
// identity register, what latched, and what of that interrupts. In the pipe's power well.
inline constexpr uint32_t kPipeInterruptStatus = 0x44400;
inline constexpr uint32_t kPipeInterruptMask = 0x44404;
inline constexpr uint32_t kPipeInterruptIdentity = 0x44408;
inline constexpr uint32_t kPipeInterruptEnable = 0x4440c;
inline constexpr uint32_t kPipeVblank = 1u << 0;        // GEN8_PIPE_VBLANK
inline constexpr uint32_t kPipePlaneFlipDone = 1u << 3; // GEN9_PIPE_PLANE1_FLIP_DONE
inline constexpr uint32_t kPipeUnderrun = 1u << 31;     // GEN8_PIPE_FIFO_UNDERRUN
// The display's master (GEN11_DISPLAY_INT_CTL): its enable, and pipe A's identity pending.
inline constexpr uint32_t kDisplayInterruptControl = 0x44200;
inline constexpr uint32_t kDisplayInterruptEnable = 1u << 31;
inline constexpr uint32_t kDisplayPipeA = 1u << 16;
inline constexpr uint32_t kDisplaySouth = 1u << 23; // GEN8_DE_PCH_IRQ
// The display's other interrupt blocks, each ISR, IMR, IIR and IER from its base, which firmware
// may leave enabled: the DE port's, DE misc's, the PICA's (Type-C hotplug) and the south
// display's, through which the PICA's come. Transcoder A's PSR block has only a mask and an
// identity.
inline constexpr uint32_t kInterruptMask = 0x4;
inline constexpr uint32_t kInterruptIdentity = 0x8;
inline constexpr uint32_t kInterruptEnable = 0xc;
inline constexpr uint32_t kPicaInterrupt = 0x16fe50;
inline constexpr uint32_t kSouthInterrupt = 0xc4000;
inline constexpr std::array<uint32_t, 4> kOtherInterruptBlocks = {0x44440, 0x44460, kPicaInterrupt,
                                                                  kSouthInterrupt};
inline constexpr uint32_t kSouthPica = 1u << 31; // SDE_PICAINTERRUPT
// A display on a Type-C port in DisplayPort's alternate mode (XELPDP_DP_ALT_HOTPLUG): in the PICA's
// status register, whether one is there now.
constexpr uint32_t typeCHotplug(unsigned port) { return 1u << (16 + port); }
inline constexpr uint32_t kPsrInterruptMask = 0x60814;
inline constexpr uint32_t kPsrInterruptIdentity = 0x60818;

// Transcoder A.
inline constexpr uint32_t kTranscoderHtotal = 0x60000;
inline constexpr uint32_t kTranscoderHblank = 0x60004;
inline constexpr uint32_t kTranscoderHsync = 0x60008;
inline constexpr uint32_t kTranscoderVtotal = 0x6000c;
inline constexpr uint32_t kTranscoderVblank = 0x60010;
inline constexpr uint32_t kTranscoderVsync = 0x60014;
inline constexpr uint32_t kTranscoderVsyncShift = 0x60028;
inline constexpr uint32_t kTranscoderMultiplier = 0x6002c;
inline constexpr uint32_t kDataM = 0x60030; // PIPE_DATA_M1
inline constexpr uint32_t kDataN = 0x60034;
inline constexpr uint32_t kLinkM = 0x60040; // PIPE_LINK_M1
inline constexpr uint32_t kLinkN = 0x60044;
inline constexpr uint32_t kContextLatency = 0x6007c;  // TRANS_SET_CONTEXT_LATENCY
inline constexpr uint32_t kMinHblank = 0x600ac;       // DP_MIN_HBLANK_CTL
inline constexpr uint32_t kDp2Control = 0x600a0;      // TRANS_DP2_CTL
inline constexpr uint32_t kVideoDipControl = 0x60200; // VIDEO_DIP_CTL
inline constexpr uint32_t kDipVscEnable = 1u << 20;   // VIDEO_DIP_ENABLE_VSC_HSW
inline constexpr uint32_t kDipVscSoftware = 2u << 25; // VSC_DIP_HW_DATA_SW_HEA
inline constexpr uint32_t kDipGmpEnable = 1u << 4;    // VIDEO_DIP_ENABLE_GMP_HSW
inline constexpr uint32_t kDipGmpData = 0x602e0;      // HSW_TVIDEO_DIP_GMP_DATA
inline constexpr uint32_t kDipVscData = 0x60320;      // HSW_TVIDEO_DIP_VSC_DATA
inline constexpr uint32_t kEmpAsSdp = 0x60204;        // EMP_AS_SDP_TL
inline constexpr uint32_t kDdiFunction = 0x60400;     // TRANS_DDI_FUNC_CTL
inline constexpr uint32_t kDdiFunction2 = 0x60404;
inline constexpr uint32_t kMsaMisc = 0x60410;                 // TRANS_MSA_MISC
inline constexpr uint32_t kChickenTranscoder = 0x604e0;       // MTL_CHICKEN_TRANS
inline constexpr uint32_t kTrainingControl = 0x60540;         // DP_TP_CTL (TGL+, per transcoder)
inline constexpr uint32_t kTrainingStatus = 0x60544;          // DP_TP_STATUS
inline constexpr uint32_t kAlpmControl = 0x60950;             // ALPM_CTL
inline constexpr uint32_t kTranscoderConfiguration = 0x70008; // TRANSCONF
inline constexpr uint32_t kTranscoderClock = 0x46140;         // TRANS_CLK_SEL(A)
inline constexpr uint32_t kDsc = 0x78000;                     // DSS_CTL1

// TRANSCONF.
inline constexpr uint32_t kTranscoderEnable = 1u << 31;
inline constexpr uint32_t kTranscoderState = 1u << 30;

// Variable refresh, on transcoder A.
inline constexpr uint32_t kVrrControl = 0x60420; // TRANS_VRR_CTL
inline constexpr uint32_t kVrrVmax = 0x60424;
inline constexpr uint32_t kVrrStatus = 0x6042c;
inline constexpr uint32_t kVrrVmin = 0x60434;
inline constexpr uint32_t kVrrFlipline = 0x60438;
inline constexpr uint32_t kVrrVsync = 0x60078;
inline constexpr uint32_t kPush = 0x60a70; // TRANS_PUSH
inline constexpr uint32_t kVrrEnable = 1u << 31;
inline constexpr uint32_t kVrrFlipLineEnable = 1u << 29;
inline constexpr uint32_t kVrrLive = 1u << 31; // TRANS_VRR_STATUS's VRR_STATUS_VRR_EN_LIVE
inline constexpr uint32_t kPushEnable = 1u << 31;
inline constexpr uint32_t kPushSend = 1u << 30;
// LNL_TRANS_PUSH_PSR_PR_EN, which xe sets on every write from Lunar Lake on.
inline constexpr uint32_t kPushPsr = 1u << 16;

// The first plane of pipe A, and the cursor and other planes the driver keeps off.
inline constexpr uint32_t kPlaneControl = 0x70180;
inline constexpr uint32_t kPlaneStride = 0x70188;
inline constexpr uint32_t kPlanePosition = 0x7018c;
inline constexpr uint32_t kPlaneSize = 0x70190;
inline constexpr uint32_t kPlaneKeyValue = 0x70194;
inline constexpr uint32_t kPlaneKeyMask = 0x70198;
inline constexpr uint32_t kPlaneSurface = 0x7019c;
inline constexpr uint32_t kPlaneKeyMax = 0x701a0;
inline constexpr uint32_t kPlaneOffset = 0x701a4;
inline constexpr uint32_t kPlaneSurfaceLive = 0x701ac;
inline constexpr uint32_t kPlaneChromaUpsampling = 0x701c8; // PLANE_CUS_CTL
inline constexpr uint32_t kPlaneColor = 0x701cc;            // PLANE_COLOR_CTL
inline constexpr uint32_t kPlaneWatermark = 0x70240;        // PLANE_WM(A, 1, level), +4 a level
inline constexpr uint32_t kPlaneWatermarkSagv = 0x70258;
inline constexpr uint32_t kPlaneWatermarkSagvTransition = 0x7025c;
inline constexpr uint32_t kPlaneWatermarkTransition = 0x70268;
inline constexpr uint32_t kPlaneMinBuffer = 0x70274;
inline constexpr uint32_t kPlaneBuffer = 0x7027c;
// The next plane's registers are this far on, to plane 5.
inline constexpr uint32_t kPlaneStep = 0x100;
inline constexpr unsigned kPlanes = 5;
inline constexpr uint32_t kCursorControl = 0x70080;
inline constexpr uint32_t kCursorBase = 0x70084;
inline constexpr uint32_t kCursorPosition = 0x70088;
inline constexpr uint32_t kCursorSurfaceLive = 0x700ac; // CUR_SURFLIVE
inline constexpr uint32_t kCursorWatermark = 0x70140;
inline constexpr uint32_t kCursorWatermarkSagv = 0x70158;
inline constexpr uint32_t kCursorWatermarkSagvTransition = 0x7015c;
inline constexpr uint32_t kCursorWatermarkTransition = 0x70168;
inline constexpr uint32_t kCursorBuffer = 0x7017c;
// The cursor 256 by 256 in ARGB8888, premultiplied (MCURSOR_MODE_256_ARGB_AX), the only picture
// the driver gives it; CUR_POS's signs and magnitudes.
inline constexpr uint32_t kCursorArgb256 = 0x23;
inline constexpr uint32_t kCursorSide = 256;
inline constexpr uint32_t kCursorBytes = kCursorSide * kCursorSide * 4;
inline constexpr uint32_t kCursorYNegative = 1u << 31;
inline constexpr uint32_t kCursorXNegative = 1u << 15;
inline constexpr uint32_t kCursorMagnitude = 0x7fff;
inline constexpr unsigned kWatermarkLevels = 6;

inline constexpr uint32_t kPlaneEnable = 1u << 31;
inline constexpr uint32_t kPlaneFormatMask = 0x1fu << 23;
inline constexpr uint32_t kPlaneFormatXrgb8888 = 4u << 24;
inline constexpr uint32_t kPlaneFormatXrgb2101010 = 2u << 24;
inline constexpr uint32_t kPlaneTilingMask = 0x7u << 10;
inline constexpr uint32_t kPlaneTiled4 = 5u << 10;
inline constexpr uint32_t kPlaneRenderDecompression = 1u << 15;
inline constexpr uint32_t kPlaneDecompression = kPlaneRenderDecompression | (1u << 4);
inline constexpr uint32_t kPlaneStrideMask = 0xfff;
// PLANE_STRIDE counts 64-byte units for a linear surface and Tile4's 128-byte-wide tiles for a
// tiled one.
inline constexpr uint32_t kPlaneStrideUnit = 64;
inline constexpr uint32_t kPlaneTileStrideUnit = 128;
inline constexpr uint32_t kSurfaceMask = ~uint32_t{0xfff};

// Frame buffer compression's first instance, FBC A, which compresses pipe A's first plane into a
// compressed frame buffer (CFB) in stolen memory. The other pipes' are not used.
inline constexpr uint32_t kFbcBase = 0x43200;      // ILK_DPFC_CB_BASE, an offset in stolen memory
inline constexpr uint32_t kFbcControl = 0x43208;   // ILK_DPFC_CONTROL
inline constexpr uint32_t kFbcStatus2 = 0x43214;   // ILK_DPFC_STATUS2
inline constexpr uint32_t kFbcStride = 0x43228;    // GLK_FBC_STRIDE
inline constexpr uint32_t kFbcDirtyRect = 0x43230; // XE3_FBC_DIRTY_RECT
inline constexpr uint32_t kFbcDirtyControl = 0x43234;  // XE3_FBC_DIRTY_CTL
inline constexpr uint32_t kFbcRenderState = 0x50380;   // MSG_FBC_REND_STATE
inline constexpr uint32_t kPipeClockGating2 = 0x60114; // MTL_PIPE_CLKGATE_DIS2, FBC A's
inline constexpr uint32_t kFbcEnable = 1u << 31;       // DPFC_CTL_EN
// DPFC_CTL_LIMIT: 0 for 1:1, 1 for 2:1, 2 for 4:1. DPFC_CTL_PLANE_BINDING, 12:11, is 0 for the
// first plane.
inline constexpr uint32_t kFbcLimitShift = 6;
inline constexpr uint32_t kFbcStrideOverride = 1u << 15;  // FBC_STRIDE_OVERRIDE
inline constexpr uint32_t kFbcDirtyRectEnable = 1u << 31; // FBC_DIRTY_RECT_EN
inline constexpr uint32_t kFbcDirtyEndShift = 16;         // FBC_DIRTY_RECT_END_LINE
inline constexpr uint32_t kFbcCompressedSegments = 0xfff; // DPFC_COMP_SEG_MASK_IVB
inline constexpr uint32_t kFbcNuke = 1u << 2;             // FBC_REND_NUKE
inline constexpr uint32_t kFbcGatingDisable = 1u << 6;    // MTL_DPFC_GATING_DIS

// The panel power sequencer.
inline constexpr uint32_t kPanelStatus = 0xc7200;  // PP_STATUS
inline constexpr uint32_t kPanelControl = 0xc7204; // PP_CONTROL
inline constexpr uint32_t kPanelOnDelays = 0xc7208;
inline constexpr uint32_t kPanelOffDelays = 0xc720c;
inline constexpr uint32_t kPanelPowerOn = 1u << 0;
inline constexpr uint32_t kPanelPowerReset = 1u << 1;
inline constexpr uint32_t kBacklightEnable = 1u << 2;
inline constexpr uint32_t kForceVdd = 1u << 3;
inline constexpr uint32_t kPowerCycleShift = 4; // BXT_POWER_CYCLE_DELAY, 8:4, 100 ms units + 1
inline constexpr uint32_t kPowerCycleMask = 0x1fu << kPowerCycleShift;
inline constexpr uint32_t kPanelOn = 1u << 31;           // PP_STATUS's PP_ON
inline constexpr uint32_t kPanelSequenceMask = 3u << 28; // PP_SEQUENCE
inline constexpr uint32_t kPanelCycleActive = 1u << 27;  // PP_CYCLE_DELAY_ACTIVE
inline constexpr uint32_t kPanelStateMask = 0xf;         // PP_SEQUENCE_STATE
inline constexpr uint32_t kPanelOnIdle = 0x8;

// The south display's first backlight PWM: its control, period and duty cycle, in cycles of its
// clock.
inline constexpr uint32_t kPwmControl = 0xc8250;
inline constexpr uint32_t kPwmPeriod = 0xc8254;
inline constexpr uint32_t kPwmDuty = 0xc8258;
inline constexpr uint32_t kPwmEnable = 1u << 31;

// The display microcontroller.
inline constexpr uint32_t kDmcProgram = 0x80000;     // DMC_PROGRAM(DMC_FW_MAIN's base, 0)
inline constexpr uint32_t kPipeDmcControl = 0x45250; // MTL_PIPEDMC_CONTROL, a pipe every four bits

// The codec that carries monitors' sound (audio.h): its link's frequency (AUD_FREQ_CNTRL) and pin
// buffer (AUD_PIN_BUF_CTL), the signal that wakes it (HSW_AUD_CHICKENBIT), and the core clock's
// ratio its time stamps are made by (AUD_TS_CDCLK_M and _N).
inline constexpr uint32_t kAudioFrequency = 0x65900;
inline constexpr uint32_t kAudioPinBuffer = 0x48414;
inline constexpr uint32_t kAudioPinBufferEnable = 1u << 31;
inline constexpr uint32_t kAudioChicken = 0x65f10;
inline constexpr uint32_t kAudioCodecWake = 1u << 15;
inline constexpr uint32_t kAudioStampM = 0x65ea0;
inline constexpr uint32_t kAudioStampN = 0x65ea4;
inline constexpr uint32_t kAudioStampEnable = 1u << 31;
// And each transcoder's part: HSW_AUD_CFG, with its N and HDMI pixel clock; its bits in
// HSW_AUD_PIN_ELD_CP_VLD, whether it takes sound and whether the hardware holds its display's
// description; and its early horizontal blank in AUD_CONFIG_BE.
constexpr uint32_t audioConfiguration(unsigned pipe) { return 0x65000 + 0x100 * pipe; }
inline constexpr uint32_t kAudioDisplayPort = 1u << 29; // AUD_CONFIG_N_VALUE_INDEX
inline constexpr uint32_t kAudioProgramN = 1u << 28;    // AUD_CONFIG_N_PROG_ENABLE
inline constexpr uint32_t kAudioNMask = (0xffu << 20) | (0xfffu << 4);
inline constexpr uint32_t kAudioClockMask = kAudioNMask | (0xfu << 16);
inline constexpr uint32_t kAudioPins = 0x650c0;
constexpr uint32_t audioOutputEnable(unsigned pipe) { return 1u << (4 * pipe + 2); }
constexpr uint32_t audioDescriptionValid(unsigned pipe) { return 1u << (4 * pipe); }
inline constexpr uint32_t kAudioBackEnd = 0x65ef0;
constexpr uint32_t audioEarlyBlank(unsigned pipe) { return 1u << (24 + pipe); }

// CPU_VGACNTRL: the legacy VGA plane, which firmware may leave on.
inline constexpr uint32_t kVgaControl = 0x41000;
inline constexpr uint32_t kVgaDisable = 1u << 31;
} // namespace reg
} // namespace desktop::intel_gpu
