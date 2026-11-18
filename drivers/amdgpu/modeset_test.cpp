/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU mode arithmetic tests
 *   Desktop Drivers
 **********************************************************/
#include "modeset.h"

#include <cstdio>

using namespace desktop;
using namespace desktop::amdgpu;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

// The laptop's panel and the Dell U2515H on its HDMI port, as their EDIDs describe them.
display::Timing panel() {
  display::Timing timing;
  timing.pixelClockKhz = 138'650;
  timing.width = 1920;
  timing.height = 1080;
  timing.horizontalTotal = 2080;
  timing.verticalTotal = 1111;
  timing.horizontalSyncOffset = 48;
  timing.horizontalSyncWidth = 32;
  timing.verticalSyncOffset = 3;
  timing.verticalSyncWidth = 5;
  return timing;
}

display::Timing monitor() {
  display::Timing timing;
  timing.pixelClockKhz = 241'500;
  timing.width = 2560;
  timing.height = 1440;
  timing.horizontalTotal = 2720;
  timing.verticalTotal = 1481;
  timing.horizontalSyncOffset = 48;
  timing.horizontalSyncWidth = 32;
  timing.verticalSyncOffset = 3;
  timing.verticalSyncWidth = 5;
  timing.horizontalSyncPositive = true;
  return timing;
}
} // namespace

int main() {
  check("the panel's display clock is the 141 MHz amdgpu set", displayClockFor(138'650) == 141);
  check("the monitor's display clock is the 246 MHz amdgpu asked for",
        displayClockFor(241'500) == 246);

  // What amdgpu wrote to OTG 1 and VTG 1 for the monitor in the console capture.
  auto lit = timingRegisters(monitor());
  check("the monitor's H_TOTAL matches the trace", lit.horizontalTotal == 0x00000a9f);
  check("its H_SYNC_A matches", lit.horizontalSync == 0x00200000);
  check("its H_BLANK_START_END matches", lit.horizontalBlank == 0x00700a70);
  check("its horizontal sync is positive", lit.horizontalSyncNegative == 0);
  check("its V_TOTAL matches", lit.verticalTotal == 0x000005c8);
  check("its V_SYNC_A matches", lit.verticalSync == 0x00050000);
  check("its V_BLANK_START_END matches", lit.verticalBlank == 0x002605c6);
  check("its vertical sync is negative", lit.verticalSyncNegative == 1);
  check("its VCOUNT_INIT matches VTG_CONTROL's", (lit.vcountInit << 15) == 0x02e30000);

  // And to OTG 0 for the panel, which firmware set the same.
  auto built = timingRegisters(panel());
  check("the panel's H_TOTAL matches", built.horizontalTotal == 0x0000081f);
  check("its H_BLANK_START_END matches", built.horizontalBlank == 0x007007f0);
  check("its horizontal sync is negative", built.horizontalSyncNegative == 1);
  check("its V_TOTAL matches", built.verticalTotal == 0x00000456);
  check("its V_BLANK_START_END matches", built.verticalBlank == 0x001c0454);
  check("its VCOUNT_INIT matches", (built.vcountInit << 15) == 0x022a0000);

  // And back: the panel's mode from what firmware left in OTG 0, and the monitor's from OTG 1.
  check("the panel's mode reads back from its registers",
        timingOf(built, panel().pixelClockKhz) == panel());
  check("the monitor's mode reads back from its registers",
        timingOf(lit, monitor().pixelClockKhz) == monitor());

  // What amdgpu wrote to the first DP stream encoder for the panel in the laptop trace.
  auto stream = dpStreamAttributes(panel());
  check("the panel's DP_PIXEL_FORMAT matches", stream.pixelFormat == 0x01000000);
  check("its DP_MSA_COLORIMETRY matches", stream.colorimetry == 0x20000000);
  check("its DP_MSA_MISC matches", stream.misc == 0);
  check("its DP_MSA_TIMING_PARAM1 matches", stream.timing[0] == 0x08200457);
  check("its DP_MSA_TIMING_PARAM2 matches", stream.timing[1] == 0x0070001c);
  check("its DP_MSA_TIMING_PARAM3 matches", stream.timing[2] == 0x80208005);
  check("its DP_MSA_TIMING_PARAM4 matches", stream.timing[3] == 0x07800438);
  // What amdgpu wrote to DP3's stream encoder for a Lenovo T32p-20 on the USB-C port at 3840x2160
  // and 60 Hz, in YCbCr 4:2:2 over two lanes at HBR2 (the 2026-11-18 capture's hotplug trace).
  display::Timing lenovo;
  lenovo.pixelClockKhz = 533'250;
  lenovo.width = 3840;
  lenovo.height = 2160;
  lenovo.horizontalTotal = 4000;
  lenovo.verticalTotal = 2222;
  lenovo.horizontalSyncOffset = 48;
  lenovo.horizontalSyncWidth = 32;
  lenovo.verticalSyncOffset = 3;
  lenovo.verticalSyncWidth = 5;
  lenovo.horizontalSyncPositive = true;
  auto subsampled = dpStreamAttributes(lenovo, dp::Encoding::kYcbcr422);
  check("the Lenovo's DP_PIXEL_FORMAT matches", subsampled.pixelFormat == 0x01000001);
  check("its DP_MSA_COLORIMETRY matches", subsampled.colorimetry == 0x3a000000);
  check("its DP_MSA_MISC matches", subsampled.misc == 0);
  check("its DP_MSA_TIMING_PARAM1 matches", subsampled.timing[0] == 0x0fa008ae);
  check("its DP_MSA_TIMING_PARAM2 matches", subsampled.timing[1] == 0x0070003b);
  check("its DP_MSA_TIMING_PARAM3 matches", subsampled.timing[2] == 0x00208005);
  check("its DP_MSA_TIMING_PARAM4 matches", subsampled.timing[3] == 0x0f000870);
  check("two lanes at HBR carry the panel", dp::Link{dp::kHbr, 2}.carries(panel()));
  check("one lane at RBR does not", !dp::Link{dp::kRbr, 1}.carries(panel()));

  // The AVI InfoFrame amdgpu wrote to DIG 1's first generic packet.
  auto frame = aviInfoFrame(monitor());
  constexpr uint32_t kPayload[8] = {0x80081e4f, 0, 0x000005ca, 0x00000aa1, 0, 0, 0, 0};
  check("the InfoFrame's header matches AFMT_GENERIC_HDR", frame.header == 0x000d0282);
  for (unsigned index = 0; index < 8; ++index) {
    char what[64];
    snprintf(what, sizeof(what), "AFMT_GENERIC_%u matches", index);
    check(what, frame.payload[index] == kPayload[index]);
  }

  if (failures) {
    printf("%d failed\n", failures);
    return 1;
  }
  printf("AMD GPU mode arithmetic: all passed\n");
  return 0;
}
