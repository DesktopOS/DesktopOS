#pragma once
#include "escape.h"
#include <deque>
#include <drawing/raster.h>
#include <drawing/skia.h>
#include <optional>
#include <ui/appearance.h>
#include <ui/controls.h>
#include <vector>
#include <window/window.h>

namespace desktop::console {
// Keeps the terminal grid as cells and paints them into a private image using the configured font
// and scale. Glyph output only changes cells; the image catches up once per frame, in flush(), so
// output arriving faster than the display refreshes costs one paint of the rows it changed rather
// than one per character or scrolled line. The final row and column also paint and damage the
// unused strips beyond the grid up to the reserved scrollbar gutter.
class Screen : public desktop::console::Surface {
  // White on black, which is what a console has always been. Little-endian 0xXXRRGGBB, as
  // drivers/display.capnp says.
  static constexpr uint32_t kDefaultForeground = 0x00c8c8c8;
  static constexpr uint32_t kDefaultBackground = 0x00000000;

  // One tab stop. Eight columns, which is what everything that has ever printed a tab assumed.
  static constexpr uint32_t kTabWidth = 8;

  // Retained cells preserve text across image reallocation.
  struct Cell {
    char32_t character = U' ';
    uint32_t foreground = kDefaultForeground;
    uint32_t background = kDefaultBackground;
    bool bold = false;
  };

public:
  static constexpr uint32_t kMaximumScrollback = 4096;

  // Attaches a window and allocates a private image for its configuration, drawing cells in `font`:
  // Appearance::monospace, unshaped (see library/font/README.md). False if the font will not open.
  bool attach(desktop::window::Window &window, const desktop::ui::Font &font);

  // Draws cells in a changed font, keeping the current one if the new family will not open, and
  // lays the screen out again for the new cell size, as resize() does.
  bool restyle(const desktop::ui::Font &font);

  // Stores one character and moves the cursor. Nothing is painted until flush().
  void put(char32_t character) override;

  void moveBy(int columns, int rows) override;
  void moveTo(unsigned row, unsigned column) override;
  void moveToColumn(unsigned column) override;
  void eraseLine(desktop::console::Erase what) override;
  void eraseDisplay(desktop::console::Erase what) override;
  void setForeground(desktop::console::Color color) override;
  void setBackground(desktop::console::Color color) override;
  void resetForeground() override;
  void resetBackground() override;
  void setBold(bool bold) override;
  void setTitle(std::string_view title) override;

  // Sends pending titles and paints changed rows and the scrollbar into the private image,
  // copies it into an acquired frame and commits the damage. Changes made during the round trip
  // remain pending for the next pass. A title alone needs no content frame.
  desktop::base::Async<bool> flush();

  // Sends a pending title and presents changed cells with the cursor where writing left it.
  // Moving the cursor is not drawing: programs move it on the way to drawing, and a redraw
  // starting with a move (vi sends the home sequence in its own write) would otherwise reach the
  // display twice.
  desktop::base::Async<bool> show();

  // Presents the cursor where writes left it, for a caller that moved it and then waited for input,
  // the one case where a move is all there is to show.
  desktop::base::Async<bool> showCursor();

  bool valid() const {
    return surface_ && text_ && text_->valid() && (!boldText_ || boldText_->valid());
  }
  uint32_t columns() const { return columns_; }
  uint32_t rows() const { return rows_; }
  uint32_t width() const { return width_; }
  uint32_t textWidth() const { return textWidth_; }
  uint32_t height() const { return height_; }

  // The cell holds the widest advance and line metrics of both weights. Changing SGR weight
  // changes glyphs without changing grid dimensions.
  uint32_t cellWidth() const { return cell_.width; }
  uint32_t cellHeight() const { return cell_.height; }

  // Positive rows move towards older output, negative rows towards the live screen. Output keeps
  // the viewed rows anchored until they expire from the bounded history. Writing still targets
  // the live grid, and the cursor is hidden while viewing history.
  void scrollView(int64_t rows);
  void wheel(int32_t vertical);
  uint32_t scrollbackRows() const { return static_cast<uint32_t>(history_.size()); }
  uint32_t viewOffset() const { return viewOffset_; }

  // The scrollbar uses logical window coordinates, with its range measured in retained rows.
  ui::ScrollBar scrollBar() const;
  void pointer(const window::Event &event);
  bool repeating() const;
  bool repeat();
  void cancelPointer();
  void setColors(const ui::Colors &colors);

  // Resizes the private image and preserves terminal cells for the current configuration.
  bool resize();

private:
  // Opens the requested font and its bold companion as one family. On initial attachment a missing
  // family can use the default; on restyle a missing family keeps the current mappings.
  bool openFonts(const desktop::ui::Font &font, bool fallback);

  uint32_t *rowAt(uint32_t y) {
    return reinterpret_cast<uint32_t *>(pixels_ + static_cast<size_t>(y) * stride_);
  }

