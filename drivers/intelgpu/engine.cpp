/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Xe3 display engine
 *   Desktop Drivers
 **********************************************************/
#include "engine.h"

#include <algorithm>
#include <base/log.h>
#include <base/timer.h>
#include <bit>
#include <utility>

// The order of every sequence here is xe's on the XPS 13, as the trace of its probe recorded it
// (drivers/xps13-proposal.md, Display and GPU), and the register fields are Linux's i915 and xe
// display headers' (MIT): intel_display_power_well.c for the power wells, intel_dmc.c for the
// DMC, intel_pps.c for the panel's power, intel_ddi.c and intel_dp_link_training.c for the link,
// and intel_display.c, intel_vrr.c and skl_universal_plane.c for the pipe and its plane.
namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;
using namespace reg;

// Power wells: their request and state bits in HSW_PWR_WELL_CTL2, and their fuses in
// SKL_FUSE_STATUS. Pipe A's well is the only one the panel needs besides PG1, which DMC keeps.
constexpr uint32_t wellRequest(unsigned index) { return 2u << (2 * index); }
constexpr uint32_t wellState(unsigned index) { return 1u << (2 * index); }
constexpr unsigned kWell1 = 0;
constexpr unsigned kWell2 = 1;
constexpr unsigned kWellA = 5;
constexpr unsigned kWellB = 6;
constexpr unsigned kWellC = 7;
constexpr unsigned kFuse1 = 26;
constexpr unsigned kFuseA = 21;
// CLKGATE_DIS_DSSDSC's DSS_PIPE_x_GATING_DISABLED, which Wa_22021048059 sets while a pipe's well
// is off and clears once it is on.
constexpr uint32_t kDssGating = 0x46548;
constexpr uint32_t dssGating(unsigned pipe) { return 1u << (25 + 2 * pipe); }
constexpr uint32_t kAuxPowerRequest = 1u << 19;

// DC states, and the DMC's wakelock.
constexpr uint32_t kDcStateMask = 0x0b;
constexpr uint32_t kDcReadOnly = (1u << 10) | (1u << 11);
constexpr uint32_t kDcUpToDc6 = 2;
constexpr uint32_t kWakelockConfig = 0x8f1b0;
constexpr uint32_t kWakelockControl = 0x8f140;
constexpr uint32_t kWakelockEnable = 1u << 31;
constexpr uint32_t kWakelockRequest = 1u << 31;
constexpr uint32_t kWakelockAck = 1u << 15;
// DMC_FQ_W2_PTS_CFG_SEL and DC_STATE_DEBUG's MASK_CORES and MASK_MEMORY_UP, which
// intel_dmc_load_program sets after loading.
constexpr uint32_t kFlipQueueSelect = 0x8f240;
constexpr uint32_t kFlipQueueSelectValue = 0x03020100;
constexpr uint32_t kDcDebugMasks = 0x3;
// Pipe A's DMC: its flip queue's registers, which intel_flipq_reset clears, and its interrupts.
constexpr uint32_t kFlipQueueRegisters[] = {0x5f078, 0x5f120, 0x5f124, 0x5f128, 0x5f138,
                                            0x5f168, 0x5f174, 0x5f180, 0x5f130, 0x5f140,
                                            0x5f170, 0x5f17c, 0x5f188, 0x5f0a0};
constexpr uint32_t kPipeDmcInterrupt = 0x5f190;
constexpr uint32_t kPipeDmcInterruptMask = 0x5f194;

// DBUF and arbitration: DBUF_CTL's power request and state, and DISP_ARB_CTL2's IPC.
constexpr uint32_t kDispArbitration2 = 0x45004;
constexpr uint32_t kIpcEnable = 1u << 3;

// DDI_BUF_CTL, the port's PHY idle bit in PORT_BUF_CTL1, and its width field.
constexpr uint32_t kDdiEnable = 1u << 31;
constexpr uint32_t kD2dEnable = 1u << 29;
constexpr uint32_t kD2dState = 1u << 28;
constexpr uint32_t ddiWidth(uint8_t lanes) { return (uint32_t{lanes == 3 ? 4u : lanes} - 1) << 1; }
constexpr uint32_t kPhyIdle = 1u << 7;
constexpr uint32_t kPortWidthMask = 0x7u << 1;
constexpr uint32_t kPortDataWidthMask = 0x3u << 18;

// DP_TP_CTL and DP_TP_STATUS.
constexpr uint32_t kTrainingEnable = 1u << 31;
constexpr uint32_t kTrainingEnhancedFraming = 1u << 18;
constexpr uint32_t kPattern1 = 0u << 8;
constexpr uint32_t kPattern2 = 1u << 8;
constexpr uint32_t kPatternIdle = 2u << 8;
constexpr uint32_t kPatternNormal = 3u << 8;
constexpr uint32_t kPattern3 = 4u << 8;
constexpr uint32_t kPattern4 = 5u << 8;
constexpr uint32_t kIdleDone = 1u << 25;

// TRANS_DDI_FUNC_CTL: enable, DDI A (TGL's encoding, the port plus one), DisplayPort SST, the bits
// per color, the sync polarities and the lane count.
constexpr uint32_t kFunctionEnable = 1u << 31;
constexpr uint32_t kFunctionPortA = 1u << 27;
constexpr uint32_t kFunctionDpSst = 2u << 24;
constexpr uint32_t functionBpc(unsigned bitsPerPixel) {
  return (bitsPerPixel == 30) ? (1u << 20) : (bitsPerPixel == 18) ? (2u << 20) : 0;
}
constexpr uint32_t kFunctionPositiveVsync = 1u << 17;
constexpr uint32_t kFunctionPositiveHsync = 1u << 16;
constexpr uint32_t functionWidth(uint8_t lanes) { return (uint32_t{lanes} - 1) << 1; }
// TRANS_CLK_SEL: port A, as TGL counts it.
constexpr uint32_t kClockSelectPortA = 1u << 28;
// TRANS_MSA_MISC: synchronous clock, RGB, and the bits per color.
constexpr uint32_t msaMisc(unsigned bitsPerPixel) {
  return 0x1 | ((bitsPerPixel == 30) ? (2u << 5) : (bitsPerPixel == 18) ? 0u : (1u << 5));
}
// PIPE_MISC: HDR mode's precision, rounding by truncation, and the bits per color.
constexpr uint32_t pipeMisc(unsigned bitsPerPixel) {
  return (1u << 23) | (1u << 8) |
         ((bitsPerPixel == 30)   ? (1u << 5)
          : (bitsPerPixel == 18) ? (2u << 5)
                                 : 0);
}
// PIPE_CHICKEN: PIXEL_ROUNDING_TRUNC_FB_PASSTHRU and PER_PIXEL_ALPHA_BYPASS_EN.
constexpr uint32_t kPipeChickenBits = (1u << 15) | (1u << 7);

// PLANE_CTL for a linear XRGB8888 plane, and PLANE_COLOR_CTL with the plane's gamma off.
constexpr uint32_t kPlaneGammaDisable = 1u << 13;
constexpr uint32_t kKeyMaxAlpha = 0xff000000;

// TRANS_VRR_CTL's guardband, from display 13.
constexpr uint32_t vrrControl(uint32_t guardband) {
  return kVrrFlipLineEnable | (guardband & 0xffff);
}

// The PWM's frequency register, BXT_BLC_PWM_FREQ.
constexpr uint32_t kPwmFrequency = kPwmPeriod;

// DPCD lane status bits.
constexpr uint8_t kClockRecoveryDone = 0x1;
constexpr uint8_t kChannelEqualized = 0x2;
constexpr uint8_t kSymbolLocked = 0x4;
constexpr uint8_t kInterlaneAligned = 0x1;
constexpr uint8_t kPattern1Dpcd = 1;
constexpr uint8_t kPattern2Dpcd = 2;
constexpr uint8_t kPattern3Dpcd = 3;
constexpr uint8_t kPattern4Dpcd = 7;

uint8_t laneStatus(const uint8_t *status, unsigned lane) {
  return (status[lane / 2] >> (4 * (lane % 2))) & 0xf;
}

// The drive a lane's adjust request asks for, held within what the C10 PHY drives: swing to level
// 3, and swing and pre-emphasis together to 3, with the maximum-reached flags where they reach it.
uint8_t requestedDrive(const uint8_t *status, unsigned lane) {
  auto request = (status[4 + lane / 2] >> (4 * (lane % 2))) & 0xf;
  uint8_t swing = request & 0x3;
  uint8_t preemphasis = (request >> 2) & 0x3;
  preemphasis = std::min<uint8_t>(preemphasis, static_cast<uint8_t>(3 - swing));
  uint8_t drive = swing | static_cast<uint8_t>(preemphasis << kPreemphasisShift);
  if (swing == 3) {
    drive |= kSwingMaxReached;
  }
  if (preemphasis == 3 - swing) {
    drive |= kPreemphasisMaxReached;
  }
  return drive;
}
} // namespace

base::Async<bool> Engine::sleep(std::chrono::microseconds time) {
  if (time.count() > 0) {
    auto timer = base::Timer::create();
    timer.setAfter(time);
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  co_return true;
}

base::Async<bool> Engine::poll(uint32_t offset, uint32_t mask, uint32_t value,
                               std::chrono::microseconds limit, std::chrono::microseconds period) {
  auto deadline = base::MonotonicClock::now() + limit;
  while ((mmio_.read(offset) & mask) != value) {
    if (base::MonotonicClock::now() >= deadline) {
      co_return false;
    }
    co_await sleep(period);
  }
  co_return true;
}

// gen9_write_dc_state: written again until seven reads in a row show it, at most 100 times.
void Engine::writeDcState(uint32_t state) {
  auto value = (mmio_.read(kDcStateEnable) & ~kDcStateMask) | state;
  mmio_.write(kDcStateEnable, value);
  unsigned matched = 0;
  for (unsigned rewrites = 0; (rewrites < 100) && (matched < 7);) {
    if ((mmio_.read(kDcStateEnable) & ~kDcReadOnly) == (value & ~kDcReadOnly)) {
      ++matched;
      continue;
    }
    mmio_.write(kDcStateEnable, value);
    matched = 0;
    ++rewrites;
  }
  if (matched < 7) {
    base::logError("The display's DC state did not stay at %x.", state);
  }
}

void Engine::disableDcStates() {
  auto wakelock = mmio_.read(kWakelockConfig) & kWakelockEnable;
  if (wakelock) {
    mmio_.modify(kWakelockControl, 0, kWakelockRequest);
    (void)mmio_.spin(kWakelockControl, kWakelockAck, kWakelockAck, 5ms);
  }
  writeDcState(0);
  if (wakelock) {
    mmio_.modify(kWakelockConfig, kWakelockEnable, 0);
    mmio_.modify(kWakelockControl, kWakelockRequest, 0);
  }
}

void Engine::allowDc6() {
  if (!dmcLoaded_) {
    return;
  }
  mmio_.modify(kWakelockConfig, 0, kWakelockEnable);
  dc5Before_ = mmio_.read(kDmcDc5Count);
  writeDcState(kDcUpToDc6);
}

// intel_dmc_load_program: every DMC's event handlers off, its program, its registers, then the flip
// queue's selection and DC_STATE_DEBUG's masks.
bool Engine::loadDmc(const dmc::Firmware &firmware) {
  for (unsigned identifier = 0; identifier < dmc::kIdentifiers; ++identifier) {
    const auto &image = firmware.images[identifier];
    if (!image.present) {
      continue;
    }
    for (unsigned handler = 0; handler < dmc::kHandlers; ++handler) {
      mmio_.write(dmc::handlerControl(identifier, handler), dmc::disabledEvent(0));
      mmio_.write(dmc::handlerProgram(identifier, handler), 0);
    }
    for (size_t index = 0; index < image.program.size(); ++index) {
      mmio_.write(image.start + static_cast<uint32_t>(4 * index), image.program[index]);
    }
    for (const auto &[address, value] : image.registers) {
      mmio_.write(address, value);
    }
    if (mmio_.read(image.start) != image.program[0]) {
      base::logError("DMC %u's program did not stay written.", identifier);
      return false;
    }
  }
  mmio_.write(kFlipQueueSelect, kFlipQueueSelectValue);
  mmio_.modify(kDcStateDebug, 0, kDcDebugMasks);
  return true;
}

// intel_dmc_enable_pipe and _disable_pipe for pipe A: its flip queue reset, its interrupts cleared
// and masked, and its DMC let run or stopped.
void Engine::enablePipeDmc(bool enable) {
  if (!dmcLoaded_) {
    return;
  }
  if (!enable) {
    mmio_.modify(kPipeDmcControl, 1u << 0, 0);
    mmio_.write(kPipeDmcInterruptMask, ~0u);
    mmio_.write(kPipeDmcInterrupt, 0xf);
  }
  for (auto address : kFlipQueueRegisters) {
    mmio_.write(address, 0);
  }
  if (enable) {
    mmio_.write(kPipeDmcInterrupt, 0xf);
    mmio_.write(kPipeDmcInterruptMask, ~0xfu);
    mmio_.modify(kPipeDmcControl, 0, 1u << 0);
  }
}

bool Engine::enableWell(unsigned index, unsigned fuse, const char *name) {
  if ((mmio_.read(kPowerWellControl2) & (wellRequest(index) | wellState(index))) ==
      (wellRequest(index) | wellState(index))) {
    return true;
  }
  mmio_.modify(kPowerWellControl2, 0, wellRequest(index));
  if (!mmio_.spin(kPowerWellControl2, wellState(index), wellState(index), 1ms) ||
      !mmio_.spin(kFuseStatus, 1u << fuse, 1u << fuse, 1ms)) {
    base::logError("The display's %s power well did not come on (%08x).", name,
                   mmio_.read(kPowerWellControl2));
    return false;
  }
  if (index == kWellA) {
    mmio_.modify(kDssGating, dssGating(0), 0);
  }
  return true;
}

void Engine::disableWell(unsigned index, const char *name) {
  if (!(mmio_.read(kPowerWellControl2) & wellRequest(index))) {
    return;
  }
  if (index >= kWellA) {
    mmio_.modify(kDssGating, 0, dssGating(index - kWellA));
  }
  mmio_.modify(kPowerWellControl2, wellRequest(index), 0);
  // Firmware or a debugger may hold it on through another of the control registers.
  if (!mmio_.spin(kPowerWellControl2, wellState(index), 0, 1ms)) {
    base::logInfo("The display's %s power well stays on: something else asks for it.", name);
  }
}

uint32_t Engine::vcoKhz() const {
  constexpr uint32_t kReferenceKhz = 38'400;
  auto pll = mmio_.read(kCdclkPllEnable);
  constexpr uint32_t kPllLock = 1u << 30;
  return (pll & kPllLock) ? kReferenceKhz * (pll & 0xff) : 0;
}

// The CD clock: the PLL's VCO, halved, through the squash waveform's share of sixteen and the
// CD2X divider.
uint32_t Engine::cdclkKhz() const {
  auto vco = vcoKhz();
  if (!vco) {
    return 0;
  }
  auto control = mmio_.read(kCdclkControl);
  constexpr unsigned kDividers[] = {1, 0, 2, 0};
  auto divider = kDividers[(control >> 22) & 0x3];
  if (!divider) {
    return 0;
  }
  auto squash = mmio_.read(kCdclkSquash);
  constexpr uint32_t kSquashEnable = 1u << 31;
  unsigned steps = 16;
  if (squash & kSquashEnable) {
    steps = static_cast<unsigned>(__builtin_popcount(squash & 0xffff));
  }
  return static_cast<uint32_t>(uint64_t{vco} * steps / 16 / 2 / divider);
}

// The slices on, with the trackers one pipe on a joined MBUS needs, then the MBUS joined and pipe
// A's credits, which xe writes again each time it lights the pipe.
bool Engine::enableBuffer(const watermarks::Values &marks) {
  for (auto slice : kDbufControl) {
    mmio_.write(slice, marks.dbuf & ~kDbufPowerState);
  }
  for (auto slice : kDbufControl) {
    if (!mmio_.spin(slice, kDbufPowerState, kDbufPowerState, 1ms)) {
      base::logError("A display buffer slice did not power up (%08x).", mmio_.read(slice));
      return false;
    }
  }
  mmio_.modify(kMbusControl, marks.mbusMask, marks.mbus);
  mmio_.write(kMbusDboxControl, marks.dbox);
  return true;
}

// In xe's order: no pipe selected while the MBUS is still joined, the trackers for an unjoined one,
// the MBUS unjoined, the latency, and every slice but the first off.
void Engine::shrinkBuffer(const watermarks::Values &marks) {
  constexpr uint32_t kJoinAndHash = 3u << 30;
  mmio_.modify(kMbusControl, marks.mbusMask, marks.darkMbus | (marks.mbus & kJoinAndHash));
  for (auto slice : kDbufControl) {
    mmio_.write(slice, marks.darkDbuf);
  }
  mmio_.modify(kMbusControl, marks.mbusMask, marks.darkMbus);
  mmio_.write(kPackageCLatency, kNoPackageCLatency);
  auto first = true;
  for (auto slice : kDbufControl) {
    if (std::exchange(first, false)) {
      continue;
    }
    mmio_.modify(slice, kDbufPowerRequest, 0);
    if (!mmio_.spin(slice, kDbufPowerState, 0, 1ms)) {
      base::logWarning("A display buffer slice stayed on (%08x).", mmio_.read(slice));
    }
  }
}

uint32_t Engine::dc5Entries() const { return mmio_.read(kDmcDc5Count) - dc5Before_; }

bool Engine::initialize(const dmc::Firmware *firmware, const watermarks::Values &marks) {
  disableDcStates();
  if (!(mmio_.read(kResetWarning) & kResetHandshake)) {
    mmio_.modify(kResetWarning, 0, kResetHandshake);
  }
  if (!enableWell(kWell1, kFuse1, "first") || !enableWell(kWellA, kFuseA, "pipe A")) {
    return false;
  }
  pipePowered_ = true;
  if (!vcoKhz()) {
    base::logError("The display's CD clock PLL is off; this driver does not start it.");
    return false;
  }

  // The VGA plane off while its well is on, then what the panel does not need off, as Linux
  // leaves it: the second, pipe B and C wells and the Type-C PHYs' PICA well.
  mmio_.modify(kVgaControl, 0, kVgaDisable);
  disableWell(kWellC, "pipe C");
  disableWell(kWellB, "pipe B");
  disableWell(kWell2, "second");
  if (mmio_.read(kPicaPowerControl) & kPicaPowerRequest) {
    mmio_.write(kPicaPowerControl, 0);
    (void)mmio_.spin(kPicaPowerControl, kPicaPowerStatus, 0, 1ms);
  }

  // The DBUF's slices and the MBUS for pipe A, and IPC.
  if (!enableBuffer(marks)) {
    return false;
  }
  mmio_.modify(kDispArbitration2, 0, kIpcEnable);

  if (firmware) {
    dmcLoaded_ = loadDmc(*firmware);
  }
  return true;
}

PanelDelays Engine::setupPanelPower(const vbt::PowerSequence *vbt) {
  constexpr uint32_t kFieldMask = 0x1fff;
  auto on = mmio_.read(kPanelOnDelays);
  auto off = mmio_.read(kPanelOffDelays);
  auto control = mmio_.read(kPanelControl);
  auto cycleField = (control & kPowerCycleMask) >> kPowerCycleShift;
  vbt::PowerSequence current{.powerUp = (on >> 16) & kFieldMask,
                             .backlightOn = on & kFieldMask,
                             .backlightOff = off & kFieldMask,
                             .powerDown = (off >> 16) & kFieldMask,
                             .powerCycle = cycleField ? (cycleField - 1) * 1000 : 0};
  vbt::PowerSequence fromVbt = vbt ? *vbt : vbt::PowerSequence{};
  // eDP 1.3's limits, in 100 us units.
  const vbt::PowerSequence spec{2100, 500, 500, 5000, 5100};
  auto choose = [](uint32_t current, uint32_t vbt, uint32_t spec) {
    auto chosen = std::max(current, vbt);
    return chosen ? chosen : spec;
  };
  vbt::PowerSequence chosen{
      .powerUp = choose(current.powerUp, fromVbt.powerUp, spec.powerUp),
      .backlightOn = choose(current.backlightOn, fromVbt.backlightOn, spec.backlightOn),
      .backlightOff = choose(current.backlightOff, fromVbt.backlightOff, spec.backlightOff),
      .powerDown = choose(current.powerDown, fromVbt.powerDown, spec.powerDown),
      .powerCycle = choose(current.powerCycle, fromVbt.powerCycle, spec.powerCycle)};
  auto milliseconds = [](uint32_t units) { return (units + 9) / 10; };
  PanelDelays delays{.powerUp = milliseconds(chosen.powerUp),
                     .backlightOn = milliseconds(chosen.backlightOn),
                     .backlightOff = milliseconds(chosen.backlightOff),
                     .powerDown = milliseconds(chosen.powerDown),
                     .powerCycle = milliseconds(chosen.powerCycle)};

  // pps_init_registers: the backlight's delays are the driver's to wait, so one unit each, and the
  // power cycle in whole tenths of a second.
  mmio_.write(kPanelOnDelays, (chosen.powerUp << 16) | 1);
  mmio_.write(kPanelOffDelays, (chosen.powerDown << 16) | 1);
  auto cycle = (chosen.powerCycle + 999) / 1000 + 1;
  mmio_.modify(kPanelControl, kPowerCycleMask, (cycle << kPowerCycleShift) & kPowerCycleMask);
  return delays;
}

bool Engine::lit() const {
  return (mmio_.read(kTranscoderConfiguration) & kTranscoderEnable) &&
         (mmio_.read(kPanelStatus) & kPanelOn);
}

// intel_pps's panel on: the power cycle's delay since power went off, then power and the reset
// line on, and the sequencer's power-up sequence to its end.
base::Async<bool> Engine::panelOn(const PanelDelays &delays) {
  if (mmio_.read(kPanelStatus) & kPanelOn) {
    co_return true;
  }
  auto since = base::MonotonicClock::now() - poweredOff_;
  auto cycle = std::chrono::milliseconds(delays.powerCycle);
  if (since < cycle) {
    co_await sleep(std::chrono::duration_cast<std::chrono::microseconds>(cycle - since));
  }
  constexpr uint32_t kCycleWaitMask =
      kPanelOn | kPanelSequenceMask | kPanelCycleActive | kPanelStateMask;
  (void)co_await poll(kPanelStatus, kCycleWaitMask, 0, 5s, 10ms);
  mmio_.modify(kPanelControl, 0, kPanelPowerOn | kPanelPowerReset);
  poweredOn_ = base::MonotonicClock::now();
  constexpr uint32_t kOnWaitMask = kPanelOn | kPanelSequenceMask | kPanelStateMask;
  if (!co_await poll(kPanelStatus, kOnWaitMask, kPanelOn | kPanelOnIdle, 5s, 10ms)) {
    base::logError("The panel's power did not come on (PP_STATUS %08x).", mmio_.read(kPanelStatus));
    co_return false;
  }
  co_return true;
}

base::Async<bool> Engine::panelOff(const PanelDelays &delays) {
  mmio_.modify(kPanelControl, kPanelPowerOn | kPanelPowerReset | kForceVdd | kBacklightEnable, 0);
  constexpr uint32_t kOffWaitMask = kPanelOn | kPanelSequenceMask;
  if (!co_await poll(kPanelStatus, kOffWaitMask, 0,
                     std::chrono::milliseconds(std::max<uint32_t>(delays.powerDown * 4, 500)),
                     5ms)) {
    base::logError("The panel's power did not go off (PP_STATUS %08x).", mmio_.read(kPanelStatus));
  }
  poweredOff_ = base::MonotonicClock::now();
  co_return true;
}

void Engine::setPattern(const Plan &plan, uint32_t pattern) {
  auto control = kTrainingEnable | pattern;
  if (plan.enhancedFraming) {
    control |= kTrainingEnhancedFraming;
  }
  mmio_.write(kTrainingControl, control);
  (void)mmio_.read(kTrainingControl);
}

// intel_dp_link_train_phy for an 8b/10b link without repeaters: clock recovery with the first
// pattern, then channel equalization with the highest the sink takes, each lane's drive as the sink
// asks, as intel_dp_link_training_clock_recovery and _channel_equalization do it.
base::Async<bool> Engine::train(const Plan &plan) {
  auto lanes = plan.link.lanes;
  std::array<uint8_t, 4> drive{};
  auto interval = plan.capabilities[dpcd::kTrainingInterval] & 0x7f;
  auto revision = plan.capabilities[dpcd::kRevision];
  auto clockDelay = (!interval || (revision >= 0x14)) ? std::chrono::microseconds(100)
                                                      : std::chrono::microseconds(interval * 4000);
  auto equalizationDelay =
      interval ? std::chrono::microseconds(std::min(interval, 4) * 4000) : 400us;

  // The link's settings: MSA timing ignored where the sink allows it, which variable refresh
  // needs; 8b/10b; the lane count with enhanced framing; and the rate, by the sink's table's index
  // where it has one.
  uint8_t settings[2] = {
      static_cast<uint8_t>((plan.capabilities[dpcd::kDownstreamPort] & dpcd::kMsaTimingIgnorable)
                               ? dpcd::kMsaTimingIgnore
                               : 0),
      dpcd::kCoding8b10b};
  bool ok = aux_.write(dpcd::kDownspreadControl, settings);
  ok = ok && aux_.write(
                 dpcd::kLaneCount,
                 static_cast<uint8_t>(lanes | (plan.enhancedFraming ? dpcd::kEnhancedFraming : 0)));
  if (plan.link.rateIndex) {
    ok = ok && aux_.write(dpcd::kLinkRateSet, *plan.link.rateIndex);
  } else {
    ok = ok && aux_.write(dpcd::kLinkBandwidth, plan.link.bandwidth());
  }
  if (!ok) {
    base::logError("The panel did not take the link's settings (AUX %08x).", aux_.lastStatus());
    co_return false;
  }

  auto sendPattern = [&](uint8_t pattern, bool scrambled) {
    uint8_t bytes[5] = {static_cast<uint8_t>(pattern | (scrambled ? 0 : dpcd::kScramblingDisable))};
    std::copy_n(drive.begin(), lanes, bytes + 1);
    return aux_.write(dpcd::kTrainingPattern, std::span(bytes, 1 + lanes));
  };
  auto sendDrive = [&]() {
    phy_.setSignalLevels(drive, lanes);
    return aux_.write(dpcd::kTrainingLane0, std::span(drive.data(), lanes));
  };
  auto readStatus = [&](uint8_t *status) {
    return aux_.read(dpcd::kLaneStatus, std::span(status, 6));
  };
  auto adjust = [&](const uint8_t *status) {
    bool changed = false;
    for (unsigned lane = 0; lane < lanes; ++lane) {
      auto wanted = requestedDrive(status, lane);
      changed |= wanted != drive[lane];
      drive[lane] = wanted;
    }
    return changed;
  };

  // Clock recovery.
  phy_.setSignalLevels(drive, lanes);
  setPattern(plan, kPattern1);
  if (!sendPattern(kPattern1Dpcd, false)) {
    base::logError("The panel did not take the first training pattern.");
    co_return false;
  }
  bool recovered = false;
  unsigned sameSwing = 1;
  for (unsigned attempt = 0; attempt < 10; ++attempt) {
    co_await sleep(clockDelay);
    uint8_t status[6] = {};
    if (!readStatus(status)) {
      break;
    }
    recovered = true;
    for (unsigned lane = 0; lane < lanes; ++lane) {
      recovered = recovered && (laneStatus(status, lane) & kClockRecoveryDone);
    }
    if (recovered) {
      break;
    }
    if (sameSwing == 5) {
      break;
    }
    bool maxed = true;
    for (unsigned lane = 0; lane < lanes; ++lane) {
      maxed = maxed && (drive[lane] & kSwingMaxReached);
    }
    if (maxed) {
      break;
    }
    auto swing = drive[0] & kSwingMask;
    (void)adjust(status);
    if (!sendDrive()) {
      break;
    }
    sameSwing = ((drive[0] & kSwingMask) == swing) ? sameSwing + 1 : 1;
  }
  if (!recovered) {
    base::logError("The panel's link did not recover its clock (drive %02x %02x %02x %02x).",
                   drive[0], drive[1], drive[2], drive[3]);
    co_return false;
  }

  // Channel equalization.
  auto pattern = plan.tps4 ? kPattern4 : plan.tps3 ? kPattern3 : kPattern2;
  auto patternDpcd = plan.tps4 ? kPattern4Dpcd : plan.tps3 ? kPattern3Dpcd : kPattern2Dpcd;
  setPattern(plan, pattern);
  if (!sendPattern(patternDpcd, plan.tps4)) {
    base::logError("The panel did not take the equalization pattern.");
    co_return false;
  }
  bool equalized = false;
  for (unsigned attempt = 0; attempt < 5; ++attempt) {
    co_await sleep(equalizationDelay);
    uint8_t status[6] = {};
    if (!readStatus(status)) {
      break;
    }
    bool clock = true;
    equalized = (status[2] & kInterlaneAligned);
    for (unsigned lane = 0; lane < lanes; ++lane) {
      auto bits = laneStatus(status, lane);
      clock = clock && (bits & kClockRecoveryDone);
      equalized = equalized && (bits & kChannelEqualized) && (bits & kSymbolLocked);
    }
    if (!clock) {
      equalized = false;
      base::logError("The panel's link lost its clock while equalizing.");
      break;
    }
    if (equalized) {
      break;
    }
    if (adjust(status) && !sendDrive()) {
      break;
    }
  }

  // Training ends either way: the sink told, and the source sends idle patterns, then the stream.
  (void)aux_.write(dpcd::kTrainingPattern, uint8_t{0});
  if (!equalized) {
    base::logError("The panel's link did not equalize (drive %02x %02x %02x %02x).", drive[0],
                   drive[1], drive[2], drive[3]);
    co_return false;
  }
  setPattern(plan, kPatternIdle);
  if (!mmio_.spin(kTrainingStatus, kIdleDone, kIdleDone, 2ms)) {
    base::logInfo("The link's idle patterns were not confirmed (DP_TP_STATUS %08x).",
                  mmio_.read(kTrainingStatus));
  }
  setPattern(plan, kPatternNormal);
  base::logInfo("The panel's link trained: %u lanes at %u.%02u Gbps, drive %02x %02x %02x %02x.",
                lanes, plan.link.rateKhz / 100000, (plan.link.rateKhz / 1000) % 100, drive[0],
                drive[1], drive[2], drive[3]);
  co_return true;
}

void Engine::programMarks(const watermarks::Values &marks) {
  for (unsigned level = 0; level < kWatermarkLevels; ++level) {
    mmio_.write(kPlaneWatermark + 4 * level, marks.plane[level]);
  }
  mmio_.write(kPlaneWatermarkTransition, marks.transition);
  mmio_.write(kPlaneWatermarkSagv, marks.sagv);
  mmio_.write(kPlaneWatermarkSagvTransition, marks.sagvTransition);
  mmio_.write(kPlaneBuffer, marks.buffer);
  mmio_.write(kPlaneMinBuffer, marks.minimumBuffer);
}

uint32_t Engine::stride(const Surface &surface) {
  return surface.stride / (surface.tiled ? kPlaneTileStrideUnit : kPlaneStrideUnit);
}

uint32_t Engine::control(const Surface &surface) {
  return kPlaneEnable | surface.format | (surface.tiled ? kPlaneTiled4 : 0) |
         (surface.compressed ? kPlaneRenderDecompression : 0);
}

// The first plane, scanning out `surface`; the other four and the cursor off with no buffer but
// the cursor's share. The surface's write arms the update for the next frame.
void Engine::programPlane(const Plan &plan, const Surface &surface) {
  const auto &timing = plan.timing;
  mmio_.write(kPlaneStride, stride(surface));
  mmio_.write(kPlanePosition, 0);
  mmio_.write(kPlaneSize, ((timing.height - 1) << 16) | (timing.width - 1));
  mmio_.write(kPlaneKeyValue, 0);
  mmio_.write(kPlaneKeyMask, 0);
  mmio_.write(kPlaneKeyMax, kKeyMaxAlpha);
  mmio_.write(kPlaneOffset, 0);
  mmio_.write(kPlaneChromaUpsampling, 0);
  mmio_.write(kPlaneColor, kPlaneGammaDisable);
  programMarks(surface.tiled ? plan.tiledMarks : plan.marks);
  tiled_ = surface.tiled;
  mmio_.write(kLut3dControl, 0);
  mmio_.write(kPlaneControl, control(surface));
  mmio_.write(kPlaneSurface, surface.address);

  for (unsigned plane = 1; plane < kPlanes; ++plane) {
    auto step = plane * kPlaneStep;
    for (unsigned level = 0; level < kWatermarkLevels; ++level) {
      mmio_.write(kPlaneWatermark + step + 4 * level, 0);
    }
    mmio_.write(kPlaneWatermarkTransition + step, 0);
    mmio_.write(kPlaneWatermarkSagv + step, 0);
    mmio_.write(kPlaneWatermarkSagvTransition + step, 0);
    mmio_.write(kPlaneBuffer + step, 0);
    mmio_.write(kPlaneMinBuffer + step, 0);
    mmio_.write(kPlaneControl + step, 0);
    mmio_.write(kPlaneSurface + step, 0);
  }
  for (unsigned level = 0; level < kWatermarkLevels; ++level) {
    mmio_.write(kCursorWatermark + 4 * level, 0);
  }
  mmio_.write(kCursorWatermarkTransition, 0);
  mmio_.write(kCursorWatermarkSagv, 0);
  mmio_.write(kCursorWatermarkSagvTransition, 0);
  mmio_.write(kCursorBuffer, plan.marks.cursorBuffer);
  mmio_.write(kCursorControl, 0);
  mmio_.write(kCursorPosition, 0);
  mmio_.write(kCursorBase, 0);
  cursorOn_ = false;
}

// skl_write_cursor_wm where the cursor turns on or off, then i9xx_cursor_update_arm's order:
// CUR_CTL before CUR_POS, and CUR_BASE always, last, which arms them all, or CUR_CTL itself where
// it turns the cursor on.
void Engine::placeCursor(const Plan &plan, uint32_t address, int32_t x, int32_t y, bool shown) {
  auto side = static_cast<int32_t>(kCursorSide);
  shown = shown && address && (x > -side) && (y > -side) &&
          (x < static_cast<int32_t>(plan.timing.width)) &&
          (y < static_cast<int32_t>(plan.timing.height));
  if (shown != cursorOn_) {
    const auto &marks = shown ? plan.marks : watermarks::Values{};
    for (unsigned level = 0; level < kWatermarkLevels; ++level) {
      mmio_.write(kCursorWatermark + 4 * level, marks.cursor[level]);
    }
    mmio_.write(kCursorWatermarkTransition, marks.cursorTransition);
    mmio_.write(kCursorWatermarkSagv, marks.cursorSagv);
    mmio_.write(kCursorWatermarkSagvTransition, marks.cursorSagvTransition);
    mmio_.write(kCursorControl, shown ? kCursorArgb256 : 0);
    cursorOn_ = shown;
  }
  uint32_t position = 0;
  if (shown) {
    if (x < 0) {
      position |= kCursorXNegative;
      x = -x;
    }
    if (y < 0) {
      position |= kCursorYNegative;
      y = -y;
    }
    position |= ((static_cast<uint32_t>(y) & kCursorMagnitude) << 16) |
                (static_cast<uint32_t>(x) & kCursorMagnitude);
  }
  mmio_.write(kCursorPosition, position);
  mmio_.write(kCursorBase, shown ? address : 0);
  if (variable_) {
    mmio_.write(kPush, kPushEnable | kPushPsr | kPushSend);
  }
}

base::Async<bool> Engine::waitVblank(std::chrono::milliseconds limit) {
  auto frame = mmio_.read(kFrameCount);
  co_return co_await poll(kFrameCount, ~0u, frame + 1, limit, 1ms) ||
      (mmio_.read(kFrameCount) != frame);
}

base::Async<bool> Engine::powerAux() {
  if (!(mmio_.read(kAuxControl) & kAuxPowerRequest)) {
    mmio_.modify(kAuxControl, 0, kAuxPowerRequest);
    co_await sleep(1200us);
  }
  co_return true;
}

base::Async<bool> Engine::light(const Plan &plan, const Surface &surface, uint32_t duty,
                                bool variable) {
  compressAfter_.reset();
  stoppedFrame_.reset();
  disableDcStates();
  if (!enableWell(kWellA, kFuseA, "pipe A")) {
    co_return false;
  }
  if (!std::exchange(pipePowered_, true) && interrupting_) {
    enablePipeInterrupts();
  }
  if (!enableBuffer(plan.marks)) {
    co_return false;
  }
  co_await powerAux();
  enablePipeDmc(true);

  if (!co_await panelOn(plan.delays)) {
    co_return false;
  }

  std::string failure;
  if (!phy_.enablePll(plan.pll, plan.link.lanes, failure)) {
    base::logError("The panel's PHY did not start: %s (%u message bus failures).", failure.c_str(),
                   phy_.failures());
    co_return false;
  }
  mmio_.write(kTranscoderClock, kClockSelectPortA);
  mmio_.write(kDp2Control, 0);
  auto function = kFunctionPortA | kFunctionDpSst | functionBpc(plan.bitsPerPixel) |
                  (plan.timing.horizontalSyncPositive ? kFunctionPositiveHsync : 0) |
                  (plan.timing.verticalSyncPositive ? kFunctionPositiveVsync : 0) |
                  functionWidth(plan.link.lanes);
  mmio_.write(kDdiFunction, function);
  mmio_.write(kDsc, 0);

  // The sink: Intel's OUI as the source's, which some panels take as a cue, and awake.
  const uint8_t oui[3] = {0x00, 0xaa, 0x01};
  (void)aux_.write(dpcd::kSourceOui, oui);
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    if (aux_.write(dpcd::kSetPower, dpcd::kPowerD0)) {
      break;
    }
    co_await sleep(1ms);
  }

  // mtl_ddi_prepare_link_retrain: the first pattern, the die-to-die link, the drive, the port's
  // width, and the buffer on.
  setPattern(plan, kPattern1);
  mmio_.modify(kDdiBuffer, 0, kD2dEnable);
  if (!mmio_.spin(kDdiBuffer, kD2dState, kD2dState, 100us)) {
    base::logError("The DDI's die-to-die link did not come up (%08x).", mmio_.read(kDdiBuffer));
  }
  phy_.setSignalLevels({}, plan.link.lanes);
  mmio_.modify(kPortBuffer1, kPortWidthMask | kPortDataWidthMask, ddiWidth(plan.link.lanes));
  mmio_.write(kDdiBuffer, kDdiEnable | kD2dEnable | ddiWidth(plan.link.lanes));
  (void)mmio_.read(kDdiBuffer);
  if (!mmio_.spin(kPortBuffer1, kPhyIdle, 0, 10ms)) {
    base::logError("The DDI's buffer did not become active (%08x).", mmio_.read(kPortBuffer1));
  }

  bool trained = co_await train(plan);
  if (!trained) {
    // One more try from the start of training, as Linux retries a failed link.
    mmio_.modify(kTrainingControl, kTrainingEnable, 0);
    co_await sleep(1ms);
    trained = co_await train(plan);
  }
  if (!trained) {
    co_return false;
  }

  // The transcoder and pipe: the stream's MSA, size and M/N, the timings, the context latency,
  // the pipe's color, the line time, then the DDI function on and the timing generator at fixed or
  // variable refresh, and the transcoder on.
  const auto &timings = plan.transcoder;
  const auto &refresh = (variable && plan.variable) ? *plan.variable : plan.fixed;
  variable_ = variable && plan.variable;
  mmio_.write(kMsaMisc, msaMisc(plan.bitsPerPixel));
  mmio_.write(kPipeSource, timings.source);
  mmio_.write(kPipeMisc, pipeMisc(plan.bitsPerPixel));
  mmio_.write(kDataM, ((mode::Ratios::kTransferUnit - 1) << 25) | plan.ratios.dataM);
  mmio_.write(kDataN, plan.ratios.dataN);
  mmio_.write(kLinkM, plan.ratios.linkM);
  mmio_.write(kLinkN, plan.ratios.linkN);
  mmio_.write(kContextLatency, mode::kContextLatency);
  mmio_.write(kTranscoderVsyncShift, 0);
  mmio_.write(kTranscoderHtotal, timings.htotal);
  mmio_.write(kTranscoderHblank, timings.hblank);
  mmio_.write(kTranscoderHsync, timings.hsync);
  mmio_.write(kTranscoderVtotal, timings.vtotal);
  mmio_.write(kTranscoderVblank, timings.vblank);
  mmio_.write(kTranscoderVsync, timings.vsync);
  mmio_.write(kMinHblank, 0);
  mmio_.write(kTranscoderMultiplier, 0);
  mmio_.write(kTranscoderConfiguration, 0);
  mmio_.write(kBottomColor, 0);
  programColor();
  const auto &marks = variable_ ? plan.variableMarks : plan.marks;
  mmio_.write(kLinetime, marks.linetime);
  mmio_.modify(kPipeChicken, 0, kPipeChickenBits);
  mmio_.write(kDdiFunction2, 0);
  mmio_.write(kDdiFunction, function | kFunctionEnable);
  mmio_.write(kVrrVmin, refresh.vmin);
  mmio_.write(kVrrVmax, refresh.vmax);
  mmio_.write(kVrrFlipline, refresh.flipline);
  mmio_.write(kVrrVsync, timings.vrrVsync);
  mmio_.write(kEmpAsSdp, timings.vrrVsync & 0xffff);
  mmio_.write(kPush, kPushEnable | kPushPsr);
  mmio_.write(kVrrControl, kVrrEnable | vrrControl(refresh.guardband));
  mmio_.write(kPackageCLatency, marks.packageC);
  mmio_.write(kTranscoderConfiguration, kTranscoderEnable);
  if (!co_await poll(kTranscoderConfiguration, kTranscoderState, kTranscoderState, 100ms, 1ms)) {
    base::logError("Transcoder A did not start (%08x).", mmio_.read(kTranscoderConfiguration));
    co_return false;
  }

  // The plane, from the next frame, compressed once it shows the surface, then the backlight once
  // the panel has had its delay since power came on and a frame has shown the picture.
  co_await waitVblank(100ms);
  programPlane(plan, surface);
  if (variable_) {
    mmio_.write(kPush, kPushEnable | kPushPsr | kPushSend);
  }
  co_await waitVblank(100ms);
  if (auto compression = compressible(plan, surface)) {
    compress(*compression);
  }
  auto since = base::MonotonicClock::now() - poweredOn_;
  auto wanted = std::chrono::milliseconds(plan.delays.backlightOn);
  if (since < wanted) {
    co_await sleep(std::chrono::duration_cast<std::chrono::microseconds>(wanted - since));
  }
  mmio_.write(kPwmControl, 0);
  mmio_.write(kPwmFrequency, plan.pwmPeriod);
  mmio_.write(kPwmDuty, duty);
  (void)mmio_.read(kPwmControl);
  mmio_.write(kPwmControl, kPwmEnable);
  mmio_.modify(kPanelControl, 0, kBacklightEnable);

  // AUX is used again only at the next lighting; its power goes until then, as Linux's does.
  mmio_.modify(kAuxControl, kAuxPowerRequest, 0);
  co_return true;
}

