#pragma once
#include "escape.h"
#include <array>
#include <deque>
#include <drawing/raster.h>
#include <drawing/skia.h>
#include <optional>
#include <settings/value.h>
#include <string>
#include <ui/appearance.h>
#include <ui/controls.h>
#include <unordered_map>
#include <vector>
#include <window/window.h>

namespace desktop::terminal {
// Keeps the terminal grid as cells and paints them into a private image using the configured font
// and scale. Glyph output only changes cells; the image catches up once per frame, in flush(), so
// output arriving faster than the display refreshes costs one paint of the cells it changed rather
// than one per character or scrolled line. The final row and column also paint and damage the
// unused strips beyond the grid up to the reserved scrollbar gutter.
class Screen : public desktop::terminal::Surface {
public:
  // What the scheme's colors are, as 0xRRGGBB: the default text and background, and the sixteen
  // ANSI palette entries. Cells refer to these rather than holding their pixels, so a new scheme
  // recolors everything already on screen and in history. The default is light gray on black with
  // the VGA palette.
  struct Scheme {
    uint32_t foreground = 0xc8c8c8;
    uint32_t background = 0x000000;
    std::array<uint32_t, 16> palette = {
        0x000000, 0x800000, 0x008000, 0x808000, 0x000080, 0x800080, 0x008080, 0xc0c0c0,
        0x808080, 0xff0000, 0x00ff00, 0xffff00, 0x0000ff, 0xff00ff, 0x00ffff, 0xffffff,
    };

    // A scheme as the apps.terminal settings spell one: `#RRGGBB` strings named foreground,
    // background and black through brightWhite. A color missing or malformed keeps the default's.
    static Scheme from(const settings::Value &entry);

    bool operator==(const Scheme &) const = default;
  };

  static constexpr uint32_t kDefaultScrollback = 4096;
  static constexpr uint32_t kDefaultWheelRows = 3;

private:
  // Tab stops are eight columns apart.
  static constexpr uint32_t kTabWidth = 8;

  // A cell's color: 0xRRGGBB, or with kPaletteInk set, a palette entry in the low bits, or
  // kDefaultInk for the scheme's default text or background, whichever the cell's use is.
  static constexpr uint32_t kPaletteInk = 0x01000000;
  static constexpr uint32_t kDefaultInk = 0x02000000;

  // Retained cells preserve text across image reallocation. Columns follow wcwidth(), as the
  // programs writing them count: a wide character takes its cell and a tail cell after it, and a
  // combining mark joins the character before it. Cells stay plain values, moved with memmove.
  struct Cell {
    char32_t character = U' ';
    uint32_t foreground = kDefaultInk;
    uint32_t background = kDefaultInk;

    // The combining marks drawn with the character: an index into marks_, zero for none.
    uint16_t marks = 0;
    bool bold = false;

    // A wide character, drawn across this cell and the next, which is its tail and draws nothing.
    bool wide = false;
    bool tail = false;

    bool operator==(const Cell &) const = default;
  };

  // What the image shows in one viewport cell. A glyph is clipped to its cell, so a cell's pixels
  // depend only on it and whether the cursor inverts it; a cell showing what it should is left
  // alone. Invalid entries describe pixels that show no cell, as in a new image.
  struct Painted {
    Cell cell;
    bool cursor = false;
    bool valid = false;

    bool operator==(const Painted &) const = default;
  };

public:
  // Attaches a window and allocates a private image for its configuration, drawing cells in `font`:
  // Appearance::monospace, one unshaped character per cell (see library/drawing/README.md#text).
  // False if neither that family nor the default is installed.
  bool attach(desktop::window::Window &window, const desktop::ui::Font &font);

  // Draws cells in a changed font, keeping the current one if the new family will not open, and
  // lays the screen out again for the new cell size, as resize() does.
  bool restyle(const desktop::ui::Font &font);

  // Stores one character and moves the cursor. Nothing is painted until flush().
  void put(char32_t character) override;

