/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a window is wrapped in
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "include/core/SkImage.h"
#include "statuses.h"
#include <cstdint>
#include <drawing/icons.h>
#include <drawing/skia.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <ui/appearance.h>
#include <utility>
#include <vector>
#include <window/geometry.h>

namespace desktop::compositor {

// Geometry and scale arithmetic are shared with clients, so they live in <window/geometry.h> beside
// the client library, and are imported into this namespace here.
using desktop::window::kUnitScale;
using desktop::window::logicalAt;
using desktop::window::logicalCovering;
using desktop::window::logicalFor;
using desktop::window::pixelsAt;
using desktop::window::pixelsFor;
using desktop::window::Rectangle;

// The screen being composed: its size in pixels and its scale. Where its pixels are is the caller's
// concern, which hands the Scene a canvas to draw into.
struct Output {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t scale = kUnitScale;
};

// Parts of a window. The border and caption belong to the compositor; only kContent belongs to the
// client, and presses elsewhere never reach it. Each tab has kCaption, kMenu, kClose, kFullScreen
// and kFloat parts, which Frame::hit tells apart by index. kMenu is the caption icon, which asks
// the window for its menu.
enum class Part {
  kNone,
  kContent,
  kCaption,
  kMenu,
  kClose,
  kFullScreen,
  kFloat,
  kLeft,
  kRight,
  kTop,
  kBottom,
  kTopLeft,
  kTopRight,
  kBottomLeft,
  kBottomRight,
};

// The sides of a frame that meet a neighboring tile's frame rather than the screen's edge.
struct Sides {
  bool left = false;
  bool top = false;
  bool right = false;
  bool bottom = false;

  constexpr bool operator==(const Sides &) const = default;
};

// A frame's rectangle, in output pixels, and the sides it shares with neighboring tiles. A bare
// rectangle converts to a frame sharing none, as a floating window's is. It compares as a
// rectangle, so a caller that cares compares `shared` too.
struct Bounds : Rectangle {
  constexpr Bounds() = default;
  constexpr Bounds(const Rectangle &area, Sides shared = {}) : Rectangle(area), shared(shared) {}
  constexpr Bounds(int32_t x, int32_t y, uint32_t width, uint32_t height, Sides shared = {})
      : Rectangle{x, y, width, height}, shared(shared) {}

  Sides shared;
};

// Whether a drag on this part resizes: every edge and corner does.
bool resizes(Part part);

// Which frame edges a part moves: one of each for a corner, one for an edge, and none otherwise.
// Here rather than in the Seat because both the Seat and the Layout use it: one turns pointer
// motion into a dragged edge, the other decides what that edge divides.
bool movesLeftEdge(Part part);
bool movesRightEdge(Part part);
bool movesTopEdge(Part part);
bool movesBottomEdge(Part part);

// The window state a frame displays.
//
// `hovered` and `pressed` are never both set. Both follow the pointer while a button is held, since
// dragging a press off its button cancels it. See Pointing in seat.h, where callers get them.
//
// A window alone in its stack shows `title`. One sharing a stack shows every window's title as a
// tab, in `tabs`, with `selected` the index of the one shown; `tab` is the index of the tab that
// `hovered` and `pressed` are in.
//
// `floating` latches the float button. Only a window alone in its caption can float, so it is the
// window's rather than each tab's.
//
// A `dialog`'s caption has only Close, since a dialog always floats over its parent and cannot be
// fullscreen.
struct Chrome {
  std::string title;
  bool active = false;
  Part hovered = Part::kNone;
  Part pressed = Part::kNone;
  std::vector<std::string> tabs;
  uint32_t selected = 0;
  uint32_t tab = 0;
  bool floating = false;
  bool dialog = false;

  // The program's own icon, and in a stack each tab's, from its launcher entries
  // (apps/shell/launcher.md#icons). Null draws the generic program icon.
  std::shared_ptr<const drawing::Icon> icon;
  std::vector<std::shared_ptr<const drawing::Icon>> tabIcons;

  // In a stack, whether each tab not shown asks for attention, as a window that opened without the
  // focus does until it is shown (services/windows.md, Input).
  std::vector<bool> attention;

  // The window's status, and in a stack each tab's, drawn as a mark beside the program's icon. See
  // services/status.md.
  StatusMark status;
  std::vector<StatusMark> statuses;

