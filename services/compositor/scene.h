/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Compositing a screen out of windows
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "frame.h"
#include "include/core/SkColorFilter.h"
#include "include/core/SkColorSpace.h"
#include "include/core/SkImage.h"
#include "include/core/SkMaskFilter.h"
#include "include/core/SkRegion.h"
#include <cstddef>
#include <cstdint>
#include <drawing/transition.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

class SkRegion;

namespace desktop::compositor {

// A window buffer the display can show as it is; see buffers.h.
struct Scanout;

// The last frame a window committed. Kept so an uncovered window can be redrawn immediately, rather
// than staying blank until its client responds.
//
// The image is the backend's: on the CPU path, a raster image read in place from the window's
// pageset. The release rule protects it while the window is live; keep retains its backing
// resources through a closing fade after the client channel has gone.
struct Buffer {
  Buffer() = default;
  Buffer(sk_sp<SkImage> image, uint32_t scale, std::shared_ptr<void> keep = {},
         bool translucent = false)
      : keep(std::move(keep)), image(std::move(image)), scale(scale), translucent(translucent) {}

  // Before the image so its backing resources are destroyed after it.
  std::shared_ptr<void> keep;
  sk_sp<SkImage> image;
  uint32_t scale = kUnitScale;

  // Premultiplied pixels blended over what is beneath, rather than opaque ones that hide it; and
  // of those, translucent only where surfaces embedded in the window are placed, and drawn as
  // opaque pixels, hiding what is beneath, everywhere else. See Scene::embed.
  bool translucent = false;
  bool opaqueAround = false;

  // What the image is drawn through, for one brighter than the output gets, and in a still, for one
  // brighter than its white; see drawing::toneMap. Null for the rest.
  sk_sp<SkColorFilter> toneMap;
  sk_sp<SkColorFilter> stillToneMap;

  // What lets the display show the buffer as it is, when it can; see WindowMemory::scanout.
  std::shared_ptr<Scanout> scanout;

  uint32_t width() const { return image ? static_cast<uint32_t>(image->width()) : 0; }
  uint32_t height() const { return image ? static_cast<uint32_t>(image->height()) : 0; }
};

// The screen as a stack of windows, plus what needs redrawing.
//
// It has no channel or display and allocates no client buffers: it draws into a caller-provided
// canvas with supplied images and backing-resource ownership. The same rules serve any canvas
// and can be tested on the build machine.
class Scene {
public:
  // Only surfaces above the tiled desktop cast shadows. All windows except the panel and a drag's
  // icon fade in with their first visible buffer and out when forgotten. Input geometry is always
  // immediate, and drawn geometry is too except for a tile place() eases. A trusted window shades
  // the whole output beneath it, with or without effects, since that shade is what no client's
  // window can draw; see services/windows.md, The trusted path. A drag's icon follows the pointer,
  // with no shadow; see services/windows.md, Drag and drop.
  enum class Surface { kFlat, kFloating, kPopup, kDialog, kPanel, kTrusted, kIcon };

  // Effects are enabled only by the GPU backend. Turning them off finishes transitions and
  // redraws the screen without shadows, dimming, attention or drop confirmation; no animation
  // work remains on the CPU path.
  void setEffects(bool enabled);

  // Samples active transitions at a monotonic time in microseconds, damaging their old and new
  // pixels. The caller schedules another paced pass while animating(), without an idle timer.
  void advance(uint64_t now);
  bool animating() const;

  // Past this many rectangles, damage collapses to their bounding rectangle. Over-copying is
  // cheaper than an unbounded list with a flush per entry.
  static constexpr size_t kMaximumDamage = 16;

  // Sets the output. Everything is damaged, since what the target already holds is unknown.
  //
  // `title` is the caption face and may be null, in which case frames are drawn without text.
  // Borrowed; it must outlive this.
  //
  // `window` is the Window icon set, read here and not kept. If null, frames are drawn without
  // their pictures. See Frame.
  //
  // `colors` are the system.appearance colors for frames, the desktop and the fill behind an
  // outdated buffer. Attaching again with new colors is how an appearance change is applied.
  void attach(const Output &output, drawing::Text *title = nullptr,
              const drawing::Icons *window = nullptr, const ui::Colors &colors = {});
  const Output &output() const { return output_; }
  const Frame &frame() const { return frame_; }

  // Shows a picture where no window covers, in place of the desktop color: an opaque raster image
  // the output's size, copied pixel for pixel, which composeWallpaper makes. Null shows the color.
  // Kept across attach(), so an output of a new size shows the picture made for the last, from the
  // top left with the color past its edges, until it is given its own. Damages the whole output. On
  // the GPU the image is uploaded once and must not change afterwards.
  void setWallpaper(sk_sp<SkImage> wallpaper);

  // Has the first `rows` of the output black in place of the wallpaper: those beside a camera,
  // above a fullscreen window that leaves them out. Damages them.
  void blacken(uint32_t rows);

  // Adds a window on top, or moves an existing one. Both rectangles are in output pixels: `frame`
  // is the whole window including chrome, with the sides it shares with neighboring tiles, and
  // `content` is where the client's buffer goes. Identical rectangles mean an undecorated window.
  // `parent` is a dialog's direct parent, or zero. A shown child dims that parent's frame with
  // effects; each parent is shaded once even when several children are shown. stationary keeps
  // a surface fixed during workspace slides; panels and popups are always stationary.
  //
  // `ease` is the monotonic time in microseconds of a layout change that moves tiles, such as a
  // split or a close. With effects, a shown tile, flat and not stationary before and after, then
  // moves its frame from where it is drawn to the new one over 120 ms. Only the frame moves: the
  // buffer is drawn at its own size from the content's top-left corner, cropped, with the face
  // color filling any gap, as an outdated buffer is, so its text is never stretched. A later
  // placement elsewhere without `ease` lands at once; one that changes nothing leaves the move
  // running.
  //
  // A shown kPopup given another content size than its buffer was shown for stays drawn as it is,
  // where it is, until show() gives it a buffer for the new size, so an overlay changes size in one
  // step.
  void place(uint32_t window, const Bounds &frame, const Rectangle &content,
             Surface surface = Surface::kFlat, uint32_t parent = 0, bool stationary = false,
             std::optional<uint64_t> ease = std::nullopt);

  // Paints the workspace without the panel, popups or other stationary surfaces, where a slide
  // in progress has it, or with `atRest`, where it is once that is over. Does not consume damage.
  // Used to capture an independent outgoing image before hidden clients may reuse their buffers.
  void paintWorkspace(SkCanvas &canvas, const Rectangle &area, bool atRest = false);

  // A window of a workspace not shown and where it would be, as place() has them.
  struct Unshown {
    uint32_t window = 0;
    Bounds frame;
    Rectangle content;
    Surface surface = Surface::kFlat;
  };

  // Paints a workspace not shown, whose windows are `windows`, bottom to top, with the last buffer
  // and chrome each was given, as paintWorkspace() would once they were placed. One never shown a
  // buffer is left out. They have then been seen, so they appear at once when next placed rather
  // than fading in.
  void paintHidden(SkCanvas &canvas, const Rectangle &area, std::span<const Unshown> windows);

  // How long a slide between workspaces takes, in microseconds.
  static constexpr uint64_t kWorkspaceDuration = 180'000;

  // Slides an independent outgoing image out and the live workspace in over `duration`. The image
  // covers area, in output pixels. Forward enters from the right; backward enters from the left.
  // `covered` is how much of the way is behind it already, from 0 to 1, as after a swipe. A caller
  // captures paintWorkspace() at now before changing placement to retarget smoothly.
  // Closing workspace images depart with the captured view. No image, empty area or disabled
  // effects switches immediately. Input geometry stays granted.
  void slideWorkspace(sk_sp<SkImage> outgoing, const Rectangle &area, bool forward, uint64_t now,
                      float covered = 0, uint64_t duration = kWorkspaceDuration);
  void settleWorkspace();

  // Holds the live workspace, whose area is `area` in output pixels, `position` of its width away
  // from its place until it is moved again, let go or settled: toward the left where positive, with
  // the picture given for the workspace after it coming in from the right, and the other way where
  // negative. Where there is no picture the wallpaper shows, shaded. Does nothing without effects.
  void holdWorkspace(float position, const Rectangle &area);
  // Gives a held workspace the picture beside it on one side, which covers its area.
  void setBeside(bool after, sk_sp<SkImage> picture);
  // Lets a held workspace ease back to its place.
  void releaseWorkspace(uint64_t now, uint64_t duration);
  // Whether the workspace is held or sliding, and where it is, as holdWorkspace() takes it: 0 in
  // its place.
  bool sliding() const { return !workspaceArea_.empty(); }
  float workspacePosition() const { return workspacePosition_.value; }

