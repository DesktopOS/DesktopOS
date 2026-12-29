/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel Xe3 display engine
 *   Desktop Drivers
 **********************************************************/
#include "engine.h"

#include "wait.h"

#include <algorithm>
#include <base/log.h>
#include <bit>
#include <utility>

// The order of the panel's sequences here is xe's on the XPS 13, as the trace of its probe recorded
// it, and a monitor's is that of the same code, i915's and xe's display code (MIT), whose headers
// give the register fields: intel_display_power_well.c for the power wells, intel_dmc.c for the
// DMC, intel_cdclk.c for the core clock, intel_pmdemand.c for the power controller, skl_watermark.c
// for the display buffer and the MBUS, and intel_hotplug_irq.c for hot plug.
namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;
using namespace reg;

// Power wells: their request and state bits in HSW_PWR_WELL_CTL2, and their fuses in
// SKL_FUSE_STATUS. Each pipe has one; the first, which the DMC keeps, is under them all, and the
// second under pipe C's and the Type-C ports' lanes.
constexpr uint32_t wellRequest(unsigned index) { return 2u << (2 * index); }
constexpr uint32_t wellState(unsigned index) { return 1u << (2 * index); }
constexpr unsigned kWell1 = 0;
constexpr unsigned kWell2 = 1;
constexpr unsigned kWellA = 5;
constexpr unsigned kFuse1 = 26;
constexpr unsigned kFuse2 = 25;
constexpr unsigned kFuseA = 21;
constexpr const char *kPipeNames[] = {"pipe A", "pipe B", "pipe C"};
// CLKGATE_DIS_DSSDSC's DSS_PIPE_x_GATING_DISABLED, which Wa_22021048059 sets while a pipe's well
// is off and clears once it is on.
constexpr uint32_t kDssGating = 0x46548;
constexpr uint32_t dssGating(unsigned pipe) { return 1u << (25 + 2 * pipe); }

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
// A pipe's DMC: its flip queue's registers, which intel_flipq_reset clears, and its interrupts;
// pipe A's.
constexpr uint32_t kFlipQueueRegisters[] = {0x5f078, 0x5f120, 0x5f124, 0x5f128, 0x5f138,
                                            0x5f168, 0x5f174, 0x5f180, 0x5f130, 0x5f140,
                                            0x5f170, 0x5f17c, 0x5f188, 0x5f0a0};
constexpr uint32_t kPipeDmcInterrupt = 0x5f190;
constexpr uint32_t kPipeDmcInterruptMask = 0x5f194;

// DBUF and arbitration: DBUF_CTL's power request and state, and DISP_ARB_CTL2's IPC.
constexpr uint32_t kDispArbitration2 = 0x45004;
constexpr uint32_t kIpcEnable = 1u << 3;

// BXT_DE_PLL_ENABLE and CDCLK_SQUASH_CTL: the core clock's PLL, its ratio and changing it while it
// runs, and the waveform that squashes it.
constexpr uint32_t kPllEnable = 1u << 31;
constexpr uint32_t kPllLock = 1u << 30;
constexpr uint32_t kPllChange = 1u << 23;
constexpr uint32_t kPllChanged = 1u << 22;
constexpr uint32_t kPllRatioMask = 0xff;
constexpr uint32_t kSquashEnable = 1u << 31;
constexpr uint32_t kSquashWindow = 0xfu << 24;
constexpr uint32_t kDividerMask = 0x3u << 22; // CDCLK_CTL's, zero for one

// DBUF_CTL's trackers and MBUS_CTL's throttle, which follow the memory clock's ratio to the core
// clock.
constexpr uint32_t kDbufTrackerMask = 0x7u << 16;
constexpr uint32_t kMbusThrottleMask = 0x7u << 13;

// XELPDP_INITIATE_PMDEMAND_REQUEST's fields: in the first, the memory bandwidth asked for, all of
// it where Linux has no point to name, and how many pipes and PHYs besides Type-C's are on; in the
// second, the core clock and the fastest link's in MHz, and how many PLLs are on.
struct DemandField {
  unsigned word;
  uint32_t mask;
};
constexpr DemandField kDemandFields[] = {{0, 0xffffu << 16}, {0, 0x7u << 12}, {0, 0xfu << 8},
                                         {0, 0xfu << 4},     {0, 0x7u},       {1, 0x7ffu << 20},
                                         {1, 0x7ffu << 8},   {1, 0x7u}};
