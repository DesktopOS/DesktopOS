/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU DisplayPort link
 *   Desktop Drivers
 **********************************************************/
#include "dplink.h"

#include "dcn.h"
#include "modeset.h"

#include <algorithm>
#include <base/log.h>
#include <base/timer.h>
#include <unistd.h>

namespace desktop::amdgpu {
namespace {

// What amdgpu passes as the lane count for actions that are not about the link.
constexpr uint8_t kAllLanes = 4;

// LANE_COUNT_SET's enhanced framing, TRAINING_PATTERN_SET's scrambling disable, and
// CHANNEL_CODING_SET's 8b/10b.
constexpr uint8_t kEnhancedFraming = 0x80;
constexpr uint8_t kScramblingDisable = 0x20;
constexpr uint8_t kChannelCoding8b10b = 1;
// EDP_CONFIGURATION_CAP's and _SET's alternate scrambler reset.
constexpr size_t kEdpConfigurationCap = 0x0d;
constexpr uint8_t kAlternateScramblerReset = 0x01;
// MSTM_CTRL with every bit clear: single-stream.
constexpr uint8_t kSingleStream = 0;

// Per lane in LANEx_y_STATUS, a nibble each, and LANE_ALIGN_STATUS_UPDATED's alignment.
constexpr uint8_t kCrDone = 0x1;
constexpr uint8_t kChannelEqDone = 0x2;
constexpr uint8_t kSymbolLocked = 0x4;
constexpr uint8_t kInterlaneAlignDone = 0x01;
// TRAINING_LANEx_SET.
constexpr uint8_t kMaxSwingReached = 0x04;
constexpr unsigned kPreEmphasisShift = 3;
constexpr uint8_t kMaxPreEmphasisReached = 0x20;
constexpr uint8_t kMaxLevel = 3;

// DP_DPHY_TRAINING_PATTERN_SEL's TPS1 to TPS4, and TRAINING_PATTERN_SET's TPS4, which is
// scrambled where the others are not.
constexpr uint32_t kPattern1 = 0;
constexpr uint32_t kPattern2 = 1;
constexpr uint32_t kPattern3 = 2;
constexpr uint32_t kPattern4 = 3;
constexpr uint8_t kSetPattern4 = 0x07;

// dc_link_dp.c's limits: the clock recovery loop's attempts in all and at one voltage swing, and
// the equalization loop's.
constexpr unsigned kMaxClockRecoveryTries = 10;
constexpr unsigned kMaxSameSwingTries = 5;
constexpr unsigned kMaxEqualizationTries = 6;
constexpr auto kTrainingRetryDelay = std::chrono::milliseconds(50);
// How long dp_verify_link_cap waits after training before reading whether the link held.
constexpr auto kLinkSettle = std::chrono::microseconds(1000);

// enc1_stream_encoder_dp_blank's wait for the stream to stop at a vertical blank: a frame at 10 Hz.
constexpr auto kStreamStopTimeout = std::chrono::milliseconds(102);
// The stream's disable point: at the start of the next vertical blank.
constexpr uint32_t kStreamDisableAtVblank = 2;
// enc1_stream_encoder_dp_unblank's N for the M/N video clock ratio.
constexpr uint32_t kVideoN = 0x8000;
// What set_dp_phy_pattern_passthrough_mode leaves.
constexpr uint32_t kIdleBsInterval = 0x2000;
constexpr uint32_t kScramblerBsCount = 0x1ff;
// A stream encoder's front end with its symbol clock on, as a lit panel's has it.
constexpr uint32_t kDigSymclkFeOn = 0x01000000;
} // namespace

DisplayPortLink::DisplayPortLink(base::Executor &executor, const Mmio &mmio, VideoBios &bios,
                                 const DisplayPath &path, std::string name)
    : executor_(executor), mmio_(mmio), bios_(bios), path_(path), name_(std::move(name)),
      aux_(mmio, path.aux) {}

Register DisplayPortLink::link(const Register &first) const {
  return at(first, path_.transmitter, kDigStride);
}

Register DisplayPortLink::aux(const Register &first) const {
  return at(first, path_.aux, kAuxStride);
}

bool DisplayPortLink::readDpcd(uint32_t address, std::span<uint8_t> into, const char *what) {
  if (aux_.read(address, into)) {
    return true;
  }
  base::logWarning("Reading %s's DPCD at %x (%s) failed: %s.", name_.c_str(), address, what,
                   AuxChannel::describe(aux_.last()));
  return false;
}

bool DisplayPortLink::writeDpcd(uint32_t address, std::span<const uint8_t> from, const char *what) {
  if (aux_.write(address, from)) {
    return true;
  }
  base::logWarning("Writing %s's DPCD at %x (%s) failed: %s.", name_.c_str(), address, what,
                   AuxChannel::describe(aux_.last()));
  return false;
}

bool DisplayPortLink::writeDpcd(uint32_t address, uint8_t value, const char *what) {
  return writeDpcd(address, std::span<const uint8_t>(&value, 1), what);
}

bool DisplayPortLink::transmitter(uint8_t action, uint8_t modeOrLaneSet, uint8_t lanes,
                                  uint32_t symbolClock10Khz, const char *what) {
  // dig_transmitter_control_ps_allocation_v1_6: the parameters, then four reserved dwords.
  uint32_t parameters[8] = {
      uint32_t{static_cast<uint8_t>(path_.transmitter)} | (uint32_t{action} << 8) |
          (uint32_t{modeOrLaneSet} << 16) | (uint32_t{lanes} << 24),
      symbolClock10Khz,
      uint32_t{static_cast<uint8_t>(path_.hpd + 1)} |
          (uint32_t{static_cast<uint8_t>(path_.connector)} << 16),
  };
  return bios_.run(mmio_, atom::kTransmitterControl, parameters, what);
}

bool DisplayPortLink::initialize() {
  if (!transmitter(atom::kActionInit, atom::kModeDp, kAllLanes, 0, "initializing the PHY")) {
    return false;
  }
  mmio_.modify(aux(kAuxControl), kAuxHpdSelect | kAuxLsReadEnable, path_.hpd << kAuxHpdSelectShift);
  mmio_.modify(aux(kAuxDphyRxControl0), kAuxRxReceiveWindow, 0);
  mmio_.modify(link(kDigBeCntl), kDigHpdSelect, path_.hpd << kDigHpdSelectShift);
  return true;
}

base::Async<bool> DisplayPortLink::sleep(std::chrono::microseconds time) {
  if (time.count() > 0) {
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::microseconds(static_cast<uint64_t>(time.count())));
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  co_return true;
}

base::Async<bool> DisplayPortLink::until(std::function<bool()> reached,
                                         std::chrono::microseconds limit,
                                         std::chrono::microseconds period) {
  auto deadline = std::chrono::steady_clock::now() + limit;
  while (!reached()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      co_return false;
    }
    co_await sleep(period);
  }
  co_return true;
}

