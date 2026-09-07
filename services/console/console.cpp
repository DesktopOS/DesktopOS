/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Console
 *   Desktop Core Program
 **********************************************************/
#include "escape.h"
#include "input.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <console.capnp.h>
#include <console.rpc.h>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <font/font.h>
#include <keyboard.capnp.h>
#include <keyboard.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <utility>
#include <vector>
#include <window.capnp.h>
#include <window.rpc.h>
#include <window/window.h>

// Where a program's output goes.
//
// It renders glyphs into a window and it does nothing else. The pixels are a pageset the compositor
// handed out, so drawing a character is writing to memory and the only message is the one that says
// which rectangles changed -- which is what makes a console affordable as a program rather than as
// something in the kernel.
//
// The window is where its size comes from and where its density comes from. A cell is a physical
// size rather than a number of pixels, so the scale the compositor gives it is what chooses between
// the three fonts in <font/font.h>.
//
// **Nothing here uses printf.** This is what printf reaches, so a line printed from inside it would
// be a program writing to itself. What it has to say it says through the Logger, like every other
// service.
namespace {

// White on black, which is what a console has always been. Little-endian 0xXXRRGGBB, as
// drivers/display.capnp says.
constexpr uint32_t kDefaultForeground = 0x00c8c8c8;
constexpr uint32_t kDefaultBackground = 0x00000000;

// One tab stop. Eight columns, which is what everything that has ever printed a tab assumed.
constexpr uint32_t kTabWidth = 8;

// The font a cell is drawn in, and how big one is in logical units.
//
// Fourteen because of what it comes to: Cascadia Code at fourteen units is an advance of sixteen
// pixels and a line of thirty-three at a scale of 2.0, so the screen is the same hundred and sixty
// columns the bitmap font gave it and a row taller. A cell is a physical size -- the same text on
// a denser screen is more pixels and not more characters -- so the units are what is written down
// and the pixels follow from the scale.
//
// Cascadia Code rather than Cascadia Mono, which is the same outlines without the programming
// ligatures. Nothing applies a ligature here: they are GSUB substitutions and this system does no
// shaping, which is what a terminal grid wants anyway. See fonts/README.md.
constexpr const char *kCellFont = "CascadiaCode-Regular";
constexpr uint32_t kCellSize = 14;

// One character on the screen, and the colors it was drawn in.
//
// A screen whose only record of its text is the pixels is a screen that can be cleared when it
// changes size and not much else. This is the record, and it is what makes resize() a rearrangement
// rather than an erasure -- which a window system will want too, for the same reason: a window
// covered up and uncovered has to be drawn again out of something.
struct Cell {
  char character = ' ';
  uint32_t foreground = kDefaultForeground;
  uint32_t background = kDefaultBackground;
};

// A window's pixels, as the escape parser asks things of it.
//
// Everything here is arithmetic on the memory a window handed out. What decides which of these is
// called is services/console/escape.cpp, which has no pixels in it -- so what a sequence means is
// checked there, and what a cell looks like is checked by looking at it.
//
// The grid sits at the top left of the window, and a window is rarely a whole number of cells. What
// is left over is a strip down the right and along the bottom that no cell covers, and the rule for
// it is that **the last cell in a direction owns the strip beyond it** -- painted with it, and
// committed with it. Anything else is a border that changes color at a different time from the
// screen it borders.
//
// How big a cell is in pixels is not a constant here. A cell is a physical size, and how many
// pixels that takes is the scale the compositor gave the window -- so the font is chosen when the
// window is configured and everything below measures itself against it.
class Screen : public desktop::console::Surface {
public:
  // Takes the window this draws into, and lays a grid on the buffer it is holding.
  bool attach(desktop::window::Window &window);

  // Lays the screen out again on a mode of a different size.
  //
  // The pixels are the same pixels: the framebuffer is allocated once at the display's ceiling and
  // a mode moves within it, so nothing is mapped or unmapped here. What changes is how much of it
  // is the screen and how far apart its rows are. False for a mode this cannot hold a character of,
  // or one that does not fit the memory the display handed over.

  // Draws one character and moves the cursor. Nothing reaches the display until flush().
  void put(char character) override;

  void moveBy(int columns, int rows) override;
  void moveTo(unsigned row, unsigned column) override;
  void moveToColumn(unsigned column) override;
  void eraseLine(desktop::console::Erase what) override;
  void eraseDisplay(desktop::console::Erase what) override;
  void setForeground(desktop::console::Color color) override;
  void setBackground(desktop::console::Color color) override;
  void resetForeground() override;
  void resetBackground() override;

  // Puts everything drawn since the last one on the screen, and says whether the device took it.
  // One message per write rather than per character, which is what makes a line of text one round
  // trip. False is a device that refused, which a caller reports and carries on from: what was
  // drawn is still in the framebuffer, and the next flush covers it.
  desktop::base::Async<bool> flush();

  // Puts the screen on the display with the cursor where the writing left it, and does nothing at
  // all if nothing was drawn. Moving the cursor is not drawing: it is what a program does on the
  // way to drawing, and a redraw that begins by moving it -- vi sends the sequence for the top left
  // in a write of its own -- would otherwise reach the display once for the move and again for the
  // drawing that was the point of it.
  desktop::base::Async<bool> show();

