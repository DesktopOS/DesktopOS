#pragma once
#include <cstdint>

namespace desktop::virtio_sound {
// Virtio 1.2 section 5.14. All fields are little-endian; both supported CPUs run little-endian.
constexpr uint32_t kPcmInfo = 0x100;
constexpr uint32_t kSetParams = 0x101;
constexpr uint32_t kPrepare = 0x102;
constexpr uint32_t kRelease = 0x103;
constexpr uint32_t kStart = 0x104;
constexpr uint32_t kStop = 0x105;
constexpr uint32_t kOk = 0x8000;
constexpr uint8_t kSigned16 = 5;
constexpr uint8_t kOutputDirection = 0, kInputDirection = 1;
constexpr uint32_t kRates[] = {5512,  8000,  11025, 16000, 22050,  32000,  44100,
                               48000, 64000, 88200, 96000, 176400, 192000, 384000};
struct Query {
  uint32_t code, start, count, size;
};
struct PcmInfo {
  uint32_t node, features;
  uint64_t formats, rates;
  uint8_t direction, channelsMin, channelsMax, padding[5];
};
struct Params {
  uint32_t code, stream, bufferBytes, periodBytes, features;
  uint8_t channels, format, rate, padding;
};
struct Command {
  uint32_t code, stream;
};
struct TransferStatus {
  uint32_t status, latencyBytes;
};
struct Event {
  uint32_t code, data;
};
static_assert(sizeof(Query) == 16 && sizeof(PcmInfo) == 32 && sizeof(Params) == 24);
static_assert(sizeof(Command) == 8 && sizeof(TransferStatus) == 8 && sizeof(Event) == 8);
} // namespace desktop::virtio_sound