base::Async<bool> Engine::darken(const Plan &plan) {
  disableDcStates();

  // Compression off a frame before the plane goes off (Display WA #1198), and its setup undone.
  // A driver that stopped while the plane was compressed left it on, so that is taken as this
  // one's.
  compressAfter_.reset();
  if (mmio_.read(kFbcControl) & kFbcEnable) {
    compressing_ = true;
  }
  if (mmio_.read(kPipeClockGating2) & kFbcGatingDisable) {
    compressionSetUp_ = true;
  }
  deactivate();
  co_await settle();
  disable();

  // The cursor and plane off with their watermarks and buffer, then the backlight, waiting its
  // delay before the PWM stops.
  placeCursor(plan, 0, 0, 0, false);
  programMarks(watermarks::Values{});
  mmio_.write(kPlaneControl, 0);
  mmio_.write(kPlaneSurface, 0);
  if (mmio_.read(kPanelControl) & kBacklightEnable) {
    mmio_.modify(kPanelControl, kBacklightEnable, 0);
    co_await sleep(std::chrono::milliseconds(plan.delays.backlightOff));
  }
  mmio_.write(kPwmDuty, 0);
  mmio_.write(kPwmControl, 0);

  // The transcoder off and its timing generator, then its DDI function.
  if (mmio_.read(kTranscoderConfiguration) & kTranscoderEnable) {
    mmio_.modify(kTranscoderConfiguration, kTranscoderEnable, 0);
    if (!co_await poll(kTranscoderConfiguration, kTranscoderState, 0, 100ms, 1ms)) {
      base::logError("Transcoder A did not stop (%08x).", mmio_.read(kTranscoderConfiguration));
    }
  }
  mmio_.write(kVrrControl, vrrControl(plan.fixed.guardband));
  (void)co_await poll(kVrrStatus, kVrrLive, 0, 100ms, 1ms);
  mmio_.write(kPush, 0);
  mmio_.write(kDdiFunction2, 0);
  mmio_.write(kDdiFunction, functionWidth(plan.link.lanes));
  mmio_.write(kScalerControl, 0);
  mmio_.write(kScalerPosition, 0);
  mmio_.write(kScalerSize, 0);
  mmio_.write(kVideoDipControl, 0);

  // The sink asleep, the DDI's buffer and die-to-die link off, training off and the clock
  // unselected, then the panel's power.
  co_await powerAux();
  (void)aux_.write(dpcd::kSetPower, dpcd::kPowerD3);
  mmio_.modify(kDdiBuffer, kDdiEnable, 0);
  (void)mmio_.spin(kPortBuffer1, kPhyIdle, kPhyIdle, 10ms);
  mmio_.modify(kDdiBuffer, kD2dEnable, 0);
  (void)mmio_.spin(kDdiBuffer, kD2dState, 0, 100us);
  mmio_.modify(kTrainingControl, kTrainingEnable, 0);
  mmio_.write(kDp2Control, 0);
  mmio_.write(kTranscoderClock, 0);
  co_await panelOff(plan.delays);

  // The PHY's PLL, the pipe's DMC, most of the DBUF, AUX and the pipe's well off, and DC6 allowed.
  phy_.disablePll();
  enablePipeDmc(false);
  shrinkBuffer(plan.marks);
  mmio_.modify(kAuxControl, kAuxPowerRequest, 0);
  if (interrupting_) {
    resetPipeInterrupts();
  }
  pipePowered_ = false;
  disableWell(kWellA, "pipe A");
  allowDc6();
  co_return true;
}

