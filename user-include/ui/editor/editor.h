#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <ui/editor/document.h>
#include <vector>

// A multi-line text editor control with standard, vi and Emacs keys. See library/ui/editor.md.
namespace desktop::ui::editor {

// Which keys the editor answers: the system's own, as a text field's extended to many lines, vi's
// modes and commands, or Emacs's. See library/ui/editor.md#keys.
enum class Keys : uint8_t { Standard, Vi, Emacs };

// What the editor asks of the application, which owns files: to save, open or close. `path` is
// one typed into the editor, as vi's :w notes.txt, or empty to ask the person with a dialog.
struct Request {
  enum class Kind : uint8_t {
    Save,   // Write the document where it came from, or ask where.
    SaveAs, // Write it to `path`, or ask where, and keep it there.
    Open,   // Show the file at `path` in its place, or ask which.
    New,    // Start an empty document in its place.
    Revert, // Read the document's file again, dropping what changed.
    Close,  // Close the window.
  };
  Kind kind = Kind::Save;
  std::string path;
  // Go ahead without saving what changed, as vi's :q! and :e! do; without it, closing or opening a
  // document that changed asks first.
  bool force = false;
  // Close once saved, as vi's :wq does.
  bool close = false;
};

struct Options {
  Keys keys = Keys::Standard;

  // Long lines continue on the rows below rather than running past the right edge, broken after
  // white space where a row has room.
  bool wrap = false;
  // Each line's number in a gutter at the left.
  bool numbers = false;
  // The caret's line has a tint behind it.
  bool highlightLine = true;
  // Tabs show as arrows and the spaces ending a line as dots.
  bool whitespace = false;

  // Columns between tab stops, and whether Tab and indenting insert spaces instead of tabs.
  unsigned tabWidth = 8;
  unsigned indentWidth = 4;
  bool expandTabs = false;
  // A new line starts with the indentation of the line it was made from.
  bool autoIndent = true;

  // A line at the bottom showing the caret's place, the mode, messages and what is being typed at a
  // prompt, such as a search or vi's command line. Without it there is no prompt.
  bool statusLine = true;
  // Nothing changes the text.
  bool readOnly = false;

  // Hears what the editor asks the application to do, after the input that asked has been handled;
  // it may replace the tree. Nothing is asked once `owner` expires.
  std::weak_ptr<bool> owner;
  std::function<void(const Request &)> requested;

  bool operator==(const Options &other) const {
    return keys == other.keys && wrap == other.wrap && numbers == other.numbers &&
           highlightLine == other.highlightLine && whitespace == other.whitespace &&
           tabWidth == other.tabWidth && indentWidth == other.indentWidth &&
           expandTabs == other.expandTabs && autoIndent == other.autoIndent &&
           statusLine == other.statusLine && readOnly == other.readOnly;
  }
};

// An editor showing `document`, which it reads and changes through the weak reference: an expired
// one disables it. It fills what it is offered.
Export Element view(std::string key, std::weak_ptr<Document> document, Options options = {});

// The columns each line of `document` takes, tabs reaching a stop every `tabWidth` columns, as an
// editor lays it out without wrapping: for sizing a window to what it shows, as a preview does.
Export std::vector<uint32_t> widths(const Document &document, unsigned tabWidth);

// The room an editor with `options` needs to show `rows` rows of `columns` columns without
// scrolling, with its rule, the room it keeps for its scroll bar, its status line, and its gutter
// numbering `lines` lines, in `cell`s of its face.
Export Size room(size_t columns, size_t rows, size_t lines, const Options &options, Cell cell);

// What an editor's node shows, for tests and an application's own status or title.
struct Export Editor {
  static Selection selection(const Node &editor);
  // The mode as the status line names it, such as "INSERT", or empty in the mode that types.
  static std::string mode(const Node &editor);
  // What the status line says: a message, or a prompt and what has been typed at it.
  static std::string status(const Node &editor);
  // The options in force, which a person can change in the editor, as vi's :set does.
  static Options options(const Node &editor);
  // The caret's line and column, counted from one, the column in characters.
  static std::pair<size_t, size_t> place(const Node &editor);
  // The first line shown, counted from zero.
  static size_t top(const Node &editor);

  // Puts the caret on a line and column, counted from one, as opening a file at a line does, and
  // scrolls it into view at the next layout.
  static void moveTo(Tree &tree, std::string_view path, size_t line, size_t column = 1);
  // Shows a message in the status line until the next key, as a save reports what it wrote.
  static void say(Tree &tree, std::string_view path, std::string message);
};
} // namespace desktop::ui::editor
