// Chromium's gfx::HDRMetadata: what a stream says of its light levels and the display it was
// mastered on.
#pragma once
#include <optional>
#include <third_party/skia/include/private/SkHdrMetadata.h>

namespace gfx {
struct HDRMetadata {
  std::optional<skhdr::ContentLightLevelInformation> cta_861_3;
  std::optional<skhdr::MasteringDisplayColorVolume> smpte_st_2086;
  // Set only by Chromium's tests: the system does no tone mapping (media/base/agtm.h).
  std::optional<skhdr::AdaptiveGlobalToneMap> agtm;

  void SetCLLI(const skhdr::ContentLightLevelInformation &clli) { cta_861_3 = clli; }
  void SetMDCV(const skhdr::MasteringDisplayColorVolume &mdcv) { smpte_st_2086 = mdcv; }
  void SetAgtm(const skhdr::AdaptiveGlobalToneMap &map) { agtm = map; }
  bool HasAgtm() const { return agtm.has_value(); }
  const skhdr::AdaptiveGlobalToneMap &GetAgtm() const { return *agtm; }
  void Reset() { *this = HDRMetadata(); }
  bool IsValid() const { return cta_861_3 || smpte_st_2086 || agtm; }
  // Takes what `other` has.
  void MergeMetadataFrom(const HDRMetadata &other) {
    if (other.cta_861_3) {
      cta_861_3 = other.cta_861_3;
    }
    if (other.smpte_st_2086) {
      smpte_st_2086 = other.smpte_st_2086;
    }
    if (other.agtm) {
      agtm = other.agtm;
    }
  }
  bool operator==(const HDRMetadata &) const = default;
};
} // namespace gfx