// The plane's registers, its watermarks and buffer among them, are double-buffered and armed by
// the write to PLANE_SURF, so the stride, format, layout and watermarks change with the address at
// the same vertical blank, as Linux writes them before arming.
//
// A flip to a surface with the compressed one's format, stride and layout keeps compression on:
// as it lands the compressor makes again the lines FBC_DIRTY_RECT names (a flip nuke). The
// driver does not know which lines of a client's buffer changed, so it names the whole plane, as
// Linux does without damage. Any other flip turns compression off first, as intel_fbc_pre_update
// does, and landed turns it on again where the surface can be compressed.
base::Async<bool> Engine::flip(const Plan &plan, const Surface &surface) {
  auto compression = compressible(plan, surface);
  auto nuke = compressing_ && (compression == compression_);
  compressAfter_.reset();
  if (!nuke) {
    deactivate();
    co_await settle();
    if (!compression) {
      disable();
    }
  }
  if (surface.tiled != tiled_) {
    programMarks(surface.tiled ? plan.tiledMarks : plan.marks);
    tiled_ = surface.tiled;
  }
  mmio_.write(kPlaneStride, stride(surface));
  mmio_.write(kPlaneControl, control(surface));
  if (nuke) {
    // How much of the plane the compressor kept compressed, once, from the first flip a second
    // after compression went on.
    if (!loggedCompressing_ && (base::MonotonicClock::now() - compressedAt_ >= 1s)) {
      loggedCompressing_ = true;
      base::logInfo("Frame buffer compression held %u segments of the panel's plane compressed.",
                    mmio_.read(kFbcStatus2) & kFbcCompressedSegments);
    }
    markDirty(plan.timing.height);
  }
  mmio_.write(kPlaneSurface, surface.address);
  if (variable_) {
    mmio_.write(kPush, kPushEnable | kPushPsr | kPushSend);
  }
  if (compression && !nuke) {
    compressAfter_ = std::pair{surface.address, *compression};
  }
  co_return true;
}