// dcn10_link_encoder_set_dp_phy_pattern_training_pattern.
void DisplayPortLink::setTrainingPattern(uint32_t pattern) {
  mmio_.write(link(kDpDphyTrainingPatternSel), pattern);
  mmio_.modify(link(kDpLinkCntl), kDpLinkTrainingComplete, 0);
  mmio_.modify(link(kDpDphyCntl), kDphyBypass, 0);
  mmio_.modify(link(kDpDphyPrbsCntl), kDphyPrbsEnable, 0);
}

// dcn10_link_encoder_dp_set_lane_settings: the video BIOS sets each lane's swing and
// pre-emphasis, all to the same values.
void DisplayPortLink::setLaneSettings(const dp::Link &settings, uint8_t laneSet) {
  for (unsigned lane = 0; lane < settings.lanes; ++lane) {
    transmitter(atom::kActionSetupVoltageSwing, laneSet, settings.lanes,
                settings.rate * dp::kLinkRateUnitKhz / 10, "setting the link's voltage swing");
  }
}

// set_dp_phy_pattern_passthrough_mode: the link carries idle patterns and then video, the source in
// DisplayPort's default panel mode unless the link is eDP's, whose mode setPanelMode chose.
void DisplayPortLink::videoIdle(bool edp) {
  if (!edp) {
    mmio_.write(link(kDpDphyInternalCtrl), 0);
  }
  mmio_.modify(link(kDpLinkFramingCntl),
               kDpIdleBsInterval | kDpVbidDisable | kDpVidEnhancedFrameMode,
               kIdleBsInterval | kDpVidEnhancedFrameMode);
  mmio_.modify(link(kDpDphyScramCntl), kDphyScramblerBsCount,
               kScramblerBsCount << kDphyScramblerBsCountShift);
  mmio_.modify(link(kDpLinkCntl), 0, kDpLinkTrainingComplete);
  mmio_.modify(link(kDpDphyCntl), kDphyBypass, 0);
  mmio_.modify(link(kDpDphyPrbsCntl), kDphyPrbsEnable, 0);
}

