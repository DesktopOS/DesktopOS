/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display output registers
 *   Desktop Drivers
 **********************************************************/
/*
 * Copyright (C) 2017  Advanced Micro Devices, Inc.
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
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 */
#pragma once
#include "registers.h"

#include <cstdint>

// DCN 1.0's display output: the link and stream encoders, the AUX channels, hot plug detection, the
// panel power sequencer, the first timing generator and its clocks, and the power domains, from
// Linux's dcn_1_0_offset.h and dcn_1_0_sh_mask.h (MIT licensed), as registers.h takes the rest. A
// block with several instances is named by its first; at() reaches the others. See panel.h.
namespace desktop::amdgpu {

inline constexpr uint32_t kDigStride = 0x100;
inline constexpr uint32_t kAuxStride = 0x1c;
inline constexpr uint32_t kHpdStride = 0x8;
inline constexpr uint32_t kDdcStride = 0x4;
inline constexpr uint32_t kI2cLineStride = 0x2;
inline constexpr uint32_t kOtgStride = 0x80;
inline constexpr uint32_t kDomainStride = 0x2;

// Instance `instance` of a block whose instances are `stride` registers apart.
constexpr Register at(const Register &reg, unsigned instance, uint32_t stride) {
  return Register{reg.block, reg.segment, reg.offset + instance * stride, reg.name};
}
// Each DIG and its DP encoder, by instance; a later instance's are kDigStride registers on.
// Instance n drives UNIPHY n.
inline constexpr Register kDigFeCntl{Block::kDce, 2, 0x2068, "DIG0_DIG_FE_CNTL"};
inline constexpr uint32_t kDigSourceSelect = 0x00000007;
inline constexpr uint32_t kDigStart = 0x00000400;
inline constexpr Register kDigBeCntl{Block::kDce, 2, 0x20af, "DIG0_DIG_BE_CNTL"};
inline constexpr uint32_t kDigMode = 0x00070000;
inline constexpr unsigned kDigModeShift = 16;
inline constexpr uint32_t kDigHpdSelect = 0x70000000;
inline constexpr unsigned kDigHpdSelectShift = 28;
inline constexpr uint32_t kDigFeSourceSelect = 0x00007f00;
inline constexpr unsigned kDigFeSourceSelectShift = 8;
inline constexpr Register kDigBeEnCntl{Block::kDce, 2, 0x20b0, "DIG0_DIG_BE_EN_CNTL"};
inline constexpr uint32_t kDigEnable = 0x00000001;
inline constexpr Register kDpConfig{Block::kDce, 2, 0x210b, "DP0_DP_CONFIG"};
inline constexpr uint32_t kDpUdiLanes = 0x00000003;
inline constexpr Register kDpLinkCntl{Block::kDce, 2, 0x2108, "DP0_DP_LINK_CNTL"};
inline constexpr uint32_t kDpLinkTrainingComplete = 0x00000010;
inline constexpr Register kDpDphyCntl{Block::kDce, 2, 0x2117, "DP0_DP_DPHY_CNTL"};
inline constexpr uint32_t kDphyBypass = 0x00010000;
inline constexpr Register kDpDphyTrainingPatternSel{Block::kDce, 2, 0x2118,
                                                    "DP0_DP_DPHY_TRAINING_PATTERN_SEL"};
inline constexpr Register kDpDphyPrbsCntl{Block::kDce, 2, 0x211d, "DP0_DP_DPHY_PRBS_CNTL"};
inline constexpr uint32_t kDphyPrbsEnable = 0x00000001;
inline constexpr Register kDpDphyScramCntl{Block::kDce, 2, 0x211e, "DP0_DP_DPHY_SCRAM_CNTL"};
inline constexpr uint32_t kDphyScramblerAdvance = 0x00000010;
inline constexpr uint32_t kDphyScramblerBsCount = 0x0003ff00;
inline constexpr unsigned kDphyScramblerBsCountShift = 8;
inline constexpr Register kDpLinkFramingCntl{Block::kDce, 2, 0x2113, "DP0_DP_LINK_FRAMING_CNTL"};
// The source's panel mode, whose 1 is eDP's alternate scrambler reset. dcn_1_0_offset.h leaves it
// out, at the offset DCE and DCN 3 give it, since amdgpu enables it on DCN 1.0 through the PSP's
// display topology application rather than by register.
inline constexpr Register kDpDphyInternalCtrl{Block::kDce, 2, 0x210f, "DP0_DP_DPHY_INTERNAL_CTRL"};
inline constexpr uint32_t kDphyPanelModeEdp = 0x00000001;
inline constexpr uint32_t kDpIdleBsInterval = 0x0003ffff;
inline constexpr uint32_t kDpVbidDisable = 0x01000000;
inline constexpr uint32_t kDpVidEnhancedFrameMode = 0x10000000;
inline constexpr Register kDpVidStreamCntl{Block::kDce, 2, 0x210c, "DP0_DP_VID_STREAM_CNTL"};
inline constexpr uint32_t kDpVidStreamEnable = 0x00000001;
inline constexpr uint32_t kDpVidStreamDisDefer = 0x00000300;
inline constexpr unsigned kDpVidStreamDisDeferShift = 8;
inline constexpr uint32_t kDpVidStreamStatus = 0x00010000;
inline constexpr Register kDpSteerFifo{Block::kDce, 2, 0x210d, "DP0_DP_STEER_FIFO"};
inline constexpr uint32_t kDpSteerFifoReset = 0x00000001;
inline constexpr Register kDpVidTiming{Block::kDce, 2, 0x2110, "DP0_DP_VID_TIMING"};
inline constexpr uint32_t kDpVidMnGenEnable = 0x00000100;
inline constexpr uint32_t kDpVidNMul = 0x00000c00;
inline constexpr unsigned kDpVidNMulShift = 10;
inline constexpr Register kDpVidN{Block::kDce, 2, 0x2111, "DP0_DP_VID_N"};
inline constexpr Register kDpVidM{Block::kDce, 2, 0x2112, "DP0_DP_VID_M"};

// Each AUX channel, by instance; a later one's are kAuxStride registers on. The impedance
// calibration is shared.
inline constexpr Register kAuxControl{Block::kDce, 2, 0x1f50, "DP_AUX0_AUX_CONTROL"};
inline constexpr uint32_t kAuxEnable = 0x00000001;
inline constexpr uint32_t kAuxHpdSelect = 0x00700000;
inline constexpr unsigned kAuxHpdSelectShift = 20;
inline constexpr uint32_t kAuxLsReadEnable = 0x00000100;
inline constexpr Register kAuxArbControl{Block::kDce, 2, 0x1f52, "DP_AUX0_AUX_ARB_CONTROL"};
inline constexpr uint32_t kAuxSwUseRequest = 0x00010000;
inline constexpr uint32_t kAuxSwDoneUsing = 0x00020000;
inline constexpr uint32_t kAuxRegRwCntlStatus = 0x0000000c;
inline constexpr unsigned kAuxRegRwCntlStatusShift = 2;
inline constexpr Register kAuxInterruptControl{Block::kDce, 2, 0x1f53,
                                               "DP_AUX0_AUX_INTERRUPT_CONTROL"};
inline constexpr uint32_t kAuxSwDoneAck = 0x00000002;
inline constexpr Register kAuxSwStatus{Block::kDce, 2, 0x1f54, "DP_AUX0_AUX_SW_STATUS"};
inline constexpr uint32_t kAuxSwDone = 0x00000001;
inline constexpr uint32_t kAuxSwReplyByteCount = 0x1f000000;
inline constexpr unsigned kAuxSwReplyByteCountShift = 24;
inline constexpr uint32_t kAuxSwHpdDiscon = 0x00000200;
inline constexpr uint32_t kAuxSwRxTimeoutState = 0x00000070;
inline constexpr unsigned kAuxSwRxTimeoutStateShift = 4;
inline constexpr uint32_t kAuxSwRxTimeout = 0x00000080;
inline constexpr uint32_t kAuxSwRxInvalidStop = 0x00004000;
inline constexpr uint32_t kAuxSwRxRecvNoDet = 0x00100000;
inline constexpr uint32_t kAuxSwRxRecvInvalidH = 0x00400000;
inline constexpr uint32_t kAuxSwRxRecvInvalidL = 0x00800000;
inline constexpr Register kAuxSwControl{Block::kDce, 2, 0x1f51, "DP_AUX0_AUX_SW_CONTROL"};
inline constexpr uint32_t kAuxSwGo = 0x00000001;
inline constexpr uint32_t kAuxSwStartDelay = 0x000000f0;
inline constexpr unsigned kAuxSwStartDelayShift = 4;
inline constexpr uint32_t kAuxSwWrBytes = 0x001f0000;
inline constexpr unsigned kAuxSwWrBytesShift = 16;
inline constexpr Register kAuxSwData{Block::kDce, 2, 0x1f56, "DP_AUX0_AUX_SW_DATA"};
inline constexpr uint32_t kAuxSwDataRw = 0x00000001;
inline constexpr uint32_t kAuxSwDataByte = 0x0000ff00;
inline constexpr unsigned kAuxSwDataByteShift = 8;
inline constexpr uint32_t kAuxSwIndex = 0x001f0000;
inline constexpr unsigned kAuxSwIndexShift = 16;
inline constexpr uint32_t kAuxSwAutoincrementDisable = 0x80000000;
inline constexpr Register kAuxDphyRxControl0{Block::kDce, 2, 0x1f5a,
                                             "DP_AUX0_AUX_DPHY_RX_CONTROL0"};
inline constexpr uint32_t kAuxRxReceiveWindow = 0x00000700;
inline constexpr unsigned kAuxRxReceiveWindowShift = 8;
inline constexpr Register kAuxnImpcal{Block::kDce, 2, 0x28a4, "AUXN_IMPCAL"};
inline constexpr uint32_t kAuxnCaloutErrorAck = 0x00000400;
inline constexpr uint32_t kAuxnImpcalEnable = 0x00000001;
inline constexpr uint32_t kAuxnImpcalOverrideEnable = 0x10000000;
inline constexpr Register kAuxpImpcal{Block::kDce, 2, 0x28a3, "AUXP_IMPCAL"};
inline constexpr uint32_t kAuxpCaloutErrorAck = 0x00000400;
inline constexpr uint32_t kAuxpImpcalOverrideEnable = 0x10000000;

// Each hot plug detect pin, by instance from 0; ATOM numbers them from 1.
inline constexpr Register kHpdIntStatus{Block::kDce, 2, 0x1f14, "HPD0_DC_HPD_INT_STATUS"};
inline constexpr uint32_t kHpdSense = 0x00000002;
inline constexpr Register kHpdControl{Block::kDce, 2, 0x1f16, "HPD0_DC_HPD_CONTROL"};
inline constexpr uint32_t kHpdEnable = 0x10000000;
inline constexpr Register kHpdToggleFilter{Block::kDce, 2, 0x1f18, "HPD0_DC_HPD_TOGGLE_FILT_CNTL"};

// Each hot plug pin's interrupt, which the IH takes as client DCE, source 9, with the pin from 0 in
// the entry's first data word: raised on the edge POLARITY names, a disconnect at 0 and a connect
// at 1, while INT_EN is set, and acknowledged by writing INT_ACK.
inline constexpr Register kHpdIntControl{Block::kDce, 2, 0x1f15, "HPD0_DC_HPD_INT_CONTROL"};
inline constexpr uint32_t kHpdIntAck = 0x00000001;
inline constexpr uint32_t kHpdIntPolarity = 0x00000100;
inline constexpr uint32_t kHpdIntEnable = 0x00010000;
inline constexpr uint8_t kSourceHpd = 9;

// The panel power sequencer, which the video BIOS drives.
inline constexpr Register kPwrseqCntl{Block::kDce, 2, 0x2883, "LVTMA_PWRSEQ_CNTL"};
inline constexpr uint32_t kPwrseqTargetState = 0x00000010;
inline constexpr uint32_t kPanelDigon = 0x00010000;
inline constexpr uint32_t kPanelDigonOverride = 0x00020000;
inline constexpr uint32_t kPanelBlon = 0x01000000;
inline constexpr uint32_t kPanelBlonOverride = 0x02000000;
inline constexpr Register kPwrseqState{Block::kDce, 2, 0x2884, "LVTMA_PWRSEQ_STATE"};
inline constexpr uint32_t kPwrseqTargetStateReached = 0x00000001;

// The first timing generator and its clocks.
inline constexpr Register kOtg0Control{Block::kDce, 2, 0x1b41, "OTG0_OTG_CONTROL"};
inline constexpr uint32_t kOtgMasterEnable = 0x00000001;
inline constexpr uint32_t kOtgDisablePointCntl = 0x00000300;
inline constexpr unsigned kOtgDisablePointCntlShift = 8;
inline constexpr Register kOtg0ClockControl{Block::kDce, 2, 0x1b88, "OTG0_OTG_CLOCK_CONTROL"};
inline constexpr uint32_t kOtgClockEnable = 0x00000001;
inline constexpr uint32_t kOtgClockGateDisable = 0x00000002;
inline constexpr uint32_t kOtgClockOn = 0x00000100;
inline constexpr uint32_t kOtgBusy = 0x00010000;
inline constexpr Register kOdm0InputClockControl{Block::kDce, 2, 0x1acd,
                                                 "ODM0_OPTC_INPUT_CLOCK_CONTROL"};
inline constexpr uint32_t kOptcInputClockEnable = 0x00000002;
inline constexpr uint32_t kOptcInputClockGateDisable = 0x00000001;
inline constexpr uint32_t kOptcInputClockOn = 0x00000004;
inline constexpr Register kVtg0Control{Block::kDce, 2, 0x0528, "VTG0_CONTROL"};
inline constexpr uint32_t kVtg0Enable = 0x80000000;
inline constexpr Register kOtg0PixelRateCntl{Block::kDce, 1, 0x0080, "OTG0_PIXEL_RATE_CNTL"};
inline constexpr uint32_t kDpDto0Enable = 0x00000010;
inline constexpr Register kDpDto0Phase{Block::kDce, 1, 0x0081, "DP_DTO0_PHASE"};
inline constexpr Register kDpDto0Modulo{Block::kDce, 1, 0x0082, "DP_DTO0_MODULO"};
inline constexpr Register kDentistDispclkCntl{Block::kDce, 1, 0x0064, "DENTIST_DISPCLK_CNTL"};
inline constexpr Register kDprefclkCntl{Block::kDce, 1, 0x0058, "DPREFCLK_CNTL"};

// Power domains: DCHUBP n is domain 2n and DPP n domain 2n+1, each kDomainStride registers on from
// domain 0.
inline constexpr Register kDomain0PgConfig{Block::kDce, 2, 0x008a, "DOMAIN0_PG_CONFIG"};
inline constexpr uint32_t kDomainPowerForceOn = 0x00000001;
inline constexpr uint32_t kDomainPowerGate = 0x00000100;
inline constexpr Register kDomain0PgStatus{Block::kDce, 2, 0x008b, "DOMAIN0_PG_STATUS"};
inline constexpr uint32_t kDomainPgfsmPwrStatus = 0xc0000000;
inline constexpr unsigned kDomainPgfsmPwrStatusShift = 30;
inline constexpr Register kDcIpRequestCntl{Block::kDce, 2, 0x00ad, "DC_IP_REQUEST_CNTL"};
inline constexpr uint32_t kIpRequestEnable = 0x00000001;

// VGA mode, which dcn10_disable_vga leaves.
inline constexpr Register kD2VgaControl{Block::kDce, 1, 0x000e, "D2VGA_CONTROL"};
inline constexpr Register kD3VgaControl{Block::kDce, 1, 0x0038, "D3VGA_CONTROL"};
inline constexpr Register kD4VgaControl{Block::kDce, 1, 0x0039, "D4VGA_CONTROL"};
inline constexpr Register kVgaTestControl{Block::kDce, 1, 0x0015, "VGA_TEST_CONTROL"};
inline constexpr uint32_t kVgaTestEnable = 0x00000001;
inline constexpr uint32_t kVgaTestRenderStart = 0x00000100;

// The GPIO pins the video BIOS's records name: the hot plug detect pins, a bit each, and each DDC
// line's pair, a register each.
inline constexpr Register kDcGpioHpdA{Block::kDce, 2, 0x28f5, "DC_GPIO_HPD_A"};
inline constexpr Register kDcGpioDdc1A{Block::kDce, 2, 0x28d1, "DC_GPIO_DDC1_A"};

// The DDC pins of each AUX channel, which carry AUX once handed to the hardware in AUX pad mode.
inline constexpr Register kDcGpioDdcMask{Block::kDce, 2, 0x28d0, "DC_GPIO_DDC1_MASK"};
inline constexpr uint32_t kDdcClockMask = 0x00000001;
inline constexpr uint32_t kDdcDataMask = 0x00000100;
inline constexpr uint32_t kAuxPadMode = 0x00010000;
inline constexpr uint32_t kDdcClockPadEnable = 0x00000010;
inline constexpr uint32_t kDdcDataPadEnable = 0x00001000;

// The display engine's I2C engine (amdgpu's dce_i2c_hw.c), which DC_I2C_DDC_SELECT points at one
// DDC line at a time: a software request takes it from the display microcontroller, up to four
// transactions are queued with their bytes in its buffer, GO starts them, and the status says when
// they are done. Each line has a speed and setup register of its own, kI2cLineStride apart.
inline constexpr Register kDcI2cControl{Block::kDce, 2, 0x1e98, "DC_I2C_CONTROL"};
inline constexpr uint32_t kI2cGo = 0x00000001;
inline constexpr uint32_t kI2cSwStatusReset = 0x00000008;
inline constexpr unsigned kI2cDdcSelectShift = 8;
inline constexpr unsigned kI2cTransactionCountShift = 20;
inline constexpr Register kDcI2cArbitration{Block::kDce, 2, 0x1e99, "DC_I2C_ARBITRATION"};
inline constexpr uint32_t kI2cSwPriority = 0x00000003;
inline constexpr uint32_t kI2cSwPriorityNormal = 0x00000001;
inline constexpr uint32_t kI2cRegRwStatus = 0x0000000c;
inline constexpr uint32_t kI2cRegRwSoftware = 0x00000004;
inline constexpr uint32_t kI2cSwUseRequest = 0x00100000;
inline constexpr uint32_t kI2cSwDone = 0x00200000;
inline constexpr Register kDcI2cSwStatus{Block::kDce, 2, 0x1e9b, "DC_I2C_SW_STATUS"};
inline constexpr uint32_t kI2cDone = 0x00000004;
inline constexpr uint32_t kI2cFailed = 0x000001f0; // Aborted, timed out, interrupted, overflowed or
                                                   // stopped on a NACK.
inline constexpr uint32_t kI2cStoppedOnNack = 0x00000100;
inline constexpr Register kDcI2cDdcSpeed{Block::kDce, 2, 0x1ea2, "DC_I2C_DDC1_SPEED"};
inline constexpr Register kDcI2cDdcSetup{Block::kDce, 2, 0x1ea3, "DC_I2C_DDC1_SETUP"};
inline constexpr Register kDcI2cTransaction0{Block::kDce, 2, 0x1eae, "DC_I2C_TRANSACTION0"};
inline constexpr Register kDcI2cTransaction1{Block::kDce, 2, 0x1eaf, "DC_I2C_TRANSACTION1"};
inline constexpr uint32_t kI2cRead = 0x00000001;
inline constexpr uint32_t kI2cStopOnNack = 0x00000100;
inline constexpr uint32_t kI2cStart = 0x00001000;
inline constexpr uint32_t kI2cStop = 0x00002000;
inline constexpr unsigned kI2cCountShift = 16;
inline constexpr Register kDcI2cData{Block::kDce, 2, 0x1eb2, "DC_I2C_DATA"};
inline constexpr uint32_t kI2cDataRead = 0x00000001;
inline constexpr unsigned kI2cDataShift = 8;
inline constexpr unsigned kI2cIndexShift = 16;
inline constexpr uint32_t kI2cIndexWrite = 0x80000000;

// What firmware tells drivers: whether it initialized the chip since power-up
// (ATOM_S7_ASIC_INIT_COMPLETE_MASK), and whether a driver rather than VGA owns the display
// (ATOM_S6_ACC_MODE).
inline constexpr Register kBiosScratch6{Block::kNbio, 1, 0x003e, "BIOS_SCRATCH_6"};
inline constexpr uint32_t kBiosAcceleratedMode = 0x00000010;
inline constexpr Register kBiosScratch7{Block::kNbio, 1, 0x003f, "BIOS_SCRATCH_7"};
inline constexpr uint32_t kBiosAsicInitComplete = 0x00000200;

// The SMU's second mailbox, which takes the display clocks (rv1_clk_mgr_vbios_smu.c).
inline constexpr Register kMp1C2pMsg67{Block::kMp1, 0, 0x0283, "MP1_SMN_C2PMSG_67"};
inline constexpr Register kMp1C2pMsg83{Block::kMp1, 0, 0x0293, "MP1_SMN_C2PMSG_83"};
inline constexpr Register kMp1C2pMsg91{Block::kMp1, 0, 0x029b, "MP1_SMN_C2PMSG_91"};
inline constexpr Register kDchubbubWatermarkChangeCntl{Block::kDce, 2, 0x051d,
                                                       "DCHUBBUB_ARB_WATERMARK_CHANGE_CNTL"};
inline constexpr uint32_t kWatermarkChangeRequest = 0x00000100;

// What the first pipe's output was configured with, which waking loses, in the order amdgpu's
// display core wrote each the first time in the laptop trace. What those writes do in sequence
// (enables, locks, blanks, the surface and its address, interrupts) is not here: the panel writes
// it at its point in the sequence. See Waking the display in the README.

// The display clocks: their gating, the deep sleep and DP reference dividers, and the first DP
// DTO's modulo, which the video BIOS's pixel clock table takes as the DP reference clock.
inline constexpr Register kClockState[] = {
    {Block::kDce, 1, 0x0074, "DCCG_GATE_DISABLE_CNTL"},
    {Block::kDce, 1, 0x007c, "DCCG_GATE_DISABLE_CNTL2"},
    {Block::kDce, 2, 0x0530, "DCFCLK_CNTL"},
    {Block::kDce, 2, 0x1ede, "DIO_MEM_PWR_CTRL"},
    {Block::kDce, 1, 0x0058, "DPREFCLK_CNTL"},
    {Block::kDce, 1, 0x0055, "DCCG_DS_CNTL"},
    {Block::kDce, 1, 0x0053, "DCCG_DS_DTO_INCR"},
    {Block::kDce, 1, 0x0054, "DCCG_DS_DTO_MODULO"},
    {Block::kDce, 1, 0x0082, "DP_DTO0_MODULO"},
};

// The panel's hot plug pin and AUX channel as amdgpu's link encoder left them, as offsets from the
// first; hpd() and aux() place them.
inline constexpr Register kHpdState[] = {
    {Block::kDce, 2, 0x1f16, "HPD0_DC_HPD_CONTROL"},
    {Block::kDce, 2, 0x1f18, "HPD0_DC_HPD_TOGGLE_FILT_CNTL"},
};
inline constexpr Register kAuxState[] = {
    {Block::kDce, 2, 0x1f58, "DP_AUX0_AUX_DPHY_TX_REF_CONTROL"},
    {Block::kDce, 2, 0x1f59, "DP_AUX0_AUX_DPHY_TX_CONTROL"},
};

// The hub's view of the frame buffer, which firmware sets, then its watermarks and arbitration,
// written by the video BIOS's golden settings and then for the mode.
inline constexpr Register kHubState[] = {
    {Block::kDce, 2, 0x0493, "DCHUBBUB_SDPIF_FB_BASE"},
    {Block::kDce, 2, 0x0494, "DCHUBBUB_SDPIF_FB_TOP"},
    {Block::kDce, 2, 0x0495, "DCHUBBUB_SDPIF_FB_OFFSET"},
    {Block::kDce, 2, 0x0498, "DCHUBBUB_SDPIF_AGP_BASE"},
    {Block::kDce, 2, 0x0496, "DCHUBBUB_SDPIF_AGP_BOT"},
    {Block::kDce, 2, 0x0497, "DCHUBBUB_SDPIF_AGP_TOP"},
    {Block::kDce, 2, 0x0499, "DCHUBBUB_SDPIF_APER_BASE"},
    {Block::kDce, 2, 0x049a, "DCHUBBUB_SDPIF_APER_TOP"},
    {Block::kDce, 2, 0x049b, "DCHUBBUB_SDPIF_APER_DEF_0"},
    {Block::kDce, 2, 0x049c, "DCHUBBUB_SDPIF_APER_DEF_1"},
    {Block::kDce, 2, 0x048f, "DCHUBBUB_SDPIF_CFG0"},
    {Block::kDce, 2, 0x0490, "DCHUBBUB_SDPIF_CFG1"},
    {Block::kDce, 2, 0x051f, "DCHUBBUB_GLOBAL_TIMER_CNTL"},
    {Block::kDce, 2, 0x0509, "DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A"},
    {Block::kDce, 2, 0x050a, "DCHUBBUB_ARB_PTE_META_URGENCY_WATERMARK_A"},
    {Block::kDce, 2, 0x050b, "DCHUBBUB_ARB_ALLOW_SR_ENTER_WATERMARK_A"},
    {Block::kDce, 2, 0x050c, "DCHUBBUB_ARB_ALLOW_SR_EXIT_WATERMARK_A"},
    {Block::kDce, 2, 0x050d, "DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_A"},
    {Block::kDce, 2, 0x050e, "DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_B"},
    {Block::kDce, 2, 0x050f, "DCHUBBUB_ARB_PTE_META_URGENCY_WATERMARK_B"},
    {Block::kDce, 2, 0x0510, "DCHUBBUB_ARB_ALLOW_SR_ENTER_WATERMARK_B"},
    {Block::kDce, 2, 0x0511, "DCHUBBUB_ARB_ALLOW_SR_EXIT_WATERMARK_B"},
    {Block::kDce, 2, 0x0512, "DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_B"},
    {Block::kDce, 2, 0x0513, "DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_C"},
    {Block::kDce, 2, 0x0514, "DCHUBBUB_ARB_PTE_META_URGENCY_WATERMARK_C"},
    {Block::kDce, 2, 0x0515, "DCHUBBUB_ARB_ALLOW_SR_ENTER_WATERMARK_C"},
    {Block::kDce, 2, 0x0516, "DCHUBBUB_ARB_ALLOW_SR_EXIT_WATERMARK_C"},
    {Block::kDce, 2, 0x0517, "DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_C"},
    {Block::kDce, 2, 0x0518, "DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_D"},
    {Block::kDce, 2, 0x0519, "DCHUBBUB_ARB_PTE_META_URGENCY_WATERMARK_D"},
    {Block::kDce, 2, 0x051a, "DCHUBBUB_ARB_ALLOW_SR_ENTER_WATERMARK_D"},
    {Block::kDce, 2, 0x051b, "DCHUBBUB_ARB_ALLOW_SR_EXIT_WATERMARK_D"},
    {Block::kDce, 2, 0x051c, "DCHUBBUB_ARB_ALLOW_DRAM_CLK_CHANGE_WATERMARK_D"},
    {Block::kDce, 2, 0x0508, "DCHUBBUB_ARB_DRAM_STATE_CNTL"},
    {Block::kDce, 2, 0x0506, "DCHUBBUB_ARB_SAT_LEVEL"},
    {Block::kDce, 2, 0x0505, "DCHUBBUB_ARB_DF_REQ_OUTSTAND"},
};

// The first timing generator's timing and the first output pipe's formatting.
inline constexpr Register kTimingState[] = {
    {Block::kDce, 2, 0x1b5b, "OTG0_OTG_DOUBLE_BUFFER_CONTROL"},
    {Block::kDce, 2, 0x1aca, "ODM0_OPTC_INPUT_GLOBAL_CONTROL"},
    {Block::kDce, 2, 0x1841, "FMT0_FMT_BIT_DEPTH_CONTROL"},
    {Block::kDce, 2, 0x1840, "FMT0_FMT_CONTROL"},
    {Block::kDce, 2, 0x1842, "FMT0_FMT_DITHER_RAND_R_SEED"},
    {Block::kDce, 2, 0x1843, "FMT0_FMT_DITHER_RAND_G_SEED"},
    {Block::kDce, 2, 0x1844, "FMT0_FMT_DITHER_RAND_B_SEED"},
    {Block::kDce, 2, 0x1848, "FMT0_FMT_CLAMP_CNTL"},
    {Block::kDce, 2, 0x183f, "FMT0_FMT_DYNAMIC_EXP_CNTL"},
    {Block::kDce, 2, 0x1b2a, "OTG0_OTG_H_TOTAL"},
    {Block::kDce, 2, 0x1b2c, "OTG0_OTG_H_SYNC_A"},
    {Block::kDce, 2, 0x1b2b, "OTG0_OTG_H_BLANK_START_END"},
    {Block::kDce, 2, 0x1b2d, "OTG0_OTG_H_SYNC_A_CNTL"},
    {Block::kDce, 2, 0x1b2f, "OTG0_OTG_V_TOTAL"},
    {Block::kDce, 2, 0x1b31, "OTG0_OTG_V_TOTAL_MAX"},
    {Block::kDce, 2, 0x1b30, "OTG0_OTG_V_TOTAL_MIN"},
    {Block::kDce, 2, 0x1b37, "OTG0_OTG_V_SYNC_A"},
    {Block::kDce, 2, 0x1b36, "OTG0_OTG_V_BLANK_START_END"},
    {Block::kDce, 2, 0x1b38, "OTG0_OTG_V_SYNC_A_CNTL"},
    {Block::kDce, 2, 0x1b44, "OTG0_OTG_INTERLACE_CONTROL"},
    {Block::kDce, 2, 0x1b89, "OTG0_OTG_VSTARTUP_PARAM"},
    {Block::kDce, 2, 0x1b8a, "OTG0_OTG_VUPDATE_PARAM"},
    {Block::kDce, 2, 0x1b8b, "OTG0_OTG_VREADY_PARAM"},
    {Block::kDce, 2, 0x1b2e, "OTG0_OTG_H_TIMING_CNTL"},
    {Block::kDce, 2, 0x1b63, "OTG0_OTG_BLACK_COLOR"},
    {Block::kDce, 2, 0x1acb, "ODM0_OPTC_DATA_SOURCE_SELECT"},
    {Block::kDce, 2, 0x1b69, "OTG0_OTG_VERTICAL_INTERRUPT2_POSITION"},
    {Block::kDce, 2, 0x1b94, "OTG0_OTG_GLOBAL_CONTROL2"},
    {Block::kDce, 2, 0x1b39, "OTG0_OTG_TRIGA_CNTL"},
    {Block::kDce, 2, 0x1b84, "OTG0_OTG_STATIC_SCREEN_CONTROL"},
    {Block::kDce, 2, 0x1884, "OPPBUF0_OPPBUF_CONTROL"},
    {Block::kDce, 2, 0x1885, "OPPBUF0_OPPBUF_3D_PARAMETERS_0"},
    {Block::kDce, 2, 0x1b54, "OTG0_OTG_STEREO_CONTROL"},
    {Block::kDce, 2, 0x1b85, "OTG0_OTG_3D_STRUCTURE_CONTROL"},
    {Block::kDce, 2, 0x188c, "OPP_PIPE0_OPP_PIPE_CONTROL"},
};

// The first DP stream encoder's attributes: pixel format and main stream attributes.
inline constexpr Register kStreamState[] = {
    {Block::kDce, 2, 0x2109, "DP0_DP_PIXEL_FORMAT"},
    {Block::kDce, 2, 0x210a, "DP0_DP_MSA_COLORIMETRY"},
    {Block::kDce, 2, 0x210e, "DP0_DP_MSA_MISC"},
    {Block::kDce, 2, 0x214c, "DP0_DP_MSA_TIMING_PARAM1"},
    {Block::kDce, 2, 0x214d, "DP0_DP_MSA_TIMING_PARAM2"},
    {Block::kDce, 2, 0x214e, "DP0_DP_MSA_TIMING_PARAM3"},
    {Block::kDce, 2, 0x214f, "DP0_DP_MSA_TIMING_PARAM4"},
    {Block::kDce, 2, 0x212b, "DP0_DP_SEC_CNTL"},
};

// The first pipe's fetch, deadlines, color, scaler and blending, less what Presenter keeps.
inline constexpr Register kPlaneState[] = {
    {Block::kDce, 2, 0x05b6, "HUBPREQ0_BLANK_OFFSET_0"},
    {Block::kDce, 2, 0x05b7, "HUBPREQ0_BLANK_OFFSET_1"},
    {Block::kDce, 2, 0x05b8, "HUBPREQ0_DST_DIMENSIONS"},
    {Block::kDce, 2, 0x05b9, "HUBPREQ0_DST_AFTER_SCALER"},
    {Block::kDce, 2, 0x05ba, "HUBPREQ0_PREFETCH_SETTINS"},
    {Block::kDce, 2, 0x05bc, "HUBPREQ0_VBLANK_PARAMETERS_0"},
    {Block::kDce, 2, 0x05cc, "HUBPREQ0_REF_FREQ_TO_PIX_FREQ"},
    {Block::kDce, 2, 0x05bd, "HUBPREQ0_VBLANK_PARAMETERS_1"},
    {Block::kDce, 2, 0x05bf, "HUBPREQ0_VBLANK_PARAMETERS_3"},
    {Block::kDce, 2, 0x05c1, "HUBPREQ0_NOM_PARAMETERS_0"},
    {Block::kDce, 2, 0x05c2, "HUBPREQ0_NOM_PARAMETERS_1"},
    {Block::kDce, 2, 0x05c5, "HUBPREQ0_NOM_PARAMETERS_4"},
    {Block::kDce, 2, 0x05c6, "HUBPREQ0_NOM_PARAMETERS_5"},
    {Block::kDce, 2, 0x05c9, "HUBPREQ0_PER_LINE_DELIVERY_PRE"},
    {Block::kDce, 2, 0x05ca, "HUBPREQ0_PER_LINE_DELIVERY"},
    {Block::kDce, 2, 0x059c, "HUBPREQ0_DCN_TTU_QOS_WM"},
    {Block::kDce, 2, 0x059d, "HUBPREQ0_DCN_GLOBAL_TTU_CNTL"},
    {Block::kDce, 2, 0x0c92, "CM0_CM_CONTROL"},
    {Block::kDce, 2, 0x1632, "MPCC0_MPCC_OPP_ID"},
    {Block::kDce, 2, 0x1630, "MPCC0_MPCC_TOP_SEL"},
    {Block::kDce, 2, 0x1631, "MPCC0_MPCC_BOT_SEL"},
    {Block::kDce, 2, 0x172f, "MPC_OUT0_MUX"},
    {Block::kDce, 2, 0x05e1, "HUBPRET0_HUBPRET_MEM_PWR_CTRL"},
    {Block::kDce, 2, 0x05f4, "CURSOR0_CURSOR_MEM_PWR_CTRL"},
    {Block::kDce, 2, 0x0c9f, "CM0_CM_IGAM_CONTROL"},
    {Block::kDce, 2, 0x0567, "HUBP0_HUBP_CLK_CNTL"},
    {Block::kDce, 2, 0x0c3d, "DPP_TOP0_DPP_CONTROL"},
    {Block::kDce, 2, 0x05a9, "HUBPREQ0_DCN_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB"},
    {Block::kDce, 2, 0x05a8, "HUBPREQ0_DCN_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB"},
    {Block::kDce, 2, 0x05a5, "HUBPREQ0_DCN_VM_SYSTEM_APERTURE_LOW_ADDR_MSB"},
    {Block::kDce, 2, 0x05a4, "HUBPREQ0_DCN_VM_SYSTEM_APERTURE_LOW_ADDR_LSB"},
    {Block::kDce, 2, 0x05a7, "HUBPREQ0_DCN_VM_SYSTEM_APERTURE_HIGH_ADDR_MSB"},
    {Block::kDce, 2, 0x05a6, "HUBPREQ0_DCN_VM_SYSTEM_APERTURE_HIGH_ADDR_LSB"},
    {Block::kDce, 2, 0x05ad, "HUBPREQ0_DCN_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_MSB"},
    {Block::kDce, 2, 0x05ac, "HUBPREQ0_DCN_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LSB"},
    {Block::kDce, 2, 0x05af, "HUBPREQ0_DCN_VM_CONTEXT0_PAGE_TABLE_START_ADDR_MSB"},
    {Block::kDce, 2, 0x05ae, "HUBPREQ0_DCN_VM_CONTEXT0_PAGE_TABLE_START_ADDR_LSB"},
    {Block::kDce, 2, 0x05b1, "HUBPREQ0_DCN_VM_CONTEXT0_PAGE_TABLE_END_ADDR_MSB"},
    {Block::kDce, 2, 0x05b0, "HUBPREQ0_DCN_VM_CONTEXT0_PAGE_TABLE_END_ADDR_LSB"},
    {Block::kDce, 2, 0x05ab, "HUBPREQ0_DCN_VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR_MSB"},
    {Block::kDce, 2, 0x05aa, "HUBPREQ0_DCN_VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR_LSB"},
    {Block::kDce, 2, 0x05b5, "HUBPREQ0_DCN_VM_MX_L1_TLB_CNTL"},
    {Block::kDce, 2, 0x05e0, "HUBPRET0_HUBPRET_CONTROL"},
    {Block::kDce, 2, 0x059b, "HUBPREQ0_DCN_EXPANSION_MODE"},
    {Block::kDce, 2, 0x0565, "HUBP0_DCHUBP_REQ_SIZE_CONFIG_C"},
    {Block::kDce, 2, 0x05be, "HUBPREQ0_VBLANK_PARAMETERS_2"},
    {Block::kDce, 2, 0x05c3, "HUBPREQ0_NOM_PARAMETERS_2"},
    {Block::kDce, 2, 0x05c4, "HUBPREQ0_NOM_PARAMETERS_3"},
    {Block::kDce, 2, 0x05c7, "HUBPREQ0_NOM_PARAMETERS_6"},
    {Block::kDce, 2, 0x05c8, "HUBPREQ0_NOM_PARAMETERS_7"},
    {Block::kDce, 2, 0x059e, "HUBPREQ0_DCN_SURF0_TTU_CNTL0"},
    {Block::kDce, 2, 0x05a0, "HUBPREQ0_DCN_SURF1_TTU_CNTL0"},
    {Block::kDce, 2, 0x05a2, "HUBPREQ0_DCN_CUR0_TTU_CNTL0"},
    {Block::kDce, 2, 0x05bb, "HUBPREQ0_PREFETCH_SETTINS_C"},
    {Block::kDce, 2, 0x05c0, "HUBPREQ0_VBLANK_PARAMETERS_4"},
    {Block::kDce, 2, 0x059f, "HUBPREQ0_DCN_SURF0_TTU_CNTL1"},
    {Block::kDce, 2, 0x05a1, "HUBPREQ0_DCN_SURF1_TTU_CNTL1"},
    {Block::kDce, 2, 0x05a3, "HUBPREQ0_DCN_CUR0_TTU_CNTL1"},
    {Block::kDce, 2, 0x0c48, "CNVC_CFG0_FORMAT_CONTROL"},
    {Block::kDce, 2, 0x0c47, "CNVC_CFG0_CNVC_SURFACE_PIXEL_FORMAT"},
    {Block::kDce, 2, 0x0ca9, "CM0_CM_ICSC_CONTROL"},
    {Block::kDce, 2, 0x0cbe, "CM0_CM_BNS_VALUES_R"},
    {Block::kDce, 2, 0x0cbf, "CM0_CM_BNS_VALUES_G"},
    {Block::kDce, 2, 0x0cc0, "CM0_CM_BNS_VALUES_B"},
    {Block::kDce, 2, 0x1633, "MPCC0_MPCC_CONTROL"},
    {Block::kDce, 2, 0x1639, "MPCC0_MPCC_BG_R_CR"},
    {Block::kDce, 2, 0x163a, "MPCC0_MPCC_BG_G_Y"},
    {Block::kDce, 2, 0x163b, "MPCC0_MPCC_BG_B_CB"},
    {Block::kDce, 2, 0x0c75, "DSCL0_DSCL_AUTOCAL"},
    {Block::kDce, 2, 0x0c66, "DSCL0_DSCL_CONTROL"},
    {Block::kDce, 2, 0x0c7a, "DSCL0_RECOUT_START"},
    {Block::kDce, 2, 0x0c7b, "DSCL0_RECOUT_SIZE"},
    {Block::kDce, 2, 0x0c7c, "DSCL0_MPC_SIZE"},
    {Block::kDce, 2, 0x0c64, "DSCL0_SCL_MODE"},
    {Block::kDce, 2, 0x0c7d, "DSCL0_LB_DATA_FORMAT"},
    {Block::kDce, 2, 0x0c7e, "DSCL0_LB_MEMORY_CTRL"},
    // The scaler's ratios, filter positions and taps, which firmware sets and amdgpu's fast boot
    // leaves, so the trace never shows them; in dpp1_dscl_set_scaler_manual_scale's order. Losing
    // power zeroes the ratios, and the pipe then shows one pixel stretched across the screen.
    {Block::kDce, 2, 0x0c73, "DSCL0_SCL_BLACK_OFFSET"},
    {Block::kDce, 2, 0x0c69, "DSCL0_SCL_HORZ_FILTER_SCALE_RATIO"},
    {Block::kDce, 2, 0x0c6a, "DSCL0_SCL_HORZ_FILTER_INIT"},
    {Block::kDce, 2, 0x0c6b, "DSCL0_SCL_HORZ_FILTER_SCALE_RATIO_C"},
    {Block::kDce, 2, 0x0c6c, "DSCL0_SCL_HORZ_FILTER_INIT_C"},
    {Block::kDce, 2, 0x0c6d, "DSCL0_SCL_VERT_FILTER_SCALE_RATIO"},
    {Block::kDce, 2, 0x0c6e, "DSCL0_SCL_VERT_FILTER_INIT"},
    {Block::kDce, 2, 0x0c6f, "DSCL0_SCL_VERT_FILTER_INIT_BOT"},
    {Block::kDce, 2, 0x0c70, "DSCL0_SCL_VERT_FILTER_SCALE_RATIO_C"},
    {Block::kDce, 2, 0x0c71, "DSCL0_SCL_VERT_FILTER_INIT_C"},
    {Block::kDce, 2, 0x0c72, "DSCL0_SCL_VERT_FILTER_INIT_BOT_C"},
    {Block::kDce, 2, 0x0c65, "DSCL0_SCL_TAP_CONTROL"},
    {Block::kDce, 2, 0x0c67, "DSCL0_DSCL_2TAP_CONTROL"},
    {Block::kDce, 2, 0x0c68, "DSCL0_SCL_MANUAL_REPLICATE_CONTROL"},
    {Block::kDce, 2, 0x0c76, "DSCL0_DSCL_EXT_OVERSCAN_LEFT_RIGHT"},
    {Block::kDce, 2, 0x0c77, "DSCL0_DSCL_EXT_OVERSCAN_TOP_BOTTOM"},
    {Block::kDce, 2, 0x0c78, "DSCL0_OTG_H_BLANK"},
    {Block::kDce, 2, 0x0c79, "DSCL0_OTG_V_BLANK"},
    {Block::kDce, 2, 0x055d, "HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION"},
    {Block::kDce, 2, 0x055c, "HUBP0_DCSURF_PRI_VIEWPORT_START"},
    {Block::kDce, 2, 0x0561, "HUBP0_DCSURF_SEC_VIEWPORT_DIMENSION"},
    {Block::kDce, 2, 0x0560, "HUBP0_DCSURF_SEC_VIEWPORT_START"},
    {Block::kDce, 2, 0x055f, "HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION_C"},
    {Block::kDce, 2, 0x055e, "HUBP0_DCSURF_PRI_VIEWPORT_START_C"},
    {Block::kDce, 2, 0x0563, "HUBP0_DCSURF_SEC_VIEWPORT_DIMENSION_C"},
    {Block::kDce, 2, 0x0562, "HUBP0_DCSURF_SEC_VIEWPORT_START_C"},
    {Block::kDce, 2, 0x0cb0, "CM0_CM_GAMUT_REMAP_CONTROL"},
    {Block::kDce, 2, 0x0cb8, "CM0_CM_OCSC_C11_C12"},
    {Block::kDce, 2, 0x0cb9, "CM0_CM_OCSC_C13_C14"},
    {Block::kDce, 2, 0x0cba, "CM0_CM_OCSC_C21_C22"},
    {Block::kDce, 2, 0x0cbb, "CM0_CM_OCSC_C23_C24"},
    {Block::kDce, 2, 0x0cbc, "CM0_CM_OCSC_C31_C32"},
    {Block::kDce, 2, 0x0cbd, "CM0_CM_OCSC_C33_C34"},
    {Block::kDce, 2, 0x0cb7, "CM0_CM_OCSC_CONTROL"},
    {Block::kDce, 2, 0x058d, "HUBPREQ0_DCSURF_SURFACE_CONTROL"},
    {Block::kDce, 2, 0x0559, "HUBP0_DCSURF_SURFACE_CONFIG"},
    {Block::kDce, 2, 0x058e, "HUBPREQ0_DCSURF_FLIP_CONTROL"},
    {Block::kDce, 2, 0x0d2b, "CM0_CM_HDR_MULT_COEF"},
    {Block::kDce, 2, 0x0d30, "CM0_CM_CMOUT_CONTROL"},
    {Block::kDce, 2, 0x0cc1, "CM0_CM_DGAM_CONTROL"},
    {Block::kDce, 2, 0x0ced, "CM0_CM_RGAM_CONTROL"},
    {Block::kDce, 2, 0x0c99, "CM0_CM_COMB_C11_C12"},
    {Block::kDce, 2, 0x0c9a, "CM0_CM_COMB_C13_C14"},
    {Block::kDce, 2, 0x0c9b, "CM0_CM_COMB_C21_C22"},
    {Block::kDce, 2, 0x0c9c, "CM0_CM_COMB_C23_C24"},
    {Block::kDce, 2, 0x0c9d, "CM0_CM_COMB_C31_C32"},
    {Block::kDce, 2, 0x0c9e, "CM0_CM_COMB_C33_C34"},
    {Block::kDce, 2, 0x05ec, "CURSOR0_CURSOR_CONTROL"},
    {Block::kDce, 2, 0x0cb1, "CM0_CM_GAMUT_REMAP_C11_C12"},
    {Block::kDce, 2, 0x0cb2, "CM0_CM_GAMUT_REMAP_C13_C14"},
    {Block::kDce, 2, 0x0cb3, "CM0_CM_GAMUT_REMAP_C21_C22"},
    {Block::kDce, 2, 0x0cb4, "CM0_CM_GAMUT_REMAP_C23_C24"},
    {Block::kDce, 2, 0x0cb5, "CM0_CM_GAMUT_REMAP_C31_C32"},
    {Block::kDce, 2, 0x0cb6, "CM0_CM_GAMUT_REMAP_C33_C34"},
    {Block::kDce, 2, 0x0586, "HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS_HIGH"},
    {Block::kDce, 2, 0x0585, "HUBPREQ0_DCSURF_PRIMARY_META_SURFACE_ADDRESS"},
    {Block::kDce, 2, 0x05ee, "CURSOR0_CURSOR_SURFACE_ADDRESS_HIGH"},
    {Block::kDce, 2, 0x05ed, "CURSOR0_CURSOR_SURFACE_ADDRESS"},
    {Block::kDce, 2, 0x05ef, "CURSOR0_CURSOR_SIZE"},
    {Block::kDce, 2, 0x05cb, "HUBPREQ0_CURSOR_SETTINS"},
    {Block::kDce, 2, 0x0c58, "CNVC_CUR0_CURSOR0_CONTROL"},
    {Block::kDce, 2, 0x0c5b, "CNVC_CUR0_CURSOR0_FP_SCALE_BIAS"},
    {Block::kDce, 2, 0x05f0, "CURSOR0_CURSOR_POSITION"},
    {Block::kDce, 2, 0x05f1, "CURSOR0_CURSOR_HOT_SPOT"},
    {Block::kDce, 2, 0x05f3, "CURSOR0_CURSOR_DST_OFFSET"},
};

// A whole pipe, for lighting one past the first (pipe.cpp): its timing generator, output pipe,
// blending, DPP and hub, each named by its first instance and placed with at() and the stride
// below. Instance n of each makes up pipe n, as amdgpu uses them without splitting a picture.
inline constexpr uint32_t kOdmStride = 0x10;
inline constexpr uint32_t kVtgStride = 0x1;
inline constexpr uint32_t kOppStride = 0x5a;
inline constexpr uint32_t kMpccStride = 0x1b;
inline constexpr uint32_t kMpcOutStride = 0x1;
inline constexpr uint32_t kDppStride = 0x11b;
inline constexpr uint32_t kHubpStride = 0xc4;

// The timing generator, beside those above.
inline constexpr Register kOtg0HSyncA{Block::kDce, 2, 0x1b2c, "OTG0_OTG_H_SYNC_A"};
inline constexpr Register kOtg0HBlankStartEnd{Block::kDce, 2, 0x1b2b, "OTG0_OTG_H_BLANK_START_END"};
inline constexpr Register kOtg0HSyncACntl{Block::kDce, 2, 0x1b2d, "OTG0_OTG_H_SYNC_A_CNTL"};
inline constexpr Register kOtg0HTimingCntl{Block::kDce, 2, 0x1b2e, "OTG0_OTG_H_TIMING_CNTL"};
inline constexpr Register kOtg0VTotalMin{Block::kDce, 2, 0x1b30, "OTG0_OTG_V_TOTAL_MIN"};
inline constexpr Register kOtg0VTotalMax{Block::kDce, 2, 0x1b31, "OTG0_OTG_V_TOTAL_MAX"};
inline constexpr Register kOtg0VBlankStartEnd{Block::kDce, 2, 0x1b36, "OTG0_OTG_V_BLANK_START_END"};
inline constexpr Register kOtg0VSyncA{Block::kDce, 2, 0x1b37, "OTG0_OTG_V_SYNC_A"};
inline constexpr Register kOtg0VSyncACntl{Block::kDce, 2, 0x1b38, "OTG0_OTG_V_SYNC_A_CNTL"};
inline constexpr Register kOtg0TrigaCntl{Block::kDce, 2, 0x1b39, "OTG0_OTG_TRIGA_CNTL"};
// optc1_setup_manual_trigger's: source 22, rising edges, cleared; the pipe in PIPE_SELECT.
inline constexpr uint32_t kOtgTrigaManual = 0x80010016;
inline constexpr unsigned kOtgTrigaPipeShift = 5;
inline constexpr Register kOtg0InterlaceControl{Block::kDce, 2, 0x1b44,
                                                "OTG0_OTG_INTERLACE_CONTROL"};
inline constexpr Register kOtg0StatusPosition{Block::kDce, 2, 0x1b4a, "OTG0_OTG_STATUS_POSITION"};
inline constexpr Register kOtg0DoubleBufferControl{Block::kDce, 2, 0x1b5b,
                                                   "OTG0_OTG_DOUBLE_BUFFER_CONTROL"};
inline constexpr uint32_t kOtgBlankDataDoubleBuffer = 0x00010000;
// When V_TOTAL_MIN and _MAX take a new value: optc1_tg_init's 2, at the frame after the lock goes.
inline constexpr uint32_t kOtgRangeTimingUpdateMode = 0x03000000;
inline constexpr uint32_t kOtgRangeTimingUpdateAfterLock = 0x02000000;
inline constexpr Register kOtg0TestPatternControl{Block::kDce, 2, 0x1b5c,
                                                  "OTG0_OTG_TEST_PATTERN_CONTROL"};
inline constexpr Register kOtg0TestPatternParameters{Block::kDce, 2, 0x1b5d,
                                                     "OTG0_OTG_TEST_PATTERN_PARAMETERS"};
inline constexpr Register kOtg0TestPatternColor{Block::kDce, 2, 0x1b5e,
                                                "OTG0_OTG_TEST_PATTERN_COLOR"};
inline constexpr Register kOtg0VerticalInterrupt2Position{Block::kDce, 2, 0x1b69,
                                                          "OTG0_OTG_VERTICAL_INTERRUPT2_POSITION"};
inline constexpr Register kOtg0StaticScreenControl{Block::kDce, 2, 0x1b84,
                                                   "OTG0_OTG_STATIC_SCREEN_CONTROL"};
// optc1_set_static_screen_control's frame count, two, with no events.
inline constexpr uint32_t kOtgStaticScreenFrames = 0x00020000;
inline constexpr Register kOtg0VstartupParam{Block::kDce, 2, 0x1b89, "OTG0_OTG_VSTARTUP_PARAM"};
inline constexpr Register kOtg0VupdateParam{Block::kDce, 2, 0x1b8a, "OTG0_OTG_VUPDATE_PARAM"};
inline constexpr Register kOtg0VreadyParam{Block::kDce, 2, 0x1b8b, "OTG0_OTG_VREADY_PARAM"};
inline constexpr Register kOtg0GlobalControl2{Block::kDce, 2, 0x1b94, "OTG0_OTG_GLOBAL_CONTROL2"};
inline constexpr unsigned kOtgManualFlowSelectShift = 16;
inline constexpr unsigned kOtgMasterUpdateLockSelectShift = 25;
inline constexpr Register kOtg0ManualFlowControl{Block::kDce, 2, 0x1b97,
                                                 "OTG0_OTG_MANUAL_FLOW_CONTROL"};
inline constexpr uint32_t kOtgManualFlow = 0x00000001;
inline constexpr uint32_t kOtgCurrentMasterEnable = 0x00010000;
inline constexpr uint32_t kVtgVcountInitShift = 15;
inline constexpr uint32_t kVtgVcountInit = 0x3fff8000;
inline constexpr uint32_t kVtgFp2 = 0x00007fff;
inline constexpr Register kOdm0DataSourceSelect{Block::kDce, 2, 0x1acb,
                                                "ODM0_OPTC_DATA_SOURCE_SELECT"};
inline constexpr unsigned kOdmSourceShift = 8;
inline constexpr Register kOdm0InputGlobalControl{Block::kDce, 2, 0x1aca,
                                                  "ODM0_OPTC_INPUT_GLOBAL_CONTROL"};
inline constexpr uint32_t kOptcUnderflowClear = 0x00001000;
inline constexpr uint32_t kOptcUnderflowOccurred = 0x00000400;

// The output pipe's bit depth reduction and clamping, and its clock.
inline constexpr Register kFmt0Control{Block::kDce, 2, 0x1840, "FMT0_FMT_CONTROL"};
inline constexpr Register kFmt0BitDepthControl{Block::kDce, 2, 0x1841,
                                               "FMT0_FMT_BIT_DEPTH_CONTROL"};
inline constexpr Register kFmt0DitherRandRSeed{Block::kDce, 2, 0x1842,
                                               "FMT0_FMT_DITHER_RAND_R_SEED"};
inline constexpr Register kFmt0DitherRandGSeed{Block::kDce, 2, 0x1843,
                                               "FMT0_FMT_DITHER_RAND_G_SEED"};
inline constexpr Register kFmt0DitherRandBSeed{Block::kDce, 2, 0x1844,
                                               "FMT0_FMT_DITHER_RAND_B_SEED"};
inline constexpr Register kFmt0ClampCntl{Block::kDce, 2, 0x1848, "FMT0_FMT_CLAMP_CNTL"};
inline constexpr Register kFmt0DynamicExpCntl{Block::kDce, 2, 0x183f, "FMT0_FMT_DYNAMIC_EXP_CNTL"};
inline constexpr Register kOppPipe0Control{Block::kDce, 2, 0x188c, "OPP_PIPE0_OPP_PIPE_CONTROL"};
inline constexpr uint32_t kOppPipeClockEnable = 0x00000001;

// Blending: each MPCC picks its DPP (TOP_SEL), what is below it (BOT_SEL) and the output pipe it
// feeds; 0xf is none. MPC_OUT n's mux names the MPCC that output pipe n takes.
inline constexpr Register kMpcc0TopSel{Block::kDce, 2, 0x1630, "MPCC0_MPCC_TOP_SEL"};
inline constexpr Register kMpcc0BotSel{Block::kDce, 2, 0x1631, "MPCC0_MPCC_BOT_SEL"};
inline constexpr Register kMpcc0OppId{Block::kDce, 2, 0x1632, "MPCC0_MPCC_OPP_ID"};
inline constexpr Register kMpcc0Control{Block::kDce, 2, 0x1633, "MPCC0_MPCC_CONTROL"};
inline constexpr Register kMpcc0UpdateLockSel{Block::kDce, 2, 0x1635, "MPCC0_MPCC_UPDATE_LOCK_SEL"};
inline constexpr Register kMpcc0BgRCr{Block::kDce, 2, 0x1639, "MPCC0_MPCC_BG_R_CR"};
inline constexpr Register kMpcc0BgGY{Block::kDce, 2, 0x163a, "MPCC0_MPCC_BG_G_Y"};
inline constexpr Register kMpcc0BgBCb{Block::kDce, 2, 0x163b, "MPCC0_MPCC_BG_B_CB"};
inline constexpr Register kMpcOut0Mux{Block::kDce, 2, 0x172f, "MPC_OUT0_MUX"};
inline constexpr uint32_t kMpcNone = 0xf;

// The DPP: its clock, the input format, color management and the scaler, bypassed.
inline constexpr Register kDppTop0Control{Block::kDce, 2, 0x0c3d, "DPP_TOP0_DPP_CONTROL"};
inline constexpr uint32_t kDppClockEnable = 0x00000010;
inline constexpr uint32_t kDppClockRateHalf = 0x01000000;
inline constexpr Register kCnvc0SurfacePixelFormat{Block::kDce, 2, 0x0c47,
                                                   "CNVC_CFG0_CNVC_SURFACE_PIXEL_FORMAT"};
inline constexpr Register kCnvc0FormatControl{Block::kDce, 2, 0x0c48, "CNVC_CFG0_FORMAT_CONTROL"};
inline constexpr uint32_t kCnvcExpansionMode = 0x00000001;
inline constexpr uint32_t kCnvcAlphaEnable = 0x00000100;
inline constexpr Register kDscl0SclMode{Block::kDce, 2, 0x0c64, "DSCL0_SCL_MODE"};
inline constexpr Register kDscl0Control{Block::kDce, 2, 0x0c66, "DSCL0_DSCL_CONTROL"};
inline constexpr Register kDscl0Autocal{Block::kDce, 2, 0x0c75, "DSCL0_DSCL_AUTOCAL"};
inline constexpr Register kDscl0RecoutStart{Block::kDce, 2, 0x0c7a, "DSCL0_RECOUT_START"};
inline constexpr Register kDscl0RecoutSize{Block::kDce, 2, 0x0c7b, "DSCL0_RECOUT_SIZE"};
inline constexpr Register kDscl0MpcSize{Block::kDce, 2, 0x0c7c, "DSCL0_MPC_SIZE"};
inline constexpr Register kDscl0LbDataFormat{Block::kDce, 2, 0x0c7d, "DSCL0_LB_DATA_FORMAT"};
inline constexpr Register kDscl0LbMemoryCtrl{Block::kDce, 2, 0x0c7e, "DSCL0_LB_MEMORY_CTRL"};
inline constexpr Register kCm0Control{Block::kDce, 2, 0x0c92, "CM0_CM_CONTROL"};
inline constexpr Register kCm0IgamControl{Block::kDce, 2, 0x0c9f, "CM0_CM_IGAM_CONTROL"};
inline constexpr uint32_t kIgamLutMode = 0x00000003;
inline constexpr Register kCm0IcscControl{Block::kDce, 2, 0x0ca9, "CM0_CM_ICSC_CONTROL"};
inline constexpr Register kCm0GamutRemapControl{Block::kDce, 2, 0x0cb0,
                                                "CM0_CM_GAMUT_REMAP_CONTROL"};
inline constexpr Register kCm0OcscControl{Block::kDce, 2, 0x0cb7, "CM0_CM_OCSC_CONTROL"};
inline constexpr Register kCm0OcscC11C12{Block::kDce, 2, 0x0cb8, "CM0_CM_OCSC_C11_C12"};
inline constexpr Register kCm0BnsValuesR{Block::kDce, 2, 0x0cbe, "CM0_CM_BNS_VALUES_R"};
inline constexpr Register kCm0DgamControl{Block::kDce, 2, 0x0cc1, "CM0_CM_DGAM_CONTROL"};
inline constexpr Register kCm0RgamControl{Block::kDce, 2, 0x0ced, "CM0_CM_RGAM_CONTROL"};
inline constexpr Register kCm0HdrMultCoef{Block::kDce, 2, 0x0d2b, "CM0_CM_HDR_MULT_COEF"};
inline constexpr Register kCm0CmoutControl{Block::kDce, 2, 0x0d30, "CM0_CM_CMOUT_CONTROL"};

// The hub's pipe: its clock, the requests and delivery deadlines a Schedule gives, the system
// aperture it reaches memory through, and the surface.
inline constexpr Register kHubp0ClkCntl{Block::kDce, 2, 0x0567, "HUBP0_HUBP_CLK_CNTL"};
inline constexpr uint32_t kHubpClockEnable = 0x00000001;
inline constexpr unsigned kHubpVtgSelectShift = 4;
inline constexpr uint32_t kHubpVtgSelect = 0x000000f0;
inline constexpr Register kHubp0RequestSizeConfigC{Block::kDce, 2, 0x0565,
                                                   "HUBP0_DCHUBP_REQ_SIZE_CONFIG_C"};
inline constexpr Register kHubp0DebugDb{Block::kDce, 2, 0x0569, "HUBP0_HUBPREQ_DEBUG_DB"};
inline constexpr Register kHubp0PriViewportStart{Block::kDce, 2, 0x055c,
                                                 "HUBP0_DCSURF_PRI_VIEWPORT_START"};
inline constexpr Register kHubp0PriViewportDimensionC{Block::kDce, 2, 0x055f,
                                                      "HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION_C"};
inline constexpr Register kHubp0PriViewportStartC{Block::kDce, 2, 0x055e,
                                                  "HUBP0_DCSURF_PRI_VIEWPORT_START_C"};
inline constexpr Register kHubp0SecViewportDimension{Block::kDce, 2, 0x0561,
                                                     "HUBP0_DCSURF_SEC_VIEWPORT_DIMENSION"};
inline constexpr Register kHubp0SecViewportStart{Block::kDce, 2, 0x0560,
                                                 "HUBP0_DCSURF_SEC_VIEWPORT_START"};
inline constexpr Register kHubp0SecViewportDimensionC{Block::kDce, 2, 0x0563,
                                                      "HUBP0_DCSURF_SEC_VIEWPORT_DIMENSION_C"};
inline constexpr Register kHubp0SecViewportStartC{Block::kDce, 2, 0x0562,
                                                  "HUBP0_DCSURF_SEC_VIEWPORT_START_C"};
inline constexpr Register kHubp0SurfaceControl{Block::kDce, 2, 0x058d,
                                               "HUBPREQ0_DCSURF_SURFACE_CONTROL"};
// Where the second plane starts in the detile buffer, and which fetched channel each of the pipe's
// comes from: for ARGB8888, as hubp1_program_pixel_format sets it, alpha from 0, blue from 2 and
// red from 3.
inline constexpr Register kHubpret0Control{Block::kDce, 2, 0x05e0, "HUBPRET0_HUBPRET_CONTROL"};
inline constexpr uint32_t kDetBufPlane1BaseMask = 0x00000fff;
inline constexpr uint32_t kCrossbarAlphaCbCrMask = 0x00f30000;
inline constexpr uint32_t kCrossbarArgb = 0x00e00000;
inline constexpr Register kHubp0ExpansionMode{Block::kDce, 2, 0x059b,
                                              "HUBPREQ0_DCN_EXPANSION_MODE"};
// The system aperture and the VM context the pipe reaches memory through, the same for every pipe,
// so a pipe being lit takes the first pipe's.
inline constexpr Register kHubpAperture[] = {
    {Block::kDce, 2, 0x05a9, "HUBPREQ0_DCN_VM_SYSTEM_APERTURE_DEFAULT_ADDR_MSB"},
    {Block::kDce, 2, 0x05a8, "HUBPREQ0_DCN_VM_SYSTEM_APERTURE_DEFAULT_ADDR_LSB"},
    {Block::kDce, 2, 0x05a5, "HUBPREQ0_DCN_VM_SYSTEM_APERTURE_LOW_ADDR_MSB"},
    {Block::kDce, 2, 0x05a4, "HUBPREQ0_DCN_VM_SYSTEM_APERTURE_LOW_ADDR_LSB"},
    {Block::kDce, 2, 0x05a7, "HUBPREQ0_DCN_VM_SYSTEM_APERTURE_HIGH_ADDR_MSB"},
    {Block::kDce, 2, 0x05a6, "HUBPREQ0_DCN_VM_SYSTEM_APERTURE_HIGH_ADDR_LSB"},
    {Block::kDce, 2, 0x05ad, "HUBPREQ0_DCN_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_MSB"},
    {Block::kDce, 2, 0x05ac, "HUBPREQ0_DCN_VM_CONTEXT0_PAGE_TABLE_BASE_ADDR_LSB"},
    {Block::kDce, 2, 0x05af, "HUBPREQ0_DCN_VM_CONTEXT0_PAGE_TABLE_START_ADDR_MSB"},
    {Block::kDce, 2, 0x05ae, "HUBPREQ0_DCN_VM_CONTEXT0_PAGE_TABLE_START_ADDR_LSB"},
    {Block::kDce, 2, 0x05b1, "HUBPREQ0_DCN_VM_CONTEXT0_PAGE_TABLE_END_ADDR_MSB"},
    {Block::kDce, 2, 0x05b0, "HUBPREQ0_DCN_VM_CONTEXT0_PAGE_TABLE_END_ADDR_LSB"},
    {Block::kDce, 2, 0x05ab, "HUBPREQ0_DCN_VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR_MSB"},
    {Block::kDce, 2, 0x05aa, "HUBPREQ0_DCN_VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR_LSB"},
    {Block::kDce, 2, 0x05b5, "HUBPREQ0_DCN_VM_MX_L1_TLB_CNTL"},
};

// The hub's watermarks, sets A to D in order, each set five registers: urgent, PTE and meta
// urgent, self refresh enter and exit, and DRAM clock change. The arbiter's saturation level and
// outstanding requests to the data fabric go with them.
inline constexpr Register kDchubbubWatermarkA{Block::kDce, 2, 0x0509,
                                              "DCHUBBUB_ARB_DATA_URGENCY_WATERMARK_A"};
inline constexpr unsigned kWatermarkSets = 4;
inline constexpr unsigned kWatermarksPerSet = 5;
inline constexpr Register kDchubbubArbSatLevel{Block::kDce, 2, 0x0506, "DCHUBBUB_ARB_SAT_LEVEL"};
inline constexpr Register kDchubbubArbDfReqOutstand{Block::kDce, 2, 0x0505,
                                                    "DCHUBBUB_ARB_DF_REQ_OUTSTAND"};

// The DIG's HDMI encoder and its packets: general control, the General Control packet (and its
// AVMUTE), InfoFrames, and the generic packets the AVI InfoFrame goes out in, through the audio
// formatter's packet memory.
inline constexpr Register kHdmiControl{Block::kDce, 2, 0x2071, "DIG0_HDMI_CONTROL"};
inline constexpr uint32_t kHdmiKeepoutMode = 0x00000001;
inline constexpr uint32_t kHdmiDataScramble = 0x00000002;
inline constexpr uint32_t kHdmiClockChannelRate = 0x00000004;
inline constexpr uint32_t kHdmiNoExtraNullPacket = 0x00000008;
inline constexpr uint32_t kHdmiPacketGenVersion = 0x00000010;
inline constexpr uint32_t kHdmiDeepColor = 0x31000000;
inline constexpr Register kHdmiVbiPacketControl{Block::kDce, 2, 0x2075,
                                                "DIG0_HDMI_VBI_PACKET_CONTROL"};
inline constexpr uint32_t kHdmiNullSend = 0x00000001;
inline constexpr uint32_t kHdmiGcSend = 0x00000010;
inline constexpr uint32_t kHdmiGcCont = 0x00000020;
inline constexpr uint32_t kHdmiAcpSend = 0x00001000;
inline constexpr Register kHdmiInfoframeControl0{Block::kDce, 2, 0x2076,
                                                 "DIG0_HDMI_INFOFRAME_CONTROL0"};
inline constexpr uint32_t kHdmiAudioInfoSend = 0x00000010;
inline constexpr Register kHdmiInfoframeControl1{Block::kDce, 2, 0x2077,
                                                 "DIG0_HDMI_INFOFRAME_CONTROL1"};
inline constexpr uint32_t kHdmiAudioInfoLine = 0x00003f00;
inline constexpr unsigned kHdmiAudioInfoLineShift = 8;
inline constexpr Register kHdmiGenericPacketControl0{Block::kDce, 2, 0x2078,
                                                     "DIG0_HDMI_GENERIC_PACKET_CONTROL0"};
inline constexpr uint32_t kHdmiGeneric0Send = 0x00000001;
inline constexpr uint32_t kHdmiGeneric0Cont = 0x00000002;
inline constexpr unsigned kHdmiGeneric0LineShift = 16;
inline constexpr Register kHdmiGenericPacketControl[] = {
    {Block::kDce, 2, 0x2078, "DIG0_HDMI_GENERIC_PACKET_CONTROL0"},
    {Block::kDce, 2, 0x2095, "DIG0_HDMI_GENERIC_PACKET_CONTROL1"},
    {Block::kDce, 2, 0x2086, "DIG0_HDMI_GENERIC_PACKET_CONTROL2"},
    {Block::kDce, 2, 0x2087, "DIG0_HDMI_GENERIC_PACKET_CONTROL3"},
};
inline constexpr Register kHdmiGc{Block::kDce, 2, 0x207b, "DIG0_HDMI_GC"};
inline constexpr uint32_t kHdmiGcAvmute = 0x00000001;
inline constexpr Register kHdmiDbControl{Block::kDce, 2, 0x2088, "DIG0_HDMI_DB_CONTROL"};
inline constexpr uint32_t kHdmiDbDisable = 0x00001000;
inline constexpr Register kAfmtGenericHdr{Block::kDce, 2, 0x208c, "DIG0_AFMT_GENERIC_HDR"};
inline constexpr Register kAfmtGeneric0{Block::kDce, 2, 0x208d, "DIG0_AFMT_GENERIC_0"};
inline constexpr Register kAfmtVbiPacketControl{Block::kDce, 2, 0x20ab,
                                                "DIG0_AFMT_VBI_PACKET_CONTROL"};
inline constexpr uint32_t kAfmtGenericConflict = 0x00010000;
inline constexpr uint32_t kAfmtGenericConflictClear = 0x00020000;
inline constexpr uint32_t kAfmtGenericIndex = 0xf0000000;
inline constexpr Register kAfmtInfoframeControl0{Block::kDce, 2, 0x20ac,
                                                 "DIG0_AFMT_INFOFRAME_CONTROL0"};
inline constexpr uint32_t kAfmtAudioInfoUpdate = 0x00000080;
inline constexpr Register kAfmtCntl{Block::kDce, 2, 0x20e6, "DIG0_AFMT_CNTL"};
inline constexpr uint32_t kAfmtAudioClockEnable = 0x00000001;
inline constexpr Register kAfmtVbiPacketControl1{Block::kDce, 2, 0x20e7,
                                                 "DIG0_AFMT_VBI_PACKET_CONTROL1"};
inline constexpr uint32_t kAfmtGeneric0ImmediateUpdate = 0x00000004;
// DIG_FE_CNTL's stereo sync selection, which amdgpu points at the timing generator and gates.
inline constexpr uint32_t kDigStereosyncSelect = 0x00000070;
inline constexpr unsigned kDigStereosyncSelectShift = 4;
inline constexpr uint32_t kDigStereosyncGate = 0x00000100;
inline constexpr uint32_t kDigTmdsEncoding = 0xd0000000;
// DIG_BE_CNTL's DIG_MODE for HDMI.
inline constexpr uint32_t kDigModeHdmi = 3;

// What the video BIOS keeps in BIOS_SCRATCH_6 besides the driver's ownership: that a mode change
// is under way, which bios_set_scratch_critical_state sets around one.
inline constexpr uint32_t kBiosCriticalState = 0x00000100;
} // namespace desktop::amdgpu
