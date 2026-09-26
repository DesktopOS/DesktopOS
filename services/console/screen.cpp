#include "screen.h"
#include "include/core/SkImage.h"
#include <base/log.h>
#include <cstring>

namespace desktop::console {
void Screen::fill(uint32_t top, uint32_t height, uint32_t color) {
  SkPaint paint;
  paint.setColor(drawing::opaque(color));
  surface_->getCanvas()->drawRect(SkRect::MakeXYWH(0, top, width_, height), paint);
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

  SkPaint paint;
  paint.setColor(drawing::opaque(background_));
  surface_->getCanvas()->drawRect(SkRect::MakeXYWH(left, top, right - left, cellHeight()), paint);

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

  auto &canvas = *surface_->getCanvas();
  SkAutoCanvasRestore restore(&canvas, true);
  auto bounds = SkRect::MakeXYWH(left, top, cellWidth(), cellHeight());
  canvas.clipRect(bounds);
  SkPaint paint;
  paint.setColor(drawing::opaque(cell.background));
  canvas.drawRect(bounds, paint);
  // The terminal parser supplies Latin-1 bytes. Glyph overhang stays inside its cell.
  text_->draw(canvas, static_cast<char32_t>(static_cast<unsigned char>(cell.character)), left,
              top + cell_.baseline, drawing::opaque(cell.foreground));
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
  auto snapshot = surface_->makeImageSnapshot();
  if (!snapshot) {
    failed_ = true;
    return;
  }
  {
    auto &canvas = *surface_->getCanvas();
    SkAutoCanvasRestore restore(&canvas, true);
    canvas.clipRect(SkRect::MakeWH(width_, (rows_ - 1) * cellHeight()));
    SkPaint paint;
    paint.setBlendMode(SkBlendMode::kSrc);
    canvas.drawImage(snapshot, 0, -static_cast<float>(cellHeight()), SkSamplingOptions(), &paint);
  }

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
    // Moves without erasing, as a terminal's backspace does: it is the `le` capability line editors
    // use to move left, and erasing is the caller sending "\b \b". Wrapping back to the end of the
    // previous line is the `bw` capability, which lets Backspace undo a character that wrapped.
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

  // The deferred line break from the last glyph, taken now that something follows it. A screen
  // filled to its last cell has not scrolled yet, because a line ends when something follows it
  // rather than when it reaches the edge; a program filling the bottom row (such as a status line)
  // never asked for scrolling.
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

  SkPaint paint;
  paint.setColor(SK_ColorWHITE);
  paint.setBlendMode(SkBlendMode::kDifference);
  surface_->getCanvas()->drawRect(SkRect::MakeXYWH(left, top, cellWidth(), cellHeight()), paint);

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
  if (!valid()) {
    co_return false;
  }
  // One flush at a time. The compositor answers a commit once the frame reaches the screen, and
  // more than one coroutine draws here: a caller's write and a key are separate, and a key can
  // arrive while a write is waiting. The commit in progress carries whatever the other marked, so a
  // second caller has nothing left to do.
  if (flushing_) {
    co_return true;
  }

  flushing_ = true;
  auto everything = true;

  // Repeat for anything drawn while a frame was in flight, until a pass finds nothing. Nothing can
  // be drawn between that pass and clearing the flag, since neither is a suspension point.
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

    // One rectangle per run of changed rows, in one commit. Rows far apart become separate
    // rectangles rather than one spanning everything between, since a screen editor redraws the
    // cursor line and the status line at the bottom and nothing in between.
    //
    // One message for all runs, since a commit carries a list and a frame split across messages
    // could be shown partially.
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

      // Marked clean before the round trip rather than after: a row drawn during the round trip is
      // not in this frame, and clearing it afterward would leave it stale on screen.
      for (auto carried = first; carried < row; ++carried) {
        dirtyRows_[carried] = false;
      }

      // Extends to the edge when the run includes the last row, since the last row owns the strip
      // below it, the same rule blank() applies horizontally, so a full-screen erase leaves no band
      // of old background at the bottom.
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

  // The face first, since everything below is measured in cells and the scale determines a cell's
  // pixel size. A cell has a physical size: the same text on a denser screen uses more pixels, not
  // more characters.
  //
  // Recreated rather than kept, since a face has one size. The file is mapped once, so this costs a
  // face and an empty cache.
  text_.reset();
  face_ = font_ ? font_->at(desktop::window::pixelsFor(fontSize_, window_->configuration().scale))
                : nullptr;
  if (face_ == nullptr) {
    desktop::base::logError("No font face to draw cells with.");
    return false;
  }

  text_ = std::make_unique<drawing::Text>(*face_);
  const auto &metrics = face_->metrics();
  cell_.width = metrics.advance;
  cell_.height = metrics.lineHeight;

  // The glyph position within the cell, centered on the ink rather than the line, so a face with
  // interline spacing puts half above and half below instead of all of it under the letters.
  auto ink = metrics.ascent + metrics.descent;
  cell_.baseline = (cell_.height - ink) / 2 + metrics.ascent;

  auto width = configuration.pixelWidth();
  auto height = configuration.pixelHeight();
  if (!cellWidth() || !cellHeight()) {
    desktop::base::logError("The font face has an empty cell size.");
    return false;
  }

  auto columns = width / cellWidth();
  auto rows = height / cellHeight();

  if (!columns || !rows) {
    desktop::base::logError("A %ux%u window cannot hold a %ux%u character cell.", width, height,
                            cellWidth(), cellHeight());
    return false;
  }

  // The previous contents are kept from the top down, except that the cursor's row is always kept.
  // A screen that shrank past the prompt to keep scrolled-back output would leave nowhere to type.
  //
  // Lines are not reflowed. A cell does not record whether the break above it was a wrap or a
  // newline, so a narrower screen truncates long lines rather than folding them; a per-row flag
  // would allow reflow, but there is none. See services/terminal.md.
  auto carried = (rows < rows_) ? rows : rows_;
  auto across = (columns < columns_) ? columns : columns_;

  // The old row that becomes the new top: the top itself, unless the cursor would not fit in what
  // is carried, in which case exactly enough rows are dropped to keep it.
  //
  // Carrying nothing is excluded regardless of the arithmetic. That is the first call, from
  // attach(), with no old screen and the cursor at the top of a blank one; dropping a row to fit it
  // would put the prompt on the last row of every fresh boot.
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

  surface_.reset();
  image_.resize(static_cast<size_t>(width) * height);
  surface_ = drawing::wrapRaster({image_.data(), width, height, width * 4});
  if (!surface_) {
    return false;
  }
  failed_ = false;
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

  // The cursor was inverted into pixels about to be repainted, and a pending line break referred to
  // a line that no longer has that width.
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

bool Screen::attach(desktop::window::Window &window, const desktop::ui::Font &font) {
  window_ = &window;

  // Opened once here rather than per mode, since a resize only recreates the face. Without a font
  // the console cannot draw cells and reports it, unlike a caption, which just goes without a
  // title.
  fontFile_ = font.file();
  fontSize_ = font.size;
  font_ = desktop::font::Font::open(fontFile_);
  if (font_ == nullptr) {
    desktop::base::logError("Could not open the console font %s.", fontFile_.c_str());
    return false;
  }

  return resize();
}

bool Screen::restyle(const desktop::ui::Font &font) {
  if (auto file = font.file(); file != fontFile_) {
    auto reopened = desktop::font::Font::open(file);
    if (!reopened) {
      desktop::base::logError("Could not open the font %s; keeping %s", file.c_str(),
                              fontFile_.c_str());
    } else {
      // The face reads the old mapping, so it goes first.
      text_.reset();
      face_.reset();
      font_ = std::move(reopened);
      fontFile_ = std::move(file);
    }
  }
  fontSize_ = font.size;
  return resize();
}

} // namespace desktop::console