// dp_set_panel_mode, with the source's half as dce110's setup_panel_mode writes it: eDP's
// alternate scrambler reset, when the panel can. amdgpu asks the PSP's display topology
// application for the source's half on DCN 1.0; firmware leaves it on at boot, and losing power
// clears it. The panel's half follows whatever the source's reads back, since a mismatch scrambles
// the video into colored noise. A DisplayPort display is left in the default mode, which it
// starts in.
void DisplayPortLink::setPanelMode(bool edp, const dp::Capabilities &capabilities) {
  if (!edp || !(capabilities.bytes[kEdpConfigurationCap] & kAlternateScramblerReset)) {
    return;
  }
  auto was = mmio_.read(link(kDpDphyInternalCtrl));
  mmio_.write(link(kDpDphyInternalCtrl), kDphyPanelModeEdp);
  auto source = mmio_.read(link(kDpDphyInternalCtrl));
  uint8_t configuration = 0;
  if (readDpcd(dp::dpcd::kEdpConfigurationSet, std::span(&configuration, 1),
               "its eDP configuration")) {
    auto wanted = static_cast<uint8_t>((source & kDphyPanelModeEdp)
                                           ? (configuration | kAlternateScramblerReset)
                                           : (configuration & ~kAlternateScramblerReset));
    if (wanted != configuration) {
      writeDpcd(dp::dpcd::kEdpConfigurationSet, wanted, "its eDP panel mode");
    }
    if (!assrReported_) {
      assrReported_ = true;
      base::logInfo("Alternate scrambler reset: source %08x, %08x after writing it; panel %02x, "
                    "now %02x.",
                    was, source, configuration, wanted);
    }
  }
}

