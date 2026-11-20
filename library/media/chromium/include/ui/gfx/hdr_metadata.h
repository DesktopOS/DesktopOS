// Chromium's gfx::HDRMetadata: what a stream says of its light levels and the display it was
// mastered on.
#pragma once
#include <optional>
#include <third_party/skia/include/private/SkHdrMetadata.h>

namespace gfx {
struct HDRMetadata {
  std::optional<skhdr::ContentLightLevelInformation> cta_861_3;
  std::optional<skhdr::MasteringDisplayColorVolume> smpte_st_2086;

  void SetCLLI(const skhdr::ContentLightLevelInformation &clli) { cta_861_3 = clli; }
  void SetMDCV(const skhdr::MasteringDisplayColorVolume &mdcv) { smpte_st_2086 = mdcv; }
  void Reset() { *this = HDRMetadata(); }
  bool IsValid() const { return cta_861_3 || smpte_st_2086; }
  // Takes what `other` has.
  void MergeMetadataFrom(const HDRMetadata &other) {
    if (other.cta_861_3) {
      cta_861_3 = other.cta_861_3;
    }
    if (other.smpte_st_2086) {
      smpte_st_2086 = other.smpte_st_2086;
    }
  }
  bool operator==(const HDRMetadata &) const = default;
};
} // namespace gfx
