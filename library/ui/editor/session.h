#pragma once
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <ui/control.h>
#include <ui/editor/editor.h>
#include <unordered_map>
#include <utility>
#include <vector>
#include <window/clipboard.h>

// The editor's engine, which its control and its keys share: what it keeps, how it lays text out in
// cells, and the edits, motions and searches every set of keys is built from. See
// library/ui/editor.md.
namespace desktop::ui::editor {

// One line laid out in the cells of a fixed-width face: its characters, each a grapheme cluster,
// the column each starts at, and where a wrapped row may begin. Shared between equal lines.
struct Line {
  enum class Kind : uint8_t {
    Plain,     // Printable ASCII, drawn in runs.
    Other,     // Any other character, drawn alone.
    Tab,       // White space to the next tab stop.
    Control,   // A control character, drawn as ^X in two cells.
    Malformed, // A byte that is not UTF-8, drawn as the replacement character.
  };
  std::string text;
  // The offset each character starts at, then the text's length.
  std::vector<uint32_t> bounds;
  // The column at each bound: the last is the line's width.
  std::vector<uint32_t> columns;
  // Each character's kind.
  std::vector<Kind> kinds;
  // Per bound, whether a wrapped row may begin there: after white space.
  std::vector<bool> breaks;

  uint32_t width() const { return columns.back(); }
  size_t count() const { return kinds.size(); }
  // The character an offset is in or starts, or count() at the end.
  size_t index(size_t offset) const;
  // The column of the character at or before an offset.
  uint32_t column(size_t offset) const { return columns[index(offset)]; }
  // The offset of the character covering `column`, or the end past the last one.
  size_t at(uint32_t column) const;
  // The rows of `width` columns it wraps into, as the index of each row's first character; one row
  // when `width` is zero.
  std::vector<size_t> rows(uint32_t width) const;
};

// Lays out lines and keeps them by their text, so a line drawn again, or one equal to another,
// costs a lookup.
class Layout {
public:
  std::shared_ptr<const Line> line(std::string_view text, unsigned tabWidth);

private:
  unsigned tabWidth_ = 0;
  std::unordered_map<std::string, std::shared_ptr<const Line>> lines_;
};

// A visual row: a line, and which of the rows it wraps into.
struct Place {
  size_t line = 0, row = 0;
  bool operator==(const Place &) const = default;
  auto operator<=>(const Place &) const = default;
};

// What a selection covers. Characters runs from one offset to another; Inclusive takes the
// character at its far end too, as vi's visual mode does; Lines takes the whole lines it touches;
// Block takes the same columns of each line it touches.
enum class Span : uint8_t { Characters, Inclusive, Lines, Block };

// How the caret is drawn: a rule between characters, or a box over one, as vi's normal mode has.
enum class Shape : uint8_t { Bar, Block, Underline };

// What a search looks for.
struct Pattern {
  std::string text;
  bool regex = false;      // An ECMAScript regular expression, matched within each line.
  bool ignoreCase = false; // Letters match either case.
  bool word = false;       // Only where it is a whole word.
  bool empty() const { return text.empty(); }
  bool operator==(const Pattern &) const = default;
};

struct Match {
  size_t first = 0, last = 0;
};

class Session;

// A line of input in the status line, as a search or vi's command line takes.
struct Prompt {
  std::string label; // What it asks, drawn before the text: "/", ":", "Find: ".
  std::string text;
  size_t caret = 0;
  // The text it opened with is selected: typing or deleting replaces all of it, and moving the
  // caret keeps it.
  bool fresh = false;
  // Enter, Escape (or Control+G), and each change to the text, as an incremental search follows.
  std::function<void(Session &, std::string)> entered;
  std::function<void(Session &)> canceled;
  std::function<void(Session &)> changed;
  // Earlier entries Up and Down bring back, newest last.
  std::vector<std::string> *history = nullptr;
  size_t recalled = 0;
};

// Text kept to put back, as vi's registers and Emacs's kill ring hold it: characters, whole lines,
// or a block of columns.
struct Yanked {
  std::string text;
  Span span = Span::Characters;
};

// The geometry of the editor's parts in the tree's coordinates, from its last layout.
struct View {
  Rect text, gutter, status;
  ScrollBar bar;
  Cell cell;
  size_t rows = 1, columns = 1;
  uint32_t wrap = 0; // columns a row holds when wrapping, zero when not
};

// A set of keys: what each key and typed text does to the session.
class Keymap {
public:
  virtual ~Keymap();

