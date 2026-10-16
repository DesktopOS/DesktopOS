/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Installed libjpeg-turbo SDK fixture
 **********************************************************/
#include <setjmp.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <turbojpeg.h>
#include <unistd.h>

/* jpeglib.h requires the caller to declare size_t and FILE first. */
#include <jpeglib.h>

static int fail(const char *message) {
  fprintf(stderr, "JpegFixture: %s\n", message);
  return 1;
}

static int tj_fail(tjhandle handle) { return fail(tj3GetErrorStr(handle)); }

/* Cross vector and MCU boundaries while keeping the lossy error bound useful. */
static void pixels8(unsigned char *pixels, int width, int height) {
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
      for (int c = 0; c < 3; ++c)
        pixels[(y * width + x) * 3 + c] = 32 + x * 2 + y * 3 + c * 20;
}

static int near8(const unsigned char *a, const unsigned char *b, size_t size) {
  for (size_t i = 0; i < size; ++i)
    if (abs((int)a[i] - (int)b[i]) > 12)
      return 0;
  return 1;
}

static int turbo8(int subsamp, int progressive, int arithmetic) {
  enum { width = 35, height = 19 };
  unsigned char pixels[width * height * 3], output[sizeof(pixels)];
  pixels8(pixels, width, height);
  tjhandle encoder = tj3Init(TJINIT_COMPRESS), decoder = tj3Init(TJINIT_DECOMPRESS);
  unsigned char *jpeg = NULL;
  size_t size = 0;
  int result = 1;
  if (!encoder || !decoder) {
    fail("TurboJPEG allocation");
    goto done;
  }
  if (tj3Set(encoder, TJPARAM_QUALITY, 95) || tj3Set(encoder, TJPARAM_SUBSAMP, subsamp) ||
      tj3Set(encoder, TJPARAM_PROGRESSIVE, progressive) ||
      tj3Set(encoder, TJPARAM_ARITHMETIC, arithmetic) ||
      tj3Compress8(encoder, pixels, width, 0, height, TJPF_RGB, &jpeg, &size)) {
    tj_fail(encoder);
    goto done;
  }
  if (tj3DecompressHeader(decoder, jpeg, size) || tj3Get(decoder, TJPARAM_JPEGWIDTH) != width ||
      tj3Get(decoder, TJPARAM_JPEGHEIGHT) != height || tj3Get(decoder, TJPARAM_PRECISION) != 8 ||
      tj3Get(decoder, TJPARAM_PROGRESSIVE) != progressive ||
      tj3Get(decoder, TJPARAM_ARITHMETIC) != arithmetic ||
      tj3Decompress8(decoder, jpeg, size, output, 0, TJPF_RGB)) {
    tj_fail(decoder);
    goto done;
  }
  if (!near8(pixels, output, sizeof(pixels))) {
    fail("TurboJPEG lossy pixels");
    goto done;
  }
  /* The legacy API is exported alongside the versioned tj3 API. */
  int w = 0, h = 0, sampling = -1, color = -1;
  if (tjDecompressHeader3(decoder, jpeg, size, &w, &h, &sampling, &color) || w != width ||
      h != height || sampling != subsamp || color != TJCS_YCbCr) {
    fail("legacy TurboJPEG header");
    goto done;
  }
  memset(output, 0, sizeof(output));
  if (tj3DecompressHeader(decoder, output, 16) != -1 || tj3GetErrorCode(decoder) != TJERR_FATAL) {
    fail("TurboJPEG accepted invalid input");
    goto done;
  }
  result = 0;
done:
  tj3Free(jpeg);
  tj3Destroy(encoder);
  tj3Destroy(decoder);
  return result;
}