constexpr uint32_t fieldOf(uint32_t mask, uint32_t value) {
  return (value << std::countr_zero(mask)) & mask;
}
constexpr uint32_t kDemandReservedMask1 = ~((0x7ffu << 20) | (0x7ffu << 8) | 0x7u | kDemandRequest);
constexpr uint32_t kDemandReservedMask0 = ~((0xffffu << 16) | (0x7u << 12) | (0xfu << 8) | 0xf7u);
} // namespace

Engine::Engine(base::Executor &executor, const Mmio &mmio)
    : executor_(executor), mmio_(mmio), lock_(executor),
      pipes_{{{executor, mmio, 0, "The panel"},
              {executor, mmio, pipeOf(0), "DP-1"},
              {executor, mmio, pipeOf(1), "DP-2"}}},
      aux_(mmio, kPortA), phy_(mmio, kPortA),
      ddi_(executor, mmio, kPortA, 0, aux_, phy_, "The panel"), panelPower_(executor, mmio),
      monitors_{{{executor, mmio, 0, pipeOf(0), "DP-1"}, {executor, mmio, 1, pipeOf(1), "DP-2"}}},
      audio_(executor, mmio), pulsed_(executor) {}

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
  if (!dmcLoaded_ || litPipes() || audioPowered_) {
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
    if ((identifier != dmc::kMain) && (identifier <= pipeDmcs_.size())) {
      pipeDmcs_[identifier - 1] = image.registers;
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

// intel_dmc_enable_pipe and _disable_pipe: the pipe's flip queue reset, its interrupts cleared and
// masked, and its DMC let run or stopped. Pipe C's DMC's registers went with its power, so they are
// written again first (need_pipedmc_load_mmio).
void Engine::enablePipeDmc(unsigned pipe, bool enable) {
  if (!dmcLoaded_) {
    return;
  }
  auto running = 1u << (4 * pipe);
  auto write = [this, pipe](uint32_t offset, uint32_t value) {
    mmio_.write(onPipe(offset, pipe), value);
  };
  if (!enable) {
    mmio_.modify(kPipeDmcControl, running, 0);
    write(kPipeDmcInterruptMask, ~0u);
    write(kPipeDmcInterrupt, 0xf);
  } else if (pipe == 2) {
    for (const auto &[address, value] : pipeDmcs_[pipe]) {
      mmio_.write(address, value);
    }
  }
  for (auto address : kFlipQueueRegisters) {
    write(address, 0);
  }
  if (enable) {
    write(kPipeDmcInterrupt, 0xf);
    write(kPipeDmcInterruptMask, ~0xfu);
    mmio_.modify(kPipeDmcControl, 0, running);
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
  if (index >= kWellA) {
    mmio_.modify(kDssGating, dssGating(index - kWellA), 0);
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

bool Engine::powerPipe(unsigned pipe) {
  if (!enableWell(kWellA + pipe, kFuseA - pipe, kPipeNames[pipe])) {
    return false;
  }
  pipes_[pipe].powered(true);
  if (interrupting_) {
    mmio_.write(kDisplayInterruptControl, kDisplayInterruptEnable);
  }
  return true;
}

void Engine::unpowerPipe(unsigned pipe) {
  pipes_[pipe].powered(false);
  disableWell(kWellA + pipe, kPipeNames[pipe]);
}

uint32_t Engine::vcoKhz() const {
  auto pll = mmio_.read(kCdclkPllEnable);
  return (pll & kPllLock) ? cdclk::kReferenceKhz * (pll & kPllRatioMask) : 0;
}

// The core clock: the PLL's VCO, halved, through the squash waveform's share of sixteen and the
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
  unsigned steps = 16;
  if (squash & kSquashEnable) {
    steps = static_cast<unsigned>(__builtin_popcount(squash & 0xffff));
  }
  return static_cast<uint32_t>(uint64_t{vco} * steps / 16 / 2 / divider);
}

uint32_t Engine::fastestPixelClockKhz() const {
  return clock() ? cdclk::kFastestPixelClockKhz : 2 * cdclkKhz();
}

std::optional<cdclk::Setting> Engine::clock() const {
  auto pll = mmio_.read(kCdclkPllEnable);
  auto squash = mmio_.read(kCdclkSquash);
  if (!(pll & kPllLock) || (mmio_.read(kCdclkControl) & kDividerMask)) {
    return std::nullopt;
  }
  return cdclk::Setting{static_cast<uint8_t>(pll & kPllRatioMask),
                        (squash & kSquashEnable) ? static_cast<uint16_t>(squash) : cdclk::kWhole};
}

// bxt_set_cdclk on display 30: the ratio the trackers count follows a slower clock before it and a
// faster one after it (xe2lpd_mdclk_cdclk_ratio_program); the PLL crawls to its new ratio without
// stopping (adlp_cdclk_pll_crawl), and the waveform is written (dg2_cdclk_squash_program).
base::Async<bool> Engine::setClock(const cdclk::Setting &to) {
  auto from = clock();
  if (!from || (*from == to)) {
    co_return from.has_value();
  }
  auto slower = to.khz() < from->khz();
  if (slower) {
    programTrackers(watermarks::bus(to.khz(), to.vcoKhz(), joined_));
  }
  audio_.clockChanging();
  auto ratio = from->ratio;
  for (const auto &step : cdclk::steps(*from, to)) {
    if (std::exchange(ratio, step.ratio) != step.ratio) {
      mmio_.write(kCdclkPllEnable, kPllEnable | step.ratio);
      mmio_.write(kCdclkPllEnable, kPllEnable | kPllChange | step.ratio);
      if (!mmio_.spin(kCdclkPllEnable, kPllLock | kPllChanged, kPllLock | kPllChanged, 1ms)) {
        base::logError("The core clock's PLL did not take its new ratio (%08x).",
                       mmio_.read(kCdclkPllEnable));
      }
      mmio_.write(kCdclkPllEnable, kPllEnable | step.ratio);
    }
    mmio_.write(kCdclkSquash, kSquashEnable | kSquashWindow | step.waveform);
  }
  if (!slower) {
    programTrackers(watermarks::bus(to.khz(), to.vcoKhz(), joined_));
  }
  audio_.clockChanged(to.khz());
  base::logInfo("The display's core clock is %u kHz, from %u.", cdclkKhz(), from->khz());
  co_return true;
}

// Firmware's, or the slowest that is enough for every lit pipe where firmware's is not.
std::optional<cdclk::Setting> Engine::neededClock() const {
  uint32_t needed = 0;
  for (const auto &lit : shown_) {
    needed = std::max(needed, lit ? cdclk::forPixelClock(lit->picture.pixelClockKhz) : 0);
    needed = std::max(needed, (lit && lit->sound) ? Audio::kSlowestClockKhz : 0);
  }
  return (firmwareClock_ && (needed <= firmwareClock_->khz())) ? firmwareClock_
                                                               : cdclk::atLeast(needed);
}

// intel_pmdemand_program_params.
base::Async<bool> Engine::demand(bool least) {
  if (!monitorLit() && !demanded_) {
    co_return true;
  }
  auto idle = [this] {
    return pollFor(executor_, mmio_, kDemand1, kDemandRequest, 0, 10ms, 100us);
  };
  if (!co_await idle() ||
      !co_await pollFor(executor_, mmio_, kDemandStatus, kDemandInFlight, 0, 10ms, 100us)) {
    base::logError("The power controller did not finish the display's last request.");
    co_return false;
  }

  std::array<uint32_t, 2> wanted = firmwareDemand_;
  if (monitorLit()) {
    uint32_t link = 0;
    for (const auto &lit : shown_) {
      link = std::max(link, lit ? lit->linkKhz : 0);
    }
    auto pipes = static_cast<uint32_t>(std::popcount(litPipes()));
    uint32_t phys = shown_[0] ? 1 : 0;
    auto needed = neededClock();
    auto clockKhz = needed ? needed->khz() : cdclkKhz();
    const uint32_t values[] = {
        0xffff, 0, 0, pipes, phys, (clockKhz + 999) / 1000, (link + 999) / 1000, phys + 1};
    wanted = {firmwareDemand_[0] & kDemandReservedMask0, firmwareDemand_[1] & kDemandReservedMask1};
    for (size_t field = 0; field < std::size(values); ++field) {
      wanted[kDemandFields[field].word] |= fieldOf(kDemandFields[field].mask, values[field]);
    }
  }
  const std::array<uint32_t, 2> current = {mmio_.read(kDemand0), mmio_.read(kDemand1)};
  if (least) {
    for (const auto &field : kDemandFields) {
      auto &word = wanted[field.word];
      word = (word & ~field.mask) | std::max(word & field.mask, current[field.word] & field.mask);
    }
  }
  demanded_ = monitorLit();
  if (wanted == current) {
    co_return true;
  }
  mmio_.write(kDemand0, wanted[0]);
  mmio_.write(kDemand1, wanted[1]);
  mmio_.modify(kDemand1, 0, kDemandRequest);
  if (!co_await idle()) {
    base::logError("The power controller did not answer the display's request (%08x, %08x).",
                   mmio_.read(kDemand0), mmio_.read(kDemand1));
    co_return false;
  }
  co_return true;
}

unsigned Engine::litPipes() const {
  unsigned lit = 0;
  for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
    lit |= shown_[pipe] ? (1u << pipe) : 0;
  }
  return lit;
}

bool Engine::monitorLit() const { return litPipes() & ~1u; }

watermarks::Bus Engine::bus() const { return watermarks::bus(cdclkKhz(), vcoKhz(), joined_); }

// intel_dbuf_mdclk_cdclk_ratio_update.
void Engine::programTrackers(const watermarks::Bus &bus) {
  mmio_.modify(kMbusControl, kMbusThrottleMask, bus.mbus & kMbusThrottleMask);
  for (auto slice : kDbufControl) {
    mmio_.modify(slice, kDbufTrackerMask, bus.dbuf & kDbufTrackerMask);
  }
}

void Engine::programCredits(const watermarks::Bus &bus) {
  for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
    if (shown_[pipe]) {
      mmio_.write(onPipe(kMbusDboxControl, pipe), bus.dbox);
    }
  }
}

// The slices on, with the trackers the lit pipes need, then the MBUS and their credits, which xe
// writes again each time it lights the pipe.
bool Engine::enableBuffer() {
  auto bus = this->bus();
  for (auto slice : kDbufControl) {
    mmio_.write(slice, bus.dbuf & ~kDbufPowerState);
  }
  for (auto slice : kDbufControl) {
    if (!mmio_.spin(slice, kDbufPowerState, kDbufPowerState, 1ms)) {
      base::logError("A display buffer slice did not power up (%08x).", mmio_.read(slice));
      return false;
    }
  }
  mmio_.modify(kMbusControl, bus.mbusMask, bus.mbus);
  programCredits(bus);
  return true;
}

// In xe's order: no pipe selected while the MBUS is still joined, the trackers for an unjoined one,
// the MBUS unjoined, the latency, and every slice but the first off.
void Engine::shrinkBuffer() {
  auto lit = bus();
  joined_.reset();
  auto dark = bus();
  mmio_.modify(kMbusControl, dark.mbusMask, lit.mbus | watermarks::kPipeSelectMask);
  for (auto slice : kDbufControl) {
    mmio_.write(slice, dark.dbuf);
  }
  mmio_.modify(kMbusControl, dark.mbusMask, dark.mbus);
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

base::Async<bool> Engine::shareBuffer() {
  std::array<uint32_t, kPipes> widths{};
  for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
    widths[pipe] = shown_[pipe] ? shown_[pipe]->picture.width : 0;
  }
  auto shares = watermarks::shares(widths);
  for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
    if (!shown_[pipe]) {
      continue;
    }
    auto picture = shown_[pipe]->picture;
    Pipe::Marks marks;
    marks.linear = watermarks::compute(memory_, picture, shares[pipe]);
    picture.tiled = true;
    marks.tiled = watermarks::compute(memory_, picture, shares[pipe]);
    if (pipes_[pipe].setMarks(marks)) {
      co_await pipes_[pipe].waitFrame();
    }
  }
  co_return true;
}

// intel_program_dpkgc_latency over the lit pipes: the longest line time, or none where a pipe's
// refresh varies.
void Engine::programPackageLatency() {
  uint32_t linetime = 0;
  auto varies = false;
  for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
    if (shown_[pipe]) {
      varies = varies || pipes_[pipe].variable();
      linetime = std::max(linetime, watermarks::compute(memory_, shown_[pipe]->picture).linetime);
    }
  }
  mmio_.write(kPackageCLatency, watermarks::packageLatency(memory_, varies ? 0 : linetime));
}