  // A key, which it claims first (Control::claims): whether anything changed.
  virtual bool key(Session &session, const KeyPress &press) = 0;
  virtual bool text(Session &session, std::string_view text) = 0;
  // Super+F: asks at the status line what to find, as the keys' own search does. Whether it did.
  virtual bool find(Session &session) = 0;
  // Super+G, and with `backward` Super+Shift+G: goes to the next or previous match of what was last
  // found, or asks when nothing was. Whether it did.
  virtual bool findAgain(Session &session, bool backward) = 0;
  // Super+Shift+F: asks what to replace and with what, as the keys' own command does. Whether it
  // did.
  virtual bool replace(Session &session) = 0;

  // The mode the status line names, empty for the one that types.
  virtual std::string mode(const Session &) const;
  virtual Shape shape(const Session &) const;

  // Super+V, or a paste the keys asked for with Session::paste: the clipboard's text, or none when
  // it held none. Unless overridden, it replaces the selection.
  virtual bool pasted(Session &session, std::optional<std::string> text);
  // Super+X: the selection was copied and goes.
  virtual bool cut(Session &session);
  // The pointer placed the caret, or with `selecting`, selected.
  virtual void pointed(Session &session, bool selecting);
  // The view scrolled without the caret moving.
  virtual void scrolled(Session &session);
  // Focus left the editor.
  virtual void interrupted(Session &session);
};

std::unique_ptr<Keymap> standardKeys();
std::unique_ptr<Keymap> viKeys();
std::unique_ptr<Keymap> emacsKeys();

// Everything an editor's node keeps between declarations, and the operations its keys use.
class Session {
public:
  explicit Session(const Options &options);

  // The declaration's document while it is live, which the control sets before any use.
  Document *document = nullptr;
  Options options;
  std::unique_ptr<Keymap> keymap;

  Selection selection;
  Span span = Span::Characters;
  // The column vertical motion keeps to, in cells across a row, until a motion along the line.
  std::optional<uint32_t> goal;
  // Typing replaces the character at the caret, as the Insert key and vi's R make it.
  bool overwrite = false;

  std::optional<Prompt> prompt;
  std::string message;
  // What a search found last and highlights in view, until it is cleared.
  Pattern highlight;
  // Places by name, kept with the text as it changes: vi's marks, Emacs's mark.
  std::map<char32_t, size_t> marks;

  // The first row shown, and how many columns the text is scrolled left when not wrapping.
  Place top;
  uint32_t left = 0;
  // Bring the caret into view at the next layout, or put its row in the middle of the view, as
  // opening a file at a line does before the view has a size.
  bool reveal = true;
  bool center = false;
  View view;
  Layout layout;

  // What to do once the input is handled: requests for the application, text to copy, with what
  // becomes of it on the clipboard, and whether to paste.
  std::vector<Request> requests;
  std::optional<std::string> copied;
  window::ClipboardKeep copiedKeep = window::ClipboardKeep::kHistory;
  bool pasting = false;

  // The document, and its text.
  Document &doc() const { return *document; }
  size_t size() const { return document->size(); }
  char at(size_t offset) const { return offset < size() ? document->at(offset) : '\0'; }
  size_t lines() const { return document->lines(); }
  size_t lineOf(size_t offset) const { return document->lineOf(offset); }
  size_t lineStart(size_t line) const { return document->lineStart(line); }
  size_t lineEnd(size_t line) const { return document->lineEnd(line); }
  std::string text(size_t first, size_t last) const { return document->text(first, last); }
  std::shared_ptr<const Line> line(size_t index);

  // Characters: the boundaries before and after an offset, staying within its line except at its
  // end, which steps over the newline.
  size_t next(size_t offset);
  size_t previous(size_t offset);
  // Unicode words (UAX #29), as a field deletes by them: back over white space and the word before
  // it, and on over white space and the word after it, staying within the line except at its ends.
  size_t wordLeft(size_t offset);
  size_t wordRight(size_t offset);
  // The start of the word before an offset and the end of the one after it, past white space and
  // the ends of lines, as motions by a word go.
  size_t previousWord(size_t offset);
  size_t nextWord(size_t offset);
  // The word, run of white space or mark at an offset.
  Match wordAt(size_t offset);
  // The first character of a line that is not white space, or its end.
  size_t firstNonBlank(size_t line);
  std::string indentation(size_t line);
  bool blank(size_t line);

  // Columns, in cells from the start of a line.
  uint32_t column(size_t offset);
  size_t atColumn(size_t line, uint32_t column);