  // Puts the cursor where the writes so far have left it. For a caller that moved it and then
  // waited to be typed at, which is the one case where a move is the whole of what there is to see.
  desktop::base::Async<bool> showCursor();

  bool valid() const { return pixels_ != nullptr; }
  uint32_t columns() const { return columns_; }
  uint32_t rows() const { return rows_; }
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

  // A cell is the widest advance in the face and a whole line of it. The widest rather than a
  // sample, because a glyph whose advance exceeded its cell would be a glyph that overhangs its
  // neighbour -- which for a monospaced face is the same number and for anything else is the one
  // that keeps a grid a grid.
  uint32_t cellWidth() const { return cell_.width; }
  uint32_t cellHeight() const { return cell_.height; }

  // Lays the grid out again on whatever the window is now. The buffer, its size and the scale all
  // come from the window, which has already taken memory to match its configuration.
  bool resize();

private:
  uint32_t *rowAt(uint32_t y) {
    return reinterpret_cast<uint32_t *>(pixels_ + static_cast<size_t>(y) * stride_);
  }

  Cell &cellAt(uint32_t column, uint32_t row) {
    return cells_[static_cast<size_t>(row) * columns_ + column];
  }

  void fill(uint32_t top, uint32_t height, uint32_t color);

  // Records rows as needing to go to the display. dirty() is that plus the note that what changed
  // them was drawing rather than the cursor moving.
  void mark(uint32_t top, uint32_t height);

  // Puts one cell of the buffer on the screen. Every glyph on the screen goes through here, so a
  // repaint after a resize is the same code that drew it in the first place.
  void paint(uint32_t column, uint32_t row);

  // Blanks the cells [from, to) of one row, which is what every erase is made of.
  void blank(uint32_t row, uint32_t from, uint32_t to);

  // And whole rows [row, row + count) of them.
  void blankRows(uint32_t row, uint32_t count);

  void draw(char character);
  void newline();
  void scroll();
  void dirty(uint32_t top, uint32_t height);

  // The cell under the cursor, drawn by inverting it. It goes on when somebody is waiting to type
  // and comes off before anything else is drawn, so nothing has to know where it was: it was never
  // on while the screen was changing.
  void invert(uint32_t column, uint32_t row);
  void lift();
  void place();

  static uint32_t pixelFor(desktop::console::Color color) {
    return static_cast<uint32_t>(color.red) << 16 | static_cast<uint32_t>(color.green) << 8 |
           color.blue;
  }

  // Neither is this program's. The window holds the memory and this draws into it; what is here is
  // where it starts and how the rows are spaced, read out of the window every time it is laid out.
  desktop::window::Window *window_ = nullptr;
  uint8_t *pixels_ = nullptr;

  // The font file, and the face at the size this window's scale asks for. The mapping outlives
  // every face made from it, so the two are held in this order: a Face reads through the bytes and
  // does not own them. See <font/font.h>.
  std::unique_ptr<desktop::font::Font> font_;
  std::unique_ptr<desktop::font::Face> face_;

  // How big a cell is, taken from the face when it is opened rather than asked for per glyph.
  struct {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t baseline = 0;
  } cell_;

  // What is on the screen, one entry per cell, in reading order.
  std::vector<Cell> cells_;

  uint32_t width_ = 0;
  uint32_t height_ = 0;
  uint32_t stride_ = 0;
  uint32_t columns_ = 0;
  uint32_t rows_ = 0;
  uint32_t x_ = 0;
  uint32_t y_ = 0;
  uint32_t foreground_ = kDefaultForeground;
  uint32_t background_ = kDefaultBackground;

  // The rows that have changed since the last flush, one flag each. A span between the first and
  // the last would be most of the screen every time a full-screen editor moved its cursor: it
  // redraws the line the cursor is on and the status line at the foot of the screen, and everything
  // between them would go to the display only because those two are far apart.
  std::vector<bool> dirtyRows_;

  // A glyph in the last column owes a line break, which is taken when the next glyph arrives
  // rather than when the glyph that filled the column was drawn. See put().
  bool pending_ = false;

  // Whether a rectangle is on its way to the device. See flush().
  bool flushing_ = false;

  // Whether anything but the cursor has changed since the screen last went to the display.
  bool drawn_ = false;

