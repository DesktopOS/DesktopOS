#include "playback.h"
#include "recording.h"
#include "ring.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
using desktop::hda::Playback;
using desktop::hda::Recording;
using desktop::hda::Ring;
static void check(bool condition, const char *message) {
  if (!condition) {
    fprintf(stderr, "HDA ring: %s\n", message);
    exit(1);
  }
}
// A recording's periods of 480 frames, looked at as its stream moves.
void record() {
  constexpr uint32_t kFrames = 480, kBytes = kFrames * Recording::kFrameBytes;
  constexpr uint32_t kLength = kBytes * Recording::kPeriods, kHeld = Recording::kHeld / 4;
  Recording recording;
  struct Taken {
    unsigned index;
    uint64_t time, lost;
  };
  std::vector<Taken> taken;
  constexpr uint64_t kBegan = 1000000;
  uint32_t clock = 0xffff0000;
  recording.start(kBytes, clock, kBegan);
  // The stream has moved `frames` frames in all.
  auto look = [&](uint64_t frames) {
    taken.clear();
    return recording.look(static_cast<uint32_t>(frames * 4 % kLength),
                          clock + static_cast<uint32_t>(frames) * Recording::kTicksPerFrame,
                          kBegan + frames * 1000000 / 48000,
                          [&](unsigned index, uint64_t time, uint64_t lost) {
                            taken.push_back({index, time, lost});
                          });
  };
  check(!look(0) && taken.empty() && !recording.soon(), "a recording began with a period");
  check(!look(kHeld / 2) && taken.empty(), "a position within the FIFO counted as a wrap");
  check(!look(kFrames) && taken.empty() && recording.soon(),
        "a period was taken before it was all in memory");
  check(!look(kFrames + kHeld) && taken.size() == 1 && !taken[0].index && !taken[0].lost &&
            !recording.soon(),
        "a whole period was not taken");
  check(taken[0].time >= kBegan && taken[0].time < kBegan + 100, "a period's time is wrong");
  check(!look(4 * kFrames + kHeld) && taken.size() == 3 && taken[0].index == 1 &&
            taken[2].index == 3 && taken[1].time - taken[0].time == 10000,
        "coalesced periods were not taken in order");
  check(!look(18 * kFrames + kHeld) && taken.size() == 14 && taken[12].index == 0 && !taken[0].lost,
        "the ring's wrap lost a period");
  // Three periods more than the ring has: the newest fifteen are kept.
  check(!look(37 * kFrames + kHeld) && taken.size() == 15 && taken[0].lost == 4 * kFrames &&
            !taken[1].lost && taken[14].index == 36 % Recording::kPeriods,
        "a late look did not count what it lost");
  check(!look(37 * kFrames + kHeld + 1) && taken.empty(), "a period was taken twice");
  auto stopped = 37 * kFrames + kHeld + 1;
  check(recording.look(stopped * 4 % kLength, clock + stopped * Recording::kTicksPerFrame,
                       kBegan + stopped * 1000000ull / 48000 + Recording::kPatience,
                       [](unsigned, uint64_t, uint64_t) {}),
        "a stream that stopped was not noticed");
  check(recording.look(kLength + 4, clock, kBegan, [](unsigned, uint64_t, uint64_t) {}),
        "a position outside the ring was accepted");
}

// Submissions of `frames` frames, each filled with its number, played as the stream moves.
constexpr uint32_t kPeriod = Playback::kPeriodBytes;
struct Player {
  std::vector<uint8_t> memory = std::vector<uint8_t>(Playback::kBytes, 0xff);
  Playback playback;
  std::vector<int> completed;
  uint8_t number = 0;

  explicit Player(uint32_t fifo = 0) { playback.start(memory.data(), fifo); }
  bool submit(uint32_t frames, bool running) {
    std::array<uint8_t, 4096> samples;
    samples.fill(++number);
    return playback.submit(samples.data(), frames, number, running);
  }
  // The stream has moved `bytes` in all; `elapsed` says so too, or 0 where nothing was missed.
  std::optional<bool> look(uint64_t bytes, uint64_t elapsed = 0) {
    completed.clear();
    return playback.look(static_cast<uint32_t>(bytes % Playback::kBytes), elapsed,
                         [this](int slot) { completed.push_back(slot); });
  }
  uint8_t at(uint64_t bytes) const { return memory[bytes % Playback::kBytes]; }
};