  void moveBy(int columns, int rows) override;
  void moveTo(unsigned row, unsigned column) override;
  void moveToColumn(unsigned column) override;
  void eraseLine(desktop::terminal::Erase what) override;
  void eraseDisplay(desktop::terminal::Erase what) override;
  void setForeground(desktop::terminal::Color color) override;
  void setBackground(desktop::terminal::Color color) override;
  void resetForeground() override;
  void resetBackground() override;
  void setBold(bool bold) override;
  void setTitle(std::string_view title) override;

  // Sends pending titles and paints changed rows and the scrollbar into the private image,
  // copies what an acquired frame lacks into it and commits the damage. Changes made during the
  // round trip remain pending for the next pass. A title alone needs no content frame.
  desktop::base::Async<bool> flush();

  // Sends a pending title and presents changed cells. `cursor` shows the cursor where writing left
  // it; otherwise it is hidden. The terminal shows it only once output pauses, since a program
  // draws a screen in several writes and the cursor would mark wherever each one happened to end.
  desktop::base::Async<bool> show(bool cursor);

  bool valid() const { return surface_ && text_; }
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

  // The colors cells are drawn in. A different scheme repaints every row.
  void setScheme(const Scheme &scheme);
  const Scheme &scheme() const { return scheme_; }

  // How many rows that leave the top of the live grid are kept, the oldest dropped first. Fewer
  // than are kept drops the oldest at once.
  void setScrollback(uint32_t rows);
  uint32_t scrollback() const { return scrollback_; }

  // Rows one wheel detent moves the view.
  void setWheelRows(uint32_t rows) { wheelRows_ = rows; }

  // Resizes the private image and preserves terminal cells for the current configuration.
  bool resize();

private:
  // Chooses the requested family. On initial attachment a missing family can use the default; on
  // restyle a missing family keeps the current one.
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

  // Paints the cells of one row that differ from what the image shows, and marks the row dirty if
  // any did. A program redrawing a screen rewrites cells with what they already held, which then
  // costs a comparison rather than glyph drawing and damage.
  void paint(uint32_t row);

  // Paints cells [first, last) of one row, and the cursor if it is among them. Every glyph goes
  // through here, so a repaint after a resize uses the same code as the original drawing.
  void paintCells(uint32_t row, uint32_t first, uint32_t last);

  // Brings the image up to date with the cells: moves the pixels of rows scrolled since the last
  // paint, then paints every stale row and the scrollbar when its state changed.
  void render();

  // Copies into `into` the pixels it lacks: `damage`, and what the commits between the image its
  // buffer last showed and now damaged. The whole image without an age or enough history.
  void copy(const window::Frame &into, const std::vector<window::Rectangle> &damage);

  // Blanks cells [from, to) of one row; every erase is built from this.
  void blank(uint32_t row, uint32_t from, uint32_t to);

  // Blanks whole rows [row, row + count).
  void blankRows(uint32_t row, uint32_t count);

  // Stores a character of `columns` cells, one or two, at the cursor.
  void draw(char32_t character, int columns);

  // Joins a combining mark to the character before the cursor.
  void join(char32_t mark);

  // Blanks the wide character, both its cells, that `column` is part of, so a write or erase over
  // either half leaves no half behind. Cells not part of one are left alone.
  void unsplit(uint32_t row, uint32_t column);

  void newline();
  void scroll();

  // mark() takes a viewport row; dirty() maps a live-grid row into the viewport. Live rows below a
  // historical view need no paint.
  void mark(uint32_t row);
  void dirty(uint32_t row);

  // The cursor is an inverted cell, painted with its row. It is shown once output pauses and lifted
  // before anything else changes, so it is never visible while the screen changes.
  void lift();
  void place();

  static uint32_t inkFor(desktop::terminal::Color color) {
    if (!color.direct()) {
      return kPaletteInk | color.entry;
    }
    return static_cast<uint32_t>(color.red) << 16 | static_cast<uint32_t>(color.green) << 8 |
           color.blue;
  }