  // Finishes all transient desktop imagery, including closing windows, slides, eased tiles and
  // drop effects, and damages the whole output. Used when entering or leaving fullscreen
  // presentation.
  void settleEffects();

  // Removes the live window immediately. With effects, its last buffer and backing resources
  // remain drawable for a 120 ms fade at the same stack position. now is monotonic microseconds.
  void forget(uint32_t window, uint64_t now = 0);

  // Moves a live window to the top, preserving the order around closing images until they fade.
  //
  // The stack order is the draw order, and place() puts new windows on top, so without this a
  // window created after an overlay would cover it. Does nothing if the window is already on top or
  // unknown.
  void raise(uint32_t window);

  // Moves live windows to the top together, the last of them topmost. Windows already in that order
  // are not a change, so it can be called on every pass. Unknown ones are skipped.
  void raise(std::span<const uint32_t> windows);

  // Sets chrome and, with effects, eases its focus colors. Other chrome state changes immediately.
  // Only the caption is damaged. `now` is monotonic microseconds; CPU callers need no clock read.
  void decorate(uint32_t window, const Chrome &chrome, uint64_t now = 0);

  // Briefly emphasizes the frame of a dialog whose blocked parent was pressed.
  void emphasize(uint32_t window, uint64_t now);

  // Sets the frame a window shows. A window with no buffer is not drawn and does not hide what is
  // below.
  //
  // The buffer is drawn to fill the content rectangle it was shown for, resampled if the sizes
  // differ, which is how a client rendering at another scale is displayed. Once place() gives the
  // window a different content size, the buffer is outdated: the client has been asked to redraw,
  // so until the next show() the buffer is drawn unscaled from the content's top-left corner,
  // cropped, with the window face color filling any gap, or for a translucent window, what is
  // beneath it. Resampling a full screen of outdated buffers took seconds on the CPU path, and the
  // client is about to replace them anyway. A kPopup waits at its old size instead; see place().
  void show(uint32_t window, const Buffer &buffer);

  // Whether a buffer committed at another scale than the output's is resampled with linear
  // filtering, rather than taking the nearest pixel. Linear is smoother but costs a filter per
  // pixel. The GPU uses hardware texture filtering; the CPU would filter in software, so the
  // Screen turns it on only for GPU composition.
  // Every resampled window is damaged when this changes. An outdated buffer is drawn unscaled
  // either way.
  void setSmoothResampling(bool smooth);

  // Shows what is beneath a translucent window through smoked glass (drawing::smokedGlass), or
  // without effects, draws `plain`, an 0xAARRGGBB color, beneath it instead; or without `plain`,
  // as at first, does neither. For a window without chrome whose buffer covers it evenly, as one of
  // the desktop's own surfaces is.
  void setBackdrop(uint32_t window, std::optional<uint32_t> plain);

  // Marks a screen rectangle for redraw. `damageWindow` takes a rectangle in a window's buffer
  // pixels, as a client's commit carries, and clips it to that window.
  void damage(const Rectangle &what);
  void damageWindow(uint32_t window, const Rectangle &what);

  // Embeds `surface` in `window` beneath `area` of the window's buffer, in its pixels, or moves it
  // there: the buffer show() gives it, by `surface` as for a window, is drawn beneath the window's
  // own, scaled to fill the area, and clipped to the window's content, so it shows where the
  // window's buffer is translucent, and damageWindow() takes a rectangle in its pixels. An opaque
  // one hides what is beneath the window, so a window drawn over one hides what is below it there
  // too. An empty area takes it off the window until it is placed again, keeping its buffer. It
  // goes with its window, and with the window's closing image. See services/windows.md, Embedded
  // surfaces.
  void embed(uint32_t window, uint32_t surface, const Rectangle &area);

  // The surface takes no more buffers or damage, and goes when its window next shows a buffer,
  // showing its last until then, so the window can draw what is to be there in its place first.
  void unembed(uint32_t surface);

  bool dirty() const { return !damage_.empty(); }

  // What is marked for redraw, as composite() would draw it.
  const std::vector<Rectangle> &damaged() const { return damage_; }

  // Draws the damage into `canvas`, whose pixels are the output's, and returns the changed
  // rectangles to send to the display. Consumes the damage.
  std::vector<Rectangle> composite(SkCanvas &canvas);

