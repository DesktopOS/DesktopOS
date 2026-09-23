/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   What a window is wrapped in
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <cstdint>
#include <drawing/icons.h>
#include <drawing/skia.h>
#include <optional>
#include <string>
#include <window/geometry.h>

namespace desktop::font {
class Face;
}

namespace desktop::compositor {

// The geometry and the scale arithmetic are shared with whoever draws into a window, so they live
// in <window/geometry.h> beside the client library rather than here. Named again inside this
// namespace so that the rest of the compositor spells them the way it spells everything else.
using desktop::window::kUnitScale;
using desktop::window::logicalFor;
using desktop::window::pixelsFor;
using desktop::window::Rectangle;

// Borrowed CPU compositor output. Canvas drawing is independent of this storage.
struct Output {
  uint32_t *pixels = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0; // bytes between rows
  uint32_t scale = kUnitScale;
};

// Where on a window a point is. The border and the caption are the compositor's; only kContent is
// the client's, and a press anywhere else never reaches it.
enum class Part {
  kNone,
  kContent,
  kCaption,
  kMinimize,
  kClose,
  kLeft,
  kRight,
  kTop,
  kBottom,
  kTopLeft,
  kTopRight,
  kBottomLeft,
  kBottomRight,
};

// Whether a part is one a drag resizes, which is every edge and every corner.
bool resizes(Part part);

// Which of a frame's edges a part moves. A corner moves one of each, an edge moves one, and
// everything else moves none. Here rather than beside the Seat because both it and the Layout ask:
// one turns a pointer into a dragged edge and the other decides what that edge divides.
bool movesLeftEdge(Part part);
bool movesRightEdge(Part part);
bool movesTopEdge(Part part);
bool movesBottomEdge(Part part);

// What a frame is told about the window inside it.
//
// `hovered` and `pressed` are never both set: a button being held down is not also merely pointed
// at. Both follow the pointer while a button is held, because a press dragged off its button is one
// being taken back. See Pointing in seat.h, which is where a caller gets them.
struct Chrome {
  std::string title;
  bool active = false;
  Part hovered = Part::kNone;
  Part pressed = Part::kNone;

  bool operator==(const Chrome &) const = default;
};

// Compositor-owned window borders, caption and buttons. Clients receive only the
// content rectangle. Geometry uses output pixels so rounding cannot leave gaps
// between the content and border. Drawing needs no I/O and can be tested on the host.
class Frame {
public:
  // The Windows 2000 metrics, in logical units at a scale of 1.0, and they are that system's own
  // numbers rather than numbers that look about right: an eighteen-unit caption, buttons sixteen
  // across and fourteen down -- wider than they are tall -- inset two from the right, two of gap
  // before close, and a sixteen-unit icon at the left. The glyph cell is sixteen tall and sits
  // inside the caption with a unit above and below it.
  //
  // There is no maximize button. Windows are tiled, so a window already has all the room the screen
  // can give it; see layout.h.
  static constexpr uint32_t kRing = 1;
  static constexpr uint32_t kRings = 4;
  static constexpr uint32_t kCaptionHeight = 18;
  static constexpr uint32_t kButtonWidth = 16;
  static constexpr uint32_t kButtonHeight = 14;
  static constexpr uint32_t kButtonInset = 2;
  static constexpr uint32_t kCloseGap = 2;
  static constexpr uint32_t kIconSize = 16;
  static constexpr uint32_t kCaptionPadding = 2;

  // And the size of the title, which is that system's number too: Tahoma Bold at eleven pixels in
  // an eighteen-unit caption. The glyph cell the caption used to be built around was sixteen tall
  // because a bitmap font is a cell; an outline is an em with an ascent above it, and eleven is
  // what fits with a unit of air above and below the ink.
  static constexpr uint32_t kTitleSize = 11;

