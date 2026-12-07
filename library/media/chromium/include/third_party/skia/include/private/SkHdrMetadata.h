// The HDR metadata Skia describes, which Chromium's parsers fill from streams' messages.
#pragma once
#include <cstdint>

struct SkColorSpacePrimaries {
  float fRX, fRY, fGX, fGY, fBX, fBY, fWX, fWY;
  bool operator==(const SkColorSpacePrimaries &) const = default;
};

namespace skhdr {
struct ContentLightLevelInformation {
  float fMaxCLL = 0;
  float fMaxFALL = 0;
  static ContentLightLevelInformation MakeUint16(uint16_t maxCLL, uint16_t maxFALL) {
    return {.fMaxCLL = float(maxCLL), .fMaxFALL = float(maxFALL)};
  }
  bool operator==(const ContentLightLevelInformation &) const = default;
};

struct MasteringDisplayColorVolume {
  SkColorSpacePrimaries fDisplayPrimaries = {0, 0, 0, 0, 0, 0, 0, 0};
  float fMaximumDisplayMasteringLuminance = 0;
  float fMinimumDisplayMasteringLuminance = 0;
  bool operator==(const MasteringDisplayColorVolume &) const = default;
};

struct AdaptiveGlobalToneMap {
  float fHdrReferenceWhite = 0;
  bool operator==(const AdaptiveGlobalToneMap &) const = default;
};
} // namespace skhdr
