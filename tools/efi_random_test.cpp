#include "../kernel/machine/pc/efi/random.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>

namespace desktop::efi {
namespace {
Status LocateStatus;
Status RawStatus;
Status DefaultStatus;
unsigned Calls;
uint8_t Pattern;
bool Vary;

Status getRng(RngProtocol *, const Guid *algorithm, uint64_t length, uint8_t *value) {
  ++Calls;
  if (algorithm) {
    assert(*algorithm == kRngAlgorithmRaw);
    assert(Calls == 1);
  } else {
    assert(RawStatus == kUnsupported && Calls == 2);
    for (uint64_t i = 0; i < length; ++i) {
      assert(value[i] == 0);
    }
  }
  for (uint64_t i = 0; i < length; ++i) {
    value[i] = static_cast<uint8_t>(Pattern + (Vary ? i : 0));
  }
  return algorithm ? RawStatus : DefaultStatus;
}

RngProtocol Rng{nullptr, getRng};

Status locate(const Guid *protocol, void *, void **result) {
  assert(*protocol == kRngProtocol);
  *result = &Rng;
  return LocateStatus;
}

void check(Status locateStatus, Status rawStatus, Status defaultStatus, uint8_t pattern, bool vary,
           Status expected, unsigned expectedCalls) {
  LocateStatus = locateStatus;
  RawStatus = rawStatus;
  DefaultStatus = defaultStatus;
  Pattern = pattern;
  Vary = vary;
  Calls = 0;

  BootServices boot{};
  boot.locateProtocol = locate;
  std::array<uint8_t, 32> seed;
  seed.fill(0xa5);
  assert(readRandomSeed(boot, seed.data(), seed.size()) == expected);
  assert(Calls == expectedCalls);
  if (expected != kSuccess) {
    assert(std::all_of(seed.begin(), seed.end(), [](uint8_t value) { return value == 0; }));
  } else {
    for (size_t i = 0; i < seed.size(); ++i) {
      assert(seed[i] == static_cast<uint8_t>(pattern + i));
    }
  }
}
} // namespace

void testRandomSeed() {
  check(kNotFound, kSuccess, kSuccess, 1, true, kNotFound, 0);
  check(kSuccess, kSuccess, kDeviceError, 1, true, kSuccess, 1);
  check(kSuccess, kUnsupported, kSuccess, 1, true, kSuccess, 2);
  check(kSuccess, kDeviceError, kSuccess, 1, true, kDeviceError, 1);
  check(kSuccess, kUnsupported, kDeviceError, 1, true, kDeviceError, 2);
  check(kSuccess, kSuccess, kSuccess, 0, false, kDeviceError, 1);
  check(kSuccess, kSuccess, kSuccess, 0xff, false, kDeviceError, 1);
  check(kSuccess, kUnsupported, kSuccess, 0xff, false, kDeviceError, 2);
}
} // namespace desktop::efi

int main() {
  desktop::efi::testRandomSeed();
  std::puts("EFI random seed tests passed.");
}
