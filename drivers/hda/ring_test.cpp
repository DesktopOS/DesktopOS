#include "recording.h"
#include "ring.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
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
  constexpr uint32_t kLength = kBytes * Ring::kPeriods, kHeld = Recording::kHeld / 4;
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
            !taken[1].lost && taken[14].index == 36 % Ring::kPeriods,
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
} // namespace
int main() {
  record();
  Ring ring;
  ring.reset(4096);
  for (int i = 0; i < 8; ++i)
    check(ring.append(i, false) == i, "prebuffer order");
  std::vector<int> consumed;
  auto complete = [&](unsigned, int slot) { consumed.push_back(slot); };
  check(ring.advance(4095, 0, complete) && consumed.empty(), "partial period completed");
  check(ring.advance(3 * 4096, 0, complete), "coalesced position rejected");
  check(consumed == std::vector<int>({0, 1, 2}), "coalesced completions lost order");
  check(ring.append(8, true) == 8, "refill lost submission order");
  check(ring.advance(15 * 4096, 0, complete), "forward position rejected");
  check(!ring.lateFrames(), "a refill in time was late");
  check(ring.append(9, true) == 1, "starvation did not leave two guard periods");
  check(ring.lateFrames() == 8 * 1024, "starvation was not counted");
  consumed.clear();
  check(ring.advance(2 * 4096, 0, complete), "wrap rejected");
  check(consumed == std::vector<int>({-1, -1, 9}), "wrap replayed stale submissions");
  consumed.clear();
  check(ring.advance(16 * 4096, 0, complete), "position at the ring's end rejected");
  check(consumed == std::vector<int>({-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1}),
        "position at the ring's end was not its start");
  check(ring.advance(0, 0, complete) && consumed.size() == 14, "start after the end moved");
  check(!ring.advance(16 * 4096 + 4, 0, complete), "out-of-range position accepted");
  check(!ring.advance(UINT32_MAX, 0, complete), "invalid position accepted");
  ring.reset(512);
  for (int i = 0; i < 16; ++i)
    check(ring.append(i, false) == i, "initial ring capacity");
  check(ring.append(16, false) == -1, "overwrote an occupied period");
  consumed.clear();
  check(ring.advance(512, 0, complete), "first completion failed");
  check(ring.append(16, true) == 0, "completed period could not be reused");
  check(ring.latencyFrames() == 16 * 128, "latency accounting");
  ring.reset(512);
  for (unsigned turn = 0; turn < 1000; ++turn) {
    auto index = ring.append(static_cast<int>(turn), true);
    check(index >= 0, "steady playback exhausted ring");
    consumed.clear();
    check(ring.advance(((turn + 1) % 16) * 512, 0, complete), "steady position failed");
    check(consumed.size() == 1, "steady completion count");
    check(consumed[0] == (turn < 2 ? -1 : static_cast<int>(turn - 2)),
          "steady playback duplicated or reordered a submission");
  }
  // A late observation: the clock counts the wraps the position hides.
  ring.reset(512);
  for (int i = 0; i < 4; ++i)
    check(ring.append(i, false) == i, "prebuffer before a late observation");
  consumed.clear();
  check(ring.advance(4 * 512, 8192 + 4 * 512 + 100, complete), "late position rejected");
  check(consumed.size() == 20, "late observation lost a wrap");
  check(std::vector<int>(consumed.begin(), consumed.begin() + 5) ==
            std::vector<int>({0, 1, 2, 3, -1}),
        "late observation reordered submissions");
  check(ring.append(4, true) == 6, "refill after a late observation was not two periods ahead");
  check(ring.latencyFrames() == 3 * 128, "latency after a late observation");
  // Under half the ring, or where the position is nearer what the clock says, no wrap is added.
  consumed.clear();
  check(ring.advance(4 * 512, 4095, complete) && consumed.empty(), "a stall counted as a wrap");
  check(ring.advance(9 * 512, 4096 + 1024, complete) && consumed.size() == 5,
        "a position near the clock gained a wrap");
  puts("HDA cyclic stream accounting passed.");
}
