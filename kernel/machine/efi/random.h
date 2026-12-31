#pragma once
#include "efi.h"

namespace desktop::efi {

// A failed request may have partially filled the buffer. None of it may become a boot seed.
inline void clearRandomSeed(uint8_t *seed, uint64_t length) {
  auto *bytes = static_cast<volatile uint8_t *>(seed);
  for (uint64_t i = 0; i < length; ++i) {
    bytes[i] = 0;
  }
}

inline Status readRandomSeed(BootServices &boot, uint8_t *seed, uint64_t length) {
  clearRandomSeed(seed, length);
  RngProtocol *rng = nullptr;
  auto status = boot.locateProtocol(&kRngProtocol, nullptr, reinterpret_cast<void **>(&rng));
  if (status != kSuccess) {
    return status;
  }
  if (!rng || !rng->getRng) {
    return kDeviceError;
  }

  status = rng->getRng(rng, &kRngAlgorithmRaw, length, seed);
  if (status == kUnsupported) {
    clearRandomSeed(seed, length);
    status = rng->getRng(rng, nullptr, length, seed);
  }

  if (status == kSuccess) {
    bool allZero = true;
    bool allOnes = true;
    for (uint64_t i = 0; i < length; ++i) {
      allZero &= seed[i] == 0;
      allOnes &= seed[i] == 0xff;
    }
    // Reject known stuck-output patterns; this is not a statistical entropy test.
    if (!allZero && !allOnes) {
      return kSuccess;
    }
    status = kDeviceError;
  }

  clearRandomSeed(seed, length);
  return status;
}
} // namespace desktop::efi
