#pragma once
#include "include/core/SkRegion.h"
#include <deque>
#include <drawing/icons.h>
#include <drawing/skia.h>
#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <ui/appearance.h>
#include <ui/controls.h>
#include <ui/fonts.h>
#include <unordered_map>

namespace desktop::ui {

// The framework's pictures: every icon in the Controls set (icons/controls.json), copied out of it,
// so the set need not outlive them. Missing pictures are not drawn, as with an empty Pictures,
// which draws the controls without icons. Copies share the icons, which nothing changes once read.
//
// Its layout does not depend on which icons the set holds, so a picture added to the set reaches
// the framework, and programs built against it, without changing this type.
struct Export Pictures {
  Pictures() = default;
  explicit Pictures(const drawing::Icons &set);

  // The installed set, /Desktop/Icons/Controls.icons, or empty pictures if it cannot be read
  // (drawing::Icons::open logs why).
  static Pictures installed();

  // The picture named `name` in the set, a constant from <icons/controls.h>, or null for one the
  // set does not hold.
  const drawing::Icon *find(std::string_view name) const;

  // The picture a glyph draws, or null for one drawn by code, as the battery is, or missing from
  // the set.
  const drawing::Icon *of(Icon glyph) const;
  // The picture a glyph has drawn for 32 units, as a table's tiles show a folder, or null.
  const drawing::Icon *large(Icon glyph) const;

  // These pictures without the one named `name`, as if the set did not hold it.
  Pictures without(std::string_view name) const;

private:
  struct Table;
  std::shared_ptr<const Table> table_;
};

// Draws at the scale `faces` were sized for, over the whole canvas, and outlines its edge when
// `colors` ask for it (Colors::outline). Canvas, faces and picture resources remain caller-owned.
Export bool paint(SkCanvas &canvas, const Tree &tree, Faces &faces, const Pictures &pictures,
                  const Colors &colors);
// Which pixels of a window differ from the frame last presented. It fingerprints what each node
// draws by itself, and the window's background, the root's padding, the overlay, the outline and
// the owner's decoration, by drawing them on a canvas that keeps a hash of each drawing operation
// and the pixels it covers rather than pixels, then compares each with what it drew last frame. An
// operation it cannot hash, such as one with a shader, makes its piece count as changed every
// frame. See library/ui/README.md#drawing-and-shutdown.
class Export Damage {
public:
  // Draws in pixels over what paint draws, as WindowHost::Options::decorate does.
  using Decorate = std::function<void(SkCanvas &)>;

  // The pixels that painting `tree` and `decorate` into a `width` x `height` window would change
  // since the frame last presented: all of them for the first frame, after reset, or when the size
  // or scale changed.
  SkRegion changed(const Tree &tree, Faces &faces, const Pictures &pictures, const Colors &colors,
                   int width, int height, const Decorate &decorate = {});

  // What to draw into a buffer `age` commits old (window::Frame::age) for it to show the frame
  // changed() fingerprinted: those changes and what the commits since the buffer was presented
  // changed, or every pixel when the age is 0 or older than what is remembered.
  SkRegion stale(const SkRegion &changed, uint32_t age) const;

  // The frame changed() last fingerprinted was presented, with `changed` as its damage.
  void presented(SkRegion changed);

  // Forgets the frames presented, so the next is drawn whole.
  void reset();

private:
  struct Piece {
    uint64_t fingerprint = 0;
    SkIRect bounds = SkIRect::MakeEmpty();
    bool comparable = true;
  };
  // Commits remembered for stale(), beyond which a buffer is drawn whole.
  static constexpr size_t kHistory = 4;

  std::unordered_map<Id, Piece> shown_, pending_;
  std::deque<SkRegion> history_; // the damage of the latest commits, newest first
  int width_ = 0, height_ = 0, pendingWidth_ = 0, pendingHeight_ = 0;
  uint32_t scale_ = 0, pendingScale_ = 0;
};

// Paints only the open overlay, as a popup showing it does: its area (Tree::overlayArea) at the
// canvas's origin, over the window color. The popup's host owns its window, scale and
// presentation, as for paint(). False with no overlay open.
Export bool paintOverlay(SkCanvas &canvas, const Tree &tree, Faces &faces, const Pictures &pictures,
                         const Colors &colors);
// Paints shared scrollbar geometry in logical coordinates without a control tree. The caller
// scales the canvas and supplies hover, held-part and arrow-press state.
Export void paintScrollBar(SkCanvas &canvas, const ScrollBar &bar, const Colors &colors,
                           bool pointed = false, ScrollPart part = ScrollPart::None,
                           bool arrowSunk = false);
// Hover text with a flat border: its lines, wrapped to keep the tooltip at most 320 logical units
// wide. Size includes padding and uses the current face.
Export Rect tooltipSize(std::string_view text, Faces &faces);
Export void paintTooltip(SkCanvas &canvas, std::string_view text, Rect area, Faces &faces,
                         const Colors &colors);
// A tip in place (Tip::inPlace): its text on one line, in the face it was drawn in, exactly where
// it was drawn, inside a flat border kInPlaceInset units before it and after it. Its popup's top
// left corner is at inPlaceTipCorner, in whole units, which a zero-height anchor there puts it at
// (a popup goes below its anchor), and it is inPlaceTipSize: as tall as the line, and as wide as
// the text.
inline constexpr float kInPlaceInset = 3;
Export Rect inPlaceTipCorner(const Tip &tip);
Export Rect inPlaceTipSize(const Tip &tip, Faces &faces);
Export void paintInPlaceTip(SkCanvas &canvas, const Tip &tip, Rect area, Faces &faces,
                            const Colors &colors);
} // namespace desktop::ui
