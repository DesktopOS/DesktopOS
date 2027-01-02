/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What keeps speakers from being damaged
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "heat.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

// Everything a speaker is given goes through this, which keeps from it what would burn its coil or
// move it too far, and watches what its amplifier says it got. It touches no hardware, so it is
// tested on the build machine. See drivers/speakers/README.md.
namespace desktop::speakers {
// Which sounds a speaker is for. Those for the same ones always play equally loud.
enum class Range { kLow, kHigh };
constexpr size_t kRanges = 2;

struct Speaker {
  const char *name;
  Range range;

  // Which of the two channels of stereo it plays.
  unsigned side;
  Coil coil;

  // Where in a frame of measurements its current and its voltage are.
  unsigned amps;
  unsigned volts;
};

struct Machine {
  std::span<const Speaker> speakers;

  // How hot it is around them at most, in degrees Celsius.
  double room;

  // What the amplifiers make of a sample at full scale, and what a measurement at full scale is.
  double fullVolts;
  double measuredVolts;
  double measuredAmps;
  unsigned measuredChannels;
};

// Two poles and two zeros, of which filters are made.
class Section {
public:
  static Section highPass(double hertz, double quality, double rate);
  static Section lowPass(double hertz, double quality, double rate);

  double take(double sample);
  void clear() { first_ = second_ = 0; }

private:
  double b0_ = 1, b1_ = 0, b2_ = 0, a1_ = 0, a2_ = 0;
  double first_ = 0, second_ = 0;
};

// Time is counted in frames that were played, so that nothing depends on when it is called.
class Protection {
public:
  // How many frames a second are played and measured.
  static constexpr uint32_t kRate = 48'000;

  // The speakers may just have been played to their limit, unless `cold`.
  Protection(const Machine &machine, bool cold);

  // Begins, with everything quiet, after the amplifiers have been off for this long. What was
  // learned of the measurements is forgotten.
  void begin(double secondsOff);

  // Makes of whole milliseconds of stereo what each speaker is to play: as many frames of a sample
  // for each, in the machine's order, at full scale of 32 bits. That has to be what is played, and
  // all of it.
  void play(std::span<const int16_t> stereo, std::span<int32_t> samples);

  // Takes frames of measurements, which begin where playing did and leave none out.
  void measured(std::span<const int16_t> samples);

  // So many frames of measurements were lost in between.
  void lost(size_t frames);

  // Whether the amplifiers may be on. Once it is false it stays so, with why in reason().
  bool on() const { return reason_.empty(); }
  const std::string &reason() const { return reason_; }

  // How a speaker is, for a log: how hot it is thought to be, how much quieter than it was given it
  // plays, as a factor, and whether its measurements have shown to be right.
  struct Status {
    double predicted;
    double measured;
    double gain;
    bool verified;
  };
  Status status(size_t speaker) const;

private:
  // The loudness changes over this many frames, a millisecond.
  static constexpr size_t kStep = kRate / 1000;

  // How much of what a speaker was sent is kept to compare with, in milliseconds.
  static constexpr size_t kKept = 512;

  // The mean of something over the last tenth of a second or so.
  struct Mean {
    double value = 0;
    void take(double next, double part) { value += (next - value) * part; }
  };

  struct State {
    State(const Machine &machine, const Speaker &speaker, double start);

    std::vector<Section> filter;
    Heat predicted;
    Heat measured;

    // What keeps its peaks under the ceiling, and the two as they were applied last.
    double limiter = 1;
    double gain = 0;

    Mean sent;
    std::array<double, kKept> kept{};
    Mean volts;
    Mean amps;
    Mean watts;

    // For how many milliseconds the measurements have fit what was sent, and have not.
    unsigned fits = 0;
    unsigned tooLittle = 0;
    unsigned tooMuch = 0;
    bool verified = false;
  };

  void playStep(const int16_t *stereo, int32_t *samples);
  void compare(size_t speaker);
  bool behind() const;
  double sentBy(const State &state) const;
  void doubt();
  void stop(size_t speaker, const char *why);

  Machine machine_;
  std::vector<State> states_;
  std::array<double, kRanges> level_{};

  // Frames played and measured since it began.
  uint64_t played_ = 0;
  uint64_t heard_ = 0;
  std::string reason_;
};
} // namespace desktop::speakers