  bool operator==(const Chrome &) const = default;
};

// Compositor-owned window borders, caption and buttons. Clients receive only the
// content rectangle. Geometry uses output pixels so rounding cannot leave gaps
// between the content and border. Drawing needs no I/O and can be tested on the host.
//
// A border is a rule at its outer edge and the face inside it. Two tiles that meet share one
// splitter of a border's width rather than each drawing a border: the face, a rule and the face
// again. The tile on the right of the splitter or below it draws the rule and the face after it as
// its border on that side, and the tile before it draws only the face before the rule. So a frame
// always rules its left and top, and its right and bottom only at the screen's edge, and where
// three or four tiles meet the rules join in a T or a cross whichever frame is drawn first.
class Frame {
public:
  // In logical units at scale 1.0: a 3-unit border and a 20-unit caption, a unit thinner and two
  // taller than Windows 2000's, with close, fullscreen and float buttons 16 wide and 14 tall,
  // spaced 2 apart and inset 2 from the right, and a 16-unit icon at the left. The buttons and icon
  // are centred in the caption, so the icon has two units above and below it. From the right they
  // are Close, Fullscreen and Float, and a narrow tab drops them in the opposite order. A caption
  // with several tabs has the same in each.
  //
  // There is no maximize button, since a tiled window already has all the space available, and no
  // minimize, since a stack holds windows that are not being looked at. See layout.h.
  static constexpr uint32_t kRing = 1;
  static constexpr uint32_t kRings = 3;
  static constexpr uint32_t kCaptionHeight = 20;
  static constexpr uint32_t kButtonWidth = 16;
  static constexpr uint32_t kButtonHeight = 14;
  static constexpr uint32_t kButtonInset = 2;
  static constexpr uint32_t kIconSize = 16;
  static constexpr uint32_t kMarkSize = 12;
  static constexpr uint32_t kCaptionPadding = 2;

  // The largest caption font size, in logical units: its ink is at most one pixel taller than the
  // 20-unit caption at any scale from 0.5 to 4, and clipping that pixel takes at most the bottom of
  // a descender. appearance.json's maximum for fonts.caption.size; the window frames host test
  // checks it.
  static constexpr uint32_t kLargestTitle = 14;

  // Suffix for a truncated title. Three periods rather than U+2026, since a single ellipsis glyph
  // is narrower than the three dots a reader expects at this size.
  static constexpr const char *kEllipsis = "...";

  // How far along each edge from a corner the two-edge resize grip extends.
  static constexpr uint32_t kCorner = 16;

  // The minimum tile size in logical units: wide enough for the buttons and part of the title, and
  // tall enough for the caption and a line or two below it, so the caption buttons always remain
  // usable.
  //
  // Defined here rather than in Layout because it is a property of the frame; the Layout, which
  // works in logical units, enforces it on every tile.
  static constexpr uint32_t kMinimumWidth = 200;
  static constexpr uint32_t kMinimumHeight = 120;

  // The title text may be null, in which case everything but the title is drawn: the caption
  // family may not be installed. Borrowed; must outlive the frame.
  //
  // The text is sized by the caller, from the system.appearance caption font; the caption is 20
  // units whatever the size, and a title taller than that is centred and clipped.
  //
  // `pictures` is the Window icon set (icons/window.json), for button glyphs and the caption icon.
  // If null, or missing an icon, that picture is omitted. Only read here; the frame keeps the icons
  // it found, not the set.
  //
  // `colors` are the system.appearance colors, copied.
  explicit Frame(uint32_t scale, drawing::Text *title = nullptr,
                 const drawing::Icons *pictures = nullptr, const ui::Colors &colors = {});

  uint32_t border() const { return border_; }
  uint32_t caption() const { return caption_; }

  // The client's area within a frame, and the frame sharing no side that would produce a given
  // content area. Empty for a frame with no room, which callers must reject before drawing.
  Rectangle content(const Bounds &frame) const;
  Rectangle around(const Rectangle &content) const;

  // The minimum size, in output pixels.
  uint32_t minimumWidth() const { return minimumWidth_; }
  uint32_t minimumHeight() const { return minimumHeight_; }

  // The caption strip inside the border, holding the title and buttons.
  Rectangle captionOf(const Bounds &frame) const;

  // One of `tabs` tabs: the caption strip divided among them, exactly, so the last takes what the
  // others round off. The whole strip for a single tab, and for none.
  Rectangle tabOf(const Bounds &frame, uint32_t tabs, uint32_t index) const;

  // The caption buttons and the icon of one tab. Empty where the tab has no room for them, and for
  // a dialog's buttons other than Close.
  Rectangle buttonOf(const Bounds &frame, Part part, uint32_t tabs = 1, uint32_t index = 0,
                     bool dialog = false) const;
  Rectangle iconOf(const Bounds &frame, uint32_t tabs = 1, uint32_t index = 0) const;

