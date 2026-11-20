// The features of Chromium's media code that its decoders read, each as Chromium has it by default.
#pragma once
#include <base/feature_list.h>

namespace media {
// Whether a color space changing in a stream starts the decoder again with it.
inline constexpr base::Feature kAVDColorSpaceChanges(base::FEATURE_ENABLED_BY_DEFAULT);
// Whether H.264 and HEVC streams' headers are checked further.
inline constexpr base::Feature kExtendedVideoBitstreamValidation(base::FEATURE_ENABLED_BY_DEFAULT);
// Whether H.264 picture parameter sets in protected streams are parsed before their slices are
// decrypted, which Chromium does on ChromeOS alone.
inline constexpr base::Feature kVaapiEarlyPPSParsingForCENCv1(base::FEATURE_DISABLED_BY_DEFAULT);
} // namespace media
