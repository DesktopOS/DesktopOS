/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel DisplayPort links
 *   Desktop Drivers
 **********************************************************/
#include "ddi.h"

#include "wait.h"

#include <algorithm>
#include <base/log.h>
#include <chrono>
#include <span>

// The order is xe's on the XPS 13 (engine.cpp), and the register fields are Linux's i915 and xe
// display headers' (MIT).
namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;
using namespace reg;
namespace dpcd = dp::dpcd;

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

// TRANS_DDI_FUNC_CTL: DisplayPort SST, the bits per color, the sync polarities and the lane count.
constexpr uint32_t kFunctionDpSst = 2u << 24;
constexpr uint32_t functionBpc(unsigned bitsPerPixel) {
  return (bitsPerPixel == 30) ? (1u << 20) : (bitsPerPixel == 18) ? (2u << 20) : 0;
}
constexpr uint32_t kFunctionPositiveVsync = 1u << 17;
constexpr uint32_t kFunctionPositiveHsync = 1u << 16;
constexpr uint32_t functionWidth(uint8_t lanes) { return (uint32_t{lanes} - 1) << 1; }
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

// The drive a lane's adjust request asks for, held within what the PHYs drive: swing to level 3,
// and swing and pre-emphasis together to 3, with the maximum-reached flags where they reach it.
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

uint32_t Ddi::function(const Plan &plan) const {
  return port_.function | kFunctionDpSst | functionBpc(plan.bitsPerPixel) |
         (plan.timing.horizontalSyncPositive ? kFunctionPositiveHsync : 0) |
         (plan.timing.verticalSyncPositive ? kFunctionPositiveVsync : 0) |
         functionWidth(plan.link.lanes);
}

void Ddi::select(const Plan &plan) {
  mmio_.write(of(kTranscoderClock), port_.clockSelect);
  mmio_.write(of(kDp2Control), 0);
  mmio_.write(of(kDdiFunction), function(plan));
  mmio_.write(of(kDsc), 0);
}

base::Async<bool> Ddi::wakeSink() {
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    if (aux_.write(dpcd::kSetPower, dpcd::kPowerD0)) {
      co_return true;
    }
    co_await sleepFor(executor_, 1ms);
  }
  co_return false;
}

void Ddi::setPattern(const Plan &plan, uint32_t pattern) {
  auto control = kTrainingEnable | pattern;
  if (plan.sink.enhancedFraming()) {
    control |= kTrainingEnhancedFraming;
  }
  mmio_.write(of(kTrainingControl), control);
  (void)mmio_.read(of(kTrainingControl));
}

base::Async<dp::Training> Ddi::start(const Plan &plan) {
  const auto buffer1 = port_.block + kPortBuffer1;
  auto lanes = plan.link.lanes;
  setPattern(plan, kPattern1);
  mmio_.modify(port_.buffer, 0, kD2dEnable);
  if (!mmio_.spin(port_.buffer, kD2dState, kD2dState, 100us)) {
    base::logError("%s's DDI's die-to-die link did not come up (%08x).", name_.c_str(),
                   mmio_.read(port_.buffer));
  }
  phy_.setSignalLevels({}, lanes);
  mmio_.modify(buffer1, kPortWidthMask | kPortDataWidthMask, ddiWidth(lanes));
  mmio_.write(port_.buffer, kDdiEnable | kD2dEnable | ddiWidth(lanes));
  (void)mmio_.read(port_.buffer);
  if (!mmio_.spin(buffer1, kPhyIdle, 0, 10ms)) {
    base::logError("%s's DDI's buffer did not become active (%08x).", name_.c_str(),
                   mmio_.read(buffer1));
  }

  auto result = co_await train(plan);
  if ((result != dp::Training::kSuccess) && (result != dp::Training::kAborted)) {
    mmio_.modify(of(kTrainingControl), kTrainingEnable, 0);
    co_await sleepFor(executor_, 1ms);
    result = co_await train(plan);
  }
  co_return result;
}

void Ddi::stop() {
  stopPort();
  mmio_.modify(of(kTrainingControl), kTrainingEnable, 0);
  mmio_.write(of(kDp2Control), 0);
  mmio_.write(of(kTranscoderClock), 0);
}

void Ddi::stopPort() {
  mmio_.modify(port_.buffer, kDdiEnable, 0);
  (void)mmio_.spin(port_.block + kPortBuffer1, kPhyIdle, kPhyIdle, 10ms);
  mmio_.modify(port_.buffer, kD2dEnable, 0);
  (void)mmio_.spin(port_.buffer, kD2dState, 0, 100us);
}

