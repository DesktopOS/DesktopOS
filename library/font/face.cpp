/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Faces and glyphs
 *   Desktop Font Library
 **********************************************************/
#include <font/font.h>
#include <text/utf8.h>

#include <ft2build.h>
// clang-format off
#include FT_FREETYPE_H
// clang-format on

#include <unordered_map>
#include <vector>

// No files, channels or system calls, so this also compiles for the build machine: the compositor's
// frame tests draw a real caption with a real face and read the pixels back. Finding and mapping
// fonts is in catalog.cpp, which is target-only.
namespace desktop::font {
namespace {

// FreeType's 26.6 fixed point, in which metrics and advances arrive, rounded to whole pixels.
// Rounded rather than truncated, since truncating each advance would put the end of a line
// somewhere other than where it was measured.
uint32_t rounded(FT_Pos value) { return static_cast<uint32_t>((value + 32) >> 6); }

} // namespace

// One FreeType library and face, and the glyphs rasterized so far.
//
// All glyph coverage goes in one growing arena rather than one allocation each: written once, read
// while the face is open, and freed together. The table stores offsets, since the arena moves as it
// grows.
struct Face::State {
  FT_Library library = nullptr;
  FT_Face face = nullptr;

  struct Kept {
    Glyph glyph;
    size_t coverage = 0;
    uint32_t bytes = 0;
  };

  std::unordered_map<char32_t, Kept> glyphs;
  std::vector<uint8_t> arena;

  // Returned by glyph() and rewritten on each miss: the table's Glyph cannot hold the pointer
  // itself, since the arena it points into may be reallocated by the next rasterized glyph.
  Glyph handed;

  ~State() {
    if (face != nullptr) {
      FT_Done_Face(face);
    }
    if (library != nullptr) {
      FT_Done_FreeType(library);
    }
  }
};

Face::Face(std::unique_ptr<State> state) : state_(std::move(state)) {}

Face::~Face() = default;

std::unique_ptr<Face> Face::open(Bytes data, uint32_t pixels) {
  if (data.data == nullptr || data.size == 0 || pixels == 0) {
    return nullptr;
  }

  auto state = std::make_unique<State>();

  if (FT_Init_FreeType(&state->library) != 0) {
    return nullptr;
  }

  // Over the caller's bytes rather than a path: the caller already mapped the file read-only
  // (shared by every process that maps it), and having FreeType open it again would make a second
  // copy.
  if (FT_New_Memory_Face(state->library, data.data, static_cast<FT_Long>(data.size), 0,
                         &state->face) != 0) {
    return nullptr;
  }

  // Square, since pixels here are square: the display reports one size and a window's scale is one
  // number.
  if (FT_Set_Pixel_Sizes(state->face, pixels, pixels) != 0) {
    return nullptr;
  }

  auto *size = state->face->size;
  if (size == nullptr) {
    return nullptr;
  }

  auto face = std::unique_ptr<Face>(new Face(std::move(state)));

  // The face's design metrics scaled to the size set above. `descender` is negative in the font
  // (measured downward from the baseline); Metrics stores it as a distance.
  face->metrics_.ascent = rounded(size->metrics.ascender);
  face->metrics_.descent = rounded(-size->metrics.descender);
  face->metrics_.advance = rounded(size->metrics.max_advance);

  // At least ascent plus descent, which is how Metrics defines line height. The face's own value
  // usually matches, but each is rounded separately, so the sum can come out a pixel larger.
  // Spacing lines by less than their ink would clip descenders against the next line.
  auto line = rounded(size->metrics.height);
  auto ink = face->metrics_.ascent + face->metrics_.descent;
  face->metrics_.lineHeight = line > ink ? line : ink;

  return face;
}

const Glyph *Face::glyph(char32_t codepoint) {
  auto *state = state_.get();
  if (state->face == nullptr) {
    return nullptr;
  }

  if (auto found = state->glyphs.find(codepoint); found != state->glyphs.end()) {
    state->handed = found->second.glyph;
    state->handed.coverage =
        found->second.bytes == 0 ? nullptr : state->arena.data() + found->second.coverage;
    return &state->handed;
  }

  // Index zero for an uncovered codepoint, the replacement box every font has. FT_Get_Char_Index
  // already returns zero for a miss, so there is nothing to test.
  auto index = FT_Get_Char_Index(state->face, codepoint);

  // FT_LOAD_TARGET_NORMAL is the hinting for the antialiased rasterizer, and the default load uses
  // the face's own bytecode, falling back to the autohinter for faces with poor instructions. This
  // hinting is why this port uses FreeType.
  //
  // FT_LOAD_NO_BITMAP forces glyphs to come from outlines. Faces may carry bitmap strikes for small
  // sizes at whatever bit depth the designer chose (one, two or four bits), while every other glyph
  // is 8-bit coverage. A single output depth is worth more than the strikes, since callers blend
  // coverage into a buffer and would otherwise need a special case.
  if (FT_Load_Glyph(state->face, index, FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_NORMAL) != 0) {
    return nullptr;
  }

  auto *slot = state->face->glyph;
  if (FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) != 0) {
    return nullptr;
  }

  // The load flags above should guarantee this. A glyph arriving in another format is reduced to
  // its advance rather than misread as coverage: a blank column is a visible bug, while reading
  // 1-bit data as 8-bit would crash.
  auto covered = slot->bitmap.pixel_mode == FT_PIXEL_MODE_GRAY && slot->bitmap.num_grays == 256;

  State::Kept kept;
  kept.glyph.left = slot->bitmap_left;
  kept.glyph.top = slot->bitmap_top;
  kept.glyph.width = covered ? slot->bitmap.width : 0;
  kept.glyph.height = covered ? slot->bitmap.rows : 0;
  kept.glyph.advance = rounded(slot->advance.x);
  kept.bytes = kept.glyph.width * kept.glyph.height;
  kept.coverage = state->arena.size();

  // Copied row by row: FreeType's bitmap rows are spaced by its own pitch, while a Glyph's rows are
  // packed. A negative pitch means the bitmap is stored bottom row first (possible in FT_Bitmap,
  // though not from this rasterizer), so rows are taken in the order the sign indicates.
  if (kept.bytes != 0) {
    state->arena.resize(kept.coverage + kept.bytes);
    auto pitch = slot->bitmap.pitch;
    const auto *source = slot->bitmap.buffer;
    if (pitch < 0) {
      source += static_cast<ptrdiff_t>(-pitch) * (kept.glyph.height - 1);
    }

    for (uint32_t row = 0; row < kept.glyph.height; ++row) {
      auto *into =
          state->arena.data() + kept.coverage + static_cast<size_t>(row) * kept.glyph.width;
      for (uint32_t column = 0; column < kept.glyph.width; ++column) {
        into[column] = source[column];
      }
      source += pitch;
    }
  }

  auto placed = state->glyphs.emplace(codepoint, kept).first;
  state->handed = placed->second.glyph;
  state->handed.coverage = kept.bytes == 0 ? nullptr : state->arena.data() + kept.coverage;
  return &state->handed;
}

uint32_t Face::advance(char32_t codepoint) {
  const auto *found = glyph(codepoint);
  return found == nullptr ? 0 : found->advance;
}

uint32_t measure(Face &face, char32_t codepoint) { return face.advance(codepoint); }

uint32_t measure(Face &face, std::string_view text) {
  uint32_t width = 0;
  for (size_t offset = 0; offset < text.size();) {
    width += face.advance(desktop::text::next(text, offset));
  }
  return width;
}

} // namespace desktop::font
