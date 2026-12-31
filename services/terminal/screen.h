#pragma once
#include "escape.h"
#include "reports.h"
#include "table.h"
#include "targets.h"
#include <algorithm>
#include <array>
#include <deque>
#include <drawing/raster.h>
#include <drawing/skia.h>
#include <map>
#include <optional>
#include <settings/value.h>
#include <string>
#include <ui/appearance.h>
#include <ui/controls.h>
#include <unordered_map>
#include <utility>
#include <vector>
#include <window/window.h>

namespace desktop::terminal {

// A mode's bit in a set of them.
constexpr uint32_t bitOf(Mode mode) { return 1u << static_cast<unsigned>(mode); }

// How light a color is, from 0 to 255.
constexpr uint32_t luminance(uint32_t color) {
  return (((color >> 16) & 0xff) * 299 + ((color >> 8) & 0xff) * 587 + (color & 0xff) * 114) / 1000;
}

// The time presses, output and commands are timed by.
uint64_t monotonicMicroseconds();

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

    // Whether the background is nearer black than white.
    bool isDark() const { return luminance(background) < 128; }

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

    // The link it is part of: an index into links_, zero for none.
    uint16_t link = 0;

    // The line under it, and its color: an index into underlineInks_, zero for the text's own.
    uint8_t underlineInk = 0;
    Underline underline : 3 = Underline::kNone;

    bool bold : 1 = false;
    bool dim : 1 = false;
    bool italic : 1 = false;
    bool struck : 1 = false;

    // Drawn with its two colors exchanged.
    bool reverse : 1 = false;

    // A wide character, drawn across this cell and the next, which is its tail and draws nothing.
    bool wide : 1 = false;
    bool tail : 1 = false;

    // The last cell of a row whose text went on to the next because the wide character there did
    // not fit. It is blank, and no part of the text.
    bool spare : 1 = false;

