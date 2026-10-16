/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Installed libpng and zlib SDK fixture
 **********************************************************/
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

static int fail(const char *message) {
  fprintf(stderr, "PngFixture: %s\n", message);
  return 1;
}

/* A scratch file with no name: removed as soon as it is open, which leaves it
 * readable and writable until it is closed. */
static FILE *open_file(char path[64]) {
  strcpy(path, "/User/Home/libpng-XXXXXX");
  int fd = mkstemp(path);
  if (fd < 0)
    return NULL;
  unlink(path);
  FILE *file = fdopen(fd, "w+b");
  if (!file)
    close(fd);
  return file;
}

static void close_file(FILE *file, const char *path) {
  (void)path;
  fclose(file);
}

static int compression(void) {
  unsigned char input[4096], compressed[8192], output[4096];
  for (size_t i = 0; i < sizeof(input); ++i)
    input[i] = (unsigned char)(i * 31 + i / 17);
  uLongf size = sizeof(compressed), decoded = sizeof(output);
  if (compress2(compressed, &size, input, sizeof(input), Z_BEST_COMPRESSION) != Z_OK ||
      uncompress(output, &decoded, compressed, size) != Z_OK || decoded != sizeof(input) ||
      memcmp(input, output, sizeof(input)))
    return fail("zlib compression round trip");
  compressed[size / 2] ^= 0x80;
  decoded = sizeof(output);
  if (uncompress(output, &decoded, compressed, size) != Z_DATA_ERROR)
    return fail("zlib accepted corrupt data");

  char path[64];
  FILE *file = open_file(path);
  if (!file)
    return fail("gzip temporary file");
  int fd = dup(fileno(file));
  gzFile gzip = gzdopen(fd, "wb");
  if (!gzip) {
    close(fd);
    close_file(file, path);
    return fail("gzip writer");
  }
  int wrote = gzwrite(gzip, input, sizeof(input));
  int closed = gzclose(gzip);
  if (wrote != sizeof(input) || closed != Z_OK || fseek(file, 0, SEEK_SET)) {
    close_file(file, path);
    return fail("gzip write");
  }
  fd = dup(fileno(file));
  gzip = gzdopen(fd, "rb");
  if (!gzip) {
    close(fd);
    close_file(file, path);
    return fail("gzip reader");
  }
  int read = gzread(gzip, output, sizeof(output));
  int eof = gzgetc(gzip);
  closed = gzclose(gzip);
  close_file(file, path);
  if (read != sizeof(input) || eof != -1 || closed != Z_OK || memcmp(input, output, sizeof(input)))
    return fail("gzip read");
  return 0;
}

static int memory_image(void) {
  unsigned char pixels[19 * 11 * 4], decoded[sizeof(pixels)];
  for (size_t i = 0; i < sizeof(pixels); ++i)
    pixels[i] = (i % 4 == 3) ? 255 : (unsigned char)(i * 37);
  png_image image = {0};
  image.version = PNG_IMAGE_VERSION;
  image.width = 19;
  image.height = 11;
  image.format = PNG_FORMAT_RGBA;
  png_alloc_size_t size = 0;
  if (!png_image_write_to_memory(&image, NULL, &size, 0, pixels, 0, NULL))
    return fail(image.message);
  unsigned char *encoded = malloc(size);
  if (!encoded)
    return fail("PNG allocation");
  if (!png_image_write_to_memory(&image, encoded, &size, 0, pixels, 0, NULL)) {
    free(encoded);
    return fail(image.message);
  }
  memset(&image, 0, sizeof(image));
  image.version = PNG_IMAGE_VERSION;
  int ok = png_image_begin_read_from_memory(&image, encoded, size);
  if (ok) {
    image.format = PNG_FORMAT_RGBA;
    ok = image.width == 19 && image.height == 11 &&
         png_image_finish_read(&image, NULL, decoded, 0, NULL) &&
         !memcmp(pixels, decoded, sizeof(pixels));
  }
  png_image_free(&image);
  if (!ok) {
    free(encoded);
    return fail("PNG memory round trip");
  }
  memset(&image, 0, sizeof(image));
  image.version = PNG_IMAGE_VERSION;
  ok = !png_image_begin_read_from_memory(&image, encoded, 16);
  png_image_free(&image);
  free(encoded);
  return ok ? 0 : fail("PNG accepted a truncated header");
}

/* Exercise stdio, setjmp, Adam7 and palette expansion, including alpha and
 * compressed metadata. Widths crossing vector boundaries reach the SIMD paths. */
