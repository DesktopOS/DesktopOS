// Adaptive global tone mapping from a stream's ITU-T T.35 messages, which the system does not use:
// it does no tone mapping.
#pragma once
#include <base/containers/span.h>
#include <cstdint>
#include <ui/gfx/hdr_metadata.h>

namespace media {
inline void SetAgtmFromT35WithCountryCode(gfx::HDRMetadata &, uint8_t, base::span<const uint8_t>) {}
inline void SetAgtmFromT35(gfx::HDRMetadata &, base::span<const uint8_t>) {}
} // namespace media