  bool cursorShown_ = false;
  uint32_t cursorX_ = 0;
  uint32_t cursorY_ = 0;
};

void Screen::fill(uint32_t top, uint32_t height, uint32_t color) {
  auto bottom = top + height;
  bottom = (bottom > height_) ? height_ : bottom;

  for (auto y = top; y < bottom; ++y) {
    auto *row = rowAt(y);
    for (uint32_t x = 0; x < width_; ++x) {
      row[x] = color;
    }
  }
}

void Screen::blank(uint32_t row, uint32_t from, uint32_t to) {
  to = (to > columns_) ? columns_ : to;
  if (from >= to) {
    return;
  }

  for (auto column = from; column < to; ++column) {
    cellAt(column, row) = {' ', foreground_, background_};
  }

  auto top = row * cellHeight();
  auto left = from * cellWidth();

  // Out to the edge when this reaches the last column, because the last cell owns the strip beyond
  // it. Anything else leaves a stripe of whatever the background used to be.
  auto right = (to == columns_) ? width_ : to * cellWidth();

  for (uint32_t line = 0; line < cellHeight(); ++line) {
    auto *pixels = rowAt(top + line);
    for (auto offset = left; offset < right; ++offset) {
      pixels[offset] = background_;
    }
  }

  dirty(top, cellHeight());
}

void Screen::blankRows(uint32_t row, uint32_t count) {
  auto last = row + count;
  last = (last > rows_) ? rows_ : last;
  if (row >= last) {
    return;
  }

  for (auto cleared = row; cleared < last; ++cleared) {
    for (uint32_t column = 0; column < columns_; ++column) {
      cellAt(column, cleared) = {' ', foreground_, background_};
    }
  }

  auto top = row * cellHeight();
  auto bottom = (last == rows_) ? height_ : last * cellHeight();
  fill(top, bottom - top, background_);
  dirty(top, bottom - top);
}

void Screen::paint(uint32_t column, uint32_t row) {
  const auto &cell = cellAt(column, row);
  auto left = column * cellWidth();
  auto top = row * cellHeight();

  // The background first and the whole cell of it, because the ink that follows is coverage mixed
  // into what is there rather than a pixel that replaces it. It is also what erases the glyph that
  // was in this cell before: a screen keeps its cells and repaints one, never a region.
  for (uint32_t line = 0; line < cellHeight(); ++line) {
    auto *pixels = rowAt(top + line) + left;
    for (uint32_t offset = 0; offset < cellWidth(); ++offset) {
      pixels[offset] = cell.background;
    }
  }

  // Latin-1, which is what a byte is until the parser above learns to accumulate UTF-8. Cascadia
  // covers it, so this is already more than the ninety-five characters the bitmap tables held. A
  // codepoint the face has no outline for comes back as the marked box at index zero, which keeps
  // the older rule: a byte nobody expected takes a column and shows as a mark instead of vanishing.
  const auto *glyph =
      face_->glyph(static_cast<char32_t>(static_cast<unsigned char>(cell.character)));
  if (glyph == nullptr || glyph->coverage == nullptr) {
    return;
  }

  // Clipped to the cell, and that is not belt and braces. A monospaced outline's ink can be wider
  // than its advance -- an italic f, a box-drawing character meant to join its neighbours -- and a
  // glyph allowed to overhang would be cut in half the next time the cell beside it was repainted.
  auto baseline = static_cast<int32_t>(top + cell_.baseline);
  auto originX = static_cast<int32_t>(left) + glyph->left;
  auto originY = baseline - glyph->top;

  for (uint32_t line = 0; line < glyph->height; ++line) {
    auto y = originY + static_cast<int32_t>(line);
    if (y < static_cast<int32_t>(top) || y >= static_cast<int32_t>(top + cellHeight()) ||
        y >= static_cast<int32_t>(height_)) {
      continue;
    }

    auto *pixels = rowAt(static_cast<uint32_t>(y));
    const auto *coverage = glyph->coverage + static_cast<size_t>(line) * glyph->width;

    for (uint32_t offset = 0; offset < glyph->width; ++offset) {
      auto x = originX + static_cast<int32_t>(offset);
      if (x < static_cast<int32_t>(left) || x >= static_cast<int32_t>(left + cellWidth()) ||
          x >= static_cast<int32_t>(width_)) {
        continue;
      }

      pixels[x] = desktop::font::mix(pixels[x], cell.foreground, coverage[offset]);
    }
  }
}

void Screen::dirty(uint32_t top, uint32_t height) {
  mark(top, height);
  drawn_ = true;
}

void Screen::mark(uint32_t top, uint32_t height) {
  auto bottom = top + height;
  bottom = (bottom > height_) ? height_ : bottom;

  if (top >= bottom) {
    return;
  }

  auto last = (bottom + cellHeight() - 1) / cellHeight();
  last = (last > rows_) ? rows_ : last;

  for (auto row = top / cellHeight(); row < last; ++row) {
    dirtyRows_[row] = true;
  }
}

void Screen::draw(char character) {
  cellAt(x_, y_) = {character, foreground_, background_};
  paint(x_, y_);
  dirty(y_ * cellHeight(), cellHeight());
}

void Screen::scroll() {
  // Up by one line, by moving the pixels. A ring of rows would save the copy and cost a translation
  // on every write and a scanout the device would have to be told about twice. This happens once a
  // line, so retaining the simple framebuffer layout is worth the copy.
  //
  // The grid and not the mode: the strip along the bottom is not a row and moving it up would put
  // it between the last two.
  auto moved = static_cast<size_t>(stride_) * (rows_ - 1) * cellHeight();
  __builtin_memmove(pixels_, pixels_ + static_cast<size_t>(stride_) * cellHeight(), moved);

  __builtin_memmove(cells_.data(), cells_.data() + columns_,
                    static_cast<size_t>(columns_) * (rows_ - 1) * sizeof(Cell));

  blankRows(rows_ - 1, 1);
  dirty(0, rows_ * cellHeight());
}

void Screen::newline() {
  x_ = 0;

  if (++y_ >= rows_) {
    y_ = rows_ - 1;
    scroll();
  }
}

void Screen::put(char character) {
  lift();

  switch (character) {
  case '\n':
    pending_ = false;
    newline();
    return;

  case '\r':
    pending_ = false;
    x_ = 0;
    return;

  case '\t':
    // To the next stop, drawn as spaces rather than skipped over: what is behind the cursor is
    // whatever was there before, and a tab that moved without drawing would leave it.
    do {
      put(' ');
    } while (x_ % kTabWidth);
    return;

  case '\b':
    // Moves and does not erase, which is what a terminal's does: it is the `le` capability a line
    // editor moves the cursor left with, and erasing is the caller sending "\b \b". Wrapping back
    // to the end of the line above is the `bw` capability, which is why a Backspace can take back a
    // character that wrapped.
    pending_ = false;
    if (x_) {
      --x_;
    } else if (y_) {
      --y_;
      x_ = columns_ - 1;
    }
    return;

  default:
    break;
  }

  // The line break the last glyph earned, taken now that there is something to put after it. A
  // screen filled to its last cell has not scrolled yet, because a line ends when something follows
  // it rather than when it reaches the edge, and a program that fills the bottom row -- which is
  // what a status line at the foot of the screen is -- never asked for the row above to move.
  if (pending_) {
    pending_ = false;
    newline();
  }

  draw(character);

  if (x_ + 1 < columns_) {
    ++x_;
  } else {
    pending_ = true;
  }
}

void Screen::moveBy(int columns, int rows) {
  lift();
  pending_ = false;

  auto column = static_cast<long>(x_) + columns;
  auto row = static_cast<long>(y_) + rows;
  x_ = (column < 0) ? 0 : static_cast<uint32_t>(column);
  y_ = (row < 0) ? 0 : static_cast<uint32_t>(row);
  x_ = (x_ >= columns_) ? columns_ - 1 : x_;
  y_ = (y_ >= rows_) ? rows_ - 1 : y_;
}

void Screen::moveTo(unsigned row, unsigned column) {
  lift();
  pending_ = false;
  x_ = (column >= columns_) ? columns_ - 1 : column;
  y_ = (row >= rows_) ? rows_ - 1 : row;
}

void Screen::moveToColumn(unsigned column) {
  lift();
  pending_ = false;
  x_ = (column >= columns_) ? columns_ - 1 : column;
}

void Screen::eraseLine(desktop::console::Erase what) {
  lift();
  pending_ = false;

  switch (what) {
  case desktop::console::Erase::kToEnd:
    blank(y_, x_, columns_);
    return;
  case desktop::console::Erase::kToStart:
    blank(y_, 0, x_ + 1);
    return;
  case desktop::console::Erase::kAll:
    blank(y_, 0, columns_);
    return;
  }
}

void Screen::eraseDisplay(desktop::console::Erase what) {
  lift();
  pending_ = false;

  switch (what) {
  case desktop::console::Erase::kToEnd:
    blank(y_, x_, columns_);
    blankRows(y_ + 1, rows_ - y_ - 1);
    return;

  case desktop::console::Erase::kToStart:
    blankRows(0, y_);
    blank(y_, 0, x_ + 1);
    return;

  case desktop::console::Erase::kAll:
    blankRows(0, rows_);
    return;
  }
}

void Screen::setForeground(desktop::console::Color color) { foreground_ = pixelFor(color); }

void Screen::setBackground(desktop::console::Color color) { background_ = pixelFor(color); }

void Screen::resetForeground() { foreground_ = kDefaultForeground; }

void Screen::resetBackground() { background_ = kDefaultBackground; }

void Screen::invert(uint32_t column, uint32_t row) {
  auto left = column * cellWidth();
  auto top = row * cellHeight();

  for (uint32_t line = 0; line < cellHeight(); ++line) {
    auto *pixels = rowAt(top + line) + left;
    for (uint32_t offset = 0; offset < cellWidth(); ++offset) {
      pixels[offset] ^= 0x00ffffff;
    }
  }

  mark(top, cellHeight());
}

void Screen::lift() {
  if (!cursorShown_) {
    return;
  }

  cursorShown_ = false;
  invert(cursorX_, cursorY_);
}

void Screen::place() {
  if (cursorShown_ && (cursorX_ == x_) && (cursorY_ == y_)) {
    return;
  }

  lift();
  cursorShown_ = true;
  cursorX_ = x_;
  cursorY_ = y_;
  invert(cursorX_, cursorY_);
}

desktop::base::Async<bool> Screen::flush() {
  // One at a time. The compositor answers a commit when the frame has reached the screen and more
  // than one thing in this program draws: a caller's write and a key from the keyboard are separate
  // coroutines, and a key arrives while a write is still waiting. The commit already running
  // carries whatever the other one marked, so a caller that finds one has nothing left of its own
  // to do.
  if (flushing_) {
    co_return true;
  }

  flushing_ = true;
  auto everything = true;

  // Round again for whatever was drawn while a frame was in flight, until a pass over the screen
  // finds nothing left. Nothing can be drawn between that pass and the flag going down, because
  // neither is a point this coroutine suspends at.
  for (auto pushed = true; pushed;) {
    pushed = false;

    // One rectangle per run of changed rows, in one commit. Two rows a screen apart are two
    // rectangles rather than one covering everything between them, which is the trade here: a
    // screen editor redraws the line its cursor is on and the status line at the foot of the
    // screen and nothing in between.
    //
    // One message rather than one per run, unlike the flush this replaced: a commit carries a list,
    // and a frame that arrived in several messages is a frame that can be shown half arrived.
    std::vector<desktop::window::Rectangle> damage;

    for (uint32_t row = 0; row < rows_;) {
      if (!dirtyRows_[row]) {
        ++row;
        continue;
      }

      auto first = row;
      while ((row < rows_) && dirtyRows_[row]) {
        ++row;
      }

      // Marked clean before the round trip rather than after it. A row drawn into while this frame
      // is on its way is a row this frame does not carry, so clearing afterwards would take the
      // drawing as already shown and leave it on the screen stale.
      for (auto carried = first; carried < row; ++carried) {
        dirtyRows_[carried] = false;
      }

      // Down to the edge when the run reaches the last row, because the last row owns the strip
      // below it -- the same rule blank() follows across, and the reason a full-screen erase does
      // not leave a band of the old background along the bottom.
      auto top = first * cellHeight();
      auto bottom = (row == rows_) ? height_ : row * cellHeight();

      damage.push_back({0, top, width_, bottom - top});
    }

    if (damage.empty()) {
      break;
    }

    if (!co_await window_->commit(damage.data(), damage.size())) {
      // Marked again rather than forgotten, so that a later frame carries what this one could not.
      // What was drawn is in the buffer either way. Not counted as progress, so a compositor that
      // refuses everything ends the pass instead of being asked round and round.
      for (const auto &rectangle : damage) {
        mark(rectangle.y, rectangle.height);
      }

      everything = false;
      break;
    }

    pushed = true;
  }

  flushing_ = false;
  co_return everything;
}

desktop::base::Async<bool> Screen::show() {
  if (!drawn_) {
    co_return true;
  }

  drawn_ = false;
  place();
  co_return co_await flush();
}

desktop::base::Async<bool> Screen::showCursor() {
  place();
  co_return co_await flush();
}
} // namespace

