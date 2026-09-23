/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Compositing a screen out of windows
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "frame.h"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace desktop::compositor {

// The last frame a window committed. The compositor keeps it because uncovering a window has to be
// a redraw out of something, and asking the client for it would mean a window is blank for as long
// as the client takes to answer.
struct Buffer {
  const uint32_t *pixels = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0; // bytes between rows
  uint32_t scale = kUnitScale;
};

// The screen as a stack of windows, and what has to be drawn again.
//
// No channel, no display and no allocation of the pixels it writes: it composites into memory a
// caller gives it. That is what makes every rule here a test on the build machine rather than
// something only a person at a screen can check.
class Scene {
public:
  // Past this many rectangles the damage collapses to the one that holds them all. A frame is
  // cheaper to over-copy than to describe: the alternative is an unbounded list and a flush per
  // entry.
  static constexpr size_t kMaximumDamage = 16;

  // What the screen is now. Everything is damaged, because nothing on a framebuffer this has not
  // written to can be assumed to hold what it held.
  // `title` is the face a window's caption is drawn in, and may be null: a Scene with none draws
  // every part of a frame but the words. Borrowed, and has to outlive this.
  //
  // `window` is the Window icon set, read here and not kept. It may be null, and a Scene without it
  // draws frames without their pictures. See Frame.
  void attach(const Output &output, desktop::font::Face *title = nullptr,
              const drawing::Icons *window = nullptr);
  const Output &output() const { return output_; }
  const Frame &frame() const { return frame_; }

  // Adds a window on top of the ones already there, or moves one that is already here. Both
  // rectangles are in the output's pixels: `frame` is the whole of the window, chrome included, and
  // `content` is the part of it the client's buffer goes in. The same rectangle twice is a window
  // with no chrome around it, which is what an undecorated one is.
  void place(uint32_t window, const Rectangle &frame, const Rectangle &content);
  void forget(uint32_t window);

  // Moves a window to the top of the pile, where the last one placed already is.
  //
  // Order here is the order things are drawn in, and place() puts a new window last -- so without
  // this, a window made after an overlay would be drawn over it. Nothing for a window that is
  // already on top, and nothing for one this does not hold.
  void raise(uint32_t window);

  // What the chrome around a window says. Only the caption is marked, because the border does not
  // change with the focus, the hover or the title.
  void decorate(uint32_t window, const Chrome &chrome);

  // The frame a window is showing from now on. A window with none is not drawn and does not hide
  // what is under it.
  //
  // A buffer is drawn to fill the content rectangle it was shown for, resampled when its size
  // differs, which is how a client rendering at another scale is shown. Once place() gives the
  // window content of another size, the buffer is outdated: the client has been told to draw again,
  // so until the next show() it is drawn unscaled from the content's top-left corner, cropped, with
  // the window face colour where it does not reach. Resampling a whole screen of outdated buffers
  // took seconds on the CPU path, and the client is about to replace them anyway.
  void show(uint32_t window, const Buffer &buffer);

  // Says a rectangle of the screen has to be drawn again. `damageWindow` says it in a window's own
  // buffer pixels and clips to that window, which is what a client's commit carries.
  void damage(const Rectangle &what);
  void damageWindow(uint32_t window, const Rectangle &what);

  bool dirty() const { return !damage_.empty(); }

  // Draws the damage and answers the rectangles that changed, which is what has to reach the
  // display. Successful composition consumes the damage; invalid output leaves it pending.
  std::vector<Rectangle> composite();

  // What shows through where no window covers.
  void setBackground(uint32_t color) { background_ = color; }

  // Where the pointer is, in the output's pixels, with the cursor's hotspot -- the arrow's tip --
  // at that point.
  //
  // Drawn last and over everything, and drawn again inside whatever damage it falls in -- so there
  // is nothing saved underneath it and nothing to put back. That is affordable only because a
  // composite is a redraw out of the window buffers rather than an edit of the screen, which is the
  // same property that makes uncovering a window free.
  void placeCursor(int32_t x, int32_t y);
  void hideCursor();

  // What the pointer looks like, from the Cursors set: which of them is the Screen's decision.
  // Empty draws no pointer, which is also what a Scene nobody has given one draws. Both the old
  // picture's pixels and the new one's are damaged.
  void setCursor(std::optional<drawing::Icon> icon);

  // How much of the screen the cursor covers, which is how much it damages when it moves.
  Rectangle cursor() const;

  size_t windows() const { return windows_.size(); }

private:
  struct Window {
    uint32_t identifier = 0;

    // The whole of the window and the part of it the client draws. Two rather than one plus an
    // inset, because the inset is the Frame's arithmetic and holding it twice is holding it twice.
    // Equal means there is no chrome: everything of this window is the client's.
    Rectangle frame;
    Rectangle where;
    Buffer buffer;
    Chrome chrome;

    // The size of `where` when the buffer was shown. See show().
    uint32_t fittedWidth = 0;
    uint32_t fittedHeight = 0;

    bool decorated() const { return frame != where; }
    bool outdated() const { return fittedWidth != where.width || fittedHeight != where.height; }

    // Whether the buffer is stretched over `where` rather than copied pixel for pixel.
    bool resampled() const {
      return !outdated() && (buffer.width != where.width || buffer.height != where.height);
    }

    // A window with no frame yet is not drawn and does not hide what is under it, which is the
    // rule the chrome inherits: there is no empty frame on the screen waiting for a first commit.
    bool shown() const { return buffer.pixels != nullptr && !where.empty() && !frame.empty(); }
  };

  Window *find(uint32_t window);

  void fill(SkCanvas &canvas, const Rectangle &what, uint32_t color);
  void draw(SkCanvas &canvas, const Window &window, const Rectangle &what);
  void drawCursor(SkCanvas &canvas, const Rectangle &what);

  // How many pixels one logical unit of the arrow becomes. A cursor is a physical size like a glyph
  // is, so it follows the output's scale rather than being a fixed number of pixels -- and it is
  // not rounded to a whole number, because the arrow is a path and a path does not need one.
  float cursorFactor() const;

  // The pointer's picture. Empty when there is none, and then nothing is drawn and nothing damaged
  // for it.
  std::optional<drawing::Icon> arrow_;

  Output output_;

  // How wide the border is and what goes in the caption, which follows the output's scale: a frame
  // is a physical size the way a glyph is.
  Frame frame_{kUnitScale};

  // Kept so that a Frame remade for a new scale is remade with the same face. Not owned; see
  // attach().
  desktop::font::Face *title_ = nullptr;

  // Bottom to top. A window drawn later covers one drawn earlier, and nothing here decides which
  // order that is -- Layout does.
  std::vector<Window> windows_;
  std::vector<Rectangle> damage_;

  // What Windows 2000 puts behind everything, which is what shows wherever no window covers.
  uint32_t background_ = 0x003a6ea5;

  int32_t cursorX_ = 0;
  int32_t cursorY_ = 0;
  bool cursorShown_ = false;
};
} // namespace desktop::compositor
