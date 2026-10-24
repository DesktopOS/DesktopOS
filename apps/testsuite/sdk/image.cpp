/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Installed libwebp, libavif and dav1d SDK fixture
 **********************************************************/
#include "include/codec/SkCodec.h"
#include "include/core/SkBitmap.h"
#include "include/core/SkData.h"
#include <algorithm>
#include <avif/avif.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dav1d/dav1d.h>
#include <vector>
#include <webp/decode.h>
#include <webp/demux.h>
#include <webp/encode.h>
#include <webp/mux.h>

// upstream libavif's test images, installed beside the program: a white pixel, and five frames of
// 150 by 150 pixels.
static constexpr const char *kWhitePixel = "/User/Apps/ImageFixture/white_1x1.avif";
static constexpr const char *kAnimated = "/User/Apps/ImageFixture/colors-animated-8bpc.avif";

static int fail(const char *message) {
  std::fprintf(stderr, "ImageFixture: %s\n", message);
  return 1;
}

static std::vector<uint8_t> readFile(const char *path) {
  std::vector<uint8_t> bytes;
  if (FILE *file = std::fopen(path, "rb")) {
    uint8_t chunk[4096];
    size_t got;
    while ((got = std::fread(chunk, 1, sizeof(chunk), file)) > 0) {
      bytes.insert(bytes.end(), chunk, chunk + got);
    }
    std::fclose(file);
  }
  return bytes;
}

static constexpr int kSize = 64;

// An opaque gradient, which a lossy encoder keeps close and a lossless one exactly.
static std::vector<uint8_t> gradient(int shift) {
  std::vector<uint8_t> pixels(kSize * kSize * 4);
  for (int y = 0; y < kSize; ++y) {
    for (int x = 0; x < kSize; ++x) {
      uint8_t *pixel = &pixels[(y * kSize + x) * 4];
      pixel[0] = static_cast<uint8_t>(x * 4 + shift);
      pixel[1] = static_cast<uint8_t>(y * 4);
      pixel[2] = static_cast<uint8_t>((x + y) * 2);
      pixel[3] = 255;
    }
  }
  return pixels;
}

// Decodes `bytes` through Skia's codecs as unpremultiplied RGBA, with its frame count.
static bool decodeWithSkia(const uint8_t *bytes, size_t size, SkBitmap &bitmap, int &frames) {
  auto codec = SkCodec::MakeFromData(SkData::MakeWithCopy(bytes, size));
  if (!codec) {
    return false;
  }
  frames = codec->getFrameCount();
  auto info =
      codec->getInfo().makeColorType(kRGBA_8888_SkColorType).makeAlphaType(kUnpremul_SkAlphaType);
  return bitmap.tryAllocPixels(info) &&
         codec->getPixels(info, bitmap.getPixels(), bitmap.rowBytes()) == SkCodec::kSuccess;
}

static int webp() {
  auto pixels = gradient(0);

  uint8_t *lossless = nullptr;
  size_t losslessSize = WebPEncodeLosslessRGBA(pixels.data(), kSize, kSize, kSize * 4, &lossless);
  int width = 0, height = 0;
  uint8_t *decoded =
      losslessSize ? WebPDecodeRGBA(lossless, losslessSize, &width, &height) : nullptr;
  bool exact = decoded && width == kSize && height == kSize &&
               !std::memcmp(decoded, pixels.data(), pixels.size());
  WebPFree(decoded);
  if (!exact) {
    WebPFree(lossless);
    return fail("lossless WebP round trip");
  }
  SkBitmap bitmap;
  int frames = 0;
  bool skia = decodeWithSkia(lossless, losslessSize, bitmap, frames) && bitmap.width() == kSize &&
              frames == 1 && !std::memcmp(bitmap.getPixels(), pixels.data(), pixels.size());
  WebPFree(lossless);
  if (!skia) {
    return fail("Skia's WebP decoding");
  }

  uint8_t *lossy = nullptr;
  size_t lossySize = WebPEncodeRGBA(pixels.data(), kSize, kSize, kSize * 4, 90, &lossy);
  decoded = lossySize ? WebPDecodeRGBA(lossy, lossySize, &width, &height) : nullptr;
  int worst = decoded ? 0 : 256;
  for (size_t i = 0; decoded && i < pixels.size(); ++i) {
    worst = std::max(worst, std::abs(decoded[i] - pixels[i]));
  }
  WebPFree(decoded);
  WebPFree(lossy);
  if (worst > 24) {
    return fail("lossy WebP round trip");
  }

  // Three frames through the mux library's animation encoder and the demux library's decoder.
  WebPAnimEncoderOptions encoderOptions;
  WebPConfig config;
  if (!WebPAnimEncoderOptionsInit(&encoderOptions) || !WebPConfigInit(&config)) {
    return fail("WebP animation options");
  }
  config.lossless = 1;
  WebPAnimEncoder *encoder = WebPAnimEncoderNew(kSize, kSize, &encoderOptions);
  int timestamp = 0;
  for (int frame = 0; encoder && frame < 3; ++frame, timestamp += 100) {
    auto framePixels = gradient(frame * 40);
    WebPPicture picture;
    bool added = WebPPictureInit(&picture);
    picture.use_argb = 1;
    picture.width = kSize;
    picture.height = kSize;
    added = added && WebPPictureImportRGBA(&picture, framePixels.data(), kSize * 4) &&
            WebPAnimEncoderAdd(encoder, &picture, timestamp, &config);
    WebPPictureFree(&picture);
    if (!added) {
      WebPAnimEncoderDelete(encoder);
      return fail("WebP animation frame");
    }
  }
  WebPData animation;
  WebPDataInit(&animation);
  bool assembled = encoder && WebPAnimEncoderAdd(encoder, nullptr, timestamp, nullptr) &&
                   WebPAnimEncoderAssemble(encoder, &animation);
  WebPAnimEncoderDelete(encoder);
  if (!assembled) {
    return fail("WebP animation encoding");
  }
  WebPAnimDecoderOptions decoderOptions;
  WebPAnimDecoder *animated = WebPAnimDecoderOptionsInit(&decoderOptions)
                                  ? WebPAnimDecoderNew(&animation, &decoderOptions)
                                  : nullptr;
  WebPAnimInfo info;
  int decodedFrames = 0;
  if (animated && WebPAnimDecoderGetInfo(animated, &info)) {
    while (WebPAnimDecoderHasMoreFrames(animated)) {
      uint8_t *canvas;
      int at;
      if (!WebPAnimDecoderGetNext(animated, &canvas, &at)) {
        break;
      }
      ++decodedFrames;
    }
  }
  WebPAnimDecoderDelete(animated);
  skia = decodeWithSkia(animation.bytes, animation.size, bitmap, frames) && frames == 3;
  WebPDataClear(&animation);
  if (!animated || info.frame_count != 3 || decodedFrames != 3) {
    return fail("WebP animation decoding");
  }
  if (!skia) {
    return fail("Skia's animated WebP decoding");
  }
  return 0;
}