bool Screen::resize() {
  const auto &surface = window_->surface();
  if (!surface.valid() || !surface.width || !surface.height) {
    desktop::base::logError("The window handed over nothing to draw into.");
    return false;
  }

  // The face first, because everything below measures itself in cells and how big a cell is in
  // pixels is what the scale decides. A cell is a physical size: the same text on a denser screen
  // is more pixels and not more characters.
  //
  // Remade rather than kept, because a face is one size. The file behind it is mapped once, so what
  // this costs is a face and an empty cache.
  face_ = font_ ? font_->at(desktop::window::pixelsFor(kCellSize, window_->configuration().scale))
                : nullptr;
  if (face_ == nullptr) {
    desktop::base::logError("There is no face to draw cells with.");
    return false;
  }

  const auto &metrics = face_->metrics();
  cell_.width = metrics.advance;
  cell_.height = metrics.lineHeight;

  // Where the glyphs sit in the cell. Centred on the ink rather than on the line, so that a face
  // whose designer asked for space between lines puts half of it above and half below instead of
  // all of it under the letters.
  auto ink = metrics.ascent + metrics.descent;
  cell_.baseline = (cell_.height - ink) / 2 + metrics.ascent;

  auto width = surface.width;
  auto height = surface.height;
  if (!cellWidth() || !cellHeight()) {
    desktop::base::logError("The face has no cell to draw in.");
    return false;
  }

  auto columns = width / cellWidth();
  auto rows = height / cellHeight();

  if (!columns || !rows) {
    desktop::base::logError("A %ux%u window holds no characters of %ux%u.", width, height,
                            cellWidth(), cellHeight());
    return false;
  }

  // What was on the screen, kept from the top down -- except that the row the cursor is on is kept
  // whatever else goes. A screen that shrank past the prompt in order to keep the top of what had
  // scrolled by would be a screen nobody could go on typing at.
  //
  // The lines are not laid out again. A cell carries no record of whether the break above it was a
  // wrap or a newline, so a narrower screen loses the ends of long lines rather than folding them;
  // a flag per row would be the way to do that, and is not here. See services/terminal.md.
  auto carried = (rows < rows_) ? rows : rows_;
  auto across = (columns < columns_) ? columns : columns_;

  // Which row of the old screen becomes the top of the new one. The top of it, unless the cursor
  // would not fit in what is carried -- and then exactly enough is dropped to keep it.
  //
  // Nothing carried is not that case, whatever the arithmetic says. It is the first call, from
  // attach(), where there is no old screen and the cursor is at the top of a blank one; asking
  // whether it fits in nothing and dropping a row to make room put the prompt on the last row of
  // every fresh boot.
  uint32_t first = 0;
  if (carried && (y_ >= carried)) {
    first = y_ - carried + 1;
  }

  std::vector<Cell> kept(static_cast<size_t>(columns) * rows, Cell{' ', foreground_, background_});
  for (uint32_t row = 0; row < carried; ++row) {
    for (uint32_t column = 0; column < across; ++column) {
      kept[static_cast<size_t>(row) * columns + column] = cellAt(column, first + row);
    }
  }

  pixels_ = reinterpret_cast<uint8_t *>(surface.pixels);
  width_ = width;
  height_ = height;
  stride_ = surface.stride;
  columns_ = columns;
  rows_ = rows;
  cells_ = std::move(kept);

  y_ -= first;
  x_ = (x_ >= columns_) ? columns_ - 1 : x_;
  y_ = (y_ >= rows_) ? rows_ - 1 : y_;

  // The cursor was inverted into pixels that are about to be painted over, and a glyph owed a line
  // break was owed it on a line that is no longer that wide.
  cursorShown_ = false;
  pending_ = false;

  dirtyRows_.assign(rows_, true);
  fill(0, height_, background_);
  for (uint32_t row = 0; row < rows_; ++row) {
    for (uint32_t column = 0; column < columns_; ++column) {
      paint(column, row);
    }
  }

  drawn_ = true;
  return true;
}