base::Async<dp::Training> DisplayPortLink::trainOnce(const Settings &settings) {
  const auto link = settings.link;
  const auto lanes = link.lanes;
  const auto symbolClock10Khz = link.rate * dp::kLinkRateUnitKhz / 10;
  const auto &caps = settings.capabilities;

  // enc1_configure_encoder, then the PHY started at the link's rate, and the sink woken.
  mmio_.modify(this->link(kDigBeCntl), kDigMode, 0);
  mmio_.write(this->link(kDpConfig), lanes - 1u);
  mmio_.modify(this->link(kDpDphyScramCntl), 0, kDphyScramblerAdvance);
  base::logInfo("Starting UNIPHY %c for %s: %s.", 'A' + path_.transmitter, name_.c_str(),
                link.describe().c_str());
  if (!transmitter(atom::kActionEnable, atom::kModeDp, lanes, symbolClock10Khz,
                   "starting the PHY")) {
    co_return dp::Training::kClockLane0;
  }
  writeDpcd(dp::dpcd::kSetPower, dp::dpcd::kPowerD0, "waking the sink");
  co_await sleep(std::chrono::microseconds(1000));

  setPanelMode(settings.edp, caps);
  // enable_link_dp leaves a sink that takes several streams in single-stream mode.
  if (!settings.edp && (caps.revision() >= 0x12)) {
    (void)aux_.write(dp::dpcd::kMstmCtrl, std::span<const uint8_t>(&kSingleStream, 1));
  }

  writeDpcd(dp::dpcd::kTrainingPatternSet, 0, "leaving training");
  (void)aux_.write(dp::dpcd::kChannelCodingSet,
                   std::span<const uint8_t>(&kChannelCoding8b10b, 1)); // Only DP 1.4 sinks take it.
  writeDpcd(dp::dpcd::kDownspreadCtrl, settings.downspread, "the downspread");
  writeDpcd(dp::dpcd::kLaneCountSet,
            static_cast<uint8_t>(lanes | (settings.enhancedFraming ? kEnhancedFraming : 0)),
            "the lane count");
  writeDpcd(dp::dpcd::kLinkBwSet, link.rate, "the link rate");

  // TRAINING_AUX_RD_INTERVAL counts in 4 ms from DPCD 1.2; zero, or an older sink, means the
  // defaults. Equalization uses the fastest pattern both ends take.
  auto interval = caps.trainingInterval();
  auto useInterval = (caps.revision() >= 0x12) && interval;
  auto crWait = std::chrono::microseconds(useInterval ? interval * 4000 : 100);
  auto eqWait = std::chrono::microseconds(useInterval ? interval * 4000 : 400);
  auto eqPattern = caps.tps4() ? kPattern4 : caps.tps3() ? kPattern3 : kPattern2;

  uint8_t swing = 0;
  uint8_t emphasis = 0;
  auto laneSet = [&] {
    return static_cast<uint8_t>(swing | ((swing == kMaxLevel) ? kMaxSwingReached : 0) |
                                (emphasis << kPreEmphasisShift) |
                                ((emphasis == kMaxLevel) ? kMaxPreEmphasisReached : 0));
  };
  // Writes the pattern and every lane's setting in one burst the first time, then the settings.
  auto writeSettings = [&](bool first, uint32_t pattern) {
    uint8_t burst[5] = {(pattern == kPattern4)
                            ? kSetPattern4
                            : static_cast<uint8_t>(kScramblingDisable | (pattern + 1))};
    for (unsigned lane = 0; lane < lanes; ++lane) {
      burst[1 + lane] = laneSet();
    }
    return first ? writeDpcd(dp::dpcd::kTrainingPatternSet,
                             std::span<const uint8_t>(burst, 1 + lanes), "a training pattern")
                 : writeDpcd(dp::dpcd::kTrainingLane0Set,
                             std::span<const uint8_t>(burst + 1, lanes), "the lanes' settings");
  };
  uint8_t status[6] = {};
  auto laneStatus = [&](unsigned lane) { return (status[lane / 2] >> (4 * (lane % 2))) & 0xf; };
  auto all = [&](uint8_t bits) {
    for (unsigned lane = 0; lane < lanes; ++lane) {
      if ((laneStatus(lane) & bits) != bits) {
        return false;
      }
    }
    return true;
  };
  // dp_decide_lane_settings with maximize_lane_settings: the highest request of any lane, for all.
  auto adjust = [&] {
    uint8_t wantSwing = 0;
    uint8_t wantEmphasis = 0;
    for (unsigned lane = 0; lane < lanes; ++lane) {
      auto request = (status[4 + lane / 2] >> (4 * (lane % 2))) & 0xf;
      wantSwing = std::max<uint8_t>(wantSwing, request & 0x3);
      wantEmphasis = std::max<uint8_t>(wantEmphasis, (request >> 2) & 0x3);
    }
    swing = std::min(wantSwing, kMaxLevel);
    emphasis = std::min<uint8_t>(wantEmphasis, kMaxLevel - swing);
  };
  // A sink whose hot plug detect fell is gone, which stops the training
  // (dp_check_dpcd_reqeust_status).
  auto gone = false;
  auto readStatus = [&] {
    auto read = readDpcd(dp::dpcd::kLaneStatus, status, "the lanes' status");
    gone = !read && (aux_.last() == AuxChannel::Result::kDisconnected);
    return read;
  };

  // Clock recovery.
  setTrainingPattern(kPattern1);
  bool recovered = false;
  unsigned sameSwing = 0;
  for (unsigned tries = 0; tries < kMaxClockRecoveryTries; ++tries) {
    setLaneSettings(link, static_cast<uint8_t>(swing | (emphasis << kPreEmphasisShift)));
    writeSettings(tries == 0, kPattern1);
    co_await sleep(crWait);
    if (!readStatus()) {
      break;
    }
    if (all(kCrDone)) {
      recovered = true;
      break;
    }
    if (swing == kMaxLevel) {
      break;
    }
    auto previous = swing;
    adjust();
    sameSwing = (swing == previous) ? sameSwing + 1 : 0;
    if (sameSwing >= kMaxSameSwingTries) {
      break;
    }
  }

  // Channel equalization, or how clock recovery failed (dp_get_cr_failure).
  auto result = dp::Training::kEqualization;
  if (!recovered) {
    result = !(laneStatus(0) & kCrDone)                     ? dp::Training::kClockLane0
             : ((lanes >= 2) && !(laneStatus(1) & kCrDone)) ? dp::Training::kClockLane1
                                                            : dp::Training::kClockLanes23;
  } else {
    setTrainingPattern(eqPattern);
    for (unsigned tries = 0; tries < kMaxEqualizationTries; ++tries) {
      setLaneSettings(link, static_cast<uint8_t>(swing | (emphasis << kPreEmphasisShift)));
      writeSettings(tries == 0, eqPattern);
      co_await sleep(eqWait);
      if (!readStatus()) {
        break;
      }
      if (!all(kCrDone)) {
        result = (laneStatus(0) & kCrDone) ? dp::Training::kEqualizationClockPartial
                                           : dp::Training::kEqualizationClock;
        break;
      }
      if (all(kChannelEqDone | kSymbolLocked) && (status[2] & kInterlaneAlignDone)) {
        result = dp::Training::kSuccess;
        break;
      }
      adjust();
    }
  }
  if (gone) {
    result = dp::Training::kAborted;
  }

  // dpcd_exit_training_mode, then dp_transition_to_video_idle.
  writeDpcd(dp::dpcd::kTrainingPatternSet, 0, "leaving training");
  if (result != dp::Training::kSuccess) {
    base::logWarning("Training %s's link at %s: %s; lane status %02x %02x, alignment %02x, sink "
                     "%02x, requests %02x %02x, at swing %u and pre-emphasis %u.",
                     name_.c_str(), link.describe().c_str(), dp::describe(result), status[0],
                     status[1], status[2], status[3], status[4], status[5], swing, emphasis);
    co_return result;
  }
  videoIdle(settings.edp);
  base::logInfo("Trained %s's link: %s, swing %u, pre-emphasis %u.", name_.c_str(),
                link.describe().c_str(), swing, emphasis);
  co_return dp::Training::kSuccess;
}

