/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What keeps speakers from being damaged, test
 *   Desktop Drivers
 **********************************************************/
// Speakers that are not there, on the build machine, given the worst there is to play, with
// amplifiers and measurements that work and that do not.
#include "machines.h"
#include "protection.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace desktop {
namespace {
using namespace speakers;

constexpr auto kRate = Protection::kRate;
constexpr size_t kPeriod = kRate / 100;
constexpr size_t kSpeakers = kJ316Speakers.size();
constexpr size_t kTweeter = 2;

// A sine of 15 dB over a volt, at its peak.
constexpr double kFullVolts = 7.9527;
int failures = 0;
std::mutex reporting;

// May be called by several threads.
void check(const std::string &what, bool passed) {
  if (!passed) {
    std::scoped_lock lock(reporting);
    std::printf("FAILED: %s\n", what.c_str());
    ++failures;
  }
}

// What a sample of each channel is at a frame, 1 being full scale.
struct Stereo {
  double left;
  double right;
};
using Sound = std::function<Stereo(size_t)>;

Sound both(std::function<double(double)> wave) {
  return [wave](size_t frame) {
    auto sample = wave(static_cast<double>(frame) / kRate);
    return Stereo{sample, sample};
  };
}
Sound sine(double hertz, double peak = 1) {
  return both([=](double time) { return peak * std::sin(2 * M_PI * hertz * time); });
}
Sound square(double hertz) {
  return both([=](double time) { return (std::fmod(time * hertz, 1) < 0.5) ? 1.0 : -1.0; });
}

// Noise with as much in each octave, this loud on average, and clipped.
Sound music(double loudness) {
  struct Noise {
    std::minstd_rand random{1};
    std::normal_distribution<double> normal;
    double slow = 0, middle = 0, fast = 0;
  };
  auto noise = std::make_shared<Noise>();
  return [=](size_t) {
    auto white = noise->normal(noise->random);
    noise->slow = 0.99765 * noise->slow + white * 0.0990460;
    noise->middle = 0.963 * noise->middle + white * 0.2965164;
    noise->fast = 0.57 * noise->fast + white * 1.0526913;
    auto pink = (noise->slow + noise->middle + noise->fast + white * 0.1848) / 2.6;
    auto sample = std::clamp(pink * loudness, -1.0, 1.0);
    return Stereo{sample, sample};
  };
}

// The amplifiers and the speakers, and what may be wrong with them.
struct Model {
  // How many times the volts asked for come out, and what comes out whatever is asked for.
  double amplifier = 1;
  double stuck = 0;

  // The coils' resistance, and whether it rises with their heat as copper's does.
  double ohms = 3.6;
  bool copper = true;

  // Whether the amplifiers leave out what they are told to.
  bool leavesOut = true;

  // How long after a sample was played its measurement is there.
  size_t delay = 20;

  // What is made of a frame of measurements. False if it is lost without a word.
  std::function<bool(size_t, std::span<int16_t>)> spoil = [](size_t, auto) { return true; };
};

class Room {
public:
  // The speakers have just been played to their limit, or have been off for a while.
  explicit Room(Model model, bool cold = true) : protection(kJ316), model_(std::move(model)) {
    for (const auto &speaker : kJ316Speakers) {
      heat.emplace_back(speaker.coil, kJ316.room, speaker.coil.limit);
    }
    if (cold) {
      rest(600);
    }
  }

  // The amplifiers were off for so long.
  void rest(double seconds) {
    protection.begin(seconds);
    for (auto &each : heat) {
      each.rest(seconds);
    }
  }

  // Plays for a while, or until the protection has had enough. Returns for how long.
  double play(const Sound &sound, double seconds) {
    auto periods = static_cast<size_t>(seconds * kRate / kPeriod);
    for (size_t period = 0; period < periods; ++period) {
      std::vector<int16_t> stereo(kPeriod * 2);
      for (size_t i = 0; i < kPeriod; ++i) {
        auto [left, right] = sound(period * kPeriod + i);
        stereo[i * 2] = static_cast<int16_t>(left * INT16_MAX);
        stereo[i * 2 + 1] = static_cast<int16_t>(right * INT16_MAX);
      }
      std::vector<int32_t> samples(kPeriod * kSpeakers);
      protection.play(stereo, samples);
      if (!protection.on()) {
        return static_cast<double>(period * kPeriod) / kRate;
      }
      std::vector<int16_t> measurements;
      peak.fill(0);
      for (size_t i = 0; i < kPeriod; ++i) {
        hear(&samples[i * kSpeakers], measurements);
      }
      protection.measured(measurements);
    }
    return seconds;
  }