  // The buffer that alone makes up the whole output, if one does, and in `window` whose: a window's
  // drawn pixel for pixel over all of it, without chrome, opaque, fully faded in and neither dimmed
  // nor emphasized, with nothing drawn over it (no other window, closing image, hint, drop outline,
  // tip, selection or cursor) and nothing animating. Showing that buffer as it is shows what
  // composite() would draw. Below the rows that are black, if any are (blacken). Null for none.
  const Buffer *sole(uint32_t *window = nullptr) const;

  // Consumes the damage as composite() does, for a pass that shows sole()'s buffer instead.
  void takeDamage() { damage_.clear(); }

  // Where a dragged window would land, in output pixels: the selection color, translucent, inside a
  // two-unit rule of it, over the windows and under the cursor. With effects it eases between
  // targets over 120 ms and fades in at the first target. Empty removes it immediately, so no
  // hint remains after a drop. `now` is monotonic time in microseconds; retargeting samples the
  // previous transition at that time so continuous pointer reports cannot stall it. hint()
  // returns the target rather than the animated rectangle.
  void hint(const Rectangle &area, uint64_t now);
  const Rectangle &hint() const { return hint_; }

  // A successful drop briefly shows a fading outline at the granted destination. No retained
  // client image is needed. Cancellation uses hint({}, now) and never confirms a drop.
  void confirmDrop(const Rectangle &area, uint64_t now);

  // What an inspector is pointing at, in output pixels: the selection color, a quarter opaque,
  // inside a two-unit rule of it, as a hint is drawn but at once, over the windows and the hint and
  // under the cursor. Empty removes it. See Compositor.highlight.
  void highlight(const Rectangle &area);
  const Rectangle &highlight() const { return highlight_; }

  // A line of text in a small frame, whose top left corner is at `x` and `y` in output pixels, or
  // as far left of there as keeps it on the output, and shortened with an ellipsis where it is
  // wider than that: a tab's status, beneath the tab. In the caption's face, over the windows and
  // under the cursor. Empty takes it away.
  void tip(std::string_view text, int32_t x, int32_t y);
  const std::string &tip() const { return tip_; }

  // While a person draws a screenshot's selection, the output is shaded but for `area`, in output
  // pixels, which has a two-unit rule of the selection color around it; an empty one leaves it all
  // shaded. Over everything else and under the cursor. stopSelecting() takes it away.
  void select(const Rectangle &area);
  void stopSelecting();

  // What a screenshot shows; see services/windows.md, Screenshots.
  struct Still {
    // Windows left out of a picture of everything, or with `only`, the windows a picture is of,
    // over nothing and without their shadows.
    std::vector<uint32_t> windows;
    bool only = false;
  };

  // Paints `area` of the output as `still` says, in output pixels: the live windows where they are
  // placed, without closing images, a workspace slide, a hint, a highlight, a tip, a selection or
  // the cursor. Leaves what `still` does not cover as it was. HDR windows are drawn as an output of
  // ordinary range shows them, whatever this output's. Does not consume damage.
  void paintStill(SkCanvas &canvas, const Rectangle &area, const Still &still);

  // The part of the output the frames of those of `windows` that are drawn lie within.
  Rectangle extentOf(const std::vector<uint32_t> &windows) const;

  // The pointer position in output pixels; the cursor's hotspot (the arrow's tip) is drawn at this
  // point.
  //
  // Drawn last, over everything, and redrawn inside whatever damage it overlaps, so nothing is
  // saved beneath it. That works because compositing redraws from window buffers rather than
  // editing the screen, the same property that makes uncovering a window cheap.
  void placeCursor(int32_t x, int32_t y);
  void hideCursor();

  // Whether the display engine draws the cursor instead of this: it is then neither drawn nor
  // damaged, so moving it costs a pass nothing, and what the Scene last drew of it is damaged away.
  void setCursorOnDisplay(bool onDisplay);
  bool cursorOnDisplay() const { return cursorOnDisplay_; }

  // Where the pointer is, and whether a cursor is shown there.
  int32_t cursorX() const { return cursorX_; }
  int32_t cursorY() const { return cursorY_; }
  bool cursorShown() const { return cursorShown_ && (arrow_ || picture_); }

  // The cursor drawn on its own, for a display that draws it: premultiplied pixels, little-endian
  // 0xAARRGGBB, rows packed, in the space the output composes in, and where the pointer is in them.
  struct CursorImage {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t hotspotX = 0;
    uint32_t hotspotY = 0;
    std::vector<uint32_t> pixels;
  };

