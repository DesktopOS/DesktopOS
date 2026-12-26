/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Monitors on Intel Type-C ports
 *   Desktop Drivers
 **********************************************************/
#include "monitor.h"

#include "wait.h"

#include <algorithm>
#include <base/log.h>
#include <chrono>

namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;
namespace dpcd = dp::dpcd;

// The largest picture a monitor's surfaces have room for.
constexpr uint32_t kWidest = 3840;
constexpr uint32_t kTallest = 2160;
// What a pipe's transcoder takes of a mode (intel_cpu_transcoder_mode_valid).
constexpr uint32_t kNarrowest = 64;
constexpr uint32_t kShortestLineBlank = 32;
constexpr uint32_t kShortestFrameBlank = 5;

constexpr unsigned kBitsPerPixel = 24;

// How often to try again what a sink does not answer, which may have been taken away.
constexpr unsigned kPatience = 4;
constexpr unsigned kWakeAttempts = 10;

mode::Link linkOf(const dp::Link &link) {
  return {.rateKhz = link.rate * dp::kLinkRateUnitKhz, .lanes = link.lanes, .rateIndex = {}};
}
} // namespace

Monitor::Monitor(base::Executor &executor, const Mmio &mmio, unsigned typeC, unsigned pipe,
                 std::string name)
    : executor_(executor), name_(std::move(name)), port_(executor, mmio, typeC),
      aux_(mmio, port_.port()), phy_(mmio, port_.port()),
      ddi_(executor, mmio, port_.port(), pipe, aux_, phy_, name_) {
  aux_.setPatience(kPatience);
}

base::Async<bool> Monitor::identify() {
  // A sink told to sleep takes a while to answer.
  uint8_t power = 0;
  auto awake = false;
  for (unsigned attempt = 0; (attempt < kWakeAttempts) && !awake && port_.live(); ++attempt) {
    awake = aux_.read(dpcd::kSetPower, std::span(&power, 1));
    if (!awake) {
      co_await sleepFor(executor_, 1ms);
    }
  }
  auto sink = awake ? dp::readSink(aux_) : std::nullopt;
  if (!sink) {
    if (port_.live()) {
      base::logError("%s: something is plugged in whose DPCD does not answer (AUX %08x).",
                     name_.c_str(), aux_.lastStatus());
    }
    co_return gone();
  }

  Found found;
  found.sink = *sink;
  found.fastest = dp::limit(sink->capabilities.max(), dp::kHbr3);
  found.fastest.lanes = std::min(found.fastest.lanes, port_.lanes());
  if (sink->displays()) {
    found.edid = aux_.readEdid();
  }
  if (found_ && (found_->sink == found.sink) && (found_->edid == found.edid)) {
    // The same display, whose link may have been found slower than it says.
    co_return false;
  }
  found_ = std::move(found);
  auto edid = display::parseEdid(found_->edid);
  base::logInfo("%s: %s over %s, %u lane(s) of the cable.", name_.c_str(),
                edid                ? edid->summary().c_str()
                : !sink->displays() ? "nothing"
                                    : "a display whose EDID did not read",
                sink->describe().c_str(), port_.lanes());
  co_return true;
}

bool Monitor::gone() {
  if (!found_) {
    return false;
  }
  found_.reset();
  base::logInfo("%s: the display was taken away.", name_.c_str());
  return true;
}

std::vector<display::Timing> Monitor::modes(uint32_t fastestPixelClockKhz) const {
  std::vector<display::Timing> modes;
  auto edid = found_ ? display::parseEdid(found_->edid) : std::nullopt;
  if (!edid) {
    return modes;
  }
  for (const auto &timing : edid->timings) {
    // An adaptor's TMDS clock is the pixel clock at 8 bits a color, and the display behind it takes
    // no faster one than its EDID says.
    auto tmds = found_->sink.capabilities.branch() ? found_->sink.tmdsLimitKhz : 0;
    if (tmds && edid->maxTmdsKhz) {
      tmds = std::min(tmds, edid->maxTmdsKhz);
    }
    auto shown = !timing.interlaced && (timing.width >= kNarrowest) && (timing.width <= kWidest) &&
                 timing.height && (timing.height <= kTallest) &&
                 (timing.horizontalTotal >= timing.width + kShortestLineBlank) &&
                 (timing.verticalTotal >= timing.height + kShortestFrameBlank) &&
                 (timing.pixelClockKhz <= fastestPixelClockKhz) &&
                 (!tmds || (timing.pixelClockKhz <= tmds)) &&
                 dp::leastCarrying(found_->fastest, timing, kBitsPerPixel);
    if (shown) {
      modes.push_back(timing);
    }
  }
  return modes;
}