static int avif() {
  // libavif decodes with dav1d, the one codec it has.
  const char *codec = avifCodecName(AVIF_CODEC_CHOICE_AUTO, AVIF_CODEC_FLAG_CAN_DECODE);
  if (!codec || std::strcmp(codec, "dav1d") != 0) {
    return fail("libavif decodes with something other than dav1d");
  }
  if (avifCodecName(AVIF_CODEC_CHOICE_AUTO, AVIF_CODEC_FLAG_CAN_ENCODE)) {
    return fail("libavif has an encoder");
  }

  auto white = readFile(kWhitePixel);
  avifDecoder *decoder = avifDecoderCreate();
  avifImage *image = avifImageCreateEmpty();
  bool read = decoder && image && !white.empty() &&
              avifDecoderReadMemory(decoder, image, white.data(), white.size()) == AVIF_RESULT_OK;
  avifRGBImage rgb;
  bool converted = false;
  if (read && image->width == 1 && image->height == 1) {
    avifRGBImageSetDefaults(&rgb, image);
    rgb.format = AVIF_RGB_FORMAT_RGBA;
    rgb.depth = 8;
    converted = avifRGBImageAllocatePixels(&rgb) == AVIF_RESULT_OK &&
                avifImageYUVToRGB(image, &rgb) == AVIF_RESULT_OK && rgb.pixels[0] > 250 &&
                rgb.pixels[1] > 250 && rgb.pixels[2] > 250;
    avifRGBImageFreePixels(&rgb);
  }
  avifImageDestroy(image);
  avifDecoderDestroy(decoder);
  if (!converted) {
    return fail("AVIF white pixel");
  }
  SkBitmap bitmap;
  int frames = 0;
  if (!decodeWithSkia(white.data(), white.size(), bitmap, frames) || bitmap.width() != 1 ||
      static_cast<const uint8_t *>(bitmap.getPixels())[0] < 250) {
    return fail("Skia's AVIF decoding");
  }

  auto animation = readFile(kAnimated);
  decoder = avifDecoderCreate();
  int decodedFrames = 0;
  if (decoder && !animation.empty() &&
      avifDecoderSetIOMemory(decoder, animation.data(), animation.size()) == AVIF_RESULT_OK &&
      avifDecoderParse(decoder) == AVIF_RESULT_OK && decoder->imageCount == 5 &&
      decoder->image->width == 150 && decoder->image->height == 150) {
    while (avifDecoderNextImage(decoder) == AVIF_RESULT_OK) {
      ++decodedFrames;
    }
  }
  avifDecoderDestroy(decoder);
  if (decodedFrames != 5) {
    return fail("animated AVIF");
  }
  if (!decodeWithSkia(animation.data(), animation.size(), bitmap, frames) || frames != 5 ||
      bitmap.width() != 150) {
    return fail("Skia's animated AVIF decoding");
  }
  return 0;
}

int main() {
  if (webp() || avif()) {
    return 1;
  }
  std::printf("ImageFixture: libwebp %d.%d.%d, libavif %s, dav1d %s\n",
              WebPGetDecoderVersion() >> 16, (WebPGetDecoderVersion() >> 8) & 0xff,
              WebPGetDecoderVersion() & 0xff, avifVersion(), dav1d_version());
  return 0;
}