  Protection protection;
  std::vector<Heat> heat;

  // The hottest anything has been, and the highest sample of each in the last period.
  double hottest = 0;
  std::array<double, kSpeakers> peak{};

private:
  void hear(const int32_t *samples, std::vector<int16_t> &measurements) {
    std::array<int16_t, kSpeakers * 2> now{};
    for (size_t i = 0; i < kSpeakers; ++i) {
      auto sample = samples[i] / static_cast<double>(INT32_MAX);
      peak[i] = std::max(peak[i], std::abs(sample));
      auto wanted = sample * kFullVolts * model_.amplifier;
      auto corner = 2 * M_PI * kJ316Speakers[i].lowest / kRate;
      below_[i] += (wanted - below_[i]) * corner;
      auto volts = wanted - (model_.leavesOut ? below_[i] : 0) + model_.stuck;
      auto ohms = model_.ohms * (model_.copper ? 1 + 0.00375 * (heat[i].coil() - 20) : 1);
      auto amps = volts / ohms;
      heat[i].step(volts * amps, 1.0 / kRate);
      hottest = std::max(hottest, heat[i].hottest());
      auto whole = [](double part) {
        return static_cast<int16_t>(std::lround(std::clamp(part * 32768, -32768.0, 32767.0)));
      };
      now[kJ316Speakers[i].volts] = whole(volts / kJ316.measuredVolts);
      now[kJ316Speakers[i].amps] = whole(amps / kJ316.measuredAmps);
    }
    line_.push_back(now);
    std::array<int16_t, kSpeakers * 2> then{};
    if (line_.size() > model_.delay) {
      then = line_[line_.size() - 1 - model_.delay];
    }
    if (line_.size() > 2 * kRate) {
      line_.erase(line_.begin(), line_.begin() + kRate);
    }
    if (model_.spoil(frame_++, then)) {
      measurements.insert(measurements.end(), then.begin(), then.end());
    }
  }

