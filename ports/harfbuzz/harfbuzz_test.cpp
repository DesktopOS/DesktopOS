/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// HarfBuzz on the build machine, over the installed fonts: that the port shapes, kerns and forms
// ligatures, and that clusters map glyphs back to the bytes of UTF-8 text. See README.md.
#include <cstdio>
#include <hb-ot.h>
#include <hb.h>
#include <string>
#include <vector>

namespace {
int failures = 0;

void check(const char *name, bool passed) {
  if (!passed) {
    std::fprintf(stderr, "FAILED: %s\n", name);
    ++failures;
  }
}

std::vector<char> readFont(const char *name) {
  std::string path = std::string(FONT_DIRECTORY) + name;
  std::vector<char> bytes;
  if (auto *file = std::fopen(path.c_str(), "rb")) {
    char chunk[65536];
    size_t read = 0;
    while ((read = std::fread(chunk, 1, sizeof(chunk), file)) > 0) {
      bytes.insert(bytes.end(), chunk, chunk + read);
    }
    std::fclose(file);
  }
  return bytes;
}

struct Shaped {
  std::vector<hb_glyph_info_t> glyphs;
  std::vector<hb_glyph_position_t> positions;
};

// `text` shaped with `font`'s own OpenType tables and features, left to right in Latin.
Shaped shape(hb_font_t *font, const char *text, const char *features = nullptr) {
  auto *buffer = hb_buffer_create();
  hb_buffer_add_utf8(buffer, text, -1, 0, -1);
  hb_buffer_guess_segment_properties(buffer);
  hb_feature_t feature{};
  bool featured = features && hb_feature_from_string(features, -1, &feature);
  hb_shape(font, buffer, featured ? &feature : nullptr, featured ? 1 : 0);

  unsigned count = 0;
  auto *infos = hb_buffer_get_glyph_infos(buffer, &count);
  auto *positions = hb_buffer_get_glyph_positions(buffer, &count);
  Shaped shaped{{infos, infos + count}, {positions, positions + count}};
  hb_buffer_destroy(buffer);
  return shaped;
}
} // namespace

int main() {
  auto sans = readFont("NotoSans-Regular.ttf");
  check("Noto Sans was read", !sans.empty());

  auto *blob = hb_blob_create(sans.data(), static_cast<unsigned>(sans.size()),
                              HB_MEMORY_MODE_READONLY, nullptr, nullptr);
  auto *face = hb_face_create(blob, 0);
  auto *font = hb_font_create(face);
  check("the face has glyphs", hb_face_get_glyph_count(face) > 1000);

  // Kerning: A then V sits closer than A then A, which the font's GPOS table arranges.
  auto kerned = shape(font, "AV");
  auto plain = shape(font, "AH");
  check("AV is two glyphs", kerned.glyphs.size() == 2);
  check("A is kerned against V", kerned.positions[0].x_advance < plain.positions[0].x_advance);

  // A ligature: "ffi" becomes fewer glyphs, all in the cluster of the first f.
  auto ligated = shape(font, "office");
  check("ffi forms a ligature", ligated.glyphs.size() < 6);
  auto unligated = shape(font, "office", "-liga");
  check("without liga there is a glyph per letter", unligated.glyphs.size() == 6);

  // Clusters are byte offsets into the UTF-8: e acute is two bytes, so t's cluster is 2.
  auto accented = shape(font, "\xc3\xa9t");
  check("clusters are byte offsets", accented.glyphs.size() == 2 &&
                                         accented.glyphs[0].cluster == 0 &&
                                         accented.glyphs[1].cluster == 2);

  // A combining mark joins the cluster of the letter before it.
  auto combined = shape(font, "e\xcc\x81t");
  bool joined = !combined.glyphs.empty() && combined.glyphs.back().cluster == 3;
  for (size_t index = 0; index + 1 < combined.glyphs.size(); ++index) {
    joined = joined && combined.glyphs[index].cluster == 0;
  }
  check("a combining mark shares its letter's cluster", joined);

  // The built-in Unicode functions know scripts beyond Latin.
  auto *unicode = hb_unicode_funcs_get_default();
  check("Hebrew is right to left",
        hb_script_get_horizontal_direction(hb_unicode_script(unicode, 0x05d0)) == HB_DIRECTION_RTL);
  check("a combining acute has a combining class",
        hb_unicode_combining_class(unicode, 0x0301) == 230);

  hb_font_destroy(font);
  hb_face_destroy(face);
  hb_blob_destroy(blob);

  if (failures) {
    std::fprintf(stderr, "%d HarfBuzz check(s) failed\n", failures);
    return 1;
  }
  return 0;
}
