// The SHA-256 an undo file carries of the text it belongs to, in place of upstream's src/sha256.c,
// which descends from GPL code. Written from FIPS 180-4, sections 5 and 6.2. The results are the
// same, so undo files move between this Vim and any other. See
// ports/vim/README.md#what-is-left-out.
#include "vim.h"

// The first 32 bits of the fractional parts of the cube roots of the first 64 primes.
static const UINT32_T kRound[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

static UINT32_T rotated(UINT32_T value, int count) {
  return (value >> count) | (value << (32 - count));
}

// Takes one 64-byte block into the state.
static void takeBlock(UINT32_T state[8], const char_u *block) {
  UINT32_T schedule[64];
  for (int i = 0; i < 16; ++i) {
    const char_u *word = block + (4 * i);
    schedule[i] = ((UINT32_T)word[0] << 24) | ((UINT32_T)word[1] << 16) | ((UINT32_T)word[2] << 8) |
                  (UINT32_T)word[3];
  }
  for (int i = 16; i < 64; ++i) {
    UINT32_T early = schedule[i - 15];
    UINT32_T late = schedule[i - 2];
    schedule[i] = schedule[i - 16] + (rotated(early, 7) ^ rotated(early, 18) ^ (early >> 3)) +
                  schedule[i - 7] + (rotated(late, 17) ^ rotated(late, 19) ^ (late >> 10));
  }

  UINT32_T a = state[0], b = state[1], c = state[2], d = state[3];
  UINT32_T e = state[4], f = state[5], g = state[6], h = state[7];
  for (int i = 0; i < 64; ++i) {
    UINT32_T first = h + (rotated(e, 6) ^ rotated(e, 11) ^ rotated(e, 25)) + ((e & f) ^ (~e & g)) +
                     kRound[i] + schedule[i];
    UINT32_T second =
        (rotated(a, 2) ^ rotated(a, 13) ^ rotated(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
    h = g;
    g = f;
    f = e;
    e = d + first;
    d = c;
    c = b;
    b = a;
    a = first + second;
  }
  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
  state[5] += f;
  state[6] += g;
  state[7] += h;
}

// `total` is the bytes taken so far, as two words with the low one first, and `buffer` those of
// them after the last whole block.
void sha256_start(context_sha256_T *ctx) {
  static const UINT32_T kInitial[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                       0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  ctx->total[0] = ctx->total[1] = 0;
  mch_memmove(ctx->state, kInitial, sizeof(kInitial));
}

void sha256_update(context_sha256_T *ctx, char_u *input, UINT32_T length) {
  UINT32_T held = ctx->total[0] % 64;
  ctx->total[0] += length;
  if (ctx->total[0] < length) {
    ++ctx->total[1];
  }
  while (length > 0) {
    if ((held == 0) && (length >= 64)) {
      takeBlock(ctx->state, input);
      input += 64;
      length -= 64;
      continue;
    }
    UINT32_T take = (length < (64 - held)) ? length : (64 - held);
    mch_memmove(ctx->buffer + held, input, take);
    input += take;
    length -= take;
    held += take;
    if (held == 64) {
      takeBlock(ctx->state, ctx->buffer);
      held = 0;
    }
  }
}

void sha256_finish(context_sha256_T *ctx, char_u digest[32]) {
  UINT32_T high = (ctx->total[1] << 3) | (ctx->total[0] >> 29);
  UINT32_T low = ctx->total[0] << 3;
  UINT32_T held = ctx->total[0] % 64;
  char_u padding[72] = {0x80};
  UINT32_T length = ((held < 56) ? 56 : 120) - held;
  for (int i = 0; i < 4; ++i) {
    padding[length + i] = (char_u)(high >> (24 - (8 * i)));
    padding[length + 4 + i] = (char_u)(low >> (24 - (8 * i)));
  }
  sha256_update(ctx, padding, length + 8);
  for (int i = 0; i < 32; ++i) {
    digest[i] = (char_u)(ctx->state[i / 4] >> (24 - (8 * (i % 4))));
  }
}