// intel_fbc_check_plane on display 30: one of the formats FBC takes, here XRGB8888 and not
// XRGB2101010, and a CFB that fits at 4:1 or better. Tiling, flat CCS and the stride do not
// matter. Not once an underrun turned compression off.
std::optional<Engine::Compression> Engine::compressible(const Plan &plan,
                                                        const Surface &surface) const {
  if (compressionFailed_ || !plan.compressedCapacity || (surface.format != kPlaneFormatXrgb8888)) {
    return std::nullopt;
  }
  auto layout =
      fbc::layout(plan.timing.width, plan.timing.height, surface.stride, plan.compressedCapacity);
  if (!layout) {
    return std::nullopt;
  }
  return Compression{.format = surface.format,
                     .stride = surface.stride,
                     .tiled = surface.tiled,
                     .compressed = surface.compressed,
                     .height = plan.timing.height,
                     .base = plan.compressedBase,
                     .layout = *layout};
}

void Engine::markDirty(uint32_t height) {
  mmio_.write(kFbcDirtyRect, (height - 1) << kFbcDirtyEndShift);
}

// __intel_fbc_enable's setup where it is not set up: the whole plane dirty, the compressor's clock
// ungated (wa_18038517565) and the CFB's base. Then intel_fbc_activate: ivb_fbc_activate's
// override of the CFB's stride, the control written first without the enable
// (wa_14019417088), the dirty rectangle on, compression on, and snb_fbc_nuke, which has the
// compressor make the CFB again.
void Engine::compress(const Compression &compression) {
  markDirty(compression.height);
  if (!compressionSetUp_) {
    mmio_.modify(kPipeClockGating2, 0, kFbcGatingDisable);
    mmio_.write(kFbcBase, compression.base);
    compressionSetUp_ = true;
  }
  const auto &layout = compression.layout;
  mmio_.write(kFbcStride, layout.strideOverride ? (kFbcStrideOverride | layout.strideOverride) : 0);
  auto control = static_cast<uint32_t>(std::countr_zero(layout.limit)) << kFbcLimitShift;
  mmio_.write(kFbcControl, control);
  mmio_.write(kFbcDirtyControl, kFbcDirtyRectEnable);
  mmio_.write(kFbcControl, kFbcEnable | control);
  mmio_.write(kFbcRenderState, kFbcNuke);
  (void)mmio_.read(kFbcRenderState);
  compressing_ = true;
  compression_ = compression;
  compressedAt_ = base::MonotonicClock::now();
  if (!std::exchange(announcedCompression_, true)) {
    base::logInfo("The panel's plane is compressed: %u:1 at worst, into %u KiB of stolen memory "
                  "at %u KiB.",
                  layout.limit, layout.bytes >> 10, compression.base >> 10);
  }
}