  // A cell's ink as pixels in the current scheme, `fallback` for the default ink.
  uint32_t pixelFor(uint32_t ink, uint32_t fallback) const {
    if (ink == kDefaultInk) {
      return fallback;
    }
    return (ink & kPaletteInk) ? scheme_.palette[ink & 0xf] : ink;
  }

  desktop::window::Window *window_ = nullptr;
  // Latest completed title, coalesced until flush sends it. Empty is a pending clear.
  std::optional<std::string> title_;
  std::vector<uint32_t> image_;
  sk_sp<SkSurface> surface_;
  uint8_t *pixels_ = nullptr;
  uint32_t imageGeneration_ = 0;

  // The installed family and size cells are drawn in, and its regular and bold text at the
  // current scale. A bold base draws both weights in bold. See <drawing/text.h>.
  std::string family_;
  bool boldBase_ = false;
  uint32_t fontSize_ = 0;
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

  // Combining mark sequences cells name by index, interned so that equal clusters are equal cells.
  // Index zero is none. Kept for the screen's life, since history rows name them too; past 65535
  // distinct sequences, further marks are dropped rather than drawn.
  std::vector<std::u32string> marks_ = {{}};
  std::unordered_map<std::u32string, uint16_t> markIndices_;

  // Oldest first. Each saved row keeps its original width and attributes; resizing does not reflow
  // it. viewOffset_ is measured backwards from the live grid's first row.
  std::deque<std::vector<Cell>> history_;
  uint32_t viewOffset_ = 0;
  uint32_t scrollback_ = kDefaultScrollback;
  int64_t wheelRemainder_ = 0;
  uint32_t wheelRows_ = kDefaultWheelRows;
  Scheme scheme_;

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
  uint32_t foreground_ = kDefaultInk;
  uint32_t background_ = kDefaultInk;
  bool bold_ = false;

  // Rows whose pixels changed since the last commit, one flag each: painted, or moved by scrolling.
  // A single span from first to last would cover most of the screen whenever a full-screen editor
  // moves its cursor, since it redraws the cursor line and the status line at the bottom.
  std::vector<bool> dirtyRows_;

  // Viewport rows whose cells or cursor changed since they were painted, one flag each; paint()
  // compares them with painted_. In the live view they move with the cells when output scrolls,
  // since retained row pixels move rather than being repainted.
  std::vector<bool> staleRows_;

  // What each viewport cell's pixels show, in reading order. Moves with the pixels.
  std::vector<Painted> painted_;

  // The damage of recent commits, oldest first. A frame of age n lacks what the last n - 1
  // damaged; see window::Frame::age. Cleared when the image is laid out again, which repaints
  // all of it, so the first commit afterward damages everything. kDamageHistory reaches the oldest
  // buffer of the compositor's four. Ages count the window's commits and this only the Screen's
  // own, so a Screen must be the only thing committing to its window.
  static constexpr size_t kDamageHistory = 3;
  std::deque<std::vector<window::Rectangle>> committed_;

  // Counts layouts of the image, so a commit made before one is not recorded after it, even by a
  // restyle that leaves the configuration generation unchanged.
  uint64_t layouts_ = 0;

  // Live-view lines scrolled since the image was last painted, at most rows_. The pixels move once
  // per frame however many lines went by; navigating the view paints over them instead.
  uint32_t scrolled_ = 0;

  // A glyph in the last column defers its line break until the next glyph arrives. See put().
  bool pending_ = false;

  // Whether a frame is in flight to the device. See flush().
  bool flushing_ = false;

  // Whether the last show() asked for the cursor, so a frame redrawn for a new configuration keeps
  // it shown or hidden.
  bool cursorWanted_ = false;
  bool cursorShown_ = false;
  uint32_t cursorX_ = 0;
  uint32_t cursorY_ = 0;
};

} // namespace desktop::terminal
