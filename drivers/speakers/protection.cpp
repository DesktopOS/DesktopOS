/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What keeps speakers from being damaged
 *   Desktop Drivers
 **********************************************************/
#include "protection.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace desktop::speakers {
namespace {
// Below each speaker's range its cone would move far for little sound. A woofer gets what is above
// the first, with a slope of 48 dB an octave, and below the second. A tweeter gets what is above
// that, with a slope of 24. Where they meet, the two add up to what came in.
constexpr double kLowest = 100;
constexpr double kMeet = 1000;
constexpr double kHalfPower = 0.70710678118654752;

// The loudness begins to fall this far below a speaker's limit, and at the limit is what the
// speaker stands for good. A measurement this far above it means that nothing here has worked.
constexpr double kWindow = 20;
constexpr double kAbove = 10;

// How fast it may rise again, as a factor a second, which is 6 dB, and after a peak that had to be
// kept under the ceiling, which is 40.
constexpr double kRecovery = 2;
constexpr double kPeakRecovery = 100;

// The highest sample a speaker gets until its measurements have shown to be right, which warms it
// by less than 20 degrees whatever is played.
constexpr double kUnverified = 0.1;

constexpr double kFrame = 1.0 / Protection::kRate;

// Means are over a tenth of a second. This is what the next frame counts for.
constexpr double kPart = kFrame / (0.1 + kFrame);

// What is too quiet to compare, as the square of volts.
constexpr double kQuiet = 0.01;
constexpr double kNoise = kQuiet / 4;

// How far the square of the volts measured may be from that of those sent, and the impedance that
// makes from the coil's resistance, to show that the measurements are right, and before they show
// that something is wrong.
constexpr double kFits = 2;
constexpr double kTooMuch = 2.5;
constexpr double kTooLittle = 4;
constexpr double kLeastOhms = 0.5;
constexpr double kMostOhms = 8;

// How many milliseconds in a row each of those takes, and how many of measurements may be missing.
constexpr unsigned kFitsFor = 100;
constexpr unsigned kTooMuchFor = 20;
constexpr unsigned kTooLittleFor = 250;
constexpr unsigned kMissing = 250;

// Less power than this on average is not what a speaker does.
constexpr double kNegative = -0.01;

// What a coil stands for good.
double lastingWatts(const Coil &coil, double room) {
  return (coil.limit - room) / (coil.coilRise + coil.magnetRise);
}

// The factor at which a speaker at its limit stays there with the loudest sound there is.
double lastingGain(const Machine &machine, const Coil &coil) {
  auto most = machine.fullVolts * machine.fullVolts / coil.ohms;
  return std::min(1.0, std::sqrt(lastingWatts(coil, machine.room) / most));
}

double gainAt(const Machine &machine, const Coil &coil, double temperature) {
  auto reduction = std::max(0.0, (temperature - (coil.limit - kWindow)) / kWindow);
  return std::pow(lastingGain(machine, coil), reduction);
}

std::vector<Section> filterFor(Range range) {
  constexpr double rate = Protection::kRate;
  if (range == Range::kHigh) {
    auto half = Section::highPass(kMeet, kHalfPower, rate);
    return {half, half};
  }
  std::vector<Section> sections;
  for (auto pair : {1, 3, 5, 7}) {
    sections.push_back(Section::highPass(kLowest, 0.5 / std::cos(pair * M_PI / 16), rate));
  }
  auto half = Section::lowPass(kMeet, kHalfPower, rate);
  sections.push_back(half);
  sections.push_back(half);
  return sections;
}
} // namespace

// The bilinear transform of a filter of the second order, with its corner where it should be.
Section Section::highPass(double hertz, double quality, double rate) {
  auto angle = 2 * M_PI * hertz / rate;
  auto alpha = std::sin(angle) / (2 * quality);
  auto cosine = std::cos(angle);
  Section section;
  section.b0_ = (1 + cosine) / 2 / (1 + alpha);
  section.b1_ = -2 * section.b0_;
  section.b2_ = section.b0_;
  section.a1_ = -2 * cosine / (1 + alpha);
  section.a2_ = (1 - alpha) / (1 + alpha);
  return section;
}