base::Async<bool> DisplayPortLink::train(const Settings &settings, unsigned attempts) {
  assrReported_ = false;
  for (unsigned attempt = 1; attempt <= attempts; ++attempt) {
    auto result = co_await trainOnce(settings);
    if (result == dp::Training::kSuccess) {
      co_return true;
    }
    // dp_disable_link_phy, then a longer wait each time.
    disable(settings.edp);
    if (result == dp::Training::kAborted) {
      break;
    }
    co_await sleep(
        std::chrono::duration_cast<std::chrono::microseconds>(kTrainingRetryDelay * attempt));
  }
  base::logError("Training %s's link at %s failed %u time(s); giving up.", name_.c_str(),
                 settings.link.describe().c_str(), attempts);
  co_return false;
}

base::Async<std::optional<dp::Link>> DisplayPortLink::verify(Settings settings) {
  assrReported_ = false;
  auto max = settings.link;
  std::optional<dp::Link> trained;
  for (;;) {
    auto result = co_await trainOnce(settings);
    if (result == dp::Training::kSuccess) {
      // A link that trained and then lost its lock at once is no better than one that failed.
      co_await sleep(kLinkSettle);
      if (!lost(settings.link.lanes)) {
        trained = settings.link;
      } else {
        base::logWarning("Training %s's link at %s: it lost its lock at once.", name_.c_str(),
                         settings.link.describe().c_str());
        result = dp::Training::kEqualization;
      }
    }
    disable(settings.edp);
    if (trained || !dp::fallBack(max, settings.link, result)) {
      break;
    }
  }
  co_return trained;
}

void DisplayPortLink::disable(bool edp) {
  writeDpcd(dp::dpcd::kSetPower, dp::dpcd::kPowerD3, "powering the sink down");
  transmitter(atom::kActionDisable, atom::kModeDp, 0, 0, "stopping the PHY");
  mmio_.write(link(kDpDphyTrainingPatternSel), 0);
  mmio_.modify(link(kDpLinkCntl), kDpLinkTrainingComplete, 0);
  if (!edp) {
    mmio_.write(link(kDpDphyInternalCtrl), 0);
  }
}

