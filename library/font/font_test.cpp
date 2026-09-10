/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Font tests
 *   Desktop Font Library
 **********************************************************/
#include <font/font.h>
#include <font/utf8.h>

#include <stdio.h>
#include <string>
#include <vector>

// Metrics and glyph coverage use installed fonts from FONT_DIRECTORY.
namespace {

using desktop::font::Bytes;
using desktop::font::Face;
using desktop::font::Glyph;

int failures = 0;

void check(const char *what, bool held) {
  if (!held) {
    printf("%s\n", what);
    ++failures;
  }
}

// A font read off the build machine, kept for as long as the faces made from it.
std::vector<uint8_t> read(const char *name) {
  std::string path = FONT_DIRECTORY;
  path.append(name);

  auto *file = fopen(path.c_str(), "rb");
  if (file == nullptr) {
    printf("%s could not be opened\n", path.c_str());
    ++failures;
    return {};
  }

  std::vector<uint8_t> bytes;
  uint8_t block[4096];
  for (size_t took = fread(block, 1, sizeof(block), file); took != 0;
       took = fread(block, 1, sizeof(block), file)) {
    bytes.insert(bytes.end(), block, block + took);
  }

  fclose(file);
  return bytes;
}

//////////////////////////////////////////////////////////////
// Reading UTF-8, which is what turns a caller's bytes into codepoints.
//////////////////////////////////////////////////////////////
void reading() {
  using desktop::font::count;
  using desktop::font::kReplacement;
  using desktop::font::next;

  size_t offset = 0;
  std::string_view text = "A\xc3\xa9\xe2\x80\xa6\xf0\x9f\x99\x82";
  check("ASCII is one byte", next(text, offset) == U'A' && offset == 1);
  check("two bytes are a Latin-1 letter", next(text, offset) == 0xe9 && offset == 3);
  check("three bytes are an ellipsis", next(text, offset) == 0x2026 && offset == 6);
  check("four bytes reach past the basic plane", next(text, offset) == 0x1f642 && offset == 10);

  check("four codepoints were counted", count(text) == 4);

  // A malformed sequence takes one byte and no more, so what follows it is still read.
  offset = 0;
  std::string_view broken = "\xc3Z";
  check("a truncated sequence is replaced", next(broken, offset) == kReplacement && offset == 1);
  check("and does not swallow what follows", next(broken, offset) == U'Z');

  offset = 0;
  std::string_view overlong = "\xc0\xaf";
  check("an overlong sequence is replaced", next(overlong, offset) == kReplacement);

  offset = 0;
  std::string_view surrogate = "\xed\xa0\x80";
  check("a surrogate is replaced", next(surrogate, offset) == kReplacement);

  offset = 0;
  std::string_view stray = "\x80";
  check("a stray continuation is replaced", next(stray, offset) == kReplacement && offset == 1);
}

//////////////////////////////////////////////////////////////
// A face, and the metrics it reports.
//////////////////////////////////////////////////////////////
void faces(const std::vector<uint8_t> &sans, const std::vector<uint8_t> &mono) {
  Bytes bytes{sans.data(), sans.size()};

  check("nothing is not a font", Face::open({nullptr, 0}, 16) == nullptr);
  check("a size of nothing is not a size", Face::open(bytes, 0) == nullptr);

  auto face = Face::open(bytes, 16);
  if (face == nullptr) {
    check("Noto Sans opens at sixteen pixels", false);
    return;
  }

  const auto &metrics = face->metrics();
  check("there is something above the baseline", metrics.ascent > 0);
  check("and something below it", metrics.descent > 0);
  check("a line is at least as tall as the two together",
        metrics.lineHeight >= metrics.ascent + metrics.descent);

  // The em is sixteen pixels and a face's ascent and descent together are a little more than that
  // for every font anybody ships. This is a sanity bound rather than a measurement of Noto Sans:
  // what it catches is a face opened at the wrong size, or metrics read in the wrong fixed point.
  check("the face is about the size it was asked for",
        metrics.ascent + metrics.descent >= 16 && metrics.ascent + metrics.descent <= 32);

  // A proportional face is proportional, which is the difference this whole change is about.
  check("an i is narrower than an m", face->advance(U'i') < face->advance(U'm'));

  auto mixedFace = Face::open({mono.data(), mono.size()}, 16);
  if (mixedFace == nullptr) {
    check("Cascadia Code opens at sixteen pixels", false);
    return;
  }

  // And a monospaced one is not, which is what makes a terminal grid a grid.
  auto advance = mixedFace->advance(U'i');
  check("every advance in a monospaced face is the same",
        advance != 0 && mixedFace->advance(U'm') == advance &&
            mixedFace->advance(U'W') == advance && mixedFace->advance(U' ') == advance);
}

//////////////////////////////////////////////////////////////
// A glyph: where its ink is, and that asking twice gives the same answer.
//////////////////////////////////////////////////////////////
void glyphs(const std::vector<uint8_t> &sans) {
  auto face = Face::open({sans.data(), sans.size()}, 32);
  if (face == nullptr) {
    check("Noto Sans opens at thirty-two pixels", false);
    return;
  }

  const auto *space = face->glyph(U' ');
  check("a space has an advance", space != nullptr && space->advance > 0);
  check("and no ink", space != nullptr && space->width == 0 && space->height == 0);

  const auto *letter = face->glyph(U'H');
  if (letter == nullptr) {
    check("an H is a glyph", false);
    return;
  }

  check("an H has ink", letter->width > 0 && letter->height > 0);
  check("and coverage to read", letter->coverage != nullptr);
  check("an H sits on the baseline", letter->top > 0);
  check("and within the ascent", static_cast<uint32_t>(letter->top) <= face->metrics().ascent);

  // A capital is solid: it has pixels that are entirely ink, which a glyph rendered at the wrong
  // depth or read through the wrong pitch would not.
  bool solid = false;
  for (uint32_t index = 0; index < letter->width * letter->height; ++index) {
    if (letter->coverage[index] == 255) {
      solid = true;
    }
  }
  check("an H has pixels that are all ink", solid);

  // Antialiased, which is the other half of the point: an outline rasterized to coverage has
  // pixels that are neither paper nor ink.
  bool partial = false;
  for (uint32_t index = 0; index < letter->width * letter->height; ++index) {
    auto value = letter->coverage[index];
    if (value != 0 && value != 255) {
      partial = true;
    }
  }
  check("and pixels that are partly covered", partial);

  // Asked for twice, drawn once: the second answer is the first one's bitmap, which is what the
  // cache is for. The pointer is allowed to move -- the arena grows -- so what is compared is what
  // it points at.
  std::vector<uint8_t> first(letter->coverage, letter->coverage + letter->width * letter->height);
  auto width = letter->width;
  auto height = letter->height;

  face->glyph(U'W');
  face->glyph(U'g');

  const auto *again = face->glyph(U'H');
  check("a glyph asked for twice is the same glyph",
        again != nullptr && again->width == width && again->height == height &&
            std::equal(first.begin(), first.end(), again->coverage));

  // A codepoint no font covers gives the marked box at index zero rather than nothing at all, so a
  // character nobody expected takes a column and is visible as a gap.
  const auto *missing = face->glyph(0xe000);
  check("a codepoint the face does not cover still draws", missing != nullptr);
}

//////////////////////////////////////////////////////////////
// Measuring codepoint advances.
//////////////////////////////////////////////////////////////
void measuring(const std::vector<uint8_t> &sans) {
  auto face = Face::open({sans.data(), sans.size()}, 24);
  if (face == nullptr) {
    check("Noto Sans opens at twenty-four pixels", false);
    return;
  }

  check("nothing measures nothing", desktop::font::measure(*face, std::string_view("")) == 0);

  auto one = desktop::font::measure(*face, std::string_view("W"));
  auto two = desktop::font::measure(*face, std::string_view("WW"));
  check("two of a letter are twice one of it", two == one * 2);

  // UTF-8 reaches the same glyph as the codepoint does, which is the whole of what the decoder is
  // for on this path.
  check("a multi-byte character measures as one glyph",
        desktop::font::measure(*face, std::string_view("\xc3\xa9")) ==
            desktop::font::measure(*face, static_cast<char32_t>(0xe9)));
}

} // namespace

int main() {
  reading();

  auto sans = read("NotoSans-Regular.ttf");
  auto mono = read("CascadiaCode-Regular.ttf");
  if (!sans.empty() && !mono.empty()) {
    faces(sans, mono);
    glyphs(sans);
    measuring(sans);
  }

  if (failures) {
    printf("%d font check(s) failed.\n", failures);
    return 1;
  }

  printf("Fonts are what they say they are.\n");
  return 0;
}