Section Section::lowPass(double hertz, double quality, double rate) {
  auto section = highPass(hertz, quality, rate);
  auto angle = 2 * M_PI * hertz / rate;
  section.b0_ = (1 - std::cos(angle)) / 2 / (1 + std::sin(angle) / (2 * quality));
  section.b1_ = 2 * section.b0_;
  section.b2_ = section.b0_;
  return section;
}

double Section::take(double sample) {
  auto result = b0_ * sample + first_;
  first_ = b1_ * sample - a1_ * result + second_;
  second_ = b2_ * sample - a2_ * result;
  return result;
}

Protection::State::State(const Machine &machine, const Speaker &speaker, double start)
    : filter(filterFor(speaker.range)), predicted(speaker.coil, machine.room, start),
      measured(speaker.coil, machine.room, start) {}

// A computer that has just been turned on may have been off for a moment, so a cold speaker is one
// that is as hot as it can be without being played more quietly.
Protection::Protection(const Machine &machine, bool cold) : machine_(machine) {
  for (const auto &speaker : machine.speakers) {
    auto limit = speaker.coil.limit;
    states_.emplace_back(machine, speaker, cold ? limit - kWindow - 1 : limit);
  }
  begin(0);
}

void Protection::begin(double secondsOff) {
  level_.fill(1);
  played_ = 0;
  heard_ = 0;
  for (auto &state : states_) {
    for (auto &section : state.filter) {
      section.clear();
    }
    state.predicted.rest(secondsOff);
    state.measured.rest(secondsOff);
    state.limiter = 1;
    state.gain = 0;
    state.sent = state.volts = state.amps = state.watts = {};
    state.kept = {};
  }
  doubt();
}

// Measurements that far behind what is played say nothing of what is played now.
bool Protection::behind() const { return played_ > heard_ + kMissing * uint64_t{kStep}; }

// The mean of what was sent, when what was measured last was played.
double Protection::sentBy(const State &state) const {
  return state.kept[(heard_ / kStep + kKept - 1) % kKept];
}

// Nothing measured counts until it has shown to be right again.
void Protection::doubt() {
  for (auto &state : states_) {
    state.fits = state.tooLittle = state.tooMuch = 0;
    state.verified = false;
  }
}

void Protection::stop(size_t speaker, const char *why) {
  if (reason_.empty()) {
    reason_ = std::string(machine_.speakers[speaker].name) + ": " + why;
  }
}

void Protection::play(std::span<const int16_t> stereo, std::span<int32_t> samples) {
  auto frames = stereo.size() / 2;
  std::fill(samples.begin(), samples.end(), 0);

  // What was played would no longer be known.
  if ((frames % kStep) || (samples.size() != frames * states_.size())) {
    stop(0, "it was given a part of a millisecond");
  }
  for (size_t frame = 0; on() && (frame < frames); frame += kStep) {
    playStep(&stereo[frame * 2], &samples[frame * states_.size()]);
  }
}

void Protection::playStep(const int16_t *stereo, int32_t *samples) {
  if (behind()) {
    doubt();
  }

  // All of a range are as loud as the hottest of them allows.
  std::array<double, kRanges> allowed;
  allowed.fill(1);
  for (size_t i = 0; i < states_.size(); ++i) {
    const auto &speaker = machine_.speakers[i];
    auto hottest = std::max(states_[i].predicted.hottest(), states_[i].measured.hottest());
    auto &range = allowed[static_cast<size_t>(speaker.range)];
    range = std::min(range, gainAt(machine_, speaker.coil, hottest));
  }
  const auto recovery = std::pow(kRecovery, kStep * kFrame);
  const auto peakRecovery = std::pow(kPeakRecovery, kStep * kFrame);
  for (size_t range = 0; range < kRanges; ++range) {
    level_[range] = std::min(allowed[range], level_[range] * recovery);
  }

  for (size_t i = 0; i < states_.size(); ++i) {
    const auto &speaker = machine_.speakers[i];
    auto &state = states_[i];
    auto level = level_[static_cast<size_t>(speaker.range)];
    auto ceiling = state.verified ? 1.0 : kUnverified;

    std::array<double, kStep> filtered;
    auto peak = 0.0;
    for (size_t frame = 0; frame < kStep; ++frame) {
      auto sample = stereo[frame * 2 + speaker.side] / 32768.0;
      for (auto &section : state.filter) {
        sample = section.take(sample);
      }
      filtered[frame] = sample;
      peak = std::max(peak, std::abs(sample));
    }
    state.limiter = std::min(1.0, state.limiter * peakRecovery);
    if (peak * level * state.limiter > ceiling) {
      state.limiter = ceiling / (peak * level);
    }

    // From what it was to what it is to be, and under the ceiling on the way as well.
    auto from = state.gain;
    auto to = level * state.limiter;
    for (size_t frame = 0; frame < kStep; ++frame) {
      auto gain = from + (to - from) * static_cast<double>(frame + 1) / kStep;
      auto sample = std::clamp(filtered[frame] * gain, -ceiling, ceiling);
      samples[frame * states_.size() + i] = static_cast<int32_t>(sample * INT32_MAX);
      auto volts = sample * machine_.fullVolts;
      state.predicted.step(volts * volts / speaker.coil.ohms, kFrame);
      state.sent.take(volts * volts, kPart);
    }
    state.gain = to;
    state.kept[played_ / kStep % kKept] = state.sent.value;
  }
  played_ += kStep;
}