  // The image for the current cursor, its sRGB colors converted into `space`, or sRGB's numbers if
  // null; or none: there is no cursor, or it is larger than `maximumSide` to a side or
  // `maximumBytes` of pixels. A display blends its cursor into what the output composed, so it
  // takes the composition space; see services/color.md, Composition.
  std::optional<CursorImage> cursorImage(uint32_t maximumSide, size_t maximumBytes,
                                         sk_sp<SkColorSpace> space = nullptr) const;

  // A pointer image from the Cursors set and the soft shadow it casts down and to the right. The
  // shadow's outline costs path operations, so the Screen builds one of these per cursor at startup
  // rather than whenever the cursor changes.
  struct Cursor {
    explicit Cursor(drawing::Icon icon);

    drawing::Icon icon;
    // The icon's silhouette, which the shadow is drawn from, in the icon's units.
    SkPath shadow;
    // The icon and its shadow, in the icon's units from its viewBox corner, rounded out to whole
    // units so the area is a whole number of pixels at every whole-number scale.
    SkRect bounds;
  };

  // The pointer image; the Screen chooses which. Empty draws no pointer, as does a Scene never
  // given one. Both the old and new image areas are damaged.
  void setCursor(std::optional<Cursor> cursor);

  // A pointer picture a client supplied, which replaces the icon: its pixels, its hotspot in them,
  // and how many of its pixels make a logical unit, in 120ths, as a commit's scale. It is resampled
  // to the output's scale. Null draws no pointer.
  struct Picture {
    sk_sp<SkImage> image;
    uint32_t hotspotX = 0;
    uint32_t hotspotY = 0;
    uint32_t scale = kUnitScale;
  };
  void setCursor(std::shared_ptr<const Picture> picture);

  // The screen area the cursor and its shadow cover, which is damaged when it moves.
  Rectangle cursor() const;

  // Live windows only; closing images are excluded.
  size_t windows() const;

private:
  using Transition = drawing::Transition;

  // A surface embedded in a window: where it goes in the window's buffer, in its pixels, what it
  // shows, and whether its channel has closed, so it goes with the window's next buffer. See
  // embed() and unembed().
  struct Embedded {
    uint32_t identifier = 0;
    Rectangle area;
    Buffer buffer;
    bool gone = false;
    bool shown() const { return buffer.image != nullptr && !area.empty(); }
    // An opaque buffer shown fills the hole its window leaves for it.
    bool fills() const { return shown() && !buffer.translucent; }
  };

  struct Window {
    uint32_t identifier = 0;

    // The whole window and the client's part of it, as drawn. Two rectangles rather than one plus
    // an inset, since the inset is Frame's calculation and should not be stored twice. Equal means
    // no chrome.
    Bounds frame;
    Rectangle where;
    Buffer buffer;
    Chrome chrome;

    // Where place() put it. The drawn rectangles equal these except while an eased move carries
    // them from `movedFrame` toward these, or while an overlay is `held` as it was until its client
    // draws the new size. See place().
    Bounds placedFrame;
    Rectangle placed;
    Bounds movedFrame;
    bool held = false;
    Transition motion{.value = 1, .from = 1, .target = 1};

    // The size of `placed` when the buffer was shown. See show().
    uint32_t fittedWidth = 0;
    uint32_t fittedHeight = 0;

    Surface surface = Surface::kFlat;
    bool stationary = false;
    Transition opacity{.value = 1, .from = 1, .target = 1};
    bool appeared = false;
    bool closing = false;
    bool chromeSet = false;
    Transition focus;
    // Direct parent of a dialog, independent of the Seat's choice of innermost modal target.
    uint32_t parent = 0;
    Transition dim;
    Transition attention;

    // Surfaces embedded in it, drawn beneath its buffer in this order.
    std::vector<Embedded> embedded;

    // See setBackdrop(). `glass` is what is seen beneath `glassArea`, the part of the window on the
    // output, kept until something beneath it there changes, which empties it: its own frames show
    // the same glass.
    std::optional<uint32_t> backdrop;
    sk_sp<SkImage> glass;
    Rectangle glassArea;

    // Whether it hides everything beneath its frame: fully faded in and drawn from opaque pixels.
    bool opaque() const { return opacity.value == 1 && !buffer.translucent; }

