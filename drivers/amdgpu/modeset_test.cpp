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
  auto subsampled = dpStreamAttributes(lenovo, {{Encoding::kYcbcr422, 8}, std::nullopt, false});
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

  // HDR over DisplayPort: the depth in both the encoder's format and MISC0, and MISC1 leaving the
  // encoding and colorimetry to the VSC packet.
  display::color::HdrDisplay television{display::color::kDisplayP3, 743.3, 0.0203};
  auto deep = dpStreamAttributes(lenovo, {{Encoding::kRgb, 10}, television, false});
  check("RGB at 10 bits is a component depth of 2", deep.pixelFormat == 0x02000000);
  check("and MISC0's 10 bits a color", deep.colorimetry == 0x40000000);
  check("MISC1 names the VSC packet in HDR", deep.misc == 0x40);
  auto narrow = dpStreamAttributes(lenovo, {{Encoding::kYcbcr422, 8}, television, false});
  check("4:2:2 in HDR has no BT.709 colorimetry",
        (narrow.pixelFormat == 0x01000001) && (narrow.colorimetry == 0x20000000));

  // The bytes of a packet, as the registers hold them.
  auto byteOf = [](const InfoPacket &packet, size_t at) {
    return static_cast<uint8_t>(packet.payload[at / 4] >> (8 * (at % 4)));
  };
  auto wordOf = [&byteOf](const InfoPacket &packet, size_t at) {
    return byteOf(packet, at) | (byteOf(packet, at + 1) << 8);
  };
  auto sums = [&byteOf](const InfoPacket &packet) {
    auto sum = (packet.header & 0xff) + ((packet.header >> 8) & 0xff) + (packet.header >> 16);
    for (size_t at = 0; at < 32; ++at) {
      sum += byteOf(packet, at);
    }
    return (sum & 0xff) == 0;
  };
  auto bright = aviInfoFrame(monitor(), {{Encoding::kRgb, 10}, television, true});
  check("the AVI InfoFrame in HDR says BT.2020 RGB in the full range",
        (byteOf(bright, 2) == 0xc8) && (byteOf(bright, 3) == 0xe8) && sums(bright));
  auto unranged = aviInfoFrame(monitor(), {{Encoding::kRgb, 10}, television, false});
  check("and names no range to a display that takes none",
        (byteOf(unranged, 3) == 0xe0) && sums(unranged));

  auto metadata = hdrInfoFrame(television);
  check("the HDR InfoFrame's header", metadata.header == 0x001a0187);
  check("it sums to zero", sums(metadata));
  check("it says PQ, with metadata of type 1",
        (byteOf(metadata, 1) == 2) && (byteOf(metadata, 2) == 0));
  check("its red is Display P3's",
        (wordOf(metadata, 3) == 34000) && (wordOf(metadata, 5) == 16000));
  check("its white is D65", (wordOf(metadata, 15) == 15635) && (wordOf(metadata, 17) == 16450));
  check("its brightest is the display's", wordOf(metadata, 19) == 743);
  check("its darkest is in ten thousandths", wordOf(metadata, 21) == 203);
  check("its brightest pixel is too", wordOf(metadata, 23) == 743);
  check("its brightest frame is unknown", wordOf(metadata, 25) == 0);

  auto secondary = infoPacket(dp::hdrPacket(television));
  check("DisplayPort's HDR packet's header", secondary.header == 0x4c1d8700);
  check("it starts with the InfoFrame's version and length",
        (byteOf(secondary, 0) == 1) && (byteOf(secondary, 1) == 26));
  check("then carries the same metadata", (byteOf(secondary, 2) == 2) &&
                                              (wordOf(secondary, 4) == 34000) &&
                                              (wordOf(secondary, 20) == 743));
  auto vsc = infoPacket(dp::colorimetryPacket(10));
  check("the VSC packet's header", vsc.header == 0x13050700);
  check("it says RGB in BT.2020 at 10 bits", vsc.payload[4] == 0x00000206);
  check("and YCbCr 4:2:2 in the limited range at 8",
        infoPacket(dp::colorimetryPacket(8, true)).payload[4] == 0x00008127);

  // Deep color over HDMI: a character rate 5/4 of the pixel clock, within the sink's limit.
  auto at = [](uint32_t khz) {
    display::Timing timing;
    timing.pixelClockKhz = khz;
    return timing;
  };
  auto bitsOf = [](const std::optional<PixelFormat> &format) { return format ? format->bits : 0; };
  check("10 bits make 594 MHz of 475.2",
        tmdsCharacterKhz(475'200, {Encoding::kRgb, 10}) == 594'000);
  check("1920x1080 at 60 Hz goes at 10 bits within 300 MHz",
        bitsOf(tmdsFormatFor(at(148'500), 300'000, false, true)) == 10);
  check("and at 8 to a display without deep color",
        bitsOf(tmdsFormatFor(at(148'500), 300'000, false, false)) == 8);
  check("3840x2160 at 60 Hz goes at 8 within HDMI 2.0's 600 MHz",
        bitsOf(tmdsFormatFor(at(594'000), 600'000, true, true)) == 8);
  check("3840x2160 at 30 Hz at 10 bits needs SCDC",
        (bitsOf(tmdsFormatFor(at(297'000), 600'000, true, true)) == 10) &&
            (bitsOf(tmdsFormatFor(at(297'000), 600'000, false, true)) == 8));
  check("a mode past the limit goes in neither", !tmdsFormatFor(at(594'000), 300'000, true, true));

  if (failures) {
    printf("%d failed\n", failures);
    return 1;
  }
  printf("AMD GPU mode arithmetic: all passed\n");
  return 0;
}