// intel_dp_link_train_phy for an 8b/10b link without repeaters: clock recovery with the first
// pattern, then channel equalization with the highest the sink takes, each lane's drive as the sink
// asks, as intel_dp_link_training_clock_recovery and _channel_equalization do it.
base::Async<dp::Training> Ddi::train(const Plan &plan) {
  auto lanes = plan.link.lanes;
  std::array<uint8_t, 4> drive{};
  auto interval = plan.sink.trainingInterval();
  auto revision = plan.sink.revision();
  auto clockDelay = (!interval || (revision >= 0x14)) ? std::chrono::microseconds(100)
                                                      : std::chrono::microseconds(interval * 4000);
  auto equalizationDelay =
      interval ? std::chrono::microseconds(std::min<int>(interval, 4) * 4000) : 400us;

  // The link's settings: MSA timing ignored for a display whose refresh varies, 8b/10b, the lane
  // count with enhanced framing, and the rate, by the sink's table's index where it has one.
  const uint8_t settings[2] = {plan.variable ? dpcd::kMsaTimingIgnore : uint8_t{0},
                               dpcd::kCoding8b10b};
  bool ok = aux_.write(dpcd::kDownspreadCtrl, settings);
  ok = ok && aux_.write(dpcd::kLaneCountSet,
                        static_cast<uint8_t>(
                            lanes | (plan.sink.enhancedFraming() ? dpcd::kEnhancedFraming : 0)));
  if (plan.link.rateIndex) {
    ok = ok && aux_.write(dpcd::kLinkRateSet, *plan.link.rateIndex);
  } else {
    ok = ok && aux_.write(dpcd::kLinkBwSet, plan.link.bandwidth());
  }
  if (!ok) {
    base::logError("%s did not take the link's settings (AUX %08x).", name_.c_str(),
                   aux_.lastStatus());
    co_return dp::Training::kAborted;
  }

  auto sendPattern = [&](uint8_t pattern, bool scrambled) {
    uint8_t bytes[5] = {static_cast<uint8_t>(pattern | (scrambled ? 0 : dpcd::kScramblingDisable))};
    std::copy_n(drive.begin(), lanes, bytes + 1);
    return aux_.write(dpcd::kTrainingPatternSet, std::span(bytes, 1 + lanes));
  };
  auto sendDrive = [&]() {
    phy_.setSignalLevels(drive, lanes);
    return aux_.write(dpcd::kTrainingLane0Set, std::span(drive.data(), lanes));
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
    base::logError("%s did not take the first training pattern.", name_.c_str());
    co_return dp::Training::kAborted;
  }
  // The lowest lane whose clock is not recovered, and four once every lane's is.
  constexpr unsigned kEvery = 4;
  auto lost = kEvery;
  auto answered = true;
  unsigned sameSwing = 1;
  for (unsigned attempt = 0; attempt < 10; ++attempt) {
    co_await sleepFor(executor_, clockDelay);
    uint8_t status[6] = {};
    answered = readStatus(status);
    if (!answered) {
      break;
    }
    lost = kEvery;
    for (unsigned lane = lanes; lane-- > 0;) {
      lost = (laneStatus(status, lane) & kClockRecoveryDone) ? lost : lane;
    }
    if (lost == kEvery) {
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
  if (!answered || (lost != kEvery)) {
    base::logError("%s's link did not recover its clock (drive %02x %02x %02x %02x).",
                   name_.c_str(), drive[0], drive[1], drive[2], drive[3]);
    co_return !answered ? dp::Training::kAborted
    : (lost == 0)       ? dp::Training::kClockLane0
    : (lost == 1)       ? dp::Training::kClockLane1
                        : dp::Training::kClockLanes23;
  }

  // Channel equalization.
  auto pattern = plan.sink.tps4() ? kPattern4 : plan.sink.tps3() ? kPattern3 : kPattern2;
  auto patternDpcd = plan.sink.tps4()   ? kPattern4Dpcd
                     : plan.sink.tps3() ? kPattern3Dpcd
                                        : kPattern2Dpcd;
  setPattern(plan, pattern);
  if (!sendPattern(patternDpcd, plan.sink.tps4())) {
    base::logError("%s did not take the equalization pattern.", name_.c_str());
    co_return dp::Training::kAborted;
  }
  auto result = dp::Training::kEqualization;
  for (unsigned attempt = 0; attempt < 5; ++attempt) {
    co_await sleepFor(executor_, equalizationDelay);
    uint8_t status[6] = {};
    if (!readStatus(status)) {
      result = dp::Training::kAborted;
      break;
    }
    unsigned clocks = 0;
    auto equalized = (status[2] & kInterlaneAligned) != 0;
    for (unsigned lane = 0; lane < lanes; ++lane) {
      auto bits = laneStatus(status, lane);
      clocks |= (bits & kClockRecoveryDone) ? (1u << lane) : 0;
      equalized = equalized && (bits & kChannelEqualized) && (bits & kSymbolLocked);
    }
    if (clocks != (1u << lanes) - 1) {
      result = (clocks & 0x1) ? dp::Training::kEqualizationClockPartial
                              : dp::Training::kEqualizationClock;
      break;
    }
    if (equalized) {
      result = dp::Training::kSuccess;
      break;
    }
    if (adjust(status) && !sendDrive()) {
      break;
    }
  }

  // Training ends either way: the sink told, and the source sends idle patterns, then the stream.
  (void)aux_.write(dpcd::kTrainingPatternSet, uint8_t{0});
  if (result != dp::Training::kSuccess) {
    base::logError("%s's link did not train: %s (drive %02x %02x %02x %02x).", name_.c_str(),
                   dp::describe(result), drive[0], drive[1], drive[2], drive[3]);
    co_return result;
  }
  setPattern(plan, kPatternIdle);
  if (!mmio_.spin(of(kTrainingStatus), kIdleDone, kIdleDone, 2ms)) {
    base::logInfo("%s's idle patterns were not confirmed (DP_TP_STATUS %08x).", name_.c_str(),
                  mmio_.read(of(kTrainingStatus)));
  }
  setPattern(plan, kPatternNormal);
  base::logInfo("%s's link trained: %u lane(s) at %u.%02u Gbps, drive %02x %02x %02x %02x.",
                name_.c_str(), lanes, plan.link.rateKhz / 100000, (plan.link.rateKhz / 1000) % 100,
                drive[0], drive[1], drive[2], drive[3]);
  co_return dp::Training::kSuccess;
}
} // namespace desktop::intel_gpu
