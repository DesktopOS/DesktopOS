#include "ring.h"
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace {
using desktop::hda::Ring;
static void check(bool condition, const char *message) {
  if (!condition) {
    fprintf(stderr, "HDA ring: %s\n", message);
    exit(1);
  }
}
} // namespace
int main() {
  Ring ring;
  ring.reset(4096);
  for (int i = 0; i < 8; ++i)
    check(ring.append(i, false) == i, "prebuffer order");
  std::vector<int> consumed;
  auto complete = [&](unsigned, int slot) { consumed.push_back(slot); };
  check(ring.advance(4095, complete) && consumed.empty(), "partial period completed");
  check(ring.advance(3 * 4096, complete), "coalesced position rejected");
  check(consumed == std::vector<int>({0, 1, 2}), "coalesced completions lost order");
  check(ring.append(8, true) == 8, "refill lost submission order");
  check(ring.advance(15 * 4096, complete), "forward position rejected");
  check(ring.append(9, true) == 1, "starvation did not leave two guard periods");
  consumed.clear();
  check(ring.advance(2 * 4096, complete), "wrap rejected");
  check(consumed == std::vector<int>({-1, -1, 9}), "wrap replayed stale submissions");
  consumed.clear();
  check(ring.advance(16 * 4096, complete), "position at the ring's end rejected");
  check(consumed == std::vector<int>({-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1}),
        "position at the ring's end was not its start");
  check(ring.advance(0, complete) && consumed.size() == 14, "start after the end moved");
  check(!ring.advance(16 * 4096 + 4, complete), "out-of-range position accepted");
  check(!ring.advance(UINT32_MAX, complete), "invalid position accepted");
  ring.reset(512);
  for (int i = 0; i < 16; ++i)
    check(ring.append(i, false) == i, "initial ring capacity");
  check(ring.append(16, false) == -1, "overwrote an occupied period");
  consumed.clear();
  check(ring.advance(512, complete), "first completion failed");
  check(ring.append(16, true) == 0, "completed period could not be reused");
  check(ring.latencyFrames() == 16 * 128, "latency accounting");
  ring.reset(512);
  for (unsigned turn = 0; turn < 1000; ++turn) {
    auto index = ring.append(static_cast<int>(turn), true);
    check(index >= 0, "steady playback exhausted ring");
    consumed.clear();
    check(ring.advance(((turn + 1) % 16) * 512, complete), "steady position failed");
    check(consumed.size() == 1, "steady completion count");
    check(consumed[0] == (turn < 2 ? -1 : static_cast<int>(turn - 2)),
          "steady playback duplicated or reordered a submission");
  }
  puts("HDA cyclic playback accounting passed.");
}
