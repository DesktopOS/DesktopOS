/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Faces and glyphs
 *   Desktop Font Library
 **********************************************************/
#include <font/font.h>
#include <font/utf8.h>

#include <ft2build.h>
// clang-format off
#include FT_FREETYPE_H
// clang-format on

#include <unordered_map>
#include <vector>

// No file, no channel and no system call, which is what lets this compile for the build machine as
// well as for the target: the compositor's frame tests draw a real caption with a real face and
// read the pixels back. Finding a font and mapping it is catalog.cpp, and is not.
namespace desktop::font {
namespace {

// FreeType's 26.6 fixed point, which every metric and advance arrives in, rounded to whole pixels.
// Rounded rather than truncated because an advance is a distance and losing most of a pixel from
// each of them puts the end of a line somewhere the measurement did not.
uint32_t rounded(FT_Pos value) { return static_cast<uint32_t>((value + 32) >> 6); }

} // namespace

// One library and one face, and the glyphs drawn from it so far.
//
// The coverage of every glyph goes in one growing arena rather than in an allocation each: they are
// written once, read for as long as the face is open, and freed together. What the table holds is
// an offset into it, because the arena moves when it grows.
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

  // Handed back from glyph(), and rewritten on each miss: the Glyph in the table cannot carry the
  // pointer itself, because the arena it points into is reallocated by the next glyph rasterized.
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

  // Over the caller's bytes rather than over a path. The file is already mapped by whoever opened
  // it -- read-only, off a volume whose pages every process that maps it shares -- and letting
  // FreeType open it again would be a second copy of a megabyte to no end.
  if (FT_New_Memory_Face(state->library, data.data, static_cast<FT_Long>(data.size), 0,
                         &state->face) != 0) {
    return nullptr;
  }

  // Square, because a pixel here is square: the display reports one size and the scale that a
  // window carries is one number.
  if (FT_Set_Pixel_Sizes(state->face, pixels, pixels) != 0) {
    return nullptr;
  }

  auto *size = state->face->size;
  if (size == nullptr) {
    return nullptr;
  }

  auto face = std::unique_ptr<Face>(new Face(std::move(state)));

  // The scaled metrics, which are the face's own design values put through the size set above.
  // `descender` is negative in a font, because it is measured downwards from the baseline, and
  // Metrics states it as a distance.
  face->metrics_.ascent = rounded(size->metrics.ascender);
  face->metrics_.descent = rounded(-size->metrics.descender);
  face->metrics_.advance = rounded(size->metrics.max_advance);

  // At least the two together, which is what Metrics says a line height is. The face's own value
  // usually is -- the three are one set of numbers scaled by one factor -- but each is rounded to
  // a whole pixel on its own, so the sum can come out a pixel over the height it was derived from.
  // A caller spacing lines by a height under the ink it has to hold would clip a descender against
  // the line below, and that is a pixel nobody would find by looking.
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

  // Index zero for a codepoint the face does not cover, which is the marked box every font puts
  // there. FT_Get_Char_Index already returns zero for a miss, so this is not a case to test for --
  // it is what the miss means.
  auto index = FT_Get_Char_Index(state->face, codepoint);

  // FT_LOAD_TARGET_NORMAL is the hinting the antialiasing rasterizer wants, and the default load
  // leaves the face's own bytecode in charge with the autohinter behind it for a face whose
  // instructions are poor. That is the whole reason this port is FreeType.
  //
  // FT_LOAD_NO_BITMAP makes the outline the only thing a glyph can come from. A face may carry
  // bitmap strikes for small sizes, and taking one would hand back a picture at whatever depth its
  // designer chose -- one bit, two, four -- where every other glyph is eight-bit coverage. One
  // depth out of here is worth more than a strike: what is above this mixes coverage into a
  // buffer, and a glyph that is not coverage is a glyph it would have to special-case.
  if (FT_Load_Glyph(state->face, index, FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_NORMAL) != 0) {
    return nullptr;
  }

  auto *slot = state->face->glyph;
  if (FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL) != 0) {
    return nullptr;
  }

  // Which the load flag above should have made certain. A glyph that arrives as anything else is
  // dropped to its advance rather than read as coverage it is not: a column of blank in a line of
  // text is a bug somebody can see, and reading one bit per pixel as eight is a crash.
  auto covered = slot->bitmap.pixel_mode == FT_PIXEL_MODE_GRAY && slot->bitmap.num_grays == 256;

  State::Kept kept;
  kept.glyph.left = slot->bitmap_left;
  kept.glyph.top = slot->bitmap_top;
  kept.glyph.width = covered ? slot->bitmap.width : 0;
  kept.glyph.height = covered ? slot->bitmap.rows : 0;
  kept.glyph.advance = rounded(slot->advance.x);
  kept.bytes = kept.glyph.width * kept.glyph.height;
  kept.coverage = state->arena.size();

  // Copied out row by row rather than wholesale: FreeType's own bitmap is spaced by a pitch it
  // chose, and a Glyph's rows are packed. The pitch is negative for a bitmap stored bottom row
  // first, which is a thing FT_Bitmap can be and this rasterizer's output is not; take the rows in
  // the order the sign says either way.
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
    width += face.advance(next(text, offset));
  }
  return width;
}

int32_t draw(const Target &into, Face &face, char32_t codepoint, int32_t pen, int32_t baseline,
             uint32_t colour, const Rectangle &clip) {
  const auto *drawn = face.glyph(codepoint);
  if (drawn == nullptr) {
    return pen;
  }

  if (into.pixels == nullptr || drawn->coverage == nullptr) {
    return pen + static_cast<int32_t>(drawn->advance);
  }

  // Met with the target's own bounds here rather than trusted from the caller, so that a clip
  // nobody narrowed still cannot write outside the buffer.
  auto within = clip.meet({0, 0, into.width, into.height});
  if (within.empty()) {
    return pen + static_cast<int32_t>(drawn->advance);
  }

  auto left = pen + drawn->left;
  auto top = baseline - drawn->top;

  for (uint32_t row = 0; row < drawn->height; ++row) {
    auto y = top + static_cast<int32_t>(row);
    if (y < static_cast<int32_t>(within.y) || y >= static_cast<int32_t>(within.bottom())) {
      continue;
    }

    const auto *coverage = drawn->coverage + static_cast<size_t>(row) * drawn->width;
    auto *pixels = reinterpret_cast<uint32_t *>(reinterpret_cast<uint8_t *>(into.pixels) +
                                                static_cast<size_t>(y) * into.stride);

    for (uint32_t column = 0; column < drawn->width; ++column) {
      auto x = left + static_cast<int32_t>(column);
      if (x < static_cast<int32_t>(within.x) || x >= static_cast<int32_t>(within.right())) {
        continue;
      }

      pixels[x] = mix(pixels[x], colour, coverage[column]);
    }
  }

  return pen + static_cast<int32_t>(drawn->advance);
}

int32_t draw(const Target &into, Face &face, std::string_view text, int32_t pen, int32_t baseline,
             uint32_t colour, const Rectangle &clip) {
  for (size_t offset = 0; offset < text.size();) {
    pen = draw(into, face, next(text, offset), pen, baseline, colour, clip);
  }
  return pen;
}
} // namespace desktop::font