bool Screen::attach(desktop::window::Window &window) {
  window_ = &window;

  // Once, here rather than per mode: what a resize remakes is the face, not the mapping. A console
  // with no font has nothing to draw a cell with and says so, unlike a caption, which is a window
  // that merely goes unnamed.
  font_ = desktop::font::Font::open(kCellFont);
  if (font_ == nullptr) {
    return false;
  }

  return resize();
}

namespace {

// One caller's stream. Every caller writes to the same screen, because there is one screen -- what
// a caller has of its own is a channel, which is what will make redirection mean something when a
// process is handed one that is not this.
class StreamService : public desktop::rpc::Stream::Service {
  struct ForegroundConnection {
    desktop::base::Channel channel;
    std::unique_ptr<desktop::base::rpc::Client> transport;
    std::unique_ptr<desktop::rpc::TerminalForeground::Client> client;
  };

public:
  StreamService(desktop::base::Executor &executor, Screen &screen, desktop::console::Input &input)
      : executor_(executor), screen_(screen), escape_(screen), input_(input) {}

  desktop::base::rpc::Handled write(WriteContext context) override {
    auto data = context.params().getData();

    // Through the parser rather than straight at the screen: what a caller writes is a stream of
    // bytes in which some of them mean where to put the next one. See services/terminal.md.
    escape_.write(reinterpret_cast<const char *>(data.begin()), data.size());

    // One flush for the whole write rather than one per character, which is what makes a line of
    // text a single round trip to the device. A device that refused has already been reported;
    // the bytes were still written, so the caller is told so.
    // show() places the cursor whenever there was drawing to put it after, so a write needs no
    // second message to say where it ended up.
    (void)co_await screen_.show();

    context.results().setWritten(data.size());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled read(ReadContext context) override {
    if (!context.params().getCount()) {
      replyRead(context);
      co_return;
    }

    if (interruptPending_) {
      interruptPending_ = false;
      replyEvent(context, ::ReadEvent::INTERRUPT);
      co_return;
    }

    if (input_.readable()) {
      replyRead(context);
      co_return;
    }

    // The context owns the call's message and reply target, so keeping it is keeping the read
    // pending. It is answered in FIFO order when Enter commits a line.
    readers_.push_back(std::move(context));
    (void)co_await settle();
    co_return;
  }

  desktop::base::rpc::Handled mode(ModeContext context) override {
    context.results().setTerminal(true);
    describe(context.results().initMode(), input_.mode());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled setMode(SetModeContext context) override {
    auto wanted = context.params().getMode();
    desktop::console::Mode mode;
    mode.canonical = wanted.getCanonical();
    mode.echo = wanted.getEcho();
    mode.signals = wanted.getSignals();
    mode.minimum = wanted.getMinimum();
    input_.setMode(mode);

    // Whose it is, so that the console goes back to editing lines when they go away. A shell that
    // exited without putting the terminal back is otherwise a terminal nobody can type at.
    owner_ = context.replyTarget().server;

    context.results().setAccepted(true);
    context.reply();

    // A discipline that carried a typed-ahead line over is one a pending reader can now be
    // answered from.
    answerReaders();
    co_return;
  }

  desktop::base::rpc::Handled windowSize(WindowSizeContext context) override {
    context.results().setColumns(static_cast<uint16_t>(screen_.columns()));
    context.results().setRows(static_cast<uint16_t>(screen_.rows()));
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled readiness(ReadinessContext context) override {
    context.results().setReadable(interruptPending_ || input_.readable());
    context.results().setWritable(true);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled claimForeground(ClaimForegroundContext context) override {
    desktop::base::Channel channel{desktop::base::ChannelRef(context.paramHandles.controller)};
    clearForeground();

    if (!channel.valid()) {
      context.results().setAccepted(false);
      context.reply();
      co_return;
    }

    foreground_ = std::make_unique<ForegroundConnection>();
    foreground_->channel = std::move(channel);
    foreground_->transport = std::make_unique<desktop::base::rpc::Client>(
        executor_, foreground_->channel.handle(), desktop::rpc::TerminalForeground::kInterfaceId);
    foreground_->client =
        std::make_unique<desktop::rpc::TerminalForeground::Client>(*foreground_->transport);
    foreground_->transport->start();
    foregroundOwner_ = context.replyTarget().server;

    context.results().setAccepted(true);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled releaseForeground(ReleaseForegroundContext context) override {
    auto accepted = foregroundOwner_ == context.replyTarget().server;
    if (accepted) {
      clearForeground();
    }
    context.results().setAccepted(accepted);
    context.reply();
    co_return;
  }

  // Said when a caller's channel has closed. The mode belongs to the terminal, but it does not
  // outlive the caller that asked for it.
  void forget(const desktop::base::rpc::Server *server) {
    if (server == foregroundOwner_) {
      clearForeground();
    }

    if (server == owner_) {
      owner_ = nullptr;
      input_.setMode({});
      answerReaders();
    }
  }

  // Said when the screen has changed size.
  //
  // Every reader waiting for a key receives a window-change event. A program blocked on the
  // terminal is the one place a console can reach a program that is not asking it anything.
  // Nothing typed is lost -- the line discipline's buffer is in Input and not in the pending call
  // -- so a caller that reads again gets what it would have got.
  desktop::base::Async<bool> resized() {
    auto waiting = std::move(readers_);
    readers_.clear();

    for (auto &context : waiting) {
      replyEvent(context, ::ReadEvent::WINDOW_CHANGED);
    }

    co_return co_await screen_.show();
  }

  // What the compositor sent this window. Only the keys are read: the console has nothing to do
  // with a pointer yet, and a window that is not being typed at is sent no keys at all -- which is
  // what the focus is for and why there is nothing here that asks about it.
  desktop::base::Async<bool> keys(const std::vector<desktop::window::Event> &events) {
    for (const auto &event : events) {
      if (event.kind != desktop::window::Input::kKey) {
        continue;
      }

      // The one place the window library's numbers become drivers/keyboard.capnp's enums again.
      // The library carries ordinals so that a program drawing into a window needs no schema; this
      // one has the schema, because a line discipline is written in terms of named keys.
      auto echo =
          input_.accept(static_cast<::Key>(event.key), static_cast<::KeyAction>(event.keyAction));
      escape_.write(echo.data(), echo.size());
      if (input_.takeInterrupt()) {
        (void)co_await interrupted();
      }
    }

    auto shown = co_await screen_.show();
    answerReaders();
    (void)co_await settle();
    co_return shown;
  }

private:
  // Where the cursor belongs is where somebody is about to type, which is exactly when a read is
  // waiting and nothing can answer it. Putting it on at every flush instead leaves one wherever a
  // write happened to stop: a program draws a frame in several writes -- vi sends the sequence for
  // the top left in a write of its own before the rest of one -- and the cursor would sit at each
  // of those places until the next write arrived.
  desktop::base::Async<bool> settle() {
    if (readers_.empty()) {
      co_return true;
    }

    co_return co_await screen_.showCursor();
  }

  static void describe(::TerminalMode::Builder into, const desktop::console::Mode &mode) {
    into.setCanonical(mode.canonical);
    into.setEcho(mode.echo);
    into.setSignals(mode.signals);
    into.setMinimum(mode.minimum);
  }

  void replyRead(ReadContext &context) {
    auto data = input_.read(context.params().getCount());
    auto result = context.results().initData(static_cast<unsigned>(data.size()));
    if (!data.empty()) {
      memcpy(result.begin(), data.data(), data.size());
    }
    context.results().setEvent(::ReadEvent::NONE);
    context.reply();
  }

  void replyEvent(ReadContext &context, ::ReadEvent event) {
    context.results().initData(0);
    context.results().setEvent(event);
    context.reply();
  }

  // With no foreground controller yet, Ctrl-C is an answer to a terminal read. If the shell is
  // between reads, remember one event so that it is not turned into an invisible key press.
  desktop::base::Async<bool> interrupted() {
    if (foreground_) {
      auto answered = co_await foreground_->client->interruptRequest().send();
      if (answered.ok()) {
        co_return true;
      }
      clearForeground();
    }

    if (readers_.empty()) {
      interruptPending_ = true;
      co_return false;
    }

    auto waiting = std::move(readers_);
    readers_.clear();
    for (auto &context : waiting) {
      replyEvent(context, ::ReadEvent::INTERRUPT);
    }
    co_return false;
  }

  void clearForeground() {
    foregroundOwner_ = nullptr;
    if (foreground_) {
      foreground_->transport->stop();
      foreground_->channel.close();
      retiredForegrounds_.push_back(std::move(foreground_));
    }

    // A Client's reader is a detached coroutine. Keep the object until that reader has observed
    // stop and ended; in particular, a claim can be replaced before its newly spawned reader has
    // had its first turn on the executor.
    std::erase_if(retiredForegrounds_,
                  [](const auto &connection) { return connection->transport->finished(); });
  }

  void answerReaders() {
    while (input_.readable() && !readers_.empty()) {
      auto context = std::move(readers_.front());
      readers_.pop_front();
      replyRead(context);
    }
  }

  desktop::base::Executor &executor_;
  Screen &screen_;
  desktop::console::Escape escape_;
  desktop::console::Input &input_;
  std::deque<ReadContext> readers_;
  const desktop::base::rpc::Server *owner_ = nullptr;
  bool interruptPending_ = false;
  std::unique_ptr<ForegroundConnection> foreground_;
  std::vector<std::unique_ptr<ForegroundConnection>> retiredForegrounds_;
  const desktop::base::rpc::Server *foregroundOwner_ = nullptr;
};

class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, StreamService &service)
      : executor_(executor), service_(service) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    reap();

    auto server = std::make_unique<desktop::rpc::Stream::Server>(
        executor_, context.paramHandles.client, service_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

  // Drops the callers whose channels have closed, which is what a process exiting does to the one
  // it was created holding. Nothing here is a subscription, so it is swept rather than notified:
  // when somebody connects, and before the next key is handled -- which is where a mode left behind
  // would otherwise still be in force.
  void reap() {
    for (auto caller = callers_.begin(); caller != callers_.end();) {
      if ((*caller)->finished()) {
        service_.forget(&(*caller)->transport());
        caller = callers_.erase(caller);
      } else {
        ++caller;
      }
    }
  }

private:
  desktop::base::Executor &executor_;
  StreamService &service_;
  std::vector<std::unique_ptr<desktop::rpc::Stream::Server>> callers_;
};

// Follows the window's configuration for as long as the console runs.
//
// A long-pending call and not a poll, exactly as readKeyboard is: the generation the console is
// laid out for goes out with the request, and the answer comes back when the compositor has put the
// window on a different one -- so a change that happened while this was busy repainting is one it
// still hears about. A screen somebody resized and a layout that moved the window are the same
// event here, which is the point of there being one call for both.
desktop::base::Task watchWindow(desktop::base::Executor &executor, desktop::window::Window &window,
                                Screen &screen, StreamService &streams) {
  for (;;) {
    if (!co_await window.reconfigured()) {
      desktop::base::logError("The compositor stopped saying what this window should be.");
      executor.stop();
      co_return;
    }

    if (!screen.resize()) {
      desktop::base::logError("Could not lay the console out on a %u by %u window.",
                              window.configuration().width, window.configuration().height);
      executor.stop();
      co_return;
    }

    desktop::base::logInfo("%u columns of %u rows in a %ux%u window at a scale of %u/120.",
                           screen.columns(), screen.rows(), screen.width(), screen.height(),
                           window.configuration().scale);
    (void)co_await streams.resized();
  }
}

// Gives the executor one more turn and ends it, which is how a stopped transport's waiters are
// drained: they are queued rather than resumed, so something has to run for them to come back on.
desktop::base::Task stopExecutor(desktop::base::Executor &executor) {
  executor.stop();
  co_return;
}

// Asks the compositor for a window, and stops the executor so that main can go on.
desktop::base::Task openWindow(desktop::base::Executor &executor, desktop::window::Window &window,
                               bool &opened) {
  opened = co_await window.open("Console");
  executor.stop();
}

// What the compositor sends this window, for as long as the console runs.
//
// The keyboard is not opened here any more. There is one keyboard and more than one window could
// want it, so which of them is being typed at is the compositor's to decide -- and a console that
// read the device directly would be a console that went on receiving keys after something else had
// the focus.
desktop::base::Task readInput(desktop::base::Executor &executor, desktop::window::Window &window,
                              StreamService &streams, ProviderImplementation &callers) {
  std::vector<desktop::window::Event> events;

  for (;;) {
    if (!co_await window.input(events)) {
      executor.stop();
      co_return;
    }

    // Somebody pressed close on the frame. There is one terminal, so the console going is the shell
    // going with it: what closes zsh is the streams it is reading closing, which is what this
    // process ending does.
    for (const auto &event : events) {
      if (event.kind == desktop::window::Input::kClose) {
        desktop::base::logInfo("The window was closed, so the console is going.");
        executor.stop();
        co_return;
      }
    }

    callers.reap();
    (void)co_await streams.keys(events);
  }
}
} // namespace

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  auto bootstrap = desktop::base::bootstrapChannel();
  if (!bootstrap.isValid()) {
    desktop::base::logWarning("Created holding no channel, so there is no compositor to reach.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  // Held for as long as this program runs: every frame is committed through it, and the memory the
  // console draws into is the window's.
  desktop::window::Window window(executor);
  auto opened = false;
  executor.spawn(openWindow(executor, window, opened));
  executor.run();

  if (!opened) {
    desktop::base::logError("There is no window to be a console in.");
    return 1;
  }

  Screen screen;
  if (!screen.attach(window)) {
    return 1;
  }

  desktop::base::logInfo("%u columns of %u rows in a %ux%u window at a scale of %u/120.",
                         screen.columns(), screen.rows(), screen.width(), screen.height(),
                         window.configuration().scale);

  desktop::console::Input input;
  StreamService streams(executor, screen, input);
  ProviderImplementation answering(executor, streams);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.spawn(watchWindow(executor, window, screen, streams));
  executor.spawn(readInput(executor, window, streams, answering));
  executor.run();

  // The loop ends when the window does -- because somebody closed it, or because the compositor
  // went away. Either way there is nowhere left to draw, and a console with nowhere to draw is a
  // process holding a port for nothing.
  //
  // Let go of the compositor before anything is destroyed. Whichever of the two loops above is
  // still suspended in a call is resumed by the run below, with everything it names still here; a
  // window destroyed first would be one they were resumed into after it had gone.
  window.stop();
  executor.spawn(stopExecutor(executor));
  executor.run();
  window.close();

  return 0;
}