// intel_atomic_commit_tail's order around a pipe that lights: the power controller and the core
// clock for what will be on, the lit pipes' shares shrunk, a frame waited for each, and the MBUS
// no longer joined where it was for one of them (intel_dbuf_mbus_post_ddb_update).
base::Async<bool> Engine::makeRoom(unsigned pipe, const Plan &plan) {
  auto alone = !(litPipes() & ~(1u << pipe));
  shown_[pipe] = Lit{.picture = {.pixelClockKhz = plan.timing.pixelClockKhz,
                                 .horizontalTotal = plan.timing.horizontalTotal,
                                 .width = plan.timing.width},
                     .linkKhz = plan.link.rateKhz,
                     .sound = plan.sound};
  auto needed = neededClock();
  auto now = clock();
  if (cdclk::forPixelClock(plan.timing.pixelClockKhz) > cdclkKhz() && (!now || !needed)) {
    base::logError("The display's core clock, %u kHz, is too slow for %u kHz of pixels.",
                   cdclkKhz(), plan.timing.pixelClockKhz);
    co_return false;
  }
  co_await demand(true);
  if (now && needed && (needed->khz() > now->khz())) {
    co_await setClock(*needed);
  }
  co_await shareBuffer();

  auto joined = watermarks::joinedPipe(litPipes());
  if (alone) {
    joined_ = joined;
    co_return enableBuffer();
  }
  auto was = std::exchange(joined_, joined);
  auto bus = this->bus();
  programTrackers(bus);
  programCredits(bus);
  if (was) {
    mmio_.modify(kMbusControl, bus.mbusMask,
                 (bus.mbus & ~watermarks::kPipeSelectMask) | watermarks::pipeSelect(*was));
    co_await pipes_[*was].waitFrame();
  }
  co_return true;
}