// ilk_fbc_deactivate.
void Engine::deactivate() {
  if (!std::exchange(compressing_, false)) {
    return;
  }
  mmio_.write(kFbcDirtyControl, 0);
  mmio_.modify(kFbcControl, kFbcEnable, 0);
  stoppedFrame_ = mmio_.read(kFrameCount);
}

base::Async<bool> Engine::settle() {
  auto frame = std::exchange(stoppedFrame_, std::nullopt);
  if (frame && (mmio_.read(kFrameCount) == *frame)) {
    co_await waitVblank(100ms);
  }
  co_return true;
}

// __intel_fbc_disable's wa_18038517565: the compressor's clock gated again.
void Engine::disable() {
  if (std::exchange(compressionSetUp_, false)) {
    mmio_.modify(kPipeClockGating2, kFbcGatingDisable, 0);
  }
}

// With interrupts, looked for once at the start and again at each flip done or vblank, the
// vblank's unmasked only while a flip waits. The timer wakes a wait at its limit, and one that
// finds the flip landed only then, with no interrupt since it began, turns interrupts off for
// flips.
base::Async<bool> Engine::landed(uint32_t address, std::chrono::milliseconds limit) {
  auto shown = co_await awaitLive(kPlaneSurfaceLive, address, limit);
  auto after = std::exchange(compressAfter_, std::nullopt);
  if (shown && after && (after->first == address) && !compressionFailed_) {
    compress(after->second);
  }
  co_return shown;
}