    bool operator==(const Cell &) const = default;
  };
  static_assert(sizeof(Cell) == 20);

  // What the image shows in one viewport cell. A glyph is clipped to its cell, so a cell's pixels
  // depend only on it and the cursor that is over it, if any; a cell showing what it should is
  // left alone. Invalid entries describe pixels that show no cell, as in a new image.
  struct Painted {
    Cell cell;
    std::optional<CursorShape> cursor;
    bool selected = false;
    bool valid = false;

    // The first cell of the row of the prompt last moved to, which carries a mark.
    bool jumped = false;

    // Part of the link under the pointer, which is drawn more strongly than other links.
    bool hovered = false;

    // Part of a match of the text being found.
    bool matched = false;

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
  void moveToRow(unsigned row) override;
  void answerCursor() override;
  void moveByTabs(int stops) override;
  void saveCursor() override;
  void restoreCursor() override;
  void eraseLine(desktop::terminal::Erase what) override;
  void eraseDisplay(desktop::terminal::Erase what) override;
  void eraseCells(unsigned count) override;
  void insertCells(unsigned count) override;
  void deleteCells(unsigned count) override;
  void setMargins(unsigned first, unsigned last) override;
  void index() override;
  void reverseIndex() override;
  void scrollBy(int rows) override;
  void insertLines(unsigned count) override;
  void deleteLines(unsigned count) override;
  void setForeground(desktop::terminal::Color color) override;
  void setBackground(desktop::terminal::Color color) override;
  void resetForeground() override;
  void resetBackground() override;
  void setStyle(Style style, bool enabled) override;
  void setUnderline(Underline underline) override { pen_.underline = underline; }
  void setUnderlineColor(desktop::terminal::Color color) override;
  void resetUnderlineColor() override { pen_.underlineInk = 0; }
  void setCursorShape(CursorShape shape) override;
  unsigned keyboard() const override { return keyboard_.empty() ? 0 : keyboard_.back(); }
  void setKeyboard(unsigned flags) override;
  void pushKeyboard(unsigned flags) override;
  void popKeyboard(unsigned count) override;
  void setMode(Mode mode, bool enabled) override;
  bool mode(Mode mode) const override {
    return mode == Mode::kAlternateScreen ? alternate() : (modes_ & bitOf(mode)) != 0;
  }
  desktop::terminal::Color defaultForeground() const override;
  desktop::terminal::Color defaultBackground() const override;
  void answerScheme() override;
  void reset() override;
  void setTitle(std::string_view title) override;
  void setDirectory(std::string_view path) override { directory_ = path; }

  // The program's working directory, as it last told it with OSC 7, or empty.
  const std::string &directory() const { return directory_; }
  void commandMark(CommandMark mark, std::optional<int> status,
                   std::optional<uint64_t> milliseconds) override;

  // The scrollback and the screen as a program would write them again, in a window of any width:
  // the text with its colors, links and the shell's marks, but not the prompt a shell waits at. Of
  // a program with a screen of its own, the screen beneath it. See
  // services/terminal.md#after-a-restart.
  std::string transcript() const;

  // What was typed for the command that is running, as the shell's marks tell it, or empty.
  const std::string &running() const { return running_; }

  // Whether the shell has written its prompt and no command runs.
  bool prompted() const { return prompted_; }
  void setLink(std::string_view uri) override;
  void report(std::string_view report) override { reports_.report(report); }
  void progress(unsigned state, std::optional<unsigned> percent) override {
    reports_.progress(state, percent);
  }
  void describe(std::string_view piece) override;
  void setClipboard(std::string_view text) override;
  void answer(std::string_view bytes) override { answer_ += bytes; }

  // What the programs in the terminal have said they are doing, and the commands its shell ran.
  Reports &reports() { return reports_; }

  // Takes what the programs' questions were answered with, to be typed to them.
  std::string takeAnswer() { return std::exchange(answer_, {}); }

  // Takes the last text a program wrote for the clipboard since this was asked, or none.
  std::optional<std::string> takeCopied() { return std::exchange(copied_, std::nullopt); }

  // Whether tables commands describe are drawn as tables, and the font and colors of the desktop
  // they are drawn in with setColors'. One described while they are not is shown as its text. See
  // services/terminal.md#tables.
  void setTables(bool drawn) { tables_ = drawn; }
  bool tables() const { return tables_; }
  void setInterface(const ui::Font &font);

  // Takes the command a press on a table's button or row asked to be typed, or empty. A path in it
  // is taken from where the shell is now.
  std::string takeTyped() { return std::exchange(typed_, {}); }

  // What has been typed at the prompt the shell waits at, up to the cursor, or empty.
  std::string typedAtPrompt() const;

  // The URI of the link under a pointer position in logical units, or empty.
  std::string linkAt(float x, float y) const;

  // What Super+Shift+O opens instead of the selected text: the link when the selection is all one
  // link, and with nothing selected the link under the pointer, or empty. See
  // services/terminal.md#links.
  std::string linkToOpen();

  // Moves to the prompt before or after the one last moved to, or from the view when none was:
  // keeps it in view, marks it, and with no newer one returns to live output. Whether anything
  // moved. See services/terminal.md#shell-integration.
  bool jumpPrompt(bool older);

  // Selects what the command last moved to wrote, or with none the last command that wrote
  // anything, and whether there was output to select.
  bool selectOutput();

  // Forgets which prompt was moved to, as returning to live output does.
  void clearJump();

  // Something the text names: how it is written, what of it to type at a prompt, what to open for
  // it as Open.plumb takes that, empty where it cannot be opened, and the folder a path is taken
  // from, empty for the directory.
  struct Named {
    std::string copied;
    std::string typed;
    std::string opened;
    std::string folder;
  };

  // Puts a label over each thing in view that a person may want: links, and what targetsIn finds.
  // Until one is picked, or stopPicking. How many different things there are. See
  // services/terminal.md#picking-from-the-screen.
  size_t startPicking();
  bool picking() const { return picking_; }
  void stopPicking();

  // Types a letter of a label, which is ignored where none goes on with it. What the label is over
  // once it is whole, which ends picking.
  std::optional<Named> pick(char letter);

  // The URL or file the text under a pointer position names, if any, but for a link (linkAt), and
  // whether Control is held, which underlines it.
  std::optional<Named> openableAt(float x, float y) const;
  void setFollowing(bool held);

  // Selects the next place in a file named by the output selectOutput selects, or the first after
  // the last. None where it names none.
  std::optional<Named> nextReference();

  // Takes the finished command whose mark was pressed, by a number no other has, and where the mark
  // is, in logical units. See services/terminal.md#shell-integration.
  struct AskedMark {
    uint64_t command = 0;
    window::Rectangle area;
  };
  std::optional<AskedMark> takeAskedMark() { return std::exchange(askedMark_, std::nullopt); }

  // What was typed for a command, and what it wrote, or empty once it is no longer kept.
  std::string typedFor(uint64_t command) const;
  std::string outputOf(uint64_t command) const;

  // Takes how many characters on, or back where negative, a click asked for the cursor to be moved
  // at the prompt the shell waits at, or zero. See services/terminal.md#shell-integration.
  int64_t takeCursorMove() { return std::exchange(cursorMove_, 0); }

  // Finds every occurrence of `text` in the scrollback and the screen, ignoring case unless it
  // holds a capital, and moves to the nearest at or above the bottom of the view. Empty ends the
  // search. See services/terminal.md#finding-text.
  void find(std::string_view text);

  // Ends the search, leaving its current match selected.
  void endFind();

  // Moves to the next occurrence toward older or newer output, wrapping around, and selects it.
  // Whether there was one.
  bool findNext(bool older);

  // What the search has found, as the find bar shows it, such as "3 of 12", counted from the
  // newest. Empty with nothing to find.
  std::string findStatus();

  // The pixels of the find bar, which covers the top right of the text: a canvas of `width` by
  // `height` logical units at the window's scale to draw it in. Null if the window has no room.
  SkCanvas *showPanel(float width, float height);
  void hidePanel();
  bool panelShown() const { return panel_.width != 0; }

  // Whether a logical pointer position is over the panel, and where the panel is.
  bool overPanel(float x, float y) const;
  float panelX() const;
  float panelY() const;

  // When what is written is shown even though a program has asked for it to be held
  // (Mode::kSynchronized), in monotonic microseconds, or zero with nothing held.
  uint64_t heldUntil() const { return mode(Mode::kSynchronized) ? heldUntil_ : 0; }

  // Whether the program draws on a screen of its own. It has no scrollback to view.
  bool alternate() const { return primary_.has_value(); }

  // Whether a program has drawn on a screen of its own and given this one back with nothing to read
  // on it or in its scrollback.
  bool leftNothing() const {
    return drewApart_ && !primary_ && history_.empty() &&
           std::ranges::all_of(
               cells_, [](const Cell &cell) { return cell.character == U' ' && !cell.tail; });
  }

  // Sends pending titles and paints changed rows and the scrollbar into the private image,
  // copies what an acquired frame lacks into it and commits the damage. Changes made during the
  // round trip remain pending for the next pass. A title alone needs no content frame.
  desktop::base::Async<bool> flush();

  // Sends a pending title and presents changed cells. `cursor` shows the cursor where writing left
  // it; otherwise it is hidden. The terminal shows it only once output pauses, since a program
  // draws a screen in several writes and the cursor would mark wherever each one happened to end.
  // Shows nothing while a program holds what it writes; see heldUntil().
  desktop::base::Async<bool> show(bool cursor);

  // Where the caret of what is shown over the text, as the Find bar, is while it has the keyboard,
  // in logical units, or empty for none: where show() tells the window typing goes to, in place of
  // the cursor.
  void setPanelCaret(const window::Rectangle &caret) { panelCaret_ = caret; }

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

  // The rows a wheel movement comes to, positive toward older output, keeping what is left over
  // of one for the next.
  int64_t wheelRows(int32_t vertical);
  uint32_t scrollbackRows() const { return static_cast<uint32_t>(history_.size()); }
  uint32_t viewOffset() const { return viewOffset_; }

  // The scrollbar uses logical window coordinates, with its range measured in retained rows.
  ui::ScrollBar scrollBar() const;

  // A pointer event, for the scrollbar and for selecting text. `now` is monotonic microseconds,
  // which group presses into double and triple clicks, and `extend` is whether Shift is held.
  void pointer(const window::Event &event, uint64_t now, bool extend);
  bool repeating() const;
  bool repeat();
  void cancelPointer();

  // Whether a pointer event is for the program, which has asked to be told of the pointer, and not
  // the Terminal's own; `report` is then what the program is told of it, or empty for nothing. A
  // press with Shift is the Terminal's, as are the scrollbar and a view of older output. See
  // services/terminal.md#mouse-reporting.
  struct Modifiers {
    bool shift = false;
    bool alt = false;
    bool control = false;
  };
  bool reportPointer(const window::Event &event, Modifiers held, std::string &report);
  void setColors(const ui::Colors &colors);

  // The colors cells are drawn in. A different scheme repaints every row, and a program that asked
  // to be told of it is.
  void setScheme(const Scheme &scheme);
  const Scheme &scheme() const { return scheme_; }

  // How many rows that leave the top of the live grid are kept, the oldest dropped first. Fewer
  // than are kept drops the oldest at once.
  void setScrollback(uint32_t rows);
  uint32_t scrollback() const { return scrollback_; }

  // Rows one wheel detent moves the view.
  void setWheelRows(uint32_t rows) { wheelRows_ = rows; }

  // The selected text, as UTF-8 with a newline between rows except where a row wrapped onto the
  // next, and the blanks that end a row left out. Empty with nothing selected. A selection whose
  // text has changed since it was made is cleared first. See services/terminal.md#copy-and-paste.
  std::string selection();
  bool selecting() const { return start_ != end_; }
  void clearSelection();

  // Resizes the private image and preserves terminal cells for the current configuration.
  bool resize();

private:
  // A place in the screen's text: a line, by a number history and the live grid share so that a
  // place keeps its text while output scrolls, and a column in that line. reflow() moves places.
  // As a selection's end, the column is the boundary before that cell.
  struct Point {
    uint64_t line = 0;
    uint32_t column = 0;

    auto operator<=>(const Point &) const = default;
  };

  // A row that has left the live grid, and whether it wrapped onto the one after it.
  struct Line {
    std::vector<Cell> cells;
    bool wrapped = false;
  };

  // A command of a shell that marks them with OSC 133, in the order they were run. `prompt` is
  // where its prompt began and `input` where what was typed began; `output` is where its output
  // began once it ran; and `end` and `status` are where it finished and what it exited with, once
  // it did. A command begins with a prompt, so `prompt` is always there; the prompt it runs from is
  // the last. Sorted by place, as a screen only writes marks where the cursor is. `serial` tells it
  // from every other, `began` is when it ran, in monotonic microseconds, and `milliseconds` how
  // long it took.
  struct Command {
    Point prompt;
    Point input;
    std::optional<Point> output;
    std::optional<Point> end;
    std::optional<int> status;
    uint64_t serial = 0;
    uint64_t began = 0;
    uint64_t milliseconds = 0;
    // Where it was run, if the shell had said.
    std::string directory;
  };

  // Something the text names, the cells it is written in, and the folder a path is taken from.
  struct Found {
    Target target;
    std::vector<Point> cells;
    std::string folder;
  };

  // What a cell shows over what is in it: a letter of a label, or a line under it.
  struct Over {
    char32_t label = 0;
    bool underlined = false;
  };

  // A table a command described and the lines it is drawn over, which are blank: `lines` of them
  // from `first`, of which the first `shown` are still its own, output having been written over the
  // rest. `serial` tells it from every other.
  struct Block {
    uint64_t serial = 0;
    uint64_t first = 0;
    uint32_t lines = 0;
    uint32_t shown = 0;
    std::unique_ptr<OutputTable> table;

    uint64_t end() const { return first + shown; }
  };

  // What a viewport row's pixels show of a table, as Painted is of a cell: which line of which one,
  // and as what. No table is serial zero.
  struct PaintedTable {
    uint64_t serial = 0;
    uint64_t revision = 0;
    uint32_t line = 0;
    bool selected = false;
    bool matched = false;

    bool operator==(const PaintedTable &) const = default;
  };

  // What a row shows of a finished command in the blanks at its right, its mark: where it starts,
  // the text, of which the first `quiet` characters are how long it took and the rest its exit
  // status, which is in `ink`, and whether the pointer is over it. `command` is the command's
  // serial.
  struct Badge {
    uint32_t first = 0;
    std::u32string text;
    size_t quiet = 0;
    uint32_t ink = 0;
    bool pointed = false;
    uint64_t command = 0;
  };

  // What a press selects, and a drag from it extends by: characters, words or whole lines.
  enum class Unit { kCharacter, kWord, kLine };

  // Lines by their number: the oldest retained, the first past the live grid, and the cell and
  // width of one, null and zero for one not retained.
  uint64_t oldestLine() const { return retired_ - history_.size(); }
  uint64_t endLine() const { return retired_ + rows_; }
  const Cell *lineCell(uint64_t line, uint32_t column) const;
  uint32_t lineWidth(uint64_t line) const;
  bool lineWrapped(uint64_t line) const;

  // The place under a pointer position in logical units, clamped to the viewport.
  Point pointAt(float x, float y, bool cell) const;

  // What `unit` selects at a point: the boundary itself for characters, the run of one class of
  // character a cell is in for words, and the rows a line wrapped across for lines.
  std::pair<Point, Point> unitAt(Point point, Unit unit) const;

  // Selects from the press's unit to the one at `head`, widened so no wide character is split.
  void select(Point head);

  // Extends a drag's selection to the pointer, or ends it if where it began has expired.
  void selectToPointer();

  // The text of [start, end), as selection() gives it.
  std::string textOf(Point start, Point end) const;

  // An occurrence of the text being found, [start, end).
  struct Match {
    Point start, end;
  };

  // Scans the text from a line on for the text being found, appending what it finds to matches_.
  void searchFrom(uint64_t line);

  // Finds what output changed since the last search and fits matches_ to it.
  void updateFind();

  // Marks which columns of a viewport row are part of a match, in matchedColumns_.
  void matchRow(uint32_t row);

  // Selects a match and brings it into view, past the panel.
  void selectMatch(const Match &match);

  // Selects [start, end), and brings a line into view with what is around it where it has to move.
  void selectText(Point start, Point end);
  void showAround(uint64_t line);

  // Reads the text that begins on a line, over the rows it wraps across, and the place of each
  // character. The line after it.
  uint64_t readLine(uint64_t line, std::u32string &text, std::vector<Point> &places) const;

  // What the text on lines [first, last] names, in order, or with `placed` only places in files.
  // A path is taken from where its command ran, or where the build it ran had gone to.
  std::vector<Found> foundIn(uint64_t first, uint64_t last, bool placed = false) const;
  std::vector<std::pair<uint64_t, std::string>> foldersOf(const Command &command) const;
  std::optional<Found> foundAt(float x, float y) const;
  static Named namedBy(const Found &found);

  // Has over_ show the labels that go on from what has been typed, and what a click with Control
  // held would open.
  void showLabels();
  void follow();

  // The columns of a viewport row the selection covers, [first, second).
  std::pair<uint32_t, uint32_t> selectedColumns(uint32_t row) const;

  // Clears a selection whose text changed or whose first line left history.
  void checkSelection();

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

  // A viewport cell as it is shown: viewCellAt, or a character of `badge` over a blank, with what
  // over_ has there.
  Cell shownCell(uint32_t column, uint32_t row, const std::optional<Badge> &badge) const;

  // The last command begun at or before a line, or null, and the one with a serial.
  const Command *commandAtOrBefore(uint64_t line) const;
  const Command *commandNamed(uint64_t serial) const;

  // The one last moved to, or with none the last that wrote anything.
  const Command *commandToSelect() const;

  // The last row of what was typed for a command that ran: the one above where its output began,
  // past any wrapping.
  static uint64_t lastTyped(const Command &command);

  // What was typed for a command, and where its output is, if it has written any.
  std::string typedFor(const Command &command) const;
  std::optional<std::pair<Point, Point>> outputOf(const Command &command) const;

  // What the mark of a finished command says, and what a viewport row shows of it, if it fits in
  // the row's blanks.
  static Badge badgeOf(const Command &command);
  std::optional<Badge> badgeFor(uint32_t row) const;

  // The mark under a pointer position, if any.
  std::optional<Badge> badgeUnder(float x, float y) const;

  // The command that wrote what is at the top of the view, when what was typed for it is above:
  // the one pinned there. Null in the live view.
  const Command *pinnedCommand() const;

  // Shows the pinned command over the first row, or nothing, when what it shows has changed.
  void showPinned();
  bool overPinned(float x, float y) const;

  // Notes where a click asks for the cursor at the prompt, as takeCursorMove gives it.
  void moveCursorTo(Point target);

  // The link cell under a pointer position, zero for none.
  uint16_t linkUnder(float x, float y) const;

  // Frees the links no cell uses any more, once the table is full.
  void collectLinks();

  // Shows the URI of the link under the pointer over the corner of the text, or nothing, and any
  // other line of text there.
  void showLinkTarget();
  void showNote(std::string_view note);

  // Text cut to `available` columns, the last an ellipsis where it did not fit, and the columns it
  // takes.
  static std::pair<std::string, uint32_t> fitted(std::string_view text, uint32_t available);

  // A length in pixels as logical units.
  float unitsOf(uint32_t pixels) const;

  // Shows a described table, as a table or its text.
  void place(description::Output output);

  // The table whose line this is, or null, and the one under a pointer position.
  Block *blockAt(uint64_t line);
  const Block *blockAt(uint64_t line) const;
  Block *blockUnder(float x, float y);
  Block *blockNamed(uint64_t serial);

  // The line one of a table's rows is on, and the row a line shows, if any.
  uint64_t lineOf(const Block &block, size_t row) const;
  std::optional<size_t> rowOn(const Block &block, uint64_t line) const;

  // Ends a table at a live line that is written on, taking all of it away at its first line.
  void cutTable(uint64_t line);
  void cutTables(uint32_t first, uint32_t last);
  void expireTables();

  // Whether the selection takes in a table, which it does whole.
  bool selected(const Block &block) const;

  // Opens what tables are drawn with, and fits every table to it and to the text's width.
  bool openTableStyle();
  void layoutTables();

  // Marks the rows a table is on, and has it searched again if its rows moved.
  void markTable(const Block &block);

  // Gives a pointer event to the table it is over, or that a press holds, and whether there was
  // one.
  bool pointerInTable(const window::Event &event, bool elsewhere);
  void leaveTable();
  void paintTable(uint32_t row, const Block &block);

  // Whether the prompt last moved to is on a viewport row.
  bool jumpedRow(uint32_t row) const;

  // Forgets the commands whose prompt was on the part of the screen a program erased, and what one
  // begun before it wrote there.
  void dropCommands(Point from, Point to);
  void cutCommands(Point from, Point to);
  void expireCommands();

  // Brings a line into view if it is not in view, clear of a command pinned over it.
  void reveal(uint64_t line);
  void remember(uint32_t row);
  void repaint();
  void damageBar();
  bool stepBar();
  bool arrowSunk() const;

  // Paints the cells of one row that differ from what the image shows, and marks the row dirty if
  // any did. A program redrawing a screen rewrites cells with what they already held, which then
  // costs a comparison rather than glyph drawing and damage. A table's row is painted from it.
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

  // How text is drawn: the colors and style of what is written, and the cells an erase leaves,
  // which take only the background, as xterm's do.
  struct Pen {
    uint32_t foreground = kDefaultInk;
    uint32_t background = kDefaultInk;
    uint8_t underlineInk = 0;
    Underline underline = Underline::kNone;
    bool bold = false;
    bool dim = false;
    bool italic = false;
    bool struck = false;
    bool reverse = false;
  };
  Cell blankCell() const { return {.background = pen_.background}; }
  Cell penCell(char32_t character) const;

  // A cursor kept to return to: its place and the pen.
  struct SavedCursor {
    uint32_t x = 0;
    uint32_t y = 0;
    Pen pen;
  };

  // Blanks cells [from, to) of one row; every erase is built from this.
  void blank(uint32_t row, uint32_t from, uint32_t to);

  // Notes that everything on the screen was erased, which what is in history does not go on to.
  void cleared();

  // Blanks whole rows [row, row + count).
  void blankRows(uint32_t row, uint32_t count);

  // Stores a character of `columns` cells, one or two, at the cursor.
  void draw(char32_t character, int columns);

  // Joins a combining mark to the character before the cursor.
  void join(char32_t mark);

  // Blanks the wide character, both its cells, that `column` is part of, so a write or erase over
  // either half leaves no half behind. Cells not part of one are left alone.
  void unsplit(uint32_t row, uint32_t column);

  // Blanks the wide character whose halves lie either side of the boundary before `column`, which
  // is about to be moved apart.
  void divide(uint32_t row, uint32_t column);

  // To the next row, scrolling the rows between the margins when the cursor is on their last.
  void down();
  void newline();

  // Scrolls the rows between the margins up one. A row leaving the top of the screen is
  // remembered, unless the program has a screen of its own.
  void scroll();

  // Moves the cells of rows [first, last) up by `rows`, or down when negative, blanking those left
  // behind. What moves out of the range is gone.
  void shift(uint32_t first, uint32_t last, int64_t rows);

  // Notes that the text of every live row may have moved, for the selection and the search.
  void moved();

  // Ends what refers to the text on screen, as another screen's takes its place.
  void leaveText();
  void enterAlternate();
  void leaveAlternate();

  // Lays the screen out in a grid of another size: a program's own screen by crop(), and otherwise
  // by reflow(). The margins go, unless the size is what it was.
  void refit(uint32_t columns, uint32_t rows);

  // Keeps rows from the top down, except that the cursor's is always kept, cutting their ends or
  // adding blanks to them. For a program that draws its screen again when told of the new size.
  void crop(uint32_t columns, uint32_t rows);

  // Wraps the lines of the scrollback and the screen again for another width, and chooses which of
  // the rows they come to are on the screen. See services/terminal.md#reflow.
  void reflow(uint32_t columns, uint32_t rows);

  // Wraps `lines`, the first of which is numbered `first`, for another width, moving `places` in
  // them, which are in order, to where their text goes. Lines from `kept` on, and those tables are
  // on, stay one row each. `cursor` is where the cursor is, up to which a line counts as written.
  std::deque<Line> wrap(std::deque<Line> lines, uint64_t first, uint32_t columns, uint64_t kept,
                        Point cursor, const std::vector<Point *> &places) const;

  // mark() takes a viewport row; dirty() maps a live-grid row into the viewport. Live rows below a
  // historical view need no paint.
  void mark(uint32_t row);
  void dirty(uint32_t row);

  // dirty(), for a row whose text a program wrote or erased, which is no longer a table's.
  void written(uint32_t row);

  // Draws the line under a character `span` cells wide, from `left`, in the cell row at `top`.
  void paintUnderline(SkCanvas &canvas, Underline underline, uint32_t left, float top,
                      uint32_t span, const SkPaint &paint) const;

  // The cursor inverts its cell, or the part its shape takes, and is painted with its row. It is
  // shown once output pauses and lifted
  // before anything else changes, so it is never visible while the screen changes.
  void lift();
  void place();

  // Pixels shown over the image rather than in it, placed in the frame after the image is copied
  // there: the cells beneath are painted as ever and come back when it goes. An overlay changing
  // adds its rectangle to overlayDamage_. Its pixels are its own and it is drawn through a canvas.
  struct Overlay {
    uint32_t x = 0, y = 0, width = 0, height = 0;
    std::vector<uint32_t> pixels;
    sk_sp<SkSurface> surface;
  };

  // Places an overlay and returns a canvas of its size to draw it in, or null if it has none.
  SkCanvas *placeOverlay(Overlay &overlay, uint32_t x, uint32_t y, uint32_t width, uint32_t height);
  void removeOverlay(Overlay &overlay);

  // Writes each shown overlay over a frame.
  void placeOverlays(const window::Surface &surface);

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
  std::string directory_;
  Reports reports_;
  std::string answer_;
  std::optional<std::string> copied_;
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

  // The colors underlines have been given, which cells name by index. Index zero stands for the
  // text's own, which every color past the last there is room for is drawn in.
  static constexpr size_t kMaximumUnderlineInks = 256;
  std::vector<uint32_t> underlineInks_ = {kDefaultInk};

  // Oldest first. A row can be shorter than the screen is wide, with blanks past its end.
  // viewOffset_ is measured backwards from the live grid's first row.
  std::deque<Line> history_;

  // The number of the live grid's first row; see Point. It goes up as rows leave the grid, and a
  // reflow numbers the lines again from the oldest.
  uint64_t retired_ = 0;

  // The line at the top of the screen when it was last cleared, before which a reflow brings
  // nothing back from history.
  uint64_t cleared_ = 0;

  // Whether each live row's text continues on the next because it reached the right edge, rather
  // than a program moving to the next line. Copying joins such rows, and a reflow wraps them again.
  std::vector<bool> wrapped_;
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

  // The selection, [start_, end_), empty when they are equal, and the text it held when made. A
  // change to a live row it covers sets selectionTouched_, and the next render compares its text.
  Point start_, end_;
  std::string selectionText_;
  bool selectionTouched_ = false;

  // A selecting drag: the unit the press chose, which the drag keeps, and what it selected, which
  // stays selected wherever the drag goes, which a Shift press extends from while anchored_.
  // Presses within kClickTime and kClickSlop of each other count up to a triple click.
  static constexpr uint64_t kClickTime = 500000;
  static constexpr float kClickSlop = 4;
  bool dragging_ = false;
  Unit unit_ = Unit::kCharacter;
  Point anchorStart_, anchorEnd_;
  bool anchored_ = false;
  uint64_t clickTime_ = 0;
  float clickX_ = 0, clickY_ = 0;
  unsigned clicks_ = 0;

  // The modes programs turn on and off, a bit each, but for the alternate screen's, which is
  // whether primary_ is held.
  static constexpr uint32_t kModesAtFirst = bitOf(Mode::kWrap) | bitOf(Mode::kCursorVisible);
  uint32_t modes_ = kModesAtFirst;
  CursorShape cursorShape_ = CursorShape::kBlock;

  // The KeyboardFlags programs have pushed, the last in force. Past the most kept, the first goes.
  static constexpr size_t kMaximumKeyboards = 16;
  std::vector<unsigned> keyboard_;

  // Of the pointer as a program was told of it: the button it was last told is down, as a
  // pointer.capnp ordinal or zero, the cell it was last told of, and what is left of a wheel notch
  // each way.
  uint16_t reportedButton_ = 0;
  std::pair<uint32_t, uint32_t> reportedCell_;
  int32_t notchVertical_ = 0, notchHorizontal_ = 0;
  std::string pointerSequence(unsigned code, bool release) const;

  // How long a program can hold what it writes, in microseconds; see heldUntil().
  static constexpr uint64_t kHeldAtMost = 1000000;
  uint64_t heldUntil_ = 0;

  // The rows that scroll, [marginTop_, marginBottom_): all of them unless a program limits them.
  uint32_t marginTop_ = 0;
  uint32_t marginBottom_ = 0;

  // The screen a program left for one of its own, as it was: what its cells, history and commands
  // were, the size it had and where its cursor was. Its lines keep their numbers, since nothing on
  // the other screen is retired. See services/terminal.md#the-alternate-screen.
  struct Primary {
    std::vector<Cell> cells;
    std::vector<bool> wrapped;
    std::deque<Line> history;
    std::deque<Command> commands;
    std::deque<Block> blocks;
    uint32_t columns = 0;
    uint32_t rows = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    SavedCursor saved;
    std::vector<unsigned> keyboard;
  };
  std::optional<Primary> primary_;
  bool drewApart_ = false; // Whether a program ever has.

  // Link URIs cells name by index, interned so equal ones are equal cells, and the indices given up
  // to be used again. Index zero is none. `link_` is what is being written; `hovered_` what the
  // pointer is over, zero for none, which is drawn with a stronger line and shows its target.
  static constexpr size_t kMaximumLinks = 8192;
  static constexpr size_t kMaximumLinkBytes = 1024 * 1024;
  std::vector<std::string> links_ = {{}};
  std::unordered_map<std::string, uint16_t> linkIndices_;
  std::vector<uint16_t> freeLinks_;
  size_t linkBytes_ = 0;
  uint16_t link_ = 0;
  uint16_t hovered_ = 0;
  Overlay linkTarget_;

  // Overlay rectangles changed since the last commit, in pixels.
  std::vector<window::Rectangle> overlayDamage_;

  // The text being found, folded if case is ignored; what it matched, oldest first and never
  // overlapping; the start of the match moved to; and the first line output changed since the last
  // search, kNoLine for none. matchedColumns_ is scratch for matchRow.
  static constexpr uint64_t kNoLine = UINT64_MAX;
  std::u32string needle_;
  bool ignoreCase_ = false;
  std::vector<Match> matches_;
  std::optional<Point> currentMatch_;
  uint64_t findFrom_ = kNoLine;
  std::vector<bool> matchedColumns_;
  bool selectedByFind_ = false;

  // The find bar's pixels.
  Overlay panel_;

  // Marked commands, oldest first, and the line of the prompt last moved to.
  std::deque<Command> commands_;
  std::optional<uint64_t> jumped_;

  // The serial the next command gets, the one whose mark the pointer is over, or zero, and the one
  // whose mark was pressed.
  uint64_t nextCommand_ = 1;
  uint64_t pointedMark_ = 0;
  std::optional<AskedMark> askedMark_;
  int64_t cursorMove_ = 0;

  // What labels are over and the labels, with what has been typed of one, while picking_; whether
  // Control is held and the cells of what a click would then open; and what cells show for either.
  bool picking_ = false;
  std::vector<Found> found_;
  std::vector<std::string> labels_;
  std::string labelTyped_;
  bool following_ = false;
  std::vector<Point> followed_;
  std::map<Point, Over> over_;

  // The command nextReference last went through, by its serial, and the place it went to.
  std::pair<uint64_t, std::string> reference_;

  // The pinned command's pixels, and what they show: which one, whether it has finished, and
  // whether the pointer is over it.
  struct Pinned {
    uint64_t command = 0;
    bool finished = false;
    bool pointed = false;

    bool operator==(const Pinned &) const = default;
  };
  Overlay pinnedRow_;
  Pinned pinned_;

  // Tables, by their first lines, none over another; the pieces of those still arriving; what they
  // are drawn with, opened for the first; the one the pointer is over and the one a press holds;
  // and the command one asked to be typed.
  std::deque<Block> blocks_;
  uint64_t serials_ = 0;
  description::OutputReader described_;
  bool tables_ = true;
  ui::Font interface_ = ui::Appearance{}.ui;
  TableStyle style_;
  uint64_t hoveredTable_ = 0;
  uint64_t heldTable_ = 0;
  std::string typed_;

  // What was typed for the command that is running, and whether a prompt waits for one.
  std::string running_;
  bool prompted_ = false;

  uint32_t width_ = 0;
  uint32_t height_ = 0;
  uint32_t stride_ = 0;
  uint32_t columns_ = 0;
  uint32_t rows_ = 0;
  uint32_t x_ = 0;
  uint32_t y_ = 0;
  Pen pen_;
  SavedCursor saved_;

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

  // What each viewport row's pixels show of a table, whose cells in painted_ are then invalid.
  std::vector<PaintedTable> paintedTables_;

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

  // Where typing goes, in logical units, for Window::setCaret, and what it was last told: the
  // cursor's cell, whether or not the program shows it, or empty while the view is of older output.
  window::Rectangle caret() const;
  window::Rectangle caret_;
  window::Rectangle panelCaret_;
};

} // namespace desktop::terminal