static int precision(int bits, int lossless) {
  enum { width = 17, height = 9 };
  short input12[width * height], output12[width * height];
  unsigned short input16[width * height], output16[width * height];
  for (int i = 0; i < width * height; ++i) {
    input12[i] = (i * 23) & 4095;
    input16[i] = (i * 421) & 65535;
  }
  tjhandle encoder = tj3Init(TJINIT_COMPRESS), decoder = tj3Init(TJINIT_DECOMPRESS);
  unsigned char *jpeg = NULL;
  size_t size = 0;
  int result = 1;
  if (!encoder || !decoder) {
    fail("precision allocation");
    goto done;
  }
  if (tj3Set(encoder, TJPARAM_QUALITY, 100) || tj3Set(encoder, TJPARAM_SUBSAMP, TJSAMP_GRAY) ||
      tj3Set(encoder, TJPARAM_LOSSLESS, lossless) ||
      (bits == 12 ? tj3Compress12(encoder, input12, width, 0, height, TJPF_GRAY, &jpeg, &size)
                  : tj3Compress16(encoder, input16, width, 0, height, TJPF_GRAY, &jpeg, &size))) {
    tj_fail(encoder);
    goto done;
  }
  if (tj3DecompressHeader(decoder, jpeg, size) || tj3Get(decoder, TJPARAM_PRECISION) != bits ||
      tj3Get(decoder, TJPARAM_LOSSLESS) != lossless ||
      (bits == 12 ? tj3Decompress12(decoder, jpeg, size, output12, 0, TJPF_GRAY)
                  : tj3Decompress16(decoder, jpeg, size, output16, 0, TJPF_GRAY))) {
    tj_fail(decoder);
    goto done;
  }
  for (int i = 0; i < width * height; ++i) {
    int difference = bits == 12 ? abs(input12[i] - output12[i]) : abs(input16[i] - output16[i]);
    if (difference > (lossless ? 0 : 2)) {
      fail("12/16-bit pixels");
      goto done;
    }
  }
  result = 0;
done:
  tj3Free(jpeg);
  tj3Destroy(encoder);
  tj3Destroy(decoder);
  return result;
}

static int transform(void) {
  enum { width = 32, height = 16 };
  unsigned char pixels[width * height * 3], before[sizeof(pixels)], after[sizeof(pixels)];
  pixels8(pixels, width, height);
  tjhandle encoder = tj3Init(TJINIT_COMPRESS), decoder = tj3Init(TJINIT_DECOMPRESS);
  tjhandle transformer = tj3Init(TJINIT_TRANSFORM);
  unsigned char *jpeg = NULL, *flipped = NULL, *restored = NULL;
  size_t size = 0, flipped_size = 0, restored_size = 0;
  tjtransform operation = {0};
  operation.op = TJXOP_HFLIP;
  operation.options = TJXOPT_PERFECT;
  int result = 1;
  if (!encoder || !decoder || !transformer) {
    fail("transform allocation");
    goto done;
  }
  if (tj3Set(encoder, TJPARAM_QUALITY, 95) || tj3Set(encoder, TJPARAM_SUBSAMP, TJSAMP_420) ||
      tj3Compress8(encoder, pixels, width, 0, height, TJPF_RGB, &jpeg, &size) ||
      tj3Decompress8(decoder, jpeg, size, before, 0, TJPF_RGB) ||
      tj3Transform(transformer, jpeg, size, 1, &flipped, &flipped_size, &operation) ||
      tj3Transform(transformer, flipped, flipped_size, 1, &restored, &restored_size, &operation) ||
      tj3Decompress8(decoder, restored, restored_size, after, 0, TJPF_RGB) ||
      memcmp(before, after, sizeof(before))) {
    fail("lossless coefficient transform round trip");
    goto done;
  }
  result = 0;
done:
  tj3Free(jpeg);
  tj3Free(flipped);
  tj3Free(restored);
  tj3Destroy(encoder);
  tj3Destroy(decoder);
  tj3Destroy(transformer);
  return result;
}

struct errors {
  struct jpeg_error_mgr base;
  jmp_buf jump;
};

static void jpeg_error(j_common_ptr info) {
  struct errors *error = (struct errors *)info->err;
  longjmp(error->jump, 1);
}