base::Async<bool> Engine::cursorLanded(uint32_t address, std::chrono::milliseconds limit) {
  co_return co_await awaitLive(kCursorSurfaceLive, address, limit);
}

base::Async<bool> Engine::awaitLive(uint32_t live, uint32_t address,
                                    std::chrono::milliseconds limit) {
  if (!interrupting_) {
    co_return co_await poll(live, kSurfaceMask, address, limit, 1ms);
  }
  auto deadline = base::MonotonicClock::now() + limit;
  if (!waiting_++) {
    raised_ = 0;
    unmask(kPipeVblank, true);
  }
  flipTimer_.setAfter(limit);
  flipTimerArmed_.notify();
  auto interrupts = pipeInterrupts_;
  auto shown = false;
  auto late = false;
  for (;;) {
    shown = (mmio_.read(live) & kSurfaceMask) == address;
    late = base::MonotonicClock::now() >= deadline;
    if (shown || late) {
      break;
    }
    co_await pipeRaised_;
  }
  auto raised = raised_;
  if (!--waiting_) {
    unmask(kPipeVblank, false);
    (void)flipTimer_.cancel();
  }

  auto plane = live == kPlaneSurfaceLive;
  if (shown && late && (pipeInterrupts_ == interrupts)) {
    base::logError("The panel's %s landed with no interrupt from the pipe; polling for flips from "
                   "now on.",
                   plane ? "flip" : "cursor");
    interrupting_ = false;
  } else if (plane && shown && (pipeInterrupts_ != interrupts) && !(raised & kPipePlaneFlipDone) &&
             !std::exchange(loggedVblankOnly_, true)) {
    base::logInfo("A flip of the panel landed with a vblank but no flip done interrupt.");
  }
  co_return shown;
}

void Engine::takeInterrupts() {
  if (interrupting_) {
    return;
  }
  // gen11_display_irq_reset: the master off, then every block firmware may have left enabled
  // masked, disabled and cleared, as xe's probe on the XPS 13 does. The other pipes' wells are
  // off.
  mmio_.write(kDisplayInterruptControl, 0);
  mmio_.write(kPsrInterruptMask, ~0u);
  mmio_.write(kPsrInterruptIdentity, ~0u);
  if (pipePowered_) {
    resetPipeInterrupts();
  }
  for (auto block : kOtherInterruptBlocks) {
    mmio_.write(block + 4, ~0u);
    (void)mmio_.read(block + 4);
    mmio_.write(block + 0xc, 0);
    for (unsigned clear = 0; clear < 2; ++clear) {
      mmio_.write(block + 8, ~0u);
      (void)mmio_.read(block + 8);
    }
  }

  flipTimer_ = base::Timer::create();
  executor_.spawn(watchFlips());
  interrupting_ = true;
  if (pipePowered_) {
    enablePipeInterrupts();
  }
  base::logInfo("The panel's flips land by interrupt.");
}