// And around one that went dark: the MBUS joined where a lit pipe is left alone that it joins for
// (intel_dbuf_mbus_pre_ddb_update), the shares grown, and the clock and demand down to what is
// left.
base::Async<bool> Engine::giveBack(unsigned pipe) {
  if (!shown_[pipe]) {
    co_return true;
  }
  shown_[pipe].reset();
  if (!litPipes()) {
    shrinkBuffer();
  } else {
    auto joined = watermarks::joinedPipe(litPipes());
    if (joined && !joined_) {
      joined_ = joined;
      auto bus = this->bus();
      mmio_.modify(kMbusControl, bus.mbusMask, bus.mbus);
      programCredits(bus);
      programTrackers(bus);
    }
    co_await shareBuffer();
    programPackageLatency();
  }
  auto needed = neededClock();
  auto now = clock();
  if (now && needed && (needed->khz() < now->khz())) {
    co_await setClock(*needed);
  }
  co_await demand(false);
  co_return true;
}

uint32_t Engine::dc5Entries() const { return mmio_.read(kDmcDc5Count) - dc5Before_; }

bool Engine::lit() const { return pipes_[0].running() && panelPower_.on(); }

// Firmware lights a monitor that was plugged in as the machine started, beside the panel or, with
// the lid closed, instead of it: whichever pipe feeds another port than the panel's is stopped, and
// the Type-C ports with their PHYs.
base::Async<bool> Engine::takeOver() {
  disableDcStates();
  constexpr uint32_t kFunctionPortMask = 0xfu << 27;
  auto wells = mmio_.read(kPowerWellControl2);
  const Plan nothing;
  for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
    if (!(wells & wellState(kWellA + pipe)) || !pipes_[pipe].running()) {
      continue;
    }
    auto function = mmio_.read(onPipe(kDdiFunction, pipe));
    if (!pipe && ((function & kFunctionPortMask) == kPortA.function)) {
      continue;
    }
    base::logInfo("Firmware lit a monitor on pipe %c (%08x); putting it out.",
                  pipes_[pipe].letter(), function);
    co_await pipes_[pipe].hide(nothing);
    co_await pipes_[pipe].stop(nothing);
    mmio_.write(onPipe(kTrainingControl, pipe), 0);
    mmio_.write(onPipe(kTranscoderClock, pipe), 0);
  }
  if ((wells & wellState(kWell2)) && (mmio_.read(kPicaPowerControl) & kPicaPowerStatus)) {
    for (auto &monitor : monitors_) {
      if (monitor.port().owned()) {
        monitor.abandonLink();
        co_await monitor.port().disconnect();
      }
    }
  }
  co_return true;
}