  // Visual rows: how many rows a line wraps into, the row an offset is on, its column across that
  // row, and the offset at a column across a row.
  size_t rows(size_t line);
  Place placeOf(size_t offset);
  uint32_t across(size_t offset);
  size_t atAcross(Place place, uint32_t across);
  // The row `count` rows after or before one, stopping at the ends.
  Place down(Place place, size_t count);
  Place up(Place place, size_t count);
  // Rows from one place to a later one.
  size_t distance(Place from, Place to);
  Place last();
  // The furthest the top row goes, which puts the last row at the bottom of the view.
  Place lastTop() { return up(last(), view.rows - 1); }

  // Moves the caret, extending the selection or collapsing it, and forgets the goal column.
  void moveTo(size_t offset, bool extend = false);
  void select(size_t anchor, size_t caret);
  // Moves down or up rows (visual) or lines, keeping to the goal column. Whether it moved.
  bool vertical(long count, bool visual, bool extend);

  // The one way the text changes: replaces [first, last), as part of the undo step open, keeping
  // marks with the text. The selection is left to the caller, except that it is kept in range.
  void replace(size_t first, size_t last, std::string_view text);
  // Replaces the selection, as typing does, and puts the caret after what it put there.
  void insert(std::string_view text);
  // Ends the undo step being made; the next change starts another. Between begin and end, steps
  // stay open, so a command made of others, as vi's :g is, undoes as one.
  void close();
  void begin();
  void end();
  bool undo();
  bool redo();
  bool editable();

  // Indents or outdents whole lines by `levels` steps of the indent width.
  void indent(size_t firstLine, size_t lastLine, long levels);
  // What a new line after `line` starts with when auto-indenting.
  std::string newLine(size_t line);

  // The selection's text as its span takes it, and its bounds for Characters and Lines.
  std::string selected();
  Match selectedRange();

  // Searches: the match nearest after `from`, or before it, wrapping past the end unless told not
  // to; and every match in [first, last).
  std::optional<Match> find(const Pattern &pattern, size_t from, bool backward, bool wrap = true);
  std::vector<Match> matches(const Pattern &pattern, size_t first, size_t last);
  // Replaces each match of `pattern` in lines [firstLine, lastLine], the first on each line or all,
  // with `replacement`, in which a regular expression's $1 and $& stand for what it matched. One
  // undo step. How many it replaced.
  size_t substitute(const Pattern &pattern, std::string_view replacement, size_t firstLine,
                    size_t lastLine, bool global);

  // The clipboard: text to write, which is refused when it is more than the clipboard holds, `keep`
  // saying whether it joins the clipboard's history, and a paste whose text reaches
  // Keymap::pasted.
  bool copy(std::string text, window::ClipboardKeep keep = window::ClipboardKeep::kHistory) {
    if (text.size() > window::kMaximumClipboardBytes) {
      return false;
    }
    copied = std::move(text);
    copiedKeep = keep;
    return true;
  }
  void paste() { pasting = true; }
  void request(Request request) { requests.push_back(std::move(request)); }

  // Shows a message until the next key, and opens a prompt.
  void say(std::string text) { message = std::move(text); }
  void ask(Prompt prompt);
  // The open prompt's line editing: whether it took the key.
  bool promptKey(const KeyPress &press);
  bool promptText(std::string_view text);

  // Scrolls by rows without moving the caret, stopping at either end, and puts the caret's row at
  // the top, middle or bottom, as near as the next layout's stop at the end allows.
  bool scroll(long rows);
  enum class Align { Top, Center, Bottom };
  void align(Align where);
  // Lays out the view in `bounds` with `cell`, and keeps the caret in view when asked to.
  void arrange(Rect bounds, Cell cell);
  // The visual rows and columns shown, and whether the caret's place is among them.
  size_t shownRows() const { return view.rows; }
  void keepCaretShown();

  // The caret's line and column, from one, the column counted in characters.
  std::pair<size_t, size_t> place();

private:
  const std::regex *compiled(const Pattern &pattern);
  std::optional<Match> findIn(const Pattern &pattern, std::string_view line, size_t from,
                              bool backward);
  int grouping_ = 0;
  std::string patternText_;
  bool patternCase_ = false;
  std::optional<std::regex> regex_;
  bool regexValid_ = false;
};

// Whether a character is part of a word, as vi and Emacs's words count them: a letter, a digit or
// an underscore, in any script.
bool wordCharacter(char32_t character);
// Case conversions of a single character, by Unicode's simple mappings for the scripts that have
// them.
char32_t upper(char32_t character);
char32_t lower(char32_t character);
std::string upper(std::string_view text);
std::string lower(std::string_view text);
} // namespace desktop::ui::editor
