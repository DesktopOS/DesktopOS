// What Chromium's encoders keep with the pictures its decoders share with them, which nothing here
// reads, since the system's decoders encode nothing.
#pragma once

namespace media {
struct H264Metadata {};
struct Vp8Metadata {};
struct Vp9Metadata {};
struct SVCGenericMetadata {};
} // namespace media