std::optional<Plan> Monitor::plan(const display::Timing &timing) const {
  auto link = found_ ? dp::leastCarrying(found_->fastest, timing, kBitsPerPixel) : std::nullopt;
  if (!link) {
    return std::nullopt;
  }
  Plan plan;
  plan.setTiming(timing);
  plan.bitsPerPixel = kBitsPerPixel;
  plan.setLink(linkOf(*link));
  plan.sink = found_->sink.capabilities;
  auto edid = display::parseEdid(found_->edid);
  plan.sound = edid && edid->audio.stereo48k();
  return plan;
}

base::Async<bool> Monitor::startLink(Plan &plan) {
  if (!found_) {
    co_return false;
  }
  phy_.setMaxLanes(port_.lanes());
  for (;;) {
    auto *pll = c20Pll(plan.link.rateKhz);
    std::string failure = "it has no settings for the link's rate";
    if (!pll || !phy_.enablePll(*pll, plan.link.lanes, failure)) {
      base::logError("%s's PHY did not start: %s (%u message bus failures).", name_.c_str(),
                     failure.c_str(), phy_.failures());
      co_return false;
    }
    ddi_.select(plan);
    co_await ddi_.wakeSink();

    // One stream, over a link of its own rather than one of several, and out of an adaptor, HDMI
    // where the display takes it (intel_dp_configure_protocol_converter).
    uint8_t multiple = 0;
    if (aux_.read(dpcd::kMstmCap, std::span(&multiple, 1)) && (multiple & 1)) {
      (void)aux_.write(dpcd::kMstmCtrl, uint8_t{0});
    }
    const auto &capabilities = found_->sink.capabilities;
    if (capabilities.branch() && (capabilities.revision() >= 0x13)) {
      auto edid = display::parseEdid(found_->edid);
      (void)aux_.write(dpcd::kProtocolConverterControl0,
                       static_cast<uint8_t>((edid && edid->hdmi) ? dpcd::kHdmiOutput : 0));
    }

    auto result = co_await ddi_.start(plan);
    if (result == dp::Training::kSuccess) {
      co_return true;
    }
    ddi_.stop();
    phy_.disablePll();
    if ((result == dp::Training::kAborted) || !port_.live()) {
      co_return false;
    }
    // What failed bounds what is tried, and which modes are offered, from now on.
    found_->fastest =
        dp::without(found_->fastest, {plan.link.bandwidth(), plan.link.lanes}, result);
    auto next = dp::leastCarrying(found_->fastest, plan.timing, plan.bitsPerPixel);
    if (!next) {
      base::logError("%s: no link left carries %ux%u.", name_.c_str(), plan.timing.width,
                     plan.timing.height);
      co_return false;
    }
    base::logInfo("%s: trying %s.", name_.c_str(), next->describe().c_str());
    plan.setLink(linkOf(*next));
  }
}

base::Async<bool> Monitor::stopLink() {
  if (port_.live()) {
    (void)aux_.write(dpcd::kSetPower, dpcd::kPowerD3);
  }
  ddi_.stop();
  phy_.disablePll();
  co_return true;
}

void Monitor::abandonLink() {
  ddi_.stopPort();
  phy_.disablePll();
}

Monitor::Attention Monitor::attention() {
  auto pulse = dp::readPulse(aux_);
  if (!pulse) {
    base::logInfo("%s: a short pulse, whose status did not read; reading the display again.",
                  name_.c_str());
    return {.retrain = false, .identify = true};
  }
  base::logInfo("%s: a short pulse: %s.", name_.c_str(), pulse->describe().c_str());
  auto changed =
      found_ && found_->sink.capabilities.branch() && (pulse->sinkCount != found_->sink.sinkCount);
  return {.retrain = pulse->linkLost && !changed, .identify = changed};
}
} // namespace desktop::intel_gpu
