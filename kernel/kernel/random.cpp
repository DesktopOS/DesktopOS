/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Random number generator
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/object.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/random.h>
#include <kernel/spinlock.h>

namespace desktop::kernel {
namespace {

constexpr size_t kKeySize = 32;
constexpr size_t kBlockSize = 64;
constexpr size_t kNonceSize = 12;
constexpr size_t kSeededBits = 256;

// Processor values initializeRandom requests: twice what seeding needs, so a processor that fails
// some requests still seeds the generator.
constexpr unsigned kProcessorSeedValues = 8;

// The two uses of the block function use different nonces, so a key mixed with input can never
// equal a key used to produce output.
constexpr uint8_t kOutputNonce[kNonceSize] = {};
constexpr uint8_t kMixNonce[kNonceSize] = {'m', 'i', 'x'};

// memset on a local that is never read again may be optimized away.
void wipe(void *memory, size_t length) {
  auto *bytes = static_cast<volatile uint8_t *>(memory);
  while (length--) {
    *bytes++ = 0;
  }
}

uint32_t load32(const uint8_t *bytes) {
  return uint32_t{bytes[0]} | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2]} << 16) |
         (uint32_t{bytes[3]} << 24);
}

void store32(uint8_t *bytes, uint32_t value) {
  bytes[0] = static_cast<uint8_t>(value);
  bytes[1] = static_cast<uint8_t>(value >> 8);
  bytes[2] = static_cast<uint8_t>(value >> 16);
  bytes[3] = static_cast<uint8_t>(value >> 24);
}

void quarterRound(uint32_t &a, uint32_t &b, uint32_t &c, uint32_t &d) {
  a += b;
  d = std::rotl(d ^ a, 16);
  c += d;
  b = std::rotl(b ^ c, 12);
  a += b;
  d = std::rotl(d ^ a, 8);
  c += d;
  b = std::rotl(b ^ c, 7);
}

// The ChaCha20 block function, RFC 8439 section 2.3.
void chachaBlock(const uint8_t *key, uint32_t counter, const uint8_t *nonce, uint8_t *out) {
  uint32_t input[16] = {0x61707865, 0x3320646e, 0x79622d32, 0x6b206574};
  for (size_t index = 0; index < 8; ++index) {
    input[4 + index] = load32(key + 4 * index);
  }

  input[12] = counter;
  for (size_t index = 0; index < 3; ++index) {
    input[13 + index] = load32(nonce + 4 * index);
  }

  uint32_t state[16];
  std::copy(std::begin(input), std::end(input), state);
  for (unsigned round = 0; round < 10; ++round) {
    quarterRound(state[0], state[4], state[8], state[12]);
    quarterRound(state[1], state[5], state[9], state[13]);
    quarterRound(state[2], state[6], state[10], state[14]);
    quarterRound(state[3], state[7], state[11], state[15]);
    quarterRound(state[0], state[5], state[10], state[15]);
    quarterRound(state[1], state[6], state[11], state[12]);
    quarterRound(state[2], state[7], state[8], state[13]);
    quarterRound(state[3], state[4], state[9], state[14]);
  }

  for (size_t index = 0; index < 16; ++index) {
    store32(out + 4 * index, state[index] + input[index]);
  }

  wipe(state, sizeof(state));
  wipe(input, sizeof(input));
}

// Signalled once, when the credited bits reach kSeededBits. No handle refers to it.
class SeededEvent : public Object {
public:
  SeededEvent() : Object(Wait::kSignalled, kSignalReady) {}
  ObjectType type() const override { return ObjectType::kNone; }
  void set() { signal(); }
};

// The key, which is the generator's entire state. Protected by KeyLock.
uint8_t Key[kKeySize];
Spinlock KeyLock{"random key"};

std::atomic<size_t> CreditedBits;
std::atomic<bool> Seeded;
boost::intrusive_ptr<SeededEvent> SeededSignal;

// XORs each chunk into the key and replaces the key with the block function of the result. A caller
// that knows its input but not the key learns nothing about the new key, so adding input can never
// make the generator more predictable.
void mixLocked(const uint8_t *data, size_t length) {
  uint8_t block[kBlockSize];

  while (length) {
    auto chunk = std::min(length, kKeySize);
    for (size_t index = 0; index < chunk; ++index) {
      Key[index] ^= data[index];
    }

    chachaBlock(Key, 0, kMixNonce, block);
    memcpy(Key, block, kKeySize);
    data += chunk;
    length -= chunk;
  }

  wipe(block, sizeof(block));
}

void mixClocks() {
  const uint64_t clocks[] = {getMonotonicTicks(), getRealtimeClock()};

  Spinlock::Region lock(KeyLock);
  mixLocked(reinterpret_cast<const uint8_t *>(clocks), sizeof(clocks));
}
} // namespace