  // Where a tab's status mark is drawn: after its icon, before its title. Empty where that leaves
  // less than the mark's own width for the title.
  Rectangle markOf(const Bounds &frame, uint32_t tabs = 1, uint32_t index = 0,
                   bool dialog = false) const;

  // What a press on the icon reaches, kMenu: the caption's height and the icon's width with the
  // padding on either side, so the press need not land on the picture itself. Empty with the icon.
  Rectangle menuOf(const Bounds &frame, uint32_t tabs = 1, uint32_t index = 0) const;

  // The part of a frame of `tabs` tabs at a point. For kCaption, kMenu and the caption buttons,
  // `tab` is set to the index of the tab the point is in. A dialog's frame has only Close.
  Part hit(const Bounds &frame, int32_t x, int32_t y, uint32_t tabs = 1, uint32_t *tab = nullptr,
           bool dialog = false) const;

  // Draws chrome in pixel coordinates, clipped to what and the canvas. Content is untouched.
  // `focus` blends the inactive and active caption colors (0 to 1); negative uses chrome.active.
  // The two gradient images are cached, so intermediate focus values need no new surfaces.
  void paint(SkCanvas &canvas, const Bounds &frame, const Chrome &chrome, const Rectangle &what,
             float focus = -1) const;

  // As much of `text` as fits `room` pixels in `face`, with an ellipsis where it is shortened, as
  // a title is.
  static std::string shortened(drawing::Text &face, std::string_view text, uint32_t room);

private:
  // How far in from each side of a frame its content and caption start.
  struct Insets {
    uint32_t left;
    uint32_t top;
    uint32_t right;
    uint32_t bottom;
  };
  Insets insets(const Bounds &frame) const;

  void fill(SkCanvas &canvas, const Rectangle &what, const Rectangle &clip, uint32_t color) const;
  void bevel(SkCanvas &canvas, const Rectangle &what, const Rectangle &clip, uint32_t light,
             uint32_t dark) const;
  // Where a tab's title may be drawn, from its icon to its buttons, as a left and a right edge.
  std::pair<int32_t, int32_t> titleRoom(const Bounds &frame, uint32_t tabs, uint32_t index,
                                        bool dialog) const;

  void paintCaption(SkCanvas &canvas, const Bounds &frame, const Chrome &chrome,
                    const Rectangle &clip, float focus) const;
  void paintTab(SkCanvas &canvas, const Bounds &frame, const Chrome &chrome, uint32_t index,
                const Rectangle &clip, float focus) const;
  void paintButton(SkCanvas &canvas, const Rectangle &where, Part part, bool hovered, bool pressed,
                   bool latched, const Rectangle &clip) const;
  void paintIcon(SkCanvas &canvas, const Rectangle &where, const Rectangle &clip,
                 const drawing::Icon *own) const;
  void paintTitle(SkCanvas &canvas, const Rectangle &where, std::string_view title, uint32_t color,
                  const Rectangle &clip) const;

  // Colors for the Window set's roles, so the pictures follow the appearance.
  drawing::Palette palette() const;

  // A caption strip's gradient, drawn once for each size and state and then copied. Null if no
  // surface could be made for it.
  sk_sp<SkImage> captionGradient(SkCanvas &canvas, uint32_t width, uint32_t height,
                                 bool active) const;

  drawing::Text *title_;
  ui::Colors colors_;
  std::optional<drawing::Icon> close_;
  std::optional<drawing::Icon> fullScreen_;
  std::optional<drawing::Icon> float_;
  std::optional<drawing::Icon> program_;
  uint32_t scale_;
  uint32_t ring_;
  uint32_t border_;
  // The face a frame draws on a side it shares with the tile after it, before that tile's rule.
  uint32_t before_;
  uint32_t caption_;
  uint32_t buttonWidth_;
  uint32_t buttonHeight_;
  uint32_t buttonInset_;
  uint32_t padding_;
  uint32_t icon_;
  uint32_t mark_;
  uint32_t corner_;
  uint32_t minimumWidth_;
  uint32_t minimumHeight_;

  // Drawn gradients, most recently made last. A cache rather than state, so painting stays const.
  // Rebuilding the Frame, as a change of scale or appearance does, empties it.
  struct Gradient {
    uint32_t width;
    uint32_t height;
    bool active;
    sk_sp<SkImage> image;
  };
  static constexpr size_t kGradientsKept = 16;
  mutable std::vector<Gradient> gradients_;
};
} // namespace desktop::compositor
