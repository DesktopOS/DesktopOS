// Skia's AVIF decoder, SkCrabbyAvifCodec.cpp, calls CrabbyAvif through the libavif-compatible API
// CrabbyAvif declares in the crabbyavif namespace. This header gives those names over libavif,
// which <avif/avif.h> declares here. See ports/skia/README.md, AVIF.

#pragma once

#include <avif/avif.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace crabbyavif {

using ::avifBool;
using ::avifCleanApertureBox;
using ::avifCropRect;
using ::avifDiagnostics;
using ::avifGainMap;
using ::avifImage;
using ::avifImageTiming;
using ::avifPixelFormat;
using ::avifPlanesFlags;
using ::avifResult;
using ::avifRGBFormat;
using ::avifRGBImage;
using ::avifROData;

using ::AVIF_CHROMA_UPSAMPLING_FASTEST;
using ::AVIF_COLOR_PRIMARIES_BT2020;
using ::AVIF_COLOR_PRIMARIES_BT709;
using ::AVIF_COLOR_PRIMARIES_SMPTE432;
using ::AVIF_IMAGE_CONTENT_COLOR_AND_ALPHA;
using ::AVIF_IMAGE_CONTENT_GAIN_MAP;
using ::AVIF_PIXEL_FORMAT_YUV400;
using ::AVIF_PLANES_ALL;
using ::AVIF_RANGE_FULL;
using ::AVIF_RESULT_OK;
using ::AVIF_RGB_FORMAT_BGRA;
using ::AVIF_RGB_FORMAT_GRAY;
using ::AVIF_RGB_FORMAT_RGBA;
using ::AVIF_STRICT_DISABLED;
using ::AVIF_TRANSFER_CHARACTERISTICS_BT2020_10BIT;
using ::AVIF_TRANSFER_CHARACTERISTICS_BT2020_12BIT;
using ::AVIF_TRANSFER_CHARACTERISTICS_BT470M;
using ::AVIF_TRANSFER_CHARACTERISTICS_BT601;
using ::AVIF_TRANSFER_CHARACTERISTICS_BT709;
using ::AVIF_TRANSFER_CHARACTERISTICS_HLG;
using ::AVIF_TRANSFER_CHARACTERISTICS_LINEAR;
using ::AVIF_TRANSFER_CHARACTERISTICS_PQ;
using ::AVIF_TRANSFER_CHARACTERISTICS_SRGB;
using ::AVIF_TRANSFORM_CLAP;
using ::AVIF_TRANSFORM_IMIR;
using ::AVIF_TRANSFORM_IROT;

using ::avifImageScale;
using ::avifRGBImageSetDefaults;

inline constexpr avifBool CRABBY_AVIF_TRUE = AVIF_TRUE;
inline constexpr avifBool CRABBY_AVIF_FALSE = AVIF_FALSE;

inline constexpr avifRGBFormat AVIF_RGB_FORMAT_RGB565 = ::AVIF_RGB_FORMAT_RGB_565;
// libavif has no packed 10-bit format, so a conversion to this one fails.
inline constexpr avifRGBFormat AVIF_RGB_FORMAT_RGBA1010102 = ::AVIF_RGB_FORMAT_COUNT;

// What CrabbyAvif decodes, which libavif always gives as AVIF.
enum CompressionFormat {
  COMPRESSION_FORMAT_AVIF = 0,
  COMPRESSION_FORMAT_HEIC = 1,
};

// What Android's MediaCodec decodes into. libavif decodes on the processor and ignores it.
enum AndroidMediaCodecOutputColorFormat {
  ANDROID_MEDIA_CODEC_OUTPUT_COLOR_FORMAT_P010 = 54,
  ANDROID_MEDIA_CODEC_OUTPUT_COLOR_FORMAT_YUV420_FLEXIBLE = 2135033992,
};

// CrabbyAvif's decoder: libavif's, whose members the codec uses are named here by reference,
// and the settings libavif does not have.
struct avifDecoder {
  explicit avifDecoder(::avifDecoder *decoder)
      : decoder(decoder), ignoreExif(decoder->ignoreExif), ignoreXMP(decoder->ignoreXMP),
        strictFlags(decoder->strictFlags), imageContentToDecode(decoder->imageContentToDecode),
        image(decoder->image), imageCount(decoder->imageCount),
        repetitionCount(decoder->repetitionCount), alphaPresent(decoder->alphaPresent),
        diag(decoder->diag) {}

  ::avifDecoder *const decoder;
  avifBool &ignoreExif;
  avifBool &ignoreXMP;
  ::avifStrictFlags &strictFlags;
  ::avifImageContentTypeFlags &imageContentToDecode;
  avifImage *&image;
  int &imageCount;
  int &repetitionCount;
  avifBool &alphaPresent;
  avifDiagnostics &diag;

