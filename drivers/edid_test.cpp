/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   EDID parsing tests
 *   Desktop Display Drivers
 **********************************************************/
#include <algorithm>
#include <cstdio>
#include <display/edid.h>
#include <vector>

#include "edid_dell.h"

using namespace desktop::display;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

const auto &kDell = fixtures::kDellU2515h;

void fixChecksum(std::vector<uint8_t> &bytes, size_t block) {
  uint8_t sum = 0;
  for (size_t index = 0; index < 127; ++index) {
    sum += bytes[block * 128 + index];
  }
  bytes[block * 128 + 127] = static_cast<uint8_t>(-sum);
}
} // namespace

int main() {
  auto dell = parseEdid(kDell);
  check("the Dell's EDID parses", dell.has_value());
  if (dell) {
    check("its manufacturer is Dell", dell->manufacturer == "DEL");
    check("its product code is d070", dell->product == 0xd070);
    check("its name is read", dell->name == "DELL U2515H");
    check("its serial text is read", dell->serialText == "TESTSERIAL01");
    check("its numeric serial is read", dell->serialNumber == 1);
    check("its identity uses the serial text", dell->identity() == "DEL-D070-TESTSERIAL01");
    check("its size is the preferred timing's millimeters",
          (dell->widthMillimeters == 553) && (dell->heightMillimeters == 311));

    // The base block's one detailed timing, then the extension's five.
    check("it has six detailed timings", dell->timings.size() == 6);
    if (!dell->timings.empty()) {
      // Linux's mode for it: "2560x1440": 60 241500 2560 2608 2640 2720 1440 1443 1448 1481 0x9.
      const auto &preferred = dell->timings.front();
      Timing expected{.pixelClockKhz = 241'500,
                      .width = 2560,
                      .height = 1440,
                      .horizontalTotal = 2720,
                      .verticalTotal = 1481,
                      .horizontalSyncOffset = 48,
                      .horizontalSyncWidth = 32,
                      .verticalSyncOffset = 3,
                      .verticalSyncWidth = 5,
                      .horizontalSyncPositive = true,
                      .verticalSyncPositive = false,
                      .interlaced = false,
                      .widthMillimeters = 553,
                      .heightMillimeters = 311};
      check("the preferred timing is the one Linux lit the Dell at", preferred == expected);
      // 241.5 MHz over 2720 by 1481 is 59.9505 Hz, which Linux rounds to 59.951.
      check("it refreshes at 59.950 Hz, rounded down", preferred.refreshMillihertz() == 59'950);
    }
    if (dell->timings.size() > 1) {
      const auto &second = dell->timings[1];
      check("the extension's first timing is 1920x1080 at 148.5 MHz",
            (second.width == 1920) && (second.height == 1080) &&
                (second.pixelClockKhz == 148'500) && (second.refreshMillihertz() == 60'000));
    }
  }

  // Its extension takes basic audio and lists two-channel LPCM at 32, 44.1 and 48 kHz in 16, 20 and
  // 24 bits, for front left and right speakers, with no latencies.
  if (dell) {
    const auto &audio = dell->audio;
    check("the Dell's extension is revision 3 and takes basic audio",
          audio.ctaRevision == 3 && audio.basic);
    check("the Dell lists one short audio descriptor, two-channel LPCM",
          audio.descriptors.size() == 1 &&
              audio.descriptors[0] == AudioDescriptor{{0x09, 0x07, 0x07}} &&
              audio.descriptors[0].format() == 1 && audio.descriptors[0].channels() == 2);
    check("the Dell's speakers are front left and right",
          audio.speakersGiven && audio.speakers == 0x01);
    check("the Dell gives no latencies", !audio.videoLatency && !audio.audioLatency);
  }

  // The Dell's HDMI 1.4 block is five bytes, which give no TMDS limit, and it has no HDMI Forum
  // block.
  check("the Dell names no TMDS limit and has no SCDC", dell && !dell->maxTmdsKhz && !dell->scdc);

  // An HDMI 2.0 display's extension, as the Dell's with its data blocks replaced by HDMI 1.4's
  // block giving 300 MHz and the HDMI Forum's giving 600 MHz with SCDC.
  {
    auto bytes = kDell;
    const uint8_t blocks[] = {0x67, 0x03, 0x0c, 0x00, 0x10, 0x00, 0x00, 0x3c,
                              0x67, 0xd8, 0x5d, 0xc4, 0x01, 0x78, 0x80, 0x00};
    std::fill(bytes.begin() + 128 + 4, bytes.begin() + 128 + 0x22, 0);
    std::copy(std::begin(blocks), std::end(blocks), bytes.begin() + 128 + 4);
    // The blocks end where they do, and the padding up to the descriptors is a zero-length block.
    fixChecksum(bytes, 1);
    auto forum = parseEdid(bytes);
    check("the HDMI Forum's block gives the TMDS limit and SCDC",
          forum && (forum->maxTmdsKhz == 600'000) && forum->scdc);
    check("an extension without audio blocks lists no descriptors or speakers",
          forum && forum->audio.descriptors.empty() && !forum->audio.speakersGiven);
    bytes[128 + 4 + 8] = 0x63;
    fixChecksum(bytes, 1);
    auto truncated = parseEdid(bytes);
    check("without it, HDMI 1.4's block gives the TMDS limit",
          truncated && (truncated->maxTmdsKhz == 300'000) && !truncated->scdc);
  }

  // Without the extension, as a display that sends only its base block.
  auto base = std::vector<uint8_t>(kDell.begin(), kDell.begin() + 128);
  auto alone = parseEdid(base);
  check("a base block alone parses", alone && (alone->timings.size() == 1));

  // The Dell's EDID 1.3 says it takes YCbCr 4:2:2 in its CTA extension only; EDID 1.4 says so in
  // the base block's feature byte.
  check("the Dell takes YCbCr 4:2:2", dell && dell->ycbcr422);
  check("its base block alone does not say so", alone && !alone->ycbcr422);
  auto fourteen = base;
  fourteen[19] = 4;
  fourteen[24] = 0x10;
  fixChecksum(fourteen, 0);
  auto featured = parseEdid(fourteen);
  check("an EDID 1.4 feature byte says YCbCr 4:2:2", featured && featured->ycbcr422);

  // An extension whose checksum fails is passed over, not the whole EDID.
  auto damaged = kDell;
  damaged[200] ^= 0xff;
  auto passed = parseEdid(damaged);
  check("a damaged extension is passed over", passed && (passed->timings.size() == 1));

  auto broken = kDell;
  broken[30] ^= 0xff;
  check("a damaged base block is refused", !parseEdid(broken));
  check("too few bytes are refused", !parseEdid(std::span(kDell).first(127)));
  auto headless = kDell;
  headless[0] = 0x01;
  fixChecksum(headless, 0);
  check("bytes without the header are refused", !parseEdid(headless));

  // No serial at all: the identity is the model, as for every head QEMU makes.
  auto anonymous = base;
  for (size_t index = 12; index < 16; ++index) {
    anonymous[index] = 0;
  }
  anonymous[75] = 0x10; // The serial descriptor becomes a dummy one.
  anonymous[126] = 0;
  fixChecksum(anonymous, 0);
  auto model = parseEdid(anonymous);
  check("a display without a serial parses", model.has_value());
  if (model) {
    check("and says it has none", !model->hasSerial() && model->serialText.empty());
    check("and is named by its model", model->identity() == "DEL-D070");
  }

  // A numeric serial alone is written in hexadecimal.
  auto numbered = anonymous;
  numbered[12] = 0x78;
  numbered[13] = 0x56;
  numbered[14] = 0x34;
  numbered[15] = 0x12;
  fixChecksum(numbered, 0);
  auto counted = parseEdid(numbered);
  check("a numeric serial names the display",
        counted && (counted->identity() == "DEL-D070-12345678"));

  // An aspect ratio rather than a size leaves the size unknown, and a timing whose millimeters
  // disagree with the base block's centimeters gives way to them.
  auto ratio = base;
  ratio[22] = 0;
  fixChecksum(ratio, 0);
  auto unknown = parseEdid(ratio);
  check("an aspect ratio leaves the size unknown",
        unknown && !unknown->widthMillimeters && !unknown->heightMillimeters);
  auto centimeters = base;
  centimeters[66] = 55;
  centimeters[67] = 31;
  centimeters[68] = 0;
  fixChecksum(centimeters, 0);
  auto rounded = parseEdid(centimeters);
  check("a timing giving centimeters leaves the base block's size",
        rounded && (rounded->widthMillimeters == 550) && (rounded->heightMillimeters == 310));

  if (failures) {
    printf("%d EDID check%s failed.\n", failures, failures == 1 ? "" : "s");
    return 1;
  }
  return 0;
}
