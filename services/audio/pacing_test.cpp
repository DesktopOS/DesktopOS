/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Host tests of how far ahead the service mixes
 **********************************************************/
#include "pacing.h"
#include <cstdio>
#include <cstdlib>
#include <deque>

using desktop::audio::Pacing;

namespace {
void check(bool condition, const char *message) {
  if (!condition) {
    fprintf(stderr, "Audio pacing: %s\n", message);
    exit(1);
  }
}

// A program's stream, which keeps two of the periods the service told it of queued, in packets of
// one, and sends another `answers` frames after the service has finished with one.
struct Stream {
  uint32_t answers = 0, period = 0, ready = 0, taken = 0, ranOut = 0;
  std::deque<uint64_t> arrivals;

  void start(uint32_t frames) { *this = {answers, frames, 2 * frames, 0, ranOut, {}}; }
  void take(uint32_t frames, uint64_t now) {
    if (!period) {
      return;
    }
    ranOut += frames > ready;
    frames = std::min(frames, ready);
    ready -= frames;
    for (taken += frames; taken >= period; taken -= period) {
      arrivals.push_back(now + answers);
    }
  }
  void look(uint64_t now) {
    for (; !arrivals.empty() && now >= arrivals.front(); arrivals.pop_front()) {
      ready += period;
    }
  }
};

// A device that plays what the service gives it, a frame at a time, and hears of each submission as
// it ends, as the service does `held` frames later.
struct Machine {
  Stream music, game;
  Pacing pacing;
  Pacing::Device device;
  std::deque<uint32_t> pending;
  // Submissions that ended, which the service has yet to hear of.
  std::deque<uint32_t> ended;
  uint32_t queued = 0, played = 0, wakes = 0, gaps = 0, nearest = UINT32_MAX;
  uint64_t frame = 0, refillAt = 0;

  explicit Machine(const Pacing::Device &device) : device(device) { pacing.begin(device); }
  // Answers the end of a submission of `ended` frames, or starts playing.
  void refill(uint32_t ended = 0) {
    uint32_t mixed = 0;
    while (auto frames = pacing.next(queued, pending.empty() ? 0 : pending.front(), pending.size(),
                                     ended, mixed)) {
      mixed += frames;
      if (frame && queued - played < device.reserveFrames) {
        ++gaps;
        pacing.late();
      }
      pending.push_back(frames);
      queued += frames;
      music.take(frames, frame);
      game.take(frames, frame);
    }
  }
  // Plays `frames`, the service answering each completion `held` frames late.
  void run(uint32_t frames, uint32_t held) {
    for (uint32_t each = 0; each < frames; ++each, ++frame) {
      if (!ended.empty() && frame >= refillAt) {
        for (; !ended.empty(); ended.pop_front()) {
          refill(ended.front());
        }
      }
      music.look(frame);
      game.look(frame);
      nearest = std::min(nearest, queued - played);
      if (pending.empty()) {
        continue;
      }
      if (++played == pending.front()) {
        if (ended.empty()) {
          refillAt = frame + 1 + held;
        }
        ended.push_back(played);
        queued -= played;
        played = 0;
        pending.pop_front();
        ++wakes;
      }
    }
  }
  uint32_t left() const { return queued - played; }
};
} // namespace

int main() {
  constexpr Pacing::Device kHda{48000, 128, 1024, 8, 256};
  constexpr uint32_t kSecond = 48000;
  {
    Machine machine(kHda);
    machine.pacing.want(false);
    machine.refill();
    check(machine.queued == 4096 && machine.pending.size() == 4, "playback is not four periods");
    machine.run(kSecond, 480);
    check(!machine.gaps && machine.wakes <= 47, "playback woke more than it needs to");
  }
  {
    // An interactive stream comes and goes while music plays.
    Machine machine(kHda);
    machine.pacing.want(false);
    machine.refill();
    // Music answers within 10 ms, and the game within 3.
    machine.music.answers = 480;
    machine.game.answers = 144;
    machine.music.start(machine.pacing.period(false));
    machine.run(10 * 1024 + 300, 48);
    for (int turn = 0; turn < 20; ++turn) {
      machine.pacing.want(true);
      machine.game.start(machine.pacing.period(true));
      machine.nearest = UINT32_MAX;
      machine.run(4096 + 1024, 48);
      check(machine.nearest >= kHda.reserveFrames, "becoming interactive nearly ran out");
      check(machine.left() <= 768, "becoming interactive did not shorten the queue");
      machine.wakes = 0;
      machine.run(kSecond, 48);
      check(machine.wakes >= 187 && machine.wakes <= 188, "interactive periods are not 256 frames");
      machine.pacing.want(false);
      machine.game.period = 0;
      machine.nearest = UINT32_MAX;
      machine.run(4096 + 77 * turn, 48);
      check(machine.nearest >= kHda.reserveFrames, "becoming relaxed nearly ran out");
      check(machine.left() > 3 * 1024 - 256 && machine.queued <= 4096,
            "becoming relaxed did not lengthen the queue");
      check(machine.pending.size() <= kHda.buffers, "more buffers were used than there are");
      if (turn % 4 == 0) {
        machine.wakes = 0;
        machine.run(kSecond, 48);
        check(machine.wakes <= 47 && machine.queued + 1024 * machine.ended.size() == 4096,
              "playback did not settle again");
      }
    }
    check(!machine.gaps, "changing kinds left a gap");
    check(!machine.music.ranOut && !machine.game.ranOut,
          "changing kinds took more than a stream had");
  }
  {
    // Held up by 5 ms the shortest queue lasts, and by 7 ms it does once it has run out.
    Machine machine(kHda);
    machine.pacing.want(true);
    machine.refill();
    check(machine.queued == 768, "an interactive queue is not three periods");
    machine.run(kSecond, 240);
    check(!machine.gaps, "a delay of 5 ms left a gap");
    machine.run(kSecond, 336);
    check(machine.gaps == 1 && machine.pacing.ahead() == 1024,
          "a device that ran out did not get a period more, once");
    for (int each = 0; each < 100; ++each) {
      machine.pacing.late();
    }
    check(machine.pacing.ahead() <= 4096, "an interactive queue grew past the others'");
    machine.pacing.want(false);
    machine.pacing.want(true);
    check(machine.pacing.ahead() == 768, "what one game needed outlasted it");
  }
  {
    // Other rates and periods keep the same time, in whole periods, within a buffer.
    Pacing pacing;
    pacing.begin({96000, 1, 1024, 8, 768});
    check(pacing.period(true) == 512 && pacing.period(false) == 1024, "96 kHz is wrong");
    pacing.begin({44100, 1, 1024, 8, 353});
    check(pacing.period(true) == 236, "44.1 kHz is wrong");
    pacing.begin({48000, 480, 1024, 3, 0});
    check(pacing.period(true) == 480 && pacing.period(false) == 960, "a long period is wrong");
    pacing.begin({192000, 128, 1024, 8, 256});
    check(pacing.period(true) == 1024, "a period is longer than a buffer");
  }
  puts("Audio pacing passed.");
}