static int palette_image(void) {
  enum { width = 17, height = 9 };
  unsigned char pixels[width * height], decoded[width * height * 4];
  png_bytep rows[height];
  png_color palette[3] = {{231, 17, 49}, {23, 199, 71}, {37, 59, 211}};
  png_byte alpha[3] = {255, 128, 64};
  for (int y = 0; y < height; ++y) {
    rows[y] = pixels + y * width;
    for (int x = 0; x < width; ++x)
      rows[y][x] = (x + y) % 3;
  }
  char path[64];
  FILE *file = open_file(path);
  if (!file)
    return fail("PNG temporary file");
  png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
  png_infop info = png ? png_create_info_struct(png) : NULL;
  if (!info) {
    png_destroy_write_struct(&png, NULL);
    close_file(file, path);
    return fail("PNG writer allocation");
  }
  if (setjmp(png_jmpbuf(png))) {
    png_destroy_write_struct(&png, &info);
    close_file(file, path);
    return fail("PNG stdio encode");
  }
  png_init_io(png, file);
  png_set_IHDR(png, info, width, height, 8, PNG_COLOR_TYPE_PALETTE, PNG_INTERLACE_ADAM7,
               PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
  png_set_PLTE(png, info, palette, 3);
  png_set_tRNS(png, info, alpha, 3, NULL);
  png_text text = {0};
  text.compression = PNG_TEXT_COMPRESSION_zTXt;
  text.key = "Description";
  text.text = "DesktopOS libpng fixture";
  png_set_text(png, info, &text, 1);
  png_set_rows(png, info, rows);
  png_write_png(png, info, PNG_TRANSFORM_IDENTITY, NULL);
  png_destroy_write_struct(&png, &info);
  if (fseek(file, 0, SEEK_SET)) {
    close_file(file, path);
    return fail("PNG rewind");
  }
  png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
  info = png ? png_create_info_struct(png) : NULL;
  if (!info) {
    png_destroy_read_struct(&png, NULL, NULL);
    close_file(file, path);
    return fail("PNG reader allocation");
  }
  if (setjmp(png_jmpbuf(png))) {
    png_destroy_read_struct(&png, &info, NULL);
    close_file(file, path);
    return fail("PNG stdio decode");
  }
  png_init_io(png, file);
  png_read_png(png, info, PNG_TRANSFORM_EXPAND, NULL);
  int ok = png_get_image_width(png, info) == width && png_get_image_height(png, info) == height &&
           png_get_rowbytes(png, info) == width * 4;
  png_textp texts = NULL;
  int count = 0;
  ok = ok && png_get_text(png, info, &texts, &count) == 1 && count == 1 &&
       !strcmp(texts[0].text, "DesktopOS libpng fixture");
  png_bytepp read_rows = png_get_rows(png, info);
  if (ok) {
    for (int y = 0; y < height; ++y)
      memcpy(decoded + y * width * 4, read_rows[y], width * 4);
    for (int i = 0; i < width * height; ++i) {
      int color = pixels[i];
      ok = ok && decoded[i * 4] == palette[color].red &&
           decoded[i * 4 + 1] == palette[color].green &&
           decoded[i * 4 + 2] == palette[color].blue && decoded[i * 4 + 3] == alpha[color];
    }
  }
  png_destroy_read_struct(&png, &info, NULL);
  close_file(file, path);
  return ok ? 0 : fail("interlaced palette pixels or metadata");
}

static void expected_error(png_structp png, png_const_charp message) {
  (void)message;
  png_longjmp(png, 1);
}

static void invalid_read(png_structp png, png_bytep bytes, size_t size) {
  (void)png;
  memset(bytes, 0, size);
}

static int error_recovery(void) {
  png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, expected_error, NULL);
  png_infop info = png ? png_create_info_struct(png) : NULL;
  if (!info) {
    png_destroy_read_struct(&png, NULL, NULL);
    return fail("PNG error test allocation");
  }
  if (setjmp(png_jmpbuf(png))) {
    png_destroy_read_struct(&png, &info, NULL);
    return 0;
  }
  png_set_read_fn(png, NULL, invalid_read);
  png_read_info(png, info);
  png_destroy_read_struct(&png, &info, NULL);
  return fail("PNG accepted an invalid signature without error recovery");
}

int main(void) {
  if (png_access_version_number() != PNG_LIBPNG_VER || strcmp(zlibVersion(), ZLIB_VERSION))
    return fail("library/header version mismatch");
  return compression() || memory_image() || palette_image() || error_recovery();
}