void initializeRandom() {
  SeededSignal = new SeededEvent();
  mixClocks();

  unsigned taken = 0;
  for (unsigned attempt = 0; attempt < kProcessorSeedValues; ++attempt) {
    uint64_t value;
    if (!processorRandom(value)) {
      continue;
    }

    randomAdd(&value, sizeof(value), 8 * sizeof(value));
    wipe(&value, sizeof(value));
    ++taken;
  }

  DbgPrintf("Random: %u of %u values from the processor; %s", taken, kProcessorSeedValues,
            randomSeeded() ? "seeded" : "waiting for a source");
}

void randomAdd(const void *data, size_t length, size_t creditedBits) {
  {
    Spinlock::Region lock(KeyLock);
    mixLocked(static_cast<const uint8_t *>(data), length);
  }

  creditedBits = std::min(creditedBits, 8 * length);
  if (CreditedBits.fetch_add(creditedBits) + creditedBits < kSeededBits) {
    return;
  }

  bool expected = false;
  if (Seeded.compare_exchange_strong(expected, true) && SeededSignal) {
    SeededSignal->set();
  }
}

bool randomSeeded() { return Seeded.load(std::memory_order_relaxed); }

bool randomWaitSeeded(int64_t timeout) {
  if (randomSeeded()) {
    return true;
  }

  if (!timeout) {
    return false;
  }

  SeededSignal->wait(timeout);
  return randomSeeded();
}

// Fast key erasure: the first half of block zero replaces the key before anything is returned, so a
// later key compromise reveals nothing already handed out. The rest of the request is generated
// from the old key, outside the lock, on this stack.
void randomRead(void *buffer, size_t length) {
  auto *out = static_cast<uint8_t *>(buffer);
  uint8_t key[kKeySize];
  uint8_t block[kBlockSize];

  while (length) {
    {
      Spinlock::Region lock(KeyLock);
      memcpy(key, Key, kKeySize);
      chachaBlock(key, 0, kOutputNonce, block);
      memcpy(Key, block, kKeySize);
    }

    auto chunk = std::min(length, kBlockSize - kKeySize);
    memcpy(out, block + kKeySize, chunk);
    out += chunk;
    length -= chunk;

    // One key produces at most 2^32 blocks; longer requests are split across keys.
    for (uint32_t counter = 1; length && counter; ++counter) {
      chachaBlock(key, counter, kOutputNonce, block);
      chunk = std::min(length, kBlockSize);
      memcpy(out, block, chunk);
      out += chunk;
      length -= chunk;
    }
  }

  wipe(key, sizeof(key));
  wipe(block, sizeof(block));
}

extern "C" uintptr_t __stack_chk_guard;

// Not instrumented itself, and the value is read into a local first: a protected function that
// changed the guard, or called randomRead on it, would find its own canary stale on returning.
[[gnu::no_stack_protector]] void seedStackGuard() {
  uintptr_t guard;
  randomRead(&guard, sizeof(guard));
  __stack_chk_guard = guard;
}

#ifdef DBG
void randomSelfTest() {
  // RFC 8439 section 2.3.2.
  uint8_t key[kKeySize];
  for (size_t index = 0; index < kKeySize; ++index) {
    key[index] = static_cast<uint8_t>(index);
  }

  constexpr uint8_t nonce[kNonceSize] = {0, 0, 0, 0x09, 0, 0, 0, 0x4a, 0, 0, 0, 0};
  constexpr uint8_t expected[kBlockSize] = {
      0x10, 0xf1, 0xe7, 0xe4, 0xd1, 0x3b, 0x59, 0x15, 0x50, 0x0f, 0xdd, 0x1f, 0xa3,
      0x20, 0x71, 0xc4, 0xc7, 0xd1, 0xf4, 0xc7, 0x33, 0xc0, 0x68, 0x03, 0x04, 0x22,
      0xaa, 0x9a, 0xc3, 0xd4, 0x6c, 0x4e, 0xd2, 0x82, 0x64, 0x46, 0x07, 0x9f, 0xaa,
      0x09, 0x14, 0xc2, 0xd7, 0x05, 0xd9, 0x8b, 0x02, 0xa2, 0xb5, 0x12, 0x9c, 0xd1,
      0xde, 0x16, 0x4e, 0xb9, 0xcb, 0xd0, 0x83, 0xe8, 0xa2, 0x50, 0x3c, 0x4e};

  uint8_t block[kBlockSize];
  chachaBlock(key, 1, nonce, block);
  if (memcmp(block, expected, sizeof(block))) {
    panic("The ChaCha20 block function does not match RFC 8439");
  }

  uint8_t first[2 * kBlockSize];
  uint8_t second[sizeof(first)];
  randomRead(first, sizeof(first));
  randomRead(second, sizeof(second));
  if (!memcmp(first, second, sizeof(first))) {
    panic("Two reads from the random number generator returned the same bytes");
  }
}
#endif
} // namespace desktop::kernel