bool Engine::initialize(const dmc::Firmware *firmware) {
  disableDcStates();
  if (!(mmio_.read(kResetWarning) & kResetHandshake)) {
    mmio_.modify(kResetWarning, 0, kResetHandshake);
  }
  if (!enableWell(kWell1, kFuse1, "first") || !powerPipe(0)) {
    return false;
  }
  if (!vcoKhz()) {
    base::logError("The display's core clock PLL is off; this driver does not start it.");
    return false;
  }
  firmwareClock_ = clock();
  audio_.clockChanged(cdclkKhz());
  firmwareDemand_ = {mmio_.read(kDemand0), mmio_.read(kDemand1) & ~kDemandRequest};
  memory_ = {.latency01 = mmio_.read(kLatencyLp01),
             .latency23 = mmio_.read(kLatencyLp23),
             .latency45 = mmio_.read(kLatencyLp45),
             .sagv = mmio_.read(kLatencySagv),
             .info = mmio_.read(kMemoryInfo)};

  // The VGA plane off while its well is on, then what the panel does not need off, as Linux
  // leaves it: the second, pipe B and C wells and the Type-C PHYs' PICA well.
  mmio_.modify(kVgaControl, 0, kVgaDisable);
  disableWell(kWellA + 2, kPipeNames[2]);
  disableWell(kWellA + 1, kPipeNames[1]);
  disableWell(kWell2, "second");
  if (mmio_.read(kPicaPowerControl) & kPicaPowerRequest) {
    unpowerPorts();
  }

  // The DBUF's slices and the MBUS for pipe A, and IPC.
  joined_ = 0;
  if (!enableBuffer()) {
    return false;
  }
  mmio_.modify(kDispArbitration2, 0, kIpcEnable);

  if (firmware) {
    dmcLoaded_ = loadDmc(*firmware);
  }
  return true;
}

