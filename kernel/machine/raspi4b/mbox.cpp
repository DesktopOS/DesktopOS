#include "mbox.h"

#include <utility>

#include "mmio.h"

namespace desktop::kernel::machine::raspi4b {

namespace {

enum MboxRegs {
  kMboxBase = 0xb880,
  kMboxStatus = kMboxBase + 0x18,
  kMboxWrite = kMboxBase + 0x20,
};

enum StatusBits : uint32_t {
  kFull = 0x80000000,
};

enum class Channel {
  kProp = 8,
};

enum class PropTags {
  kEnd = 0,
  kGetArmMemory = 0x10005,
  kSetClkRate = 0x38002,
};

volatile uint32_t buffer[36] __attribute__((aligned(16)));

void call(Channel channel) {
  while (Mmio::read(kMboxStatus) & StatusBits::kFull)
    ;
  Mmio::write(kMboxWrite,
              (reinterpret_cast<uintptr_t>(&buffer) & 0xfffffff0) | std::to_underlying(channel));
}

} // namespace

void Mbox::getArmMemory(uint32_t &base, uint32_t &size) {
  int i = 1;
  buffer[i++] = 0; // Process request
  buffer[i++] = std::to_underlying(PropTags::kGetArmMemory);
  buffer[i++] = 2 * sizeof(buffer[0]); // Value buffer size
  buffer[i++] = 0;                     // Request
  buffer[i++] = 0;
  buffer[i++] = 0;
  buffer[i++] = std::to_underlying(PropTags::kEnd);
  buffer[0] = i * sizeof(buffer[0]); // Total buffer size
  call(Channel::kProp);
  base = buffer[5];
  size = buffer[6];
}

void Mbox::setClockRate(Clock clockId, uint32_t hz, uint32_t skipTurbo) {
  int i = 1;
  buffer[i++] = 0; // Process request
  buffer[i++] = std::to_underlying(PropTags::kSetClkRate);
  buffer[i++] = 3 * sizeof(buffer[0]); // Value buffer size
  buffer[i++] = 0;                     // Request
  buffer[i++] = std::to_underlying(clockId);
  buffer[i++] = hz;
  buffer[i++] = skipTurbo;
  buffer[i++] = std::to_underlying(PropTags::kEnd);
  buffer[0] = i * sizeof(buffer[0]); // Total buffer size
  call(Channel::kProp);
}

} // namespace desktop::kernel::machine::raspi4b