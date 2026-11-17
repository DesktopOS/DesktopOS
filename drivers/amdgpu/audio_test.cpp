/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU HDMI audio arithmetic tests
 *   Desktop Drivers
 **********************************************************/
#include "audio.h"

#include "edid_dell.h"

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

void checkValue(const char *what, uint32_t actual, uint32_t expected) {
  if (actual != expected) {
    printf("%s: %08x, not %08x\n", what, actual, expected);
    ++failures;
  }
}
} // namespace

int main() {
  // The Dell U2515H on the laptop's HDMI port at 2560x1440 and 59.95 Hz, for which amdgpu wrote
  // the values below (the console capture's probe trace, lines 30754-30960 and 31666-31673; see
  // HDMI audio in the README).
  auto edid = display::parseEdid(display::fixtures::kDellU2515h);
  check("the Dell's EDID parses", edid.has_value());
  if (!edid) {
    return 1;
  }
  auto sink = sinkAudio(*edid);
  check("the Dell takes audio", sink.has_value());
  if (!sink) {
    return 1;
  }
  check("the Dell lists one descriptor, two-channel LPCM",
        sink->descriptors.size() == 1 && sink->descriptors[0].format() == kFormatLpcm &&
            sink->descriptors[0].channels() == 2);
  display::Timing timing;
  timing.pixelClockKhz = 241500;
  timing.width = 2560;
  timing.height = 1440;
  timing.horizontalTotal = 2720;
  timing.verticalTotal = 1481;
  auto plan = planAudio(*sink, timing);

  // The endpoint: CHANNEL_SPEAKER read as 0x00001300 and written as 0x00011301, ACP_DATA left
  // clear, LPCM's descriptor and the rest empty but One Bit Audio's and DST's, which are not
  // written, high bit rate audio possible, no latencies, and the display's description.
  checkValue("the speaker allocation", plan.speakerAllocation, 0x01);
  check("no ACP support", !plan.supportsAi);
  for (unsigned index = 0; index < endpoint::kAudioDescriptors; ++index) {
    auto format = index + kFormatLpcm;
    if ((format == kFormatOneBit) || (format == kFormatDst)) {
      check("One Bit Audio's and DST's descriptors are not written", !plan.descriptors[index]);
      continue;
    }
    check("every other descriptor is written", plan.descriptors[index].has_value());
    checkValue("a descriptor", plan.descriptors[index].value_or(0),
               format == kFormatLpcm ? 0x07070701 : 0);
  }
  check("high bit rate audio fits", plan.hbrCapable);
  check("no latencies", !plan.videoLatency && !plan.audioLatency);
  const uint32_t sinkInfo[] = {0xd070ac10, 0x0000000c, 0x5558859e, 0x0d989449, 0x4c4c4544,
                               0x35325520, 0x00483531, 0x00000000, 0x00000000};
  for (unsigned index = 0; index < endpoint::kSinkInfos; ++index) {
    checkValue("a sink information register", plan.sinkInfo[index], sinkInfo[index]);
  }

  // The stream encoder: front left and right enabled, AFMT_AUDIO_PACKET_CONTROL2 0x00000300, and
  // HDMI's N for other clocks with the clock as CTS, HDMI_ACR_32_0 0x3af5c000 and HDMI_ACR_32_1
  // 0x00001000, 44.1 kHz's N 0x1880 and 48 kHz's 0x1800.
  checkValue("the channels", plan.channels, 0x03);
  checkValue("32 kHz's N", plan.at32.n, 0x1000);
  checkValue("44.1 kHz's N", plan.at44.n, 0x1880);
  checkValue("48 kHz's N", plan.at48.n, 0x1800);
  for (auto cts : {plan.at32.cts, plan.at44.cts, plan.at48.cts}) {
    checkValue("a CTS", cts << 12, 0x3af5c000);
  }

  // The DTO, DCCG_AUDIO_DTO0_PHASE 0x0003a980 and DCCG_AUDIO_DTO0_MODULE 0x0024d998.
  checkValue("the DTO's phase", plan.dtoPhase, 0x0003a980);
  checkValue("the DTO's module", plan.dtoModule, 0x0024d998);

  // A clock the table knows, 148.5 MHz, takes its N and CTS.
  timing.pixelClockKhz = 148500;
  auto table = planAudio(*sink, timing);
  check("148.5 MHz takes the table's values",
        table.at32.n == 4096 && table.at32.cts == 148500 && table.at44.n == 6272 &&
            table.at44.cts == 165000 && table.at48.n == 6144 && table.at48.cts == 148500);

  // A display whose extension takes basic audio and lists no LPCM is given basic audio's; one
  // that takes none, or whose extension is older than revision 3 and lists none, takes no audio.
  auto basic = *edid;
  basic.audio.descriptors.clear();
  auto basicSink = sinkAudio(basic);
  check("basic audio gives two-channel LPCM at 32 to 48 kHz in 16 bits",
        basicSink && basicSink->descriptors.size() == 1 &&
            basicSink->descriptors[0].bytes == std::array<uint8_t, 3>{0x09, 0x07, 0x01});
  basic.audio.basic = false;
  check("a display that lists no audio and takes no basic audio takes none", !sinkAudio(basic));
  auto older = *edid;
  older.audio.ctaRevision = 2;
  older.audio.basic = false;
  check("an extension before revision 3 gives no descriptors", !sinkAudio(older));

  // No speaker allocation is front left, right and center, which take three channels.
  auto unplaced = *edid;
  unplaced.audio.speakersGiven = false;
  auto unplacedSink = sinkAudio(unplaced);
  check("no speaker allocation is front left, right and center",
        unplacedSink && unplacedSink->speakers == 5 &&
            planAudio(*unplacedSink, timing).channels == 0x0b);

  // Blanking too short for eight channels at 192 kHz rules out high bit rate audio, and a small
  // mode's eight channels stop at 48 kHz.
  display::Timing small;
  small.pixelClockKhz = 25175;
  small.width = 640;
  small.height = 480;
  small.horizontalTotal = 800;
  small.verticalTotal = 525;
  check("640x480's blanking carries no high bit rate audio", !planAudio(*sink, small).hbrCapable);
  check("640x480's eight channels stop at 48 kHz", audio::carriedRates(small, 8, 0x7f) == 0x07);

  if (failures) {
    printf("%d AMD GPU HDMI audio checks failed.\n", failures);
    return 1;
  }
  printf("AMD GPU HDMI audio arithmetic matches amdgpu's.\n");
  return 0;
}