base::Async<bool> Engine::powerAux() {
  if (!aux_.powered()) {
    aux_.setPower(true);
    co_await sleepFor(executor_, AuxChannel::kPowerUp);
  }
  co_return true;
}

base::Async<bool> Engine::light(const PanelPlan &plan, const Surface &surface, uint32_t duty,
                                bool variable) {
  auto held = co_await lock_.lock();
  auto lit = co_await lightNow(plan, surface, duty, variable);
  if (!lit) {
    co_await darkenNow(plan);
  }
  co_return lit;
}

base::Async<bool> Engine::lightNow(const PanelPlan &plan, const Surface &surface, uint32_t duty,
                                   bool variable) {
  disableDcStates();
  if (!powerPipe(0) || !co_await makeRoom(0, plan)) {
    co_return false;
  }
  co_await powerAux();
  enablePipeDmc(0, true);
  if (!co_await panelPower_.turnOn(plan.delays)) {
    co_return false;
  }
  std::string failure;
  if (!phy_.enablePll(plan.pll, plan.link.lanes, failure)) {
    base::logError("The panel's PHY did not start: %s (%u message bus failures).", failure.c_str(),
                   phy_.failures());
    co_return false;
  }
  ddi_.select(plan);

  // The sink: Intel's OUI as the source's, which some panels take as a cue, and awake.
  const uint8_t oui[3] = {0x00, 0xaa, 0x01};
  (void)aux_.write(dp::dpcd::kSourceOui, oui);
  co_await ddi_.wakeSink();
  if (co_await ddi_.start(plan) != dp::Training::kSuccess) {
    co_return false;
  }

  auto &pipe = panel();
  pipe.configure(plan, ddi_.function(plan), variable);
  programPackageLatency();
  if (!co_await pipe.start(plan, surface)) {
    co_return false;
  }
  co_await demand(false);
  // The backlight once a frame has shown the picture.
  co_await panelPower_.lightBacklight(plan, duty);

  // AUX is used again only at the next lighting; its power goes until then, as Linux's does.
  aux_.setPower(false);
  co_return true;
}

base::Async<bool> Engine::darken(const PanelPlan &plan) {
  auto held = co_await lock_.lock();
  co_return co_await darkenNow(plan);
}

base::Async<bool> Engine::darkenNow(const PanelPlan &plan) {
  disableDcStates();

  // The plane and cursor off, the backlight, the transcoder, then the sink asleep and the link off.
  auto &pipe = panel();
  co_await pipe.hide(plan);
  co_await panelPower_.darkenBacklight(plan.delays);
  co_await pipe.stop(plan);
  co_await powerAux();
  (void)aux_.write(dp::dpcd::kSetPower, dp::dpcd::kPowerD3);
  ddi_.stop();
  co_await panelPower_.turnOff(plan.delays);

  // The PHY's PLL, the pipe's DMC, its room, AUX and the pipe's well off, and DC6 allowed.
  phy_.disablePll();
  enablePipeDmc(0, false);
  co_await giveBack(0);
  aux_.setPower(false);
  unpowerPipe(0);
  allowDc6();
  co_return true;
}

void Engine::setVariable(Pipe &pipe, const Plan &plan, bool variable) {
  if (!plan.variable || (pipe.variable() == variable)) {
    return;
  }
  // No latency to keep to for as long as the refresh may vary.
  if (variable) {
    mmio_.write(kPackageCLatency, kNoPackageCLatency);
  }
  pipe.setVariable(plan, variable);
  if (!variable) {
    programPackageLatency();
  }
}

bool Engine::powerPorts() {
  if (mmio_.read(kPicaPowerControl) & kPicaPowerStatus) {
    return true;
  }
  mmio_.write(kPicaPowerControl, kPicaPowerRequest);
  if (!mmio_.spin(kPicaPowerControl, kPicaPowerStatus, kPicaPowerStatus, 1ms)) {
    base::logError("The Type-C ports' power well did not come on (%08x).",
                   mmio_.read(kPicaPowerControl));
    return false;
  }
  return true;
}