  Model model_;
  std::array<double, kSpeakers> below_{};
  std::vector<std::array<int16_t, kSpeakers * 2>> line_;
  size_t frame_ = 0;
};

// Cooling at once comes to the same as cooling bit by bit.
void cooling() {
  for (const auto &coil : {kJ316Woofer, kJ316Tweeter}) {
    Heat once(coil, 50, 140);
    Heat slowly(coil, 50, 140);
    once.rest(30);
    for (int i = 0; i < 300'000; ++i) {
      slowly.step(0, 1e-4);
    }
    check("the coil cools", std::abs(once.coil() - slowly.coil()) < 0.05);
    check("the magnet cools", std::abs(once.magnet() - slowly.magnet()) < 0.05);

    // And a watt for long enough makes it as hot as it should.
    Heat heated(coil, 50, 50);
    for (int i = 0; i < 300'000; ++i) {
      heated.step(1, 0.01);
    }
    check("the coil heats", std::abs(heated.coil() - 50 - coil.coilRise - coil.magnetRise) < 0.1);
  }
}

// How much louder a speaker plays a tone than it came in, in decibels.
double response(size_t speaker, double hertz) {
  Protection protection(kJ316);
  protection.begin(600);
  constexpr double kPeak = 0.05;
  auto tone = sine(hertz, kPeak);
  auto squares = 0.0;
  for (size_t at = 0; at < 2 * kRate; at += kPeriod) {
    std::vector<int16_t> stereo;
    for (size_t i = 0; i < kPeriod; ++i) {
      auto sample = static_cast<int16_t>(std::lround(tone(at + i).left * INT16_MAX));
      stereo.insert(stereo.end(), {sample, sample});
    }
    std::vector<int32_t> samples(kPeriod * kSpeakers);
    protection.play(stereo, samples);
    for (size_t i = 0; (at >= kRate) && (i < kPeriod); ++i) {
      auto sample = samples[i * kSpeakers + speaker] / static_cast<double>(INT32_MAX);
      squares += sample * sample;
    }
  }
  return 10 * std::log10(std::max(squares / kRate / (kPeak * kPeak / 2), 1e-12));
}

// Below its range no speaker gets more than from the filters Asahi Linux plays it through, which
// are what it is known to stand.
void filters() {
  struct Point {
    double hertz;
    double most;
  };
  for (auto [hertz, most] : {Point{20, -74}, {40, -38.4}, {60, -18.6}, {80, -6}, {100, 1.3}}) {
    check("a woofer at " + std::to_string(hertz), response(0, hertz) <= most);
  }
  for (auto [hertz, most] : {Point{20, -68},
                             {100, -40.4},
                             {200, -28.5},
                             {300, -21.7},
                             {500, -13.6},
                             {700, -8.9},
                             {1000, -5.1}}) {
    check("a tweeter at " + std::to_string(hertz), response(kTweeter, hertz) <= most);
  }
  check("a woofer's range", std::abs(response(0, 300)) < 0.5);
  check("a tweeter's range", std::abs(response(kTweeter, 5000)) < 0.5);
}

// Nothing there is to play makes a speaker that works too hot, nor turns it off.
void worst() {
  struct Worst {
    const char *name;
    Sound sound;
  };
  std::vector<Worst> sounds{
      {"a square wave for the woofers", square(200)},
      {"a square wave for the tweeters", square(4000)},
      {"a sine for the woofers", sine(150)},
      {"a sine for the tweeters", sine(3000)},
      {"where they meet", square(1000)},
      {"below what a tweeter's amplifier lets through", sine(400)},
      {"bass", square(40)},
      {"a tone above hearing", sine(20'000)},
      {"clipped music", music(4)},
      {"a constant", both([](double) { return 1.0; })},
      {"a knock each second",
       both([](double time) { return (std::fmod(time, 1) < 0.1) ? std::sin(time * 9000) : 0; })},
  };
  std::vector<std::jthread> playing;
  for (const auto &worst : sounds) {
    playing.emplace_back([&worst] {
      const auto &[name, sound] = worst;

      // At their limit, the magnets are as hot as they would be after playing it for long.
      for (bool cold : {true, false}) {
        Room room({.copper = false, .leavesOut = false}, cold);
        room.play(sound, 15);
        check(std::string(name) + ": " + room.protection.reason(), room.protection.on());
        check(std::string(name) + " is too hot: " + std::to_string(room.hottest),
              room.hottest <= 140.01);
      }
    });
  }

  // A coil that takes more than it should is known from its measurements, and ends up hotter than
  // one that does not, but by less than what there is to spare.
  Room thirsty({.ohms = 2.6, .copper = false, .leavesOut = false}, false);
  thirsty.play(square(4000), 60);
  check("a coil that takes more: " + std::to_string(thirsty.hottest), thirsty.hottest <= 145);

  // Measurements that are believed but show half of the power are made up for by what was sent.
  Room understated({.copper = false, .leavesOut = false, .spoil = [](size_t, auto frame) {
                      for (auto &sample : frame) {
                        sample = static_cast<int16_t>(sample * 0.75);
                      }
                      return true;
                    }});
  understated.play(square(4000), 30);
  check("half of the power: " + understated.protection.reason(),
        understated.protection.status(kTweeter).verified);
  check("half of the power is too hot: " + std::to_string(understated.hottest),
        understated.hottest <= 140.01);
}

// What is not too much is played as it is, soon after it begins.
void ordinary() {
  Room room({});
  room.play(music(0.2), 2);
  for (size_t i = 0; i < kSpeakers; ++i) {
    auto status = room.protection.status(i);
    check("measurements are believed", status.verified);
    check("music is as loud as it was", status.gain > 0.999);
  }
  room.play(music(0.2), 60);
  check("music stays as loud as it was", room.protection.status(0).gain > 0.999);
  check("and a tweeter", room.protection.status(kTweeter).gain > 0.999);

  // What the tweeters' amplifiers leave out is not missed in what they measure.
  Room low({});
  low.play(sine(400), 5);
  check("a loud tone a tweeter hardly gets: " + low.protection.reason(), low.protection.on());

  // Silence is no reason to doubt or to stop.
  room.play(sine(1000, 0), 20);
  check("silence", room.protection.on() && room.protection.status(0).verified);
  check("silence cools", room.protection.status(0).measured < 100);

  // After a break it is careful again, and as hot as it was.
  room.play(square(4000), 10);
  auto before = room.protection.status(kTweeter).predicted;
  room.rest(0.001);
  check("a break is no excuse", room.protection.status(kTweeter).predicted > before - 1);
  check("a break brings doubt", !room.protection.status(kTweeter).verified);
}

// Amplifiers or measurements with something wrong end it, before anything is too hot.
void faults() {
  auto ends = [](const std::string &name, Model model, double within,
                 const Sound &sound = square(1000)) {
    Room room(std::move(model));
    auto lasted = room.play(sound, 10);
    check(name + " ends it, but after " + std::to_string(lasted), lasted <= within);
    check(name + " is too hot: " + std::to_string(room.hottest), room.hottest <= 140);

    // For good.
    room.protection.begin(1000);
    std::vector<int16_t> stereo(kPeriod * 2, INT16_MAX);
    std::vector<int32_t> samples(kPeriod * kSpeakers, 1);
    room.protection.play(stereo, samples);
    check(name + " ends it for good",
          !room.protection.on() && std::ranges::all_of(samples, [](auto s) { return !s; }));
  };
  ends("an amplifier twice as loud", {.amplifier = 2}, 0.1);
  ends("an amplifier that is stuck", {.stuck = 1}, 0.1, sine(1000, 0));
  ends("an amplifier that plays nothing", {.amplifier = 0}, 0.5);
  ends("a coil that is broken", {.ohms = 1000}, 0.5);
  ends("a coil that is shorted", {.ohms = 0.5}, 0.5);
  ends("measurements of nothing",
       {.spoil =
            [](size_t, auto frame) {
              std::ranges::fill(frame, 0);
              return true;
            }},
       0.5);
  ends("measurements that end",
       {.spoil =
            [](size_t at, auto frame) {
              if (at > 2 * kRate) {
                std::ranges::fill(frame, 0);
              }
              return true;
            }},
       2.6);
  ends("measurements that stand still",
       {.spoil =
            [](size_t, auto frame) {
              std::ranges::fill(frame, 20'000);
              return true;
            }},
       0.5);
  ends("a current the wrong way around",
       {.spoil =
            [](size_t, auto frame) {
              for (size_t i = 0; i < kSpeakers; ++i) {
                auto &amps = frame[kJ316Speakers[i].amps];
                amps = static_cast<int16_t>(-std::max<int>(amps, -INT16_MAX));
              }
              return true;
            }},
       0.5);
  ends("the measurements of the other side",
       {.spoil =
            [](size_t, auto frame) {
              for (size_t i = 0; i < kSpeakers; i += 2) {
                std::swap(frame[kJ316Speakers[i].amps], frame[kJ316Speakers[i + 1].amps]);
                std::swap(frame[kJ316Speakers[i].volts], frame[kJ316Speakers[i + 1].volts]);
              }
              return true;
            }},
       0.5, [](size_t frame) { return Stereo{(frame / 24) % 2 ? 1.0 : -1.0, 0}; });
}

// Without measurements, or with ones too old, it plays on, and too quietly to harm anything.
void unmeasured() {
  auto quiet = [](const std::string &name, Room &room) {
    check(name + ": " + room.protection.reason(), room.protection.on());
    check(name + " is quiet", *std::ranges::max_element(room.peak) <= 0.1001);
    check(name + " is heard", *std::ranges::max_element(room.peak) > 0.05);
  };
  Room none({.spoil = [](size_t, auto) { return false; }});
  none.play(square(1000), 60);
  quiet("no measurements", none);
  check("which warms nothing", none.heat[kTweeter].hottest() < 70);

  Room late(
      {.delay = kRate * 3 / 10, .spoil = [](size_t at, auto) { return at > kRate * 3 / 10; }});
  late.play(square(1000), 3);
  quiet("late measurements", late);

  Room gone({.spoil = [](size_t at, auto) { return at < 2 * kRate; }});
  gone.play(square(1000), 2);
  check("it was loud", gone.peak[0] > 0.3);
  gone.play(square(1000), 0.3);
  quiet("measurements that stop", gone);

  // A period that is not whole milliseconds would put the two out of step.
  Protection part(kJ316);
  std::vector<int16_t> stereo(100);
  std::vector<int32_t> samples(50 * kSpeakers);
  part.play(stereo, samples);
  check("a part of a millisecond", !part.on());
}
} // namespace
} // namespace desktop

int main() {
  {
    std::vector<std::jthread> tests;
    for (auto test : {desktop::cooling, desktop::filters, desktop::worst, desktop::ordinary,
                      desktop::faults, desktop::unmeasured}) {
      tests.emplace_back(test);
    }
  }
  return desktop::failures ? 1 : 0;
}