  // Whether to apply an image's sample transforms. libavif applies them only when
  // imageContentToDecode asks, which the codec's setting never does.
  avifBool allowSampleTransform = AVIF_FALSE;
  int compressionFormat = COMPRESSION_FORMAT_AVIF;
  int androidMediaCodecOutputColorFormat = ANDROID_MEDIA_CODEC_OUTPUT_COLOR_FORMAT_YUV420_FLEXIBLE;
};

// Whether the data starts an AVIF file. Skia sniffs the first 32 bytes, and many files' FileTypeBox
// runs past them, which libavif takes for no file at all. CrabbyAvif reads the brands the bytes
// hold, as this does.
inline avifBool avifPeekCompatibleFileType(const avifROData *input) {
  if (::avifPeekCompatibleFileType(input)) {
    return AVIF_TRUE;
  }
  const uint8_t *data = input->data;
  if (input->size < 16 || std::memcmp(data + 4, "ftyp", 4) != 0) {
    return AVIF_FALSE;
  }
  // A box of size 0 runs to the end of the file, and one of size 1 gives its size after its type.
  uint32_t size = static_cast<uint32_t>(data[0]) << 24 | static_cast<uint32_t>(data[1]) << 16 |
                  static_cast<uint32_t>(data[2]) << 8 | data[3];
  if (size < 16 || size <= input->size) {
    return AVIF_FALSE;
  }
  // The major brand, then the minor version, then the compatible brands.
  for (size_t at = 8; at + 4 <= input->size; at += at == 8 ? 8 : 4) {
    if (std::memcmp(data + at, "avif", 4) == 0 || std::memcmp(data + at, "avis", 4) == 0) {
      return AVIF_TRUE;
    }
  }
  return AVIF_FALSE;
}

inline avifDecoder *avifDecoderCreate() {
  ::avifDecoder *decoder = ::avifDecoderCreate();
  return decoder == nullptr ? nullptr : new avifDecoder(decoder);
}

inline void avifDecoderDestroy(avifDecoder *decoder) {
  ::avifDecoderDestroy(decoder->decoder);
  delete decoder;
}

inline avifResult avifDecoderSetIOMemory(avifDecoder *decoder, const uint8_t *data, size_t size) {
  return ::avifDecoderSetIOMemory(decoder->decoder, data, size);
}

inline avifResult avifDecoderParse(avifDecoder *decoder) {
  return ::avifDecoderParse(decoder->decoder);
}

inline avifResult avifDecoderNthImage(avifDecoder *decoder, uint32_t frameIndex) {
  return ::avifDecoderNthImage(decoder->decoder, frameIndex);
}

inline avifResult avifDecoderNthImageTiming(const avifDecoder *decoder, uint32_t frameIndex,
                                            avifImageTiming *timing) {
  return ::avifDecoderNthImageTiming(decoder->decoder, frameIndex, timing);
}

inline avifResult avifImageYUVToRGB(const avifImage *image, avifRGBImage *rgb) {
  if (rgb->format == AVIF_RGB_FORMAT_RGBA1010102) {
    return ::AVIF_RESULT_NOT_IMPLEMENTED;
  }
  return ::avifImageYUVToRGB(image, rgb);
}

inline avifImage *crabby_avifImageCreateEmpty() { return ::avifImageCreateEmpty(); }

inline void crabby_avifImageDestroy(avifImage *image) { ::avifImageDestroy(image); }

inline avifResult crabby_avifImageCopy(avifImage *destination, const avifImage *source,
                                       avifPlanesFlags planes) {
  return ::avifImageCopy(destination, source, planes);
}

inline avifResult crabby_avifImageSetViewRect(avifImage *destination, const avifImage *source,
                                              const avifCropRect *rect) {
  return ::avifImageSetViewRect(destination, source, rect);
}

// The clean aperture's rectangle, if it is valid and the image's chroma planes can be cropped to
// it without upsampling first.
inline avifBool crabby_avifCropRectConvertCleanApertureBox(avifCropRect *rect,
                                                           const avifCleanApertureBox *clap,
                                                           uint32_t width, uint32_t height,
                                                           avifPixelFormat format,
                                                           avifDiagnostics *diag) {
  return ::avifCropRectFromCleanApertureBox(rect, clap, width, height, diag) &&
                 !::avifCropRectRequiresUpsampling(rect, format)
             ? AVIF_TRUE
             : AVIF_FALSE;
}

} // namespace crabbyavif
