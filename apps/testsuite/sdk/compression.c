/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Installed zstd and brotli SDK fixture
 **********************************************************/
#include <brotli/decode.h>
#include <brotli/encode.h>
#include <stdio.h>
#include <string.h>
#include <zdict.h>
#include <zstd.h>

static int fail(const char *message) {
  fprintf(stderr, "CompressionFixture: %s\n", message);
  return 1;
}

static unsigned char input[65536], packed[70000], output[65536];

static void fill(void) {
  for (size_t i = 0; i < sizeof(input); ++i)
    input[i] = (unsigned char)("compressible text "[i % 18] + (i / 4096));
}

/* One-shot and streaming round trips, multithreaded compression, a trained dictionary, and a
 * corrupt frame refused. */
static int zstd(void) {
  size_t size = ZSTD_compress(packed, sizeof(packed), input, sizeof(input), 19);
  if (ZSTD_isError(size) || size > sizeof(input) / 8)
    return fail("zstd compression");
  size_t decoded = ZSTD_decompress(output, sizeof(output), packed, size);
  if (ZSTD_isError(decoded) || decoded != sizeof(input) || memcmp(input, output, decoded))
    return fail("zstd round trip");

  ZSTD_CCtx *compressor = ZSTD_createCCtx();
  if (ZSTD_isError(ZSTD_CCtx_setParameter(compressor, ZSTD_c_nbWorkers, 2)))
    return fail("zstd has no worker threads");
  ZSTD_inBuffer in = {input, sizeof(input), 0};
  ZSTD_outBuffer out = {packed, sizeof(packed), 0};
  if (ZSTD_compressStream2(compressor, &out, &in, ZSTD_e_end) != 0)
    return fail("zstd streaming compression");
  ZSTD_freeCCtx(compressor);
  ZSTD_DCtx *decompressor = ZSTD_createDCtx();
  ZSTD_inBuffer back = {packed, out.pos, 0};
  ZSTD_outBuffer result = {output, sizeof(output), 0};
  size_t left = ZSTD_decompressStream(decompressor, &result, &back);
  ZSTD_freeDCtx(decompressor);
  if (left != 0 || result.pos != sizeof(input) || memcmp(input, output, result.pos))
    return fail("zstd streaming round trip");

  static char samples[2000][40];
  static size_t sample_sizes[2000];
  for (int i = 0; i < 2000; ++i)
    sample_sizes[i] = (size_t)snprintf(samples[i], sizeof(samples[i]),
                                       "{\"record\": %d, \"total\": %d}", i, i * 7);
  static unsigned char dictionary[2048];
  size_t dictionary_size =
      ZDICT_trainFromBuffer(dictionary, sizeof(dictionary), samples, sample_sizes, 2000);
  if (ZDICT_isError(dictionary_size))
    return fail("zstd dictionary training");
  ZSTD_CCtx *with_dictionary = ZSTD_createCCtx();
  ZSTD_DCtx *from_dictionary = ZSTD_createDCtx();
  size_t small = ZSTD_compress_usingDict(with_dictionary, packed, sizeof(packed), samples[7],
                                         sample_sizes[7], dictionary, dictionary_size, 3);
  size_t back_size = ZSTD_isError(small)
                         ? small
                         : ZSTD_decompress_usingDict(from_dictionary, output, sizeof(output),
                                                     packed, small, dictionary, dictionary_size);
  ZSTD_freeCCtx(with_dictionary);
  ZSTD_freeDCtx(from_dictionary);
  if (ZSTD_isError(back_size) || back_size != sample_sizes[7] ||
      memcmp(output, samples[7], back_size))
    return fail("zstd dictionary round trip");

  /* The frame from the first compression, which the dictionary round trip did not overwrite. */
  size = ZSTD_compress(packed, sizeof(packed), input, sizeof(input), 19);
  packed[size / 2] ^= 0x55;
  decoded = ZSTD_decompress(output, sizeof(output), packed, size);
  if (!ZSTD_isError(decoded) && decoded == sizeof(input) && !memcmp(input, output, decoded))
    return fail("zstd accepted a corrupt frame");
  return 0;
}

/* A round trip at the best quality and a corrupt stream refused. */
static int brotli(void) {
  size_t size = sizeof(packed);
  if (!BrotliEncoderCompress(BROTLI_MAX_QUALITY, BROTLI_DEFAULT_WINDOW, BROTLI_MODE_TEXT,
                             sizeof(input), input, &size, packed) ||
      size > sizeof(input) / 8)
    return fail("brotli compression");
  size_t decoded = sizeof(output);
  if (BrotliDecoderDecompress(size, packed, &decoded, output) != BROTLI_DECODER_RESULT_SUCCESS ||
      decoded != sizeof(input) || memcmp(input, output, decoded))
    return fail("brotli round trip");
  packed[size / 2] ^= 0x55;
  decoded = sizeof(output);
  if (BrotliDecoderDecompress(size, packed, &decoded, output) == BROTLI_DECODER_RESULT_SUCCESS &&
      decoded == sizeof(input) && !memcmp(input, output, decoded))
    return fail("brotli accepted a corrupt stream");
  return 0;
}

int main(void) {
  fill();
  if (zstd() || brotli())
    return 1;
  printf("CompressionFixture: zstd %s, brotli %u.%u.%u\n", ZSTD_versionString(),
         BrotliDecoderVersion() >> 24, (BrotliDecoderVersion() >> 12) & 0xfff,
         BrotliDecoderVersion() & 0xfff);
  return 0;
}