void Engine::unpowerPorts() {
  auto used = std::any_of(monitors_.begin(), monitors_.end(),
                          [](Monitor &other) { return other.port().connected(); });
  if (!used) {
    mmio_.write(kPicaPowerControl, 0);
    (void)mmio_.spin(kPicaPowerControl, kPicaPowerStatus, 0, 1ms);
  }
}

// The PICA's power, the port's PHY from the Type-C subsystem, and its AUX channel's power, which
// the link on a Type-C port needs for as long as it is on.
base::Async<bool> Engine::claimPort(unsigned index) {
  auto &monitor = monitors_[index];
  if (monitor.port().connected()) {
    co_return true;
  }
  if (!powerPorts()) {
    co_return false;
  }
  if (!co_await monitor.port().connect()) {
    co_await releasePort(index);
    co_return false;
  }
  monitor.aux().setPower(true);
  co_await sleepFor(executor_, AuxChannel::kPowerUp);
  co_return true;
}

base::Async<bool> Engine::releasePort(unsigned index) {
  auto &monitor = monitors_[index];
  if (monitor.port().connected()) {
    monitor.aux().setPower(false);
    co_await monitor.port().disconnect();
  }
  unpowerPorts();
  co_return true;
}

base::Async<bool> Engine::identify(unsigned index) {
  auto held = co_await lock_.lock();
  auto &monitor = monitors_[index];
  auto lit = shown_[pipeOf(index)].has_value();
  if (!monitor.port().live()) {
    co_return monitor.gone();
  }
  disableDcStates();
  auto changed = co_await claimPort(index) ? co_await monitor.identify() : monitor.gone();
  if (!lit) {
    co_await releasePort(index);
  }
  allowDc6();
  co_return changed;
}

base::Async<Monitor::Attention> Engine::attention(unsigned index) {
  auto held = co_await lock_.lock();
  co_return shown_[pipeOf(index)] ? monitors_[index].attention()
                                  : Monitor::Attention{.retrain = false, .identify = true};
}

base::Async<bool> Engine::lightMonitor(unsigned index, Plan &plan, const Surface &surface,
                                       bool variable) {
  auto held = co_await lock_.lock();
  auto lit = co_await lightMonitorNow(index, plan, surface, variable);
  if (!lit) {
    co_await darkenMonitorNow(index, plan);
  }
  co_return lit;
}

base::Async<bool> Engine::lightMonitorNow(unsigned index, Plan &plan, const Surface &surface,
                                          bool variable) {
  auto &monitor = monitors_[index];
  auto &pipe = pipes_[pipeOf(index)];
  disableDcStates();
  if (!co_await claimPort(index) || !enableWell(kWell2, kFuse2, "second") ||
      !powerPipe(pipe.index()) || !co_await makeRoom(pipe.index(), plan)) {
    co_return false;
  }
  enablePipeDmc(pipe.index(), true);
  if (!co_await monitor.startLink(plan)) {
    co_return false;
  }
  shown_[pipe.index()]->linkKhz = plan.link.rateKhz;
  pipe.configure(plan, monitor.ddi().function(plan), variable);
  programPackageLatency();
  if (!co_await pipe.start(plan, surface)) {
    co_return false;
  }
  co_await demand(false);
  if (plan.sound) {
    co_await audio_.start(pipe);
  }
  co_return true;
}

base::Async<bool> Engine::darkenMonitor(unsigned index, const Plan &plan) {
  auto held = co_await lock_.lock();
  co_return co_await darkenMonitorNow(index, plan);
}

base::Async<bool> Engine::darkenMonitorNow(unsigned index, const Plan &plan) {
  auto &monitor = monitors_[index];
  auto &pipe = pipes_[pipeOf(index)];
  disableDcStates();
  if (shown_[pipe.index()]) {
    if (shown_[pipe.index()]->sound && pipe.running()) {
      co_await audio_.stop(pipe);
    }
    co_await pipe.hide(plan);
    co_await pipe.stop(plan);
    if (monitor.port().connected()) {
      co_await monitor.stopLink();
    }
    enablePipeDmc(pipe.index(), false);
    co_await giveBack(pipe.index());
  }
  co_await releasePort(index);
  unpowerPipe(pipe.index());
  if (!monitorLit()) {
    disableWell(kWell2, "second");
  }
  allowDc6();
  co_return true;
}

