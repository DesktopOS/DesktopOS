/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#include "cipher.h"

#include <string.h>

#if defined(__aarch64__)
#include <arm_neon.h>
#if !defined(__APPLE__)
#include <sys/auxv.h>
#endif
#define DESKTOP_AES_TARGET __attribute__((target("aes")))
#elif defined(__x86_64__)
#include <cpuid.h>
#include <wmmintrin.h>
#define DESKTOP_AES_TARGET __attribute__((target("aes,sse2")))
#else
#error "desktopfs's cipher needs AES instructions this architecture does not have"
#endif

namespace desktop::filesystem::desktopfs {
namespace {

// AES's round constants for the eight-word key schedule.
constexpr uint8_t kRoundConstants[7] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40};

// How many AES blocks of a data unit go through the rounds together, so the instructions of one
// overlap those of the others.
constexpr size_t kLanes = 4;

uint64_t load64(const uint8_t *at) {
  uint64_t value;
  memcpy(&value, at, sizeof(value));
  return value;
}

void store64(uint8_t *at, uint64_t value) { memcpy(at, &value, sizeof(value)); }

// The next tweak: multiplied by x in GF(2^128), little-endian, as IEEE 1619 does.
void advance(uint64_t &low, uint64_t &high) {
  auto carry = high >> 63;
  high = (high << 1) | (low >> 63);
  low = (low << 1) ^ (carry * 0x87);
}

void wipe(void *at, size_t length) {
  auto *bytes = static_cast<volatile uint8_t *>(at);
  for (size_t index = 0; index < length; ++index) {
    bytes[index] = 0;
  }
}

// FIPS 197's key expansion for a 256-bit key, with SubWord, the only part that would otherwise look
// up a table indexed by the key, done by the AES instruction.
template <typename SubWord>
void expand(const uint8_t key[32], uint8_t into[15][16], SubWord subWord) {
  uint8_t words[60][4];
  memcpy(words, key, 32);
  for (unsigned index = 8; index < 60; ++index) {
    uint8_t word[4];
    memcpy(word, words[index - 1], 4);
    if (!(index % 8)) {
      uint8_t rotated[4] = {word[1], word[2], word[3], word[0]};
      subWord(rotated);
      memcpy(word, rotated, 4);
      word[0] ^= kRoundConstants[index / 8 - 1];
    } else if ((index % 8) == 4) {
      subWord(word);
    }
    for (unsigned byte = 0; byte < 4; ++byte) {
      words[index][byte] = static_cast<uint8_t>(words[index - 8][byte] ^ word[byte]);
    }
  }
  memcpy(into, words, 15 * 16);
  wipe(words, sizeof(words));
}

#if defined(__aarch64__)

bool hasAes() {
#if defined(__APPLE__)
  // Every Apple processor this builds for has them.
  return true;
#else
  return (getauxval(AT_HWCAP) & (1u << 3)) != 0;
#endif
}

// With the four bytes in every column, ShiftRows moves nothing that differs, so the instruction's
// SubBytes is SubWord.
DESKTOP_AES_TARGET void subWord(uint8_t word[4]) {
  uint32_t value;
  memcpy(&value, word, 4);
  auto state = vaeseq_u8(vreinterpretq_u8_u32(vdupq_n_u32(value)), vdupq_n_u8(0));
  value = vgetq_lane_u32(vreinterpretq_u32_u8(state), 0);
  memcpy(word, &value, 4);
}

// The decryption round keys: the last encryption round key, then the others but the first with
// InvMixColumns applied, in reverse, then the first.
DESKTOP_AES_TARGET void invert(const uint8_t from[15][16], uint8_t into[15][16]) {
  vst1q_u8(into[0], vld1q_u8(from[14]));
  for (unsigned round = 1; round < 14; ++round) {
    vst1q_u8(into[round], vaesimcq_u8(vld1q_u8(from[14 - round])));
  }
  vst1q_u8(into[14], vld1q_u8(from[0]));
}

DESKTOP_AES_TARGET uint8x16_t encryptOne(const uint8_t keys[15][16], uint8x16_t state) {
  for (unsigned round = 0; round < 13; ++round) {
    state = vaesmcq_u8(vaeseq_u8(state, vld1q_u8(keys[round])));
  }
  return veorq_u8(vaeseq_u8(state, vld1q_u8(keys[13])), vld1q_u8(keys[14]));
}

DESKTOP_AES_TARGET void xts(const uint8_t keys[15][16], const uint8_t tweakKeys[15][16],
                            uint64_t number, uint8_t *data, bool decrypting) {
  uint8_t tweak[16] = {};
  store64(tweak, number);
  uint8_t encrypted[16];
  vst1q_u8(encrypted, encryptOne(tweakKeys, vld1q_u8(tweak)));
  auto low = load64(encrypted);
  auto high = load64(encrypted + 8);

  uint8x16_t rounds[15];
  for (unsigned round = 0; round < 15; ++round) {
    rounds[round] = vld1q_u8(keys[round]);
  }

  for (size_t at = 0; at < kCipherBlock; at += 16 * kLanes) {
    uint8x16_t tweaks[kLanes];
    uint8x16_t states[kLanes];
    for (size_t lane = 0; lane < kLanes; ++lane) {
      store64(tweak, low);
      store64(tweak + 8, high);
      tweaks[lane] = vld1q_u8(tweak);
      advance(low, high);
      states[lane] = veorq_u8(vld1q_u8(data + at + 16 * lane), tweaks[lane]);
    }

    if (decrypting) {
      for (unsigned round = 0; round < 13; ++round) {
        for (size_t lane = 0; lane < kLanes; ++lane) {
          states[lane] = vaesimcq_u8(vaesdq_u8(states[lane], rounds[round]));
        }
      }
      for (size_t lane = 0; lane < kLanes; ++lane) {
        states[lane] = veorq_u8(vaesdq_u8(states[lane], rounds[13]), rounds[14]);
      }
    } else {
      for (unsigned round = 0; round < 13; ++round) {
        for (size_t lane = 0; lane < kLanes; ++lane) {
          states[lane] = vaesmcq_u8(vaeseq_u8(states[lane], rounds[round]));
        }
      }
      for (size_t lane = 0; lane < kLanes; ++lane) {
        states[lane] = veorq_u8(vaeseq_u8(states[lane], rounds[13]), rounds[14]);
      }
    }

    for (size_t lane = 0; lane < kLanes; ++lane) {
      vst1q_u8(data + at + 16 * lane, veorq_u8(states[lane], tweaks[lane]));
    }
  }

  wipe(tweak, sizeof(tweak));
  wipe(encrypted, sizeof(encrypted));
}

#elif defined(__x86_64__)

bool hasAes() {
  unsigned eax = 0;
  unsigned ebx = 0;
  unsigned ecx = 0;
  unsigned edx = 0;
  return __get_cpuid(1, &eax, &ebx, &ecx, &edx) && (ecx & bit_AES);
}

// With the four bytes in every column, ShiftRows moves nothing that differs, so the instruction's
// SubBytes is SubWord.
DESKTOP_AES_TARGET void subWord(uint8_t word[4]) {
  int value;
  memcpy(&value, word, 4);
  auto state = _mm_aesenclast_si128(_mm_set1_epi32(value), _mm_setzero_si128());
  value = _mm_cvtsi128_si32(state);
  memcpy(word, &value, 4);
}

// The decryption round keys: the last encryption round key, then the others but the first with
// InvMixColumns applied, in reverse, then the first.
DESKTOP_AES_TARGET void invert(const uint8_t from[15][16], uint8_t into[15][16]) {
  auto load = [](const uint8_t *at) {
    return _mm_loadu_si128(reinterpret_cast<const __m128i *>(at));
  };
  auto store = [](uint8_t *at, __m128i value) {
    _mm_storeu_si128(reinterpret_cast<__m128i *>(at), value);
  };
  store(into[0], load(from[14]));
  for (unsigned round = 1; round < 14; ++round) {
    store(into[round], _mm_aesimc_si128(load(from[14 - round])));
  }
  store(into[14], load(from[0]));
}

DESKTOP_AES_TARGET __m128i encryptOne(const uint8_t keys[15][16], __m128i state) {
  auto key = [&](unsigned round) {
    return _mm_loadu_si128(reinterpret_cast<const __m128i *>(keys[round]));
  };
  state = _mm_xor_si128(state, key(0));
  for (unsigned round = 1; round < 14; ++round) {
    state = _mm_aesenc_si128(state, key(round));
  }
  return _mm_aesenclast_si128(state, key(14));
}

DESKTOP_AES_TARGET void xts(const uint8_t keys[15][16], const uint8_t tweakKeys[15][16],
                            uint64_t number, uint8_t *data, bool decrypting) {
  uint8_t tweak[16] = {};
  store64(tweak, number);
  uint8_t encrypted[16];
  _mm_storeu_si128(
      reinterpret_cast<__m128i *>(encrypted),
      encryptOne(tweakKeys, _mm_loadu_si128(reinterpret_cast<const __m128i *>(tweak))));
  auto low = load64(encrypted);
  auto high = load64(encrypted + 8);

  __m128i rounds[15];
  for (unsigned round = 0; round < 15; ++round) {
    rounds[round] = _mm_loadu_si128(reinterpret_cast<const __m128i *>(keys[round]));
  }

  for (size_t at = 0; at < kCipherBlock; at += 16 * kLanes) {
    __m128i tweaks[kLanes];
    __m128i states[kLanes];
    for (size_t lane = 0; lane < kLanes; ++lane) {
      tweaks[lane] = _mm_set_epi64x(static_cast<long long>(high), static_cast<long long>(low));
      advance(low, high);
      auto *block = reinterpret_cast<const __m128i *>(data + at + 16 * lane);
      states[lane] = _mm_xor_si128(_mm_loadu_si128(block), _mm_xor_si128(tweaks[lane], rounds[0]));
    }

    if (decrypting) {
      for (unsigned round = 1; round < 14; ++round) {
        for (size_t lane = 0; lane < kLanes; ++lane) {
          states[lane] = _mm_aesdec_si128(states[lane], rounds[round]);
        }
      }
      for (size_t lane = 0; lane < kLanes; ++lane) {
        states[lane] = _mm_aesdeclast_si128(states[lane], rounds[14]);
      }
    } else {
      for (unsigned round = 1; round < 14; ++round) {
        for (size_t lane = 0; lane < kLanes; ++lane) {
          states[lane] = _mm_aesenc_si128(states[lane], rounds[round]);
        }
      }
      for (size_t lane = 0; lane < kLanes; ++lane) {
        states[lane] = _mm_aesenclast_si128(states[lane], rounds[14]);
      }
    }

    for (size_t lane = 0; lane < kLanes; ++lane) {
      _mm_storeu_si128(reinterpret_cast<__m128i *>(data + at + 16 * lane),
                       _mm_xor_si128(states[lane], tweaks[lane]));
    }
  }

  wipe(tweak, sizeof(tweak));
  wipe(encrypted, sizeof(encrypted));
}

#endif
} // namespace

bool Cipher::available() { return hasAes(); }

bool Cipher::setKey(const uint8_t key[kCipherKeySize]) {
  clear();
  if (!available()) {
    return false;
  }

  expand(key, encrypting_, subWord);
  expand(key + 32, tweaking_, subWord);
  invert(encrypting_, decrypting_);
  keyed_ = true;
  return true;
}

void Cipher::encrypt(uint64_t block, uint8_t *data) const {
  xts(encrypting_, tweaking_, block, data, false);
}

void Cipher::decrypt(uint64_t block, uint8_t *data) const {
  xts(decrypting_, tweaking_, block, data, true);
}

void Cipher::clear() {
  wipe(encrypting_, sizeof(encrypting_));
  wipe(decrypting_, sizeof(decrypting_));
  wipe(tweaking_, sizeof(tweaking_));
  keyed_ = false;
}
} // namespace desktop::filesystem::desktopfs
