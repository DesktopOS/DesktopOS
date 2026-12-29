/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   DisplayPort link choice tests
 *   Desktop Drivers
 **********************************************************/
#include "dpcd.h"

#include <cstdio>
#include <vector>

using namespace desktop;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

display::Timing mode(uint32_t pixelClockKhz) {
  display::Timing timing;
  timing.pixelClockKhz = pixelClockKhz;
  return timing;
}

// The links the fallback tries after `first`, each failing with `result`, until it gives up or
// reaches `success`.
std::vector<dp::Link> fallbacks(dp::Link first, dp::Training result, dp::Link success = {}) {
  std::vector<dp::Link> tried{first};
  auto max = first;
  auto current = first;
  while ((current != success) && dp::fallBack(max, current, result)) {
    tried.push_back(current);
  }
  return tried;
}
} // namespace

int main() {
  // The laptop's panel: DPCD 1.1, two lanes at HBR, enhanced framing, 0.5% downspread and no
  // AUX handshake (README, The panel and its video BIOS).
  {
    const uint8_t bytes[16] = {0x11, 0x0a, 0x82, 0x41};
    auto caps = dp::Capabilities::from(bytes);
    check("the panel's DPCD revision", caps.revision() == 0x11);
    check("the panel's link", caps.max() == dp::Link{dp::kHbr, 2});
    check("the panel's enhanced framing", caps.enhancedFraming());
    check("the panel has no TPS3 or TPS4", !caps.tps3() && !caps.tps4());
    check("the panel takes downspread", caps.downspread());
    check("the panel is no branch device", !caps.branch());
  }

  // A DisplayPort 1.4 sink says HBR2 in the first field, for older sources, and HBR3 in the
  // extended one, which replaces it.
  {
    const uint8_t first[16] = {0x12, 0x14, 0xc4, 0x81, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x80};
    const uint8_t extended[16] = {0x14, 0x1e, 0xc4, 0x81};
    auto caps = dp::Capabilities::from(first, extended);
    check("the extended field's revision", caps.revision() == 0x14);
    check("the extended field's link", caps.max() == dp::Link{dp::kHbr3, 4});
    check("TPS3 and TPS4", caps.tps3() && caps.tps4());
    auto without = dp::Capabilities::from(first);
    check("the first field alone", without.max() == dp::Link{dp::kHbr2, 4});
    const uint8_t older[16] = {0x11, 0x1e, 0x84};
    check("an extended field older than the first is ignored",
          dp::Capabilities::from(first, older).max() == dp::Link{dp::kHbr2, 4});
  }

  // A branch device to HDMI, with its port's limit.
  {
    const uint8_t bytes[16] = {0x12, 0x14, 0x84, 0x01, 0, 0x15};
    auto caps = dp::Capabilities::from(bytes);
    check("a branch device", caps.branch());
    check("to HDMI or DVI", caps.downstreamType() == 2);
    check("with detailed capabilities", caps.detailedDownstream());
    const uint8_t hdmi[4] = {0x0b, 0x78};
    check("an HDMI port's 300 MHz", dp::downstreamTmdsLimitKhz(hdmi) == 300'000);
    check("and its 8 bits a color", !dp::downstreamDeepColor(hdmi));
    const uint8_t deep[4] = {0x0b, 0xf0, 0x02, 0x00};
    check("another's 12", dp::downstreamDeepColor(deep));
    const uint8_t display[4] = {0x08, 0x78};
    check("a DisplayPort port has no TMDS limit", dp::downstreamTmdsLimitKhz(display) == 0);
  }

  // What a link carries, and the slowest that carries a mode.
  {
    check("four lanes at HBR2 carry 3840x2160 at 60 Hz",
          dp::Link{dp::kHbr2, 4}.carries(mode(533'250)));
    check("two lanes at HBR2 do not", !dp::Link{dp::kHbr2, 2}.carries(mode(533'250)));
    check("two lanes at HBR2 carry 3840x2160 at 30 Hz",
          dp::Link{dp::kHbr2, 2}.carries(mode(262'750)));
    check("the slowest for 1920x1080 at 60 Hz is four lanes at RBR",
          dp::leastCarrying({dp::kHbr2, 4}, mode(148'500)) == dp::Link{dp::kRbr, 4});
    check("or two at HBR over a USB-C port's two lanes",
          dp::leastCarrying({dp::kHbr2, 2}, mode(148'500)) == dp::Link{dp::kHbr, 2});
    check("the slowest for the Dell's 2560x1440 is four lanes at HBR",
          dp::leastCarrying({dp::kHbr3, 4}, mode(241'500)) == dp::Link{dp::kHbr, 4});
    check("the slowest for 3840x2160 at 60 Hz is four lanes at HBR2",
          dp::leastCarrying({dp::kHbr3, 4}, mode(533'250)) == dp::Link{dp::kHbr2, 4});
    check("nothing over two lanes at HBR2 carries 3840x2160 at 60 Hz",
          !dp::leastCarrying({dp::kHbr2, 2}, mode(533'250)));
    check("4:2:2 halves the chroma: two lanes at HBR2 carry 3840x2160 at 60 Hz in it",
          dp::Link{dp::kHbr2, 2}.carries(mode(533'250), 16));
    check("a source's limit", dp::limit({dp::kHbr3, 4}, dp::kHbr2) == dp::Link{dp::kHbr2, 4});
    check("a sink's odd rate and lane count come down to ones training takes",
          dp::limit({0x0c, 3}, dp::kHbr3) == dp::Link{dp::kHbr, 2});
    check("a sink below RBR takes no link", dp::limit({0x05, 4}, dp::kHbr3) == dp::Link{});
  }

  // Falling back as amdgpu does. A USB-C port carrying two lanes of DisplayPort beside USB fails
  // clock recovery on lanes 2 and 3: the rate comes down to RBR first, then two lanes at the
  // fastest rate train.
  {
    auto tried = fallbacks({dp::kHbr2, 4}, dp::Training::kClockLanes23, {dp::kHbr2, 2});
    check("lanes 2 and 3 failing comes down to two lanes at HBR2",
          tried ==
              std::vector<dp::Link>{{dp::kHbr2, 4}, {dp::kHbr, 4}, {dp::kRbr, 4}, {dp::kHbr2, 2}});
    auto lane0 = fallbacks({dp::kHbr2, 4}, dp::Training::kClockLane0);
    check("lane 0 failing gives up at RBR",
          lane0 == std::vector<dp::Link>{{dp::kHbr2, 4}, {dp::kHbr, 4}, {dp::kRbr, 4}});
    auto equalization = fallbacks({dp::kHbr2, 4}, dp::Training::kEqualization);
    check("equalization failing drops lanes, then the rate",
          equalization == std::vector<dp::Link>{{dp::kHbr2, 4},
                                                {dp::kHbr2, 2},
                                                {dp::kHbr2, 1},
                                                {dp::kHbr, 4},
                                                {dp::kHbr, 2},
                                                {dp::kHbr, 1},
                                                {dp::kRbr, 4},
                                                {dp::kRbr, 2},
                                                {dp::kRbr, 1}});
    auto clock = fallbacks({dp::kHbr3, 2}, dp::Training::kEqualizationClock);
    check("equalization losing the clock drops the rate",
          clock ==
              std::vector<dp::Link>{{dp::kHbr3, 2}, {dp::kHbr2, 2}, {dp::kHbr, 2}, {dp::kRbr, 2}});
    dp::Link max{dp::kHbr2, 4};
    dp::Link current = max;
    check("a sink that went away is not tried again",
          !dp::fallBack(max, current, dp::Training::kAborted));
  }

  check("trainable links", dp::trainable({dp::kHbr2, 4}) && !dp::trainable({0x0c, 4}) &&
                               !dp::trainable({dp::kHbr, 3}));
  check("a link's description", dp::Link{dp::kHbr2, 4}.describe() == "4 lanes at HBR2");

  // What is left of the links after one that carries the mode fails.
  {
    const dp::Link all{dp::kHbr3, 4};
    check("lanes 2 and 3 failing leaves two lanes at any rate",
          dp::without(all, {dp::kHbr, 4}, dp::Training::kClockLanes23) == dp::Link{dp::kHbr3, 2});
    check("lane 1 failing leaves one",
          dp::without(all, {dp::kHbr, 4}, dp::Training::kClockLane1) == dp::Link{dp::kHbr3, 1});
    check("equalization failing leaves slower rates over every lane",
          dp::without(all, {dp::kHbr2, 2}, dp::Training::kEqualization) == dp::Link{dp::kHbr, 4});
    check("and at RBR fewer lanes",
          dp::without(all, {dp::kRbr, 4}, dp::Training::kEqualization) == dp::Link{dp::kRbr, 2});
    check("lane 0 failing at RBR leaves nothing",
          dp::without(all, {dp::kRbr, 1}, dp::Training::kClockLane0) == dp::Link{});
  }

  if (failures) {
    printf("%d DisplayPort link check(s) failed.\n", failures);
    return 1;
  }
  return 0;
}
