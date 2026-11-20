// What Chromium's media code asks of the platform.
#pragma once

namespace media {
// Whether the decoder reads VP9 streams of spatial layers made for video calls (k-SVC), which
// Chromium does on ChromeOS alone.
constexpr bool IsVp9kSVCHWDecodingEnabled() { return false; }
} // namespace media