bool DisplayPortLink::lost(uint8_t lanes) {
  uint8_t status[6] = {};
  if (!aux_.read(dp::dpcd::kLaneStatus, status)) {
    return true;
  }
  for (unsigned lane = 0; lane < lanes; ++lane) {
    auto bits = (status[lane / 2] >> (4 * (lane % 2))) & 0xf;
    if ((bits & (kCrDone | kChannelEqDone | kSymbolLocked)) !=
        (kCrDone | kChannelEqDone | kSymbolLocked)) {
      return true;
    }
  }
  return !(status[2] & kInterlaneAlignDone);
}

void DisplayPortLink::setStreamAttributes(unsigned frontEnd, unsigned generator,
                                          const display::Timing &timing, dp::Encoding encoding) {
  // enc1_setup_stereo_sync and the source: the front end, its symbol clock on, on the timing
  // generator.
  auto stream = [frontEnd](const Register &first) { return at(first, frontEnd, kDigStride); };
  mmio_.write(stream(kDigFeCntl), kDigSymclkFeOn | kDigStereosyncGate |
                                      (generator << kDigStereosyncSelectShift) | generator);
  auto attributes = dpStreamAttributes(timing, encoding);
  const uint32_t values[] = {
      attributes.pixelFormat, attributes.colorimetry, attributes.misc,      attributes.timing[0],
      attributes.timing[1],   attributes.timing[2],   attributes.timing[3], 0};
  static_assert(std::size(values) == std::size(kStreamAttributes));
  for (size_t index = 0; index < std::size(values); ++index) {
    mmio_.write(stream(kStreamAttributes[index]), values[index]);
  }
}

void DisplayPortLink::connect(unsigned frontEnd) {
  mmio_.modify(link(kDigBeCntl), kDigMode | kDigFeSourceSelect | kDigHpdSelect,
               ((1u << frontEnd) << kDigFeSourceSelectShift) | (path_.hpd << kDigHpdSelectShift));
}

void DisplayPortLink::disconnect(unsigned frontEnd) {
  mmio_.modify(link(kDigBeCntl), (1u << frontEnd) << kDigFeSourceSelectShift, 0);
}

void DisplayPortLink::unblank(unsigned frontEnd, uint32_t pixelClockKhz, const dp::Link &settings) {
  auto stream = [frontEnd](const Register &first) { return at(first, frontEnd, kDigStride); };
  auto linkKhz = uint64_t{settings.rate} * dp::kLinkRateUnitKhz;
  auto videoM = static_cast<uint32_t>(uint64_t{kVideoN} * pixelClockKhz / linkKhz);
  mmio_.modify(stream(kDpVidTiming), kDpVidMnGenEnable, 0);
  mmio_.write(stream(kDpVidN), kVideoN);
  mmio_.write(stream(kDpVidM), videoM);
  mmio_.modify(stream(kDpVidTiming), kDpVidMnGenEnable | kDpVidNMul, kDpVidMnGenEnable);
  mmio_.modify(stream(kDigFeCntl), 0, kDigStart);
  mmio_.modify(stream(kDpSteerFifo), kDpSteerFifoReset, 0);
  usleep(100);
  mmio_.modify(stream(kDpVidStreamCntl), 0, kDpVidStreamEnable);
}

base::Async<bool> DisplayPortLink::blank(unsigned frontEnd) {
  auto stream = [frontEnd](const Register &first) { return at(first, frontEnd, kDigStride); };
  if (!(mmio_.read(stream(kDpVidStreamCntl)) & kDpVidStreamEnable)) {
    co_return true;
  }
  mmio_.modify(stream(kDpVidStreamCntl), kDpVidStreamDisDefer,
               kStreamDisableAtVblank << kDpVidStreamDisDeferShift);
  mmio_.modify(stream(kDpVidStreamCntl), kDpVidStreamEnable, 0);
  if (!co_await until(
          [this, &stream] { return !(mmio_.read(stream(kDpVidStreamCntl)) & kDpVidStreamStatus); },
          kStreamStopTimeout, std::chrono::microseconds(1000))) {
    base::logWarning("Stopping %s's stream: it did not stop at a vertical blank.", name_.c_str());
  }
  mmio_.modify(stream(kDpSteerFifo), 0, kDpSteerFifoReset);
  co_return true;
}
} // namespace desktop::amdgpu