void play() {
  constexpr uint64_t kLength = Playback::kBytes;
  {
    Player player;
    check(!player.at(0) && !player.at(kLength - 1), "a stream did not start silent");
    check(!player.playback.untilComplete() && !player.playback.latencyFrames(),
          "an empty stream had something to play");
    // Four of 1,024 frames, then two of 256.
    for (int i = 0; i < 4; ++i)
      check(player.submit(1024, false), "a submission before the start was refused");
    check(player.submit(256, false) && player.submit(256, false), "a short one was refused");
    check(player.playback.latencyFrames() == 4 * 1024 + 512 && !player.playback.lateFrames(),
          "what is queued was not counted");
    check(player.at(4096) == 2 && player.at(4 * 4096 + 1023) == 5 &&
              player.at(4 * 4096 + 1024) == 6,
          "submissions of different lengths do not follow each other");
    check(player.playback.untilComplete() == 1024u, "the first is not the next to complete");
    check(player.look(4092) == true && player.completed.empty(), "a submission completed early");
    check(player.playback.untilComplete() == 1u, "the frame left was not counted");
    check(!player.at(0) && player.at(4096 - kPeriod) == 1, "a period played was not cleared");
    check(player.look(4096 * 3) == true && player.completed == std::vector<int>({1, 2, 3}),
          "coalesced completions lost order");
    check(player.look(4096 * 3) == false && player.completed.empty(), "standing still moved");
    check(player.look(4096 * 4 + 1024) == true && player.completed == std::vector<int>({4, 5}),
          "a short submission did not complete by itself");
    // Two periods are left, which is as near as one may come.
    check(player.submit(256, true) && !player.playback.lateFrames(),
          "one just in time did not follow the last");
    check(player.at(4 * 4096 + 2048) == 7, "one just in time is not after the last");
  }
  {
    // One period left is too near: what comes starts after silence.
    Player player;
    check(player.submit(256, false) && player.look(kPeriod + 4) == true, "a start failed");
    check(player.submit(256, true) && player.playback.lateFrames() == 128,
          "a late submission was not counted");
    check(!player.at(2 * kPeriod) && player.at(3 * kPeriod) == 2, "it does not follow silence");
    check(player.look(kPeriod * 5) == true && player.completed == std::vector<int>({1, 2}),
          "a late submission did not complete");
    check(player.look(kPeriod * 20) == true && player.submit(128, true) &&
              player.playback.lateFrames() == (20 + 2 - 5) * 128,
          "a long silence was not counted");
  }
  {
    // A FIFO of more than a period keeps submissions further off, and an absurd one is not
    // believed.
    check(Player().playback.reserveFrames() == 256 &&
              Player(kPeriod).playback.reserveFrames() == 256,
          "a small FIFO's reserve is wrong");
    check(Player(kPeriod + 1).playback.reserveFrames() == 384, "a FIFO's reserve is wrong");
    check(Player(0x10000).playback.reserveFrames() == 640, "an absurd FIFO was believed");
    Player player(kPeriod * 2);
    check(player.submit(256, false) && player.look(4) == false && player.submit(128, true) &&
              player.playback.lateFrames() == 128,
          "a submission within the FIFO's reach followed the last");
  }
  {
    // The ring's whole length, and no more.
    Player player;
    for (int i = 0; i < 16; ++i)
      check(player.submit(1024, false), "the ring's length was refused");
    check(!player.submit(128, false), "a period still to play was written over");
    check(player.look(kPeriod) == true && player.submit(128, true) && !player.submit(128, true),
          "a period played could not be used again");
    check(player.playback.latencyFrames() == kLength / 4, "a full ring's latency is wrong");
    check(player.at(0) == 18, "a submission did not wrap around");
    check(!player.submit(0, true), "nothing was submitted");
  }
  {
    // Around the ring many times in submissions that straddle its end.
    Player player;
    uint64_t position = 0;
    for (int i = 0; i < 3; ++i)
      check(player.submit(384, false), "a start was refused");
    for (int turn = 0; turn < 1000; ++turn) {
      auto next = static_cast<uint8_t>(player.number - 2);
      check(player.at(position) == next && player.at(position + 384 * 4 - 1) == next,
            "what plays is not what was submitted");
      position += 384 * 4;
      check(player.look(position) == true && player.completed.size() == 1, "completion lost step");
      check(player.submit(384, true) && !player.playback.lateFrames(), "steady playback was late");
    }
  }
  {
    // A late observation: the clock counts the wraps the position hides.
    Player player;
    for (int i = 0; i < 4; ++i)
      check(player.submit(128, false), "a start was refused");
    check(player.look(4 * kPeriod, kLength + 4 * kPeriod + 100) == true &&
              player.completed == std::vector<int>({1, 2, 3, 4}) &&
              player.playback.total() == kLength + 4 * kPeriod,
          "a late observation lost a wrap");
    check(player.submit(128, true) && player.playback.lateFrames() == (128 + 2) * 128,
          "a late observation's silence was not counted");
    // Under half the ring, or where the position is nearer what the clock says, no wrap is added.
    check(player.look(4 * kPeriod, kLength / 2 - 1) == false, "a stall counted as a wrap");
    check(player.look(9 * kPeriod, kLength / 2 + 1024) == true &&
              player.playback.total() == kLength + 9 * kPeriod,
          "a position near the clock gained a wrap");
  }
  {
    Player player;
    check(player.submit(128, false) && player.look(kLength - 4) == true, "a move was refused");
    auto passed = [](int) {};
    check(player.playback.look(kLength, 0, passed) == true, "the ring's end was refused");
    check(player.playback.look(0, 0, passed) == false, "the ring's end was not its start");
    check(!player.playback.look(kLength + 4, 0, passed), "a position outside was accepted");
    check(!player.playback.look(UINT32_MAX, 0, passed), "an invalid position was accepted");
  }
}
} // namespace
int main() {
  record();
  play();
  puts("HDA cyclic stream accounting passed.");
}