base::Async<bool> Engine::powerAudio(bool on, bool wake) {
  auto held = co_await lock_.lock();
  if (!on && !audioPowered_) {
    co_return true;
  }
  disableDcStates();
  if (on && !std::exchange(audioPowered_, true)) {
    audio_.power();
  }
  co_await audio_.wake(on && wake);
  audioPowered_ = on;
  allowDc6();
  co_return true;
}

void Engine::takeInterrupts() {
  if (std::exchange(interrupting_, true)) {
    return;
  }
  // gen11_display_irq_reset: the master off, then every block firmware may have left enabled
  // masked, disabled and cleared, as xe's probe on the XPS 13 does.
  mmio_.write(kDisplayInterruptControl, 0);
  mmio_.write(kPsrInterruptMask, ~0u);
  mmio_.write(kPsrInterruptIdentity, ~0u);
  for (auto block : kOtherInterruptBlocks) {
    mmio_.write(block + kInterruptMask, ~0u);
    (void)mmio_.read(block + kInterruptMask);
    mmio_.write(block + kInterruptEnable, 0);
    for (unsigned clear = 0; clear < 2; ++clear) {
      mmio_.write(block + kInterruptIdentity, ~0u);
      (void)mmio_.read(block + kInterruptIdentity);
    }
  }
  for (auto &pipe : pipes_) {
    pipe.takeInterrupts();
  }
  enableHotplug();
  mmio_.write(kDisplayInterruptControl, kDisplayInterruptEnable);
  base::logInfo("Flips land, and monitors come and go, by interrupt.");
}

// xelpdp_hpd_irq_setup for the Type-C ports' alternate mode: each port's detection on, which lasts
// while their power is off, and the PICA's interrupt through the south display's.
void Engine::enableHotplug() {
  uint32_t ports = 0;
  powerPorts();
  for (unsigned index = 0; index < kTypeC; ++index) {
    ports |= typeCHotplug(index);
    mmio_.modify(kTypeCPorts[index].block + kPortHotplug, 0, kHotplugAltEnable);
  }
  unpowerPorts();
  mmio_.write(kPicaInterrupt + kInterruptEnable, ports);
  mmio_.write(kPicaInterrupt + kInterruptMask, ~ports);
  (void)mmio_.read(kPicaInterrupt + kInterruptMask);
  mmio_.write(kSouthInterrupt + kInterruptEnable, kSouthPica);
  mmio_.write(kSouthInterrupt + kInterruptMask, ~kSouthPica);
  (void)mmio_.read(kSouthInterrupt + kInterruptMask);
}

// gen11_display_irq_handler: the master off while each source's identity is read and cleared, then
// on again.
void Engine::interrupt() {
  auto control = mmio_.read(kDisplayInterruptControl);
  mmio_.write(kDisplayInterruptControl, 0);
  for (unsigned pipe = 0; pipe < kPipes; ++pipe) {
    if (control & (kDisplayPipeA << pipe)) {
      pipes_[pipe].interrupt();
    }
  }
  if (control & kDisplaySouth) {
    hotplug();
  }
  mmio_.write(kDisplayInterruptControl, kDisplayInterruptEnable);
}

// gen8_read_and_ack_pch_irqs, with the PICA's interrupts off while theirs are cleared so that one
// raised meanwhile is raised again, and xelpdp_pica_irq_handler.
void Engine::hotplug() {
  auto south = mmio_.read(kSouthInterrupt + kInterruptIdentity);
  if (!south) {
    return;
  }
  uint32_t pica = 0;
  uint32_t enabled = 0;
  if (south & kSouthPica) {
    enabled = mmio_.read(kPicaInterrupt + kInterruptEnable);
    mmio_.write(kPicaInterrupt + kInterruptEnable, 0);
    pica = mmio_.read(kPicaInterrupt + kInterruptIdentity);
    mmio_.write(kPicaInterrupt + kInterruptIdentity, pica);
  }
  mmio_.write(kSouthInterrupt + kInterruptIdentity, south);
  if (south & kSouthPica) {
    mmio_.write(kPicaInterrupt + kInterruptEnable, enabled);
  }
  for (unsigned index = 0; index < kTypeC; ++index) {
    if (!(pica & typeCHotplug(index))) {
      continue;
    }
    auto control = kTypeCPorts[index].block + kPortHotplug;
    auto seen = mmio_.read(control);
    mmio_.write(control, seen);
    pulses_.longs |= (seen & kHotplugAltLong) ? (1u << index) : 0;
    pulses_.shorts |= (seen & kHotplugAltShort) ? (1u << index) : 0;
  }
  if (pulsing()) {
    pulsed_.notify();
  }
}
} // namespace desktop::intel_gpu