  // What a title that does not fit ends with. Three periods rather than U+2026, because a caption
  // clipped at a proportional font's advance is already tight and one ellipsis glyph is narrower
  // than the three dots a reader expects at that size.
  static constexpr const char *kEllipsis = "...";

  // How far from a corner the grip that resizes both edges at once reaches along each of them.
  static constexpr uint32_t kCorner = 16;

  // The smallest a tile may be, in logical units. Wide enough that the buttons and something of the
  // title still fit, and tall enough for the caption and a line or two under it: a window shrunk to
  // nothing is a window nobody can press close on.
  //
  // Here rather than beside the Layout because it is a fact about the frame, and the Layout, which
  // works in logical units, is what holds every tile to it.
  static constexpr uint32_t kMinimumWidth = 200;
  static constexpr uint32_t kMinimumHeight = 120;

  // The face the title is drawn in may be null, and a frame with none draws everything but the
  // title. That is not a convenience: the Compositor reads its font off the system volume and the
  // frame tests on the build machine make their own, so a Frame that required one would be a Frame
  // neither could construct until it had one. It is borrowed and has to outlive the frame.
  //
  // `pictures` is the Window icon set, icons/window.json, for the buttons' glyphs and the caption's
  // icon. Null, or a set without one of them, leaves that picture out, for the same reason. Only
  // read here: what the frame keeps are the icons it found, not the set.
  explicit Frame(uint32_t scale, desktop::font::Face *title = nullptr,
                 const drawing::Icons *pictures = nullptr);

  uint32_t border() const { return border_; }
  uint32_t caption() const { return caption_; }

  // What is left for the client, and the frame that would leave it. Empty for a frame with no room
  // in it, which a caller has to have refused before it drew one.
  Rectangle content(const Rectangle &frame) const;
  Rectangle around(const Rectangle &content) const;

  // The same two, in the output's pixels.
  uint32_t minimumWidth() const { return minimumWidth_; }
  uint32_t minimumHeight() const { return minimumHeight_; }

  // The strip the title and the buttons are drawn in, inside the border, and what is in it.
  Rectangle captionOf(const Rectangle &frame) const;
  Rectangle buttonOf(const Rectangle &frame, Part part) const;
  Rectangle iconOf(const Rectangle &frame) const;

  Part hit(const Rectangle &frame, int32_t x, int32_t y) const;

  // Draws chrome in pixel coordinates, clipped to what and the canvas. Content is untouched.
  void paint(SkCanvas &canvas, const Rectangle &frame, const Chrome &chrome,
             const Rectangle &what) const;

private:
  void fill(SkCanvas &canvas, const Rectangle &what, const Rectangle &clip, uint32_t color) const;
  void bevel(SkCanvas &canvas, const Rectangle &what, const Rectangle &clip, uint32_t light,
             uint32_t dark) const;
  void paintCaption(SkCanvas &canvas, const Rectangle &frame, const Chrome &chrome,
                    const Rectangle &clip) const;
  void paintButton(SkCanvas &canvas, const Rectangle &where, Part part, const Chrome &chrome,
                   const Rectangle &clip) const;
  void paintIcon(SkCanvas &canvas, const Rectangle &where, const Rectangle &clip) const;
  void paintTitle(SkCanvas &canvas, const Rectangle &where, const Chrome &chrome,
                  const Rectangle &clip) const;

  desktop::font::Face *title_;
  std::unique_ptr<drawing::Text> text_;
  std::optional<drawing::Icon> close_;
  std::optional<drawing::Icon> minimize_;
  std::optional<drawing::Icon> program_;
  uint32_t scale_;
  uint32_t ring_;
  uint32_t border_;
  uint32_t caption_;
  uint32_t buttonWidth_;
  uint32_t buttonHeight_;
  uint32_t buttonInset_;
  uint32_t closeGap_;
  uint32_t padding_;
  uint32_t icon_;
  uint32_t corner_;
  uint32_t minimumWidth_;
  uint32_t minimumHeight_;
};
} // namespace desktop::compositor
