// The limits Chromium's media code holds streams to that its decoders read.
#pragma once

namespace media::limits {
// The largest width or height, and number of pixels, of a picture.
inline constexpr int kMaxDimension = (1 << 15) - 1;
inline constexpr int kMaxCanvas = (1 << 29) - 1;
// How many pictures a decoder may hold beyond its references.
inline constexpr int kMaxVideoFrames = 4;
inline constexpr int kMaxSubsamplesPerBuffer = 65535;
} // namespace media::limits
