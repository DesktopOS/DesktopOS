/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Installed opus SDK fixture
 **********************************************************/
#include <math.h>
#include <opus.h>
#include <stdio.h>
#include <string.h>

enum { kRate = 48000, kChannels = 2, kFrame = 960, kFrames = 50 };

static int fail(const char *message) {
  fprintf(stderr, "OpusFixture: %s\n", message);
  return 1;
}

static float input[kFrame * kFrames * kChannels], output[kFrame * kFrames * kChannels];

/* A second of a 440 Hz tone, encoded at 64 kbit/s and decoded again, compared after the encoder's
 * delay; then a lost packet, which the decoder conceals. */
int main(void) {
  for (int i = 0; i < kFrame * kFrames; ++i) {
    float sample = 0.5f * sinf(2.0f * 3.14159265f * 440.0f * (float)i / kRate);
    input[i * 2] = sample;
    input[i * 2 + 1] = sample;
  }

  int error;
  OpusEncoder *encoder = opus_encoder_create(kRate, kChannels, OPUS_APPLICATION_AUDIO, &error);
  OpusDecoder *decoder = error == OPUS_OK ? opus_decoder_create(kRate, kChannels, &error) : NULL;
  if (!encoder || !decoder)
    return fail("creating the encoder and decoder");
  opus_int32 lookahead = 0;
  if (opus_encoder_ctl(encoder, OPUS_SET_BITRATE(64000)) != OPUS_OK ||
      opus_encoder_ctl(encoder, OPUS_GET_LOOKAHEAD(&lookahead)) != OPUS_OK)
    return fail("configuring the encoder");

  unsigned char packet[1500];
  for (int frame = 0; frame < kFrames; ++frame) {
    opus_int32 size = opus_encode_float(encoder, input + frame * kFrame * kChannels, kFrame, packet,
                                        sizeof(packet));
    if (size <= 0)
      return fail("encoding");
    if (opus_decode_float(decoder, packet, size, output + frame * kFrame * kChannels, kFrame, 0) !=
        kFrame)
      return fail("decoding");
  }

  /* The signal to noise ratio of the left channel, past the first frame. */
  double signal = 0, noise = 0;
  for (int i = kFrame; i < kFrame * kFrames - lookahead; ++i) {
    double wanted = input[i * 2], got = output[(i + lookahead) * 2];
    signal += wanted * wanted;
    noise += (wanted - got) * (wanted - got);
  }
  if (noise <= 0 || 10 * log10(signal / noise) < 15)
    return fail("the decoded tone is not the tone encoded");

  float concealed[kFrame * kChannels];
  if (opus_decode_float(decoder, NULL, 0, concealed, kFrame, 0) != kFrame)
    return fail("concealing a lost packet");

  opus_encoder_destroy(encoder);
  opus_decoder_destroy(decoder);
  printf("OpusFixture: %s, %.0f dB\n", opus_get_version_string(), 10 * log10(signal / noise));
  return 0;
}
