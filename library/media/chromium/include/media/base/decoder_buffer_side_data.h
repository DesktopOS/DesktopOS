// What Chromium carries with a buffer besides its bytes. The system's buffers carry nothing.
#pragma once
#include <cstdint>
#include <ui/gfx/hdr_metadata.h>
#include <vector>

namespace media {
struct DecoderBufferSideData {
  // The sizes of a VP9 superframe's spatial layers.
  std::vector<uint32_t> spatial_layers;
  // A handle to protected memory holding the stream.
  uint64_t secure_handle = 0;
  gfx::HDRMetadata hdr_metadata;
};
} // namespace media
