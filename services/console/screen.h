#pragma once
#include "escape.h"
#include <drawing/raster.h>
#include <drawing/skia.h>
#include <vector>
#include <window/window.h>

namespace desktop::console {
// Renders the terminal grid into a private image using the configured font and scale.
// The final row and column also paint and damage the unused strips beyond the grid.
class Screen : public desktop::console::Surface {
  // White on black, which is what a console has always been. Little-endian 0xXXRRGGBB, as
  // drivers/display.capnp says.
  static constexpr uint32_t kDefaultForeground = 0x00c8c8c8;
  static constexpr uint32_t kDefaultBackground = 0x00000000;

  // One tab stop. Eight columns, which is what everything that has ever printed a tab assumed.
  static constexpr uint32_t kTabWidth = 8;

  // Filename lookup and unshaped glyphs; see library/font/README.md.
  static constexpr const char *kCellFont = "CascadiaCode-Regular";
  static constexpr uint32_t kCellSize = 14;

  // Retained cells preserve text across image reallocation.
  struct Cell {
    char character = ' ';
    uint32_t foreground = kDefaultForeground;
    uint32_t background = kDefaultBackground;
  };

public:
  // Attaches a window and allocates a private image for its configuration.
  bool attach(desktop::window::Window &window);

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

  // Copies the private image into an acquired frame and commits pending damage.
  // Changes made during the round trip remain pending for the next frame.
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

  bool valid() const { return surface_ && text_ && text_->valid() && !failed_; }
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

  // Resizes the private image and preserves terminal cells for the current configuration.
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

  desktop::window::Window *window_ = nullptr;
  std::vector<uint32_t> image_;
  sk_sp<SkSurface> surface_;
  bool failed_ = false;
  uint8_t *pixels_ = nullptr;
  uint32_t imageGeneration_ = 0;

  // The font file, and the face at the size this window's scale asks for. The mapping outlives
  // every face made from it, so the two are held in this order: a Face reads through the bytes and
  // does not own them. See <font/font.h>.
  std::unique_ptr<desktop::font::Font> font_;
  std::unique_ptr<desktop::font::Face> face_;
  std::unique_ptr<desktop::drawing::Text> text_;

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

} // namespace desktop::console