    bool castsShadow() const {
      return surface == Surface::kFloating || surface == Surface::kPopup ||
             surface == Surface::kDialog || surface == Surface::kTrusted;
    }
    bool decorated() const { return frame != where; }
    bool outdated() const { return fittedWidth != placed.width || fittedHeight != placed.height; }

    // Whether the buffer is stretched to the size it was shown for, which unless it is held is
    // that of `placed`, rather than copied pixel for pixel.
    bool resampled() const {
      return (held || !outdated()) &&
             (buffer.width() != fittedWidth || buffer.height() != fittedHeight);
    }

    // Draws it where it was placed, ending any move or hold.
    void land();

    // Sets the drawn rectangles from the move's progress.
    void follow();

    // A window with no buffer yet is not drawn and does not hide what is below, and its chrome
    // follows the same rule: no empty frame appears while waiting for the first commit.
    bool shown() const {
      return buffer.image != nullptr && !placed.empty() && !placedFrame.empty();
    }
  };

  Window *find(uint32_t window);
  size_t indexOf(const Window &window) const {
    return static_cast<size_t>(&window - windows_.data());
  }
  void appear(Window &window);

  // The live window `surface` is embedded in and the surface, or nulls, as for one gone.
  std::pair<Window *, Embedded *> findEmbedded(uint32_t surface);

  // Where an embedded surface's `area`, in its window's buffer pixels, is drawn on the screen,
  // before it is clipped to the window's content: offset from the content's corner, or scaled as
  // the buffer is when it is resampled. Empty while the window has no buffer.
  Rectangle embeddedOn(const Window &window, const Rectangle &area) const;
  void drawEmbedded(SkCanvas &canvas, const Window &window, const Rectangle &part);

  // Where its placed surfaces show through its buffer on the screen, within its content, with
  // each surface.
  std::vector<std::pair<Rectangle, const Embedded *>> holes(const Window &window) const;
  // Whether the window hides everything beneath it in `what`: it is fully faded in, and its
  // opaque buffer, or its buffer opaque around its surfaces and an opaque surface shown in each
  // hole `what` meets, or an opaque surface holding all of `what`, covers it.
  bool hides(const Window &window, const Rectangle &what) const;
  // Where it hides what is beneath it, as hides() says: its frame for an opaque window, its frame
  // but for its unfilled holes for one opaque around them, and otherwise its filled holes. Empty
  // for one not fully faded in.
  SkRegion hiding(const Window &window) const;

  // A missing stationary selector draws the whole stack. Workspace and global passes select
  // their respective surfaces; only the workspace pass fills the uncovered background. A still
  // selects the live windows it shows.
  // Only the windows below the one at `end` are drawn.
  static constexpr size_t kAll = SIZE_MAX;
  void drawWindows(SkCanvas &canvas, const Rectangle &what,
                   std::optional<bool> stationary = std::nullopt, bool background = true,
                   const Still *still = nullptr, size_t end = kAll);
  void drawScene(SkCanvas &canvas, const Rectangle &what, size_t end = kAll);
  void drawBackdrop(SkCanvas &canvas, size_t index, const Rectangle &part);
  void drawGlint(SkCanvas &canvas, const Window &window, const Rectangle &part);
  // What is seen beneath a window with a backdrop, or null where none can be made.
  sk_sp<SkImage> glassOf(size_t index, SkCanvas &canvas);
  void fill(SkCanvas &canvas, const Rectangle &what, uint32_t color);
  // The wallpaper, and the desktop color where it does not reach.
  void drawBackground(SkCanvas &canvas, const SkRegion &everywhere);
  void draw(SkCanvas &canvas, const Window &window, const Rectangle &what);
  // The window's buffer over its embedded surfaces, into `part` of its content.
  void drawBuffer(SkCanvas &canvas, const Window &window, Rectangle part);
  void drawWindow(SkCanvas &canvas, size_t index, const Rectangle &what, bool shadow);

