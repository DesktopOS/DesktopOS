#include "screen.h"
#include <base/log.h>
#include <cstring>

namespace desktop::console {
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
  // Scroll only the cell grid; the unused bottom strip stays below the last row.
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

    auto frame = co_await window_->acquire();
    if (!frame.valid()) {
      everything = false;
      break;
    }
    if (frame.configuration().generation != imageGeneration_) {
      if (!resize()) {
        everything = false;
        break;
      }
      place();
    }
    // Acquisition can suspend. Capture pixels and dirty rows together afterwards.
    const auto surface = frame.surface();
    for (uint32_t y = 0; y < height_; ++y) {
      std::memcpy(surface.rowAt(y), rowAt(y), static_cast<size_t>(width_) * 4);
    }
    const auto generation = imageGeneration_;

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

    auto result = co_await window_->commit(std::move(frame), damage.data(), damage.size());
    if (result != desktop::window::CommitResult::kPresented) {
      // The image may have resized during presentation; old damage cannot describe it.
      dirtyRows_.assign(rows_, true);
      drawn_ = true;
      if (result == desktop::window::CommitResult::kReconfigured) {
        if (imageGeneration_ != window_->configuration().generation && !resize()) {
          everything = false;
          break;
        }
        place();
        pushed = true;
        continue;
      }
      everything = false;
      break;
    }
    if (generation != imageGeneration_) {
      dirtyRows_.assign(rows_, true);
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
bool Screen::resize() {
  const auto configuration = window_->configuration();
  if (!window_->valid() || !configuration.pixelWidth() || !configuration.pixelHeight()) {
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

  auto width = configuration.pixelWidth();
  auto height = configuration.pixelHeight();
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

  image_.assign(static_cast<size_t>(width) * height, background_);
  pixels_ = reinterpret_cast<uint8_t *>(image_.data());
  imageGeneration_ = configuration.generation;
  width_ = width;
  height_ = height;
  stride_ = width * sizeof(uint32_t);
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

} // namespace desktop::console