  Cell &cellAt(uint32_t column, uint32_t row) {
    return cells_[static_cast<size_t>(row) * columns_ + column];
  }

  const Cell &viewCellAt(uint32_t column, uint32_t row) const;
  void remember(uint32_t row);
  void repaint();
  void damageBar();
  bool stepBar();
  bool arrowSunk() const;

  // Paints one row of cells, and the cursor if it is on that row. Every glyph goes through here,
  // so a repaint after a resize uses the same code as the original drawing.
  void paint(uint32_t row);

  // Brings the image up to date with the cells: moves the pixels of rows scrolled since the last
  // paint, then paints every stale row and the scrollbar when its state changed.
  void render();

  // Blanks cells [from, to) of one row; every erase is built from this.
  void blank(uint32_t row, uint32_t from, uint32_t to);

  // Blanks whole rows [row, row + count).
  void blankRows(uint32_t row, uint32_t count);

  void draw(char32_t character);
  void newline();
  void scroll();

  // mark() takes a viewport row; dirty() maps a live-grid row into the viewport and also notes that
  // drawing, not just a cursor move, changed it. Live rows below a historical view need no paint.
  void mark(uint32_t row);
  void dirty(uint32_t row);

  // The cursor is an inverted cell, painted with its row. It is shown while input is awaited and
  // lifted before anything else changes, so it is never visible while the screen changes.
  void lift();
  void place();

  static uint32_t pixelFor(desktop::console::Color color) {
    return static_cast<uint32_t>(color.red) << 16 | static_cast<uint32_t>(color.green) << 8 |
           color.blue;
  }

  desktop::window::Window *window_ = nullptr;
  // Latest completed title, coalesced until flush sends it. Empty is a pending clear.
  std::optional<std::string> title_;
  std::vector<uint32_t> image_;
  sk_sp<SkSurface> surface_;
  uint8_t *pixels_ = nullptr;
  uint32_t imageGeneration_ = 0;

  // The requested base file, size, and mappings for the base and bold weights. Mappings outlive
  // their faces, and faces outlive their drawing caches, so they are declared in this order.
  // A bold base shares its mapping and face for both weights. See <font/font.h>.
  std::string fontFile_;
  uint32_t fontSize_ = 0;
  std::unique_ptr<desktop::font::Font> font_;
  std::unique_ptr<desktop::font::Font> boldFont_;
  std::unique_ptr<desktop::font::Face> face_;
  std::unique_ptr<desktop::font::Face> boldFace_;
  std::unique_ptr<desktop::drawing::Text> text_;
  std::unique_ptr<desktop::drawing::Text> boldText_;

  // The cell size, taken from the face when opened rather than per glyph.
  struct {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t baseline = 0;
  } cell_;

  // The screen contents, one entry per cell, in reading order.
  std::vector<Cell> cells_;

  // Oldest first. Each saved row keeps its original width and attributes; resizing does not reflow
  // it. viewOffset_ is measured backwards from the live grid's first row.
  std::deque<std::vector<Cell>> history_;
  uint32_t viewOffset_ = 0;
  int64_t wheelRemainder_ = 0;

  // Scrollbar geometry and pointer positions use logical units; textWidth_ is its pixel boundary.
  // Its damage is independent of row damage, including when output keeps a historical view fixed.
  ui::Colors colors_;
  ui::ScrollPart heldPart_ = ui::ScrollPart::None;
  float pointerX_ = -1, pointerY_ = -1, grab_ = 0;
  bool pointed_ = false;
  bool dirtyBar_ = false;
  uint32_t textWidth_ = 0;

  uint32_t width_ = 0;
  uint32_t height_ = 0;
  uint32_t stride_ = 0;
  uint32_t columns_ = 0;
  uint32_t rows_ = 0;
  uint32_t x_ = 0;
  uint32_t y_ = 0;
  uint32_t foreground_ = kDefaultForeground;
  uint32_t background_ = kDefaultBackground;
  bool bold_ = false;

  // Rows changed since the last flush, one flag each. A single span from first to last would cover
  // most of the screen whenever a full-screen editor moves its cursor, since it redraws the cursor
  // line and the status line at the bottom.
  std::vector<bool> dirtyRows_;

  // Viewport rows whose pixels do not match their cells, one flag each. In the live view they move
  // with the cells when output scrolls, since retained row pixels move rather than being repainted.
  std::vector<bool> staleRows_;

  // Live-view lines scrolled since the image was last painted, at most rows_. The pixels move once
  // per frame however many lines went by; navigating the view repaints instead.
  uint32_t scrolled_ = 0;

  // A glyph in the last column defers its line break until the next glyph arrives. See put().
  bool pending_ = false;

  // Whether a frame is in flight to the device. See flush().
  bool flushing_ = false;

  // Whether anything other than the cursor has changed since the last presentation.
  bool drawn_ = false;

  bool cursorShown_ = false;
  uint32_t cursorX_ = 0;
  uint32_t cursorY_ = 0;
};

} // namespace desktop::console