  // Marks `what` for redraw where the change is to the window at `index` or to what is drawn with
  // it, so that glass over it shows the change and glass beneath does not look again; or for
  // mark(), where it is to what is drawn over every window.
  void damageAt(size_t index, const Rectangle &what);
  void mark(const Rectangle &what);
  // Has the glass at `index`, if there is any over `what`, look at what is beneath it again.
  void lookAgain(size_t index, const Rectangle &what);
  void dropGlass();
  // `what`, or with it all of a workspace out of its place that it lies in.
  Rectangle expanded(const Rectangle &what) const;
  void drawCursor(SkCanvas &canvas, const Rectangle &what);
  void drawHint(SkCanvas &canvas, const Rectangle &what);
  void advanceHint(uint64_t now);
  void finishTransitions();
  void drawEmphasis(SkCanvas &canvas, const Window &window, const Rectangle &what);
  void drawOutline(SkCanvas &canvas, const Rectangle &area, float alpha);
  void drawTip(SkCanvas &canvas, const Rectangle &what);
  void drawSelecting(SkCanvas &canvas, const Rectangle &what);
  // The selection with the rule around it.
  Rectangle ruled(const Rectangle &selection) const;
  // Whether `still` shows the window.
  static bool shows(const Still &still, const Window &window);
  void drawShadow(SkCanvas &canvas, const Rectangle &area, const Rectangle &what);
  void prepareShadows();
  Rectangle footprint(const Window &window) const;
  Rectangle shadowBounds(const Rectangle &area) const;
  bool dimmed(const Window &window) const;

  // How many pixels one logical unit of the cursor becomes. The cursor has a physical size, like a
  // glyph, so it follows the output scale, and it is not rounded, since the arrow is a path.
  float cursorFactor() const;

  // What the image and its shadow cover, in pixels from the pointer, rounded outward.
  SkIRect cursorExtent() const;

  // The pointer image, in pixels from the pointer, onto `canvas`.
  void paintCursor(SkCanvas &canvas) const;

  // The pointer image, or the client's picture instead. With neither, nothing is drawn or damaged
  // for it.
  std::optional<Cursor> arrow_;
  std::shared_ptr<const Picture> picture_;

  Output output_;

  // Border width and caption contents, which follow the output scale, since a frame has a physical
  // size like a glyph.
  Frame frame_{kUnitScale};

  // Kept so a Frame recreated for a new scale uses the same face. Not owned; see attach().
  drawing::Text *title_ = nullptr;

  // Bottom to top. Later windows cover earlier ones; Layout decides the order.
  std::vector<Window> windows_;
  std::vector<Rectangle> damage_;

  // A workspace out of its place: its area, empty while it is in it, how far away it is, as
  // holdWorkspace() has it, and pictures of the workspaces on either side, independent of live
  // client buffers. The pictures go on completion, retargeting or reattachment.
  Rectangle workspaceArea_;
  Transition workspacePosition_;
  sk_sp<SkImage> workspaceBefore_;
  sk_sp<SkImage> workspaceAfter_;

  // Shown where no window covers: the wallpaper, and the color where it does not reach.
  uint32_t background_ = ui::Colors{}.desktop;
  sk_sp<SkImage> wallpaper_;
  uint32_t black_ = 0;

  // The window face, shown beside an outdated opaque buffer. See show().
  uint32_t face_ = ui::Colors{}.face;

  // What an inspector is pointing at; see highlight().
  Rectangle highlight_;

  // The text over the windows and where it is drawn, its frame included; see tip().
  std::string tip_;
  Rectangle tipArea_;
  ui::Colors colors_;

  // A screenshot's selection, engaged while one is being drawn; see select().
  std::optional<Rectangle> selecting_;

  // Where a dragged window would land, and the color it is shown in. See hint().
  Rectangle hint_;
  Rectangle hintDrawn_;
  Rectangle hintFrom_;
  float hintAlpha_ = 1;
  float hintFromAlpha_ = 1;
  bool hintMoving_ = false;
  std::optional<uint64_t> hintStart_;
  Rectangle drop_;
  Transition dropFade_;
  uint32_t selection_ = ui::Colors{}.selection;

  int32_t cursorX_ = 0;
  int32_t cursorY_ = 0;
  bool cursorShown_ = false;
  bool cursorOnDisplay_ = false;

  // While paintStill draws, which draws in ordinary range whatever the output's, and whether what
  // it draws is over nothing.
  bool paintingStill_ = false;
  bool paintingAlone_ = false;
  bool smoothResampling_ = false;
  bool effects_ = false;
  sk_sp<SkMaskFilter> contactShadow_;
  sk_sp<SkMaskFilter> ambientShadow_;
  // In the cursor's units, since it is drawn under the cursor's scale.
  sk_sp<SkMaskFilter> cursorShadow_;
};
} // namespace desktop::compositor