// gen8_irq_power_well_post_enable for pipe A, and gen11_de_irq_postinstall's master on: flip done,
// vblank and underrun enabled, as xe enables them on the XPS 13, and flip done and underrun
// unmasked, with the vblank too while a flip waits.
void Engine::enablePipeInterrupts() {
  for (unsigned clear = 0; clear < 2; ++clear) {
    mmio_.write(kPipeInterruptIdentity, ~0u);
    (void)mmio_.read(kPipeInterruptIdentity);
  }
  unmasked_ = kPipePlaneFlipDone | kPipeUnderrun | (waiting_ ? kPipeVblank : 0);
  mmio_.write(kPipeInterruptEnable, kPipeVblank | kPipePlaneFlipDone | kPipeUnderrun);
  mmio_.write(kPipeInterruptMask, ~unmasked_);
  (void)mmio_.read(kPipeInterruptMask);
  mmio_.write(kDisplayInterruptControl, kDisplayInterruptEnable);
}

// gen8_irq_power_well_pre_disable for pipe A: masked, disabled and cleared before its well goes
// off.
void Engine::resetPipeInterrupts() {
  mmio_.write(kPipeInterruptMask, ~0u);
  (void)mmio_.read(kPipeInterruptMask);
  mmio_.write(kPipeInterruptEnable, 0);
  for (unsigned clear = 0; clear < 2; ++clear) {
    mmio_.write(kPipeInterruptIdentity, ~0u);
    (void)mmio_.read(kPipeInterruptIdentity);
  }
  unmasked_ = 0;
}

void Engine::unmask(uint32_t bits, bool unmasked) {
  auto wanted = unmasked ? (unmasked_ | bits) : (unmasked_ & ~bits);
  if (!pipePowered_ || (wanted == unmasked_)) {
    return;
  }
  unmasked_ = wanted;
  mmio_.write(kPipeInterruptMask, ~unmasked_);
}

// gen11_display_irq_handler for pipe A: the master off while the pipe's identity is read and
// cleared, then on again.
void Engine::interrupt() {
  auto control = mmio_.read(kDisplayInterruptControl);
  mmio_.write(kDisplayInterruptControl, 0);
  uint32_t raised = 0;
  if ((control & kDisplayPipeA) && pipePowered_) {
    raised = mmio_.read(kPipeInterruptIdentity);
    if (raised) {
      mmio_.write(kPipeInterruptIdentity, raised);
    }
  }
  mmio_.write(kDisplayInterruptControl, kDisplayInterruptEnable);
  if (!raised) {
    return;
  }

  ++pipeInterrupts_;
  raised_ |= raised;
  if (raised & kPipeUnderrun) {
    // As Linux reports an underrun: once, until the pipe is lit again. Compression goes off and,
    // as intel_fbc_underrun_work_fn leaves it, stays off; the next flip or darkening undoes its
    // setup, a frame on.
    unmask(kPipeUnderrun, false);
    auto compressed = compressionSetUp_ && !compressionFailed_;
    if (compressed) {
      compressionFailed_ = true;
      compressAfter_.reset();
      deactivate();
    }
    base::logError("Pipe A underran: its plane's buffer emptied while it scanned out %08x. Not "
                   "reported again until it is next lit.%s",
                   mmio_.read(kPlaneSurfaceLive) & kSurfaceMask,
                   compressed ? " Frame buffer compression is off until the driver restarts." : "");
  }
  if (raised & (kPipeVblank | kPipePlaneFlipDone)) {
    pipeRaised_.notify();
  }
}

base::Task Engine::watchFlips() {
  for (;;) {
    auto status = co_await base::Awaitable(executor_, flipTimer_.handle());
    if (status != SystemCallError::kSuccess) {
      base::logError("The panel's flip timer failed with %ld.", static_cast<long>(status));
      co_return;
    }
    // Signaled until armed again, which a wait does before it can need the timer.
    pipeRaised_.notify();
    co_await flipTimerArmed_;
  }
}

void Engine::setDuty(uint32_t duty) { mmio_.write(kPwmDuty, duty); }

// intel_vrr's fastset between fixed and variable refresh: the timing generator's maximum, the
// watermarks and package C latency that go with it, and pushes from the next frame.
void Engine::setVariable(const Plan &plan, bool variable) {
  if (!plan.variable || (variable == variable_)) {
    return;
  }
  variable_ = variable;
  const auto &refresh = variable ? *plan.variable : plan.fixed;
  const auto &marks = variable ? plan.variableMarks : plan.marks;
  mmio_.write(kVrrVmin, refresh.vmin);
  mmio_.write(kVrrVmax, refresh.vmax);
  mmio_.write(kVrrFlipline, refresh.flipline);
  mmio_.write(kPackageCLatency, marks.packageC);
  mmio_.write(kPush, kPushEnable | kPushPsr | (variable ? kPushSend : 0));
}

void Engine::setColor(color::PipeColor color, bool lit) {
  if (color == color_) {
    return;
  }
  color_ = std::move(color);
  if (!color_.converts()) {
    base::logDebug("The pipe converts nothing of what it shows.");
  } else {
    const auto &c = color_.coefficients;
    base::logDebug("The pipe converts what it shows: degamma %s, CSC %s %04x %04x %04x / %04x %04x "
                   "%04x / %04x %04x %04x, gamma %s.",
                   color_.degamma.empty() ? "off" : "on", color_.csc ? "on" : "off", c[0], c[1],
                   c[2], c[3], c[4], c[5], c[6], c[7], c[8], color_.gamma.empty() ? "off" : "on");
  }
  if (lit) {
    programColor();
    if (variable_) {
      mmio_.write(kPush, kPushEnable | kPushPsr | kPushSend);
    }
  }
}

// intel_color_load_luts, then intel_color_commit_noarm's CSC and commit_arm's modes, as xe wrote
// them for Hyprland's matrix on the XPS 13. From display 30 the LUTs are double-buffered as the
// CSC is (HAS_DOUBLE_BUFFERED_LUT), so all of it may be written while the pipe scans out and
// changes together at the frame after the modes are written. A LUT bypassed is not written.
void Engine::programColor() {
  constexpr uint32_t kRegister = 4;
  if (!color_.degamma.empty()) {
    // The index is written alone first: with auto-increment set, the hardware seems to ignore it.
    mmio_.write(kDegammaIndex, 0);
    mmio_.write(kDegammaIndex, kDegammaAutoIncrement);
    for (auto word : color_.degamma) {
      mmio_.write(kDegammaData, word);
    }
    mmio_.write(kDegammaIndex, 0);
  }
  if (color_.csc) {
    // Each row's first two coefficients share a register, the third has the next to itself.
    const auto &c = color_.coefficients;
    for (uint32_t row = 0; row < 3; ++row) {
      mmio_.write(kCscPreOffset + row * kRegister, 0);
    }
    for (uint32_t row = 0; row < 3; ++row) {
      mmio_.write(kCscCoefficients + 2 * row * kRegister,
                  (uint32_t{c[row * 3]} << 16) | c[row * 3 + 1]);
      mmio_.write(kCscCoefficients + (2 * row + 1) * kRegister, uint32_t{c[row * 3 + 2]} << 16);
    }
    for (uint32_t row = 0; row < 3; ++row) {
      mmio_.write(kCscPostOffset + row * kRegister, color_.offsets[row]);
    }
  }
  if (!color_.gamma.empty()) {
    mmio_.write(kPaletteIndex, 0);
    mmio_.write(kPaletteIndex, kPaletteAutoIncrement);
    for (auto word : color_.gamma) {
      mmio_.write(kPaletteData, word);
    }
    // Reset, as Linux leaves it, so the index does not run on into a later write.
    mmio_.write(kPaletteIndex, 0);
    for (uint32_t channel = 0; channel < 3; ++channel) {
      mmio_.write(kPaletteExtendedMaximum + channel * kRegister, color::kGammaMaximum);
      mmio_.write(kPaletteExtended2Maximum + channel * kRegister, color::kGammaMaximum);
    }
  }
  mmio_.write(kGammaMode, color_.gammaMode());
  mmio_.write(kCscMode, color_.cscMode());
}
} // namespace desktop::intel_gpu
