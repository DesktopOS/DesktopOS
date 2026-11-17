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

using namespace desktop::display;

namespace {
int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

// A Dell U2515H's EDID as amdgpu read it over the laptop's HDMI port (drivers/amdgpu/README.md,
// The HDMI port), with both serial numbers replaced and the base block's checksum made again. The
// base block and one CTA-861 extension.
const std::vector<uint8_t> kDell = {
    0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x10, 0xac, 0x70, 0xd0, 0x01, 0x00, 0x00, 0x00,
    0x24, 0x1a, 0x01, 0x03, 0x80, 0x37, 0x1f, 0x78, 0xee, 0x44, 0x55, 0xa9, 0x55, 0x4d, 0x9d, 0x26,
    0x0f, 0x50, 0x54, 0xa5, 0x4b, 0x00, 0xb3, 0x00, 0xd1, 0x00, 0x71, 0x4f, 0xa9, 0x40, 0x81, 0x80,
    0x77, 0x80, 0x01, 0x01, 0x01, 0x01, 0x56, 0x5e, 0x00, 0xa0, 0xa0, 0xa0, 0x29, 0x50, 0x30, 0x20,
    0x35, 0x00, 0x29, 0x37, 0x21, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0xff, 0x00, 0x54, 0x45, 0x53,
    0x54, 0x53, 0x45, 0x52, 0x49, 0x41, 0x4c, 0x30, 0x31, 0x0a, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x44,
    0x45, 0x4c, 0x4c, 0x20, 0x55, 0x32, 0x35, 0x31, 0x35, 0x48, 0x0a, 0x20, 0x00, 0x00, 0x00, 0xfd,
    0x00, 0x38, 0x56, 0x1e, 0x71, 0x1e, 0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x01, 0xad,
    0x02, 0x03, 0x22, 0xf1, 0x4f, 0x10, 0x05, 0x04, 0x03, 0x02, 0x07, 0x16, 0x01, 0x14, 0x1f, 0x12,
    0x13, 0x20, 0x21, 0x22, 0x23, 0x09, 0x07, 0x07, 0x83, 0x01, 0x00, 0x00, 0x65, 0x03, 0x0c, 0x00,
    0x10, 0x00, 0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58, 0x2c, 0x25, 0x00, 0x29, 0x37,
    0x21, 0x00, 0x00, 0x1e, 0x01, 0x1d, 0x80, 0x18, 0x71, 0x1c, 0x16, 0x20, 0x58, 0x2c, 0x25, 0x00,
    0x29, 0x37, 0x21, 0x00, 0x00, 0x9e, 0x01, 0x1d, 0x00, 0x72, 0x51, 0xd0, 0x1e, 0x20, 0x6e, 0x28,
    0x55, 0x00, 0x29, 0x37, 0x21, 0x00, 0x00, 0x1e, 0x8c, 0x0a, 0xd0, 0x8a, 0x20, 0xe0, 0x2d, 0x10,
    0x10, 0x3e, 0x96, 0x00, 0x29, 0x37, 0x21, 0x00, 0x00, 0x18, 0x48, 0x3f, 0x00, 0xca, 0x80, 0x80,
    0x30, 0x40, 0x1a, 0x50, 0x13, 0x00, 0x29, 0x37, 0x21, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0xed,
};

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