static int stdio_image(void) {
  enum { width = 35, height = 19 };
  unsigned char pixels[width * height * 3], output[sizeof(pixels)];
  pixels8(pixels, width, height);
  char path[] = "/User/Home/libjpeg-XXXXXX";
  int fd = mkstemp(path);
  if (fd < 0)
    return fail("JPEG temporary file");
  FILE *file = fdopen(fd, "w+b");
  if (!file) {
    close(fd);
    unlink(path);
    return fail("JPEG stdio file");
  }
  struct jpeg_compress_struct *encoder = calloc(1, sizeof(*encoder));
  struct jpeg_decompress_struct *decoder = calloc(1, sizeof(*decoder));
  struct errors error;
  int result = 1;
  if (!encoder || !decoder) {
    fail("libjpeg allocation");
    goto done;
  }
  encoder->err = decoder->err = jpeg_std_error(&error.base);
  error.base.error_exit = jpeg_error;
  if (setjmp(error.jump)) {
    fail("libjpeg stdio round trip");
    goto done;
  }
  jpeg_create_compress(encoder);
  jpeg_stdio_dest(encoder, file);
  encoder->image_width = width;
  encoder->image_height = height;
  encoder->input_components = 3;
  encoder->in_color_space = JCS_RGB;
  jpeg_set_defaults(encoder);
  jpeg_set_quality(encoder, 95, TRUE);
  jpeg_simple_progression(encoder);
  jpeg_start_compress(encoder, TRUE);
  while (encoder->next_scanline < height) {
    JSAMPROW row = pixels + encoder->next_scanline * width * 3;
    jpeg_write_scanlines(encoder, &row, 1);
  }
  jpeg_finish_compress(encoder);
  if (fseek(file, 0, SEEK_SET)) {
    fail("JPEG rewind");
    goto done;
  }
  jpeg_create_decompress(decoder);
  jpeg_stdio_src(decoder, file);
  if (jpeg_read_header(decoder, TRUE) != JPEG_HEADER_OK || !decoder->progressive_mode ||
      !jpeg_start_decompress(decoder) || decoder->output_width != width ||
      decoder->output_height != height || decoder->output_components != 3) {
    fail("libjpeg stdio header");
    goto done;
  }
  while (decoder->output_scanline < height) {
    JSAMPROW row = output + decoder->output_scanline * width * 3;
    jpeg_read_scanlines(decoder, &row, 1);
  }
  jpeg_finish_decompress(decoder);
  if (!near8(pixels, output, sizeof(pixels))) {
    fail("libjpeg stdio pixels");
    goto done;
  }
  /* Reuse the decoder and recover from a fatal invalid-signature error. */
  memset(output, 0, sizeof(output));
  if (setjmp(error.jump)) {
    result = 0;
    goto done;
  }
  jpeg_mem_src(decoder, output, 16);
  jpeg_read_header(decoder, TRUE);
  fail("libjpeg accepted invalid input");
done:
  if (encoder)
    jpeg_destroy_compress(encoder);
  if (decoder)
    jpeg_destroy_decompress(decoder);
  free(encoder);
  free(decoder);
  fclose(file);
  unlink(path);
  return result;
}

static int image_file(const char *extension) {
  enum { width = 35, height = 19 };
  unsigned char pixels[width * height * 3];
  pixels8(pixels, width, height);
  char temporary[] = "/User/Home/turbojpeg-XXXXXX", path[80];
  int fd = mkstemp(temporary);
  if (fd < 0)
    return fail("image temporary file");
  close(fd);
  snprintf(path, sizeof(path), "%s.%s", temporary, extension);
  unlink(temporary);
  tjhandle handle = tj3Init(TJINIT_COMPRESS);
  if (!handle)
    return fail("image helper allocation");
  int result = 1, w = 0, h = 0, format = TJPF_RGB;
  unsigned char *output = NULL;
  if (tj3SaveImage8(handle, path, pixels, width, 0, height, TJPF_RGB)) {
    tj_fail(handle);
    goto done;
  }
  output = tj3LoadImage8(handle, path, &w, 1, &h, &format);
  if (!output || w != width || h != height || format != TJPF_RGB ||
      memcmp(pixels, output, sizeof(pixels))) {
    fail("BMP/PNG/PPM helper round trip");
    goto done;
  }
  result = 0;
done:
  tj3Free(output);
  tj3Destroy(handle);
  unlink(path);
  return result;
}

int main(void) {
  if (stdio_image() || turbo8(TJSAMP_444, 0, 0) || turbo8(TJSAMP_420, 1, 0) ||
      turbo8(TJSAMP_444, 1, 1) || precision(12, 0) || precision(12, 1) || precision(16, 1) ||
      transform() || image_file("png") || image_file("bmp") || image_file("ppm"))
    return 1;
  if (setenv("JSIMD_FORCENONE", "1", 1))
    return fail("scalar configuration");
  return turbo8(TJSAMP_420, 0, 0);
}