void Protection::measured(std::span<const int16_t> samples) {
  auto channels = machine_.measuredChannels;
  for (size_t at = 0; on() && (at + channels <= samples.size()); at += channels) {
    for (size_t i = 0; i < states_.size(); ++i) {
      const auto &speaker = machine_.speakers[i];
      auto &state = states_[i];
      auto volts = samples[at + speaker.volts] / 32768.0 * machine_.measuredVolts;
      auto amps = samples[at + speaker.amps] / 32768.0 * machine_.measuredAmps;
      state.measured.step(volts * amps, kFrame);
      state.volts.take(volts * volts, kPart);
      state.amps.take(amps * amps, kPart);
      state.watts.take(volts * amps, kPart);
    }
    if (++heard_ % kStep == 0) {
      for (size_t i = 0; i < states_.size(); ++i) {
        compare(i);
      }
    }
  }
}

void Protection::lost(size_t frames) {
  heard_ += frames;
  for (size_t i = 0; i < states_.size(); ++i) {
    auto &state = states_[i];
    auto ohms = machine_.speakers[i].coil.ohms;
    state.measured.raise(state.predicted);

    // The means go on from what was sent, as those from before are of something else.
    state.volts.value = sentBy(state);
    state.amps.value = state.volts.value / (ohms * ohms);
    state.watts.value = state.volts.value / ohms;
  }
  doubt();
}

void Protection::compare(size_t speaker) {
  auto &state = states_[speaker];
  const auto &coil = machine_.speakers[speaker].coil;
  if (state.measured.hottest() > coil.limit + kAbove) {
    stop(speaker, "it is too hot");
    return;
  }

  // Measurements of what was not played yet are of something else, and of what was played long ago
  // there is nothing left to compare with.
  if ((heard_ > played_) || behind()) {
    doubt();
    return;
  }
  auto sent = sentBy(state);
  auto volts = state.volts.value;
  auto ohms = std::sqrt(volts / std::max(state.amps.value, 1e-12));
  auto likely = (ohms > coil.ohms * kLeastOhms) && (ohms < coil.ohms * kMostOhms);
  auto heard = sent > kQuiet;

  auto tooMuch = volts > kTooMuch * std::max(sent, kNoise);
  state.tooMuch = tooMuch ? state.tooMuch + 1 : 0;
  auto tooLittle =
      (heard && ((volts < sent / kTooLittle) || !likely)) || (state.watts.value < kNegative);
  state.tooLittle = tooLittle ? state.tooLittle + 1 : 0;
  if (state.tooMuch >= kTooMuchFor) {
    stop(speaker, "its amplifier gives it more than it was sent");
  } else if (state.tooLittle >= kTooLittleFor) {
    stop(speaker, "its measurements do not fit what it was sent");
  }

  if (heard) {
    auto fits = likely && (volts < sent * kFits) && (volts > sent / kFits);
    state.fits = fits ? state.fits + 1 : 0;
    state.verified = state.verified || (state.fits >= kFitsFor);
  }
}

Protection::Status Protection::status(size_t speaker) const {
  const auto &state = states_[speaker];
  return {state.predicted.hottest(), state.measured.hottest(), state.gain, state.verified};
}
} // namespace desktop::speakers
