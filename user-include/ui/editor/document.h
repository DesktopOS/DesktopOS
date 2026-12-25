#pragma once
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The text an editor shows and changes. See library/ui/editor.md#documents.
namespace desktop::ui::editor {

// Where the caret is and where the selection it ends was started, as byte offsets.
struct Selection {
  size_t caret = 0, anchor = 0;

  size_t first() const { return caret < anchor ? caret : anchor; }
  size_t last() const { return caret < anchor ? anchor : caret; }
  bool empty() const { return caret == anchor; }
  bool operator==(const Selection &) const = default;
};

// UTF-8 text with '\n' between its lines, and the history of changes undo and redo walk. An
// application owns one, fills it from a file and saves it, and gives it to the editors that show it
// (ui::editor::view). Bytes that are not UTF-8 are kept as they are, so a file round-trips.
//
// The text is a gap buffer: the free space sits where the last change was made, so typing moves
// nothing else. Line starts are kept in order, the change most recently made to their offsets
// waiting to be applied to the lines after it until a change elsewhere needs them.
class Export Document {
public:
  Document();
  explicit Document(std::string_view text);
  Document(const Document &) = delete;
  Document &operator=(const Document &) = delete;

  // Replaces the whole text and forgets the history, as loading a file does. The result counts as
  // saved.
  void reset(std::string_view text);

  size_t size() const { return buffer_.size() - (gapEnd_ - gapStart_); }
  bool empty() const { return size() == 0; }
  char at(size_t offset) const {
    return offset < gapStart_ ? buffer_[offset] : buffer_[offset + (gapEnd_ - gapStart_)];
  }
  std::string text() const { return text(0, size()); }
  std::string text(size_t first, size_t last) const;

  // The text in one piece, which a search reads. It moves the gap to the end, which the next change
  // somewhere else moves back; valid until the next change.
  std::string_view view() const;

  // How many lines there are: one more than the newlines. A final newline ends a last, empty line.
  size_t lines() const { return starts_.size(); }
  // Where line `line` starts, and where it ends: at its newline, or at the end of the text.
  size_t lineStart(size_t line) const;
  size_t lineEnd(size_t line) const;
  // The line holding byte `offset`; the end of the text is on the last line.
  size_t lineOf(size_t offset) const;
  // A line's text, without its newline.
  std::string line(size_t line) const { return text(lineStart(line), lineEnd(line)); }

  // Replaces [first, last) with `text`. A change opens an undo step if none is open, recording
  // `before` as the selection to give back when the step is undone; the changes made until the
  // step is closed undo and redo together.
  void replace(size_t first, size_t last, std::string_view text, Selection before);

  // Ends the open step, if there is one, with `after` as the selection redo gives back.
  void close(Selection after);
  bool open() const { return open_.has_value(); }

  // Undoes the last step, or redoes the last undone one, closing any open step first, and gives
  // back the selection from before it or after it. Nothing when there is no step to undo or redo.
  std::optional<Selection> undo();
  std::optional<Selection> redo();
  bool canUndo() const { return open_ || !undo_.empty(); }
  bool canRedo() const { return !open_ && !redo_.empty(); }
  // Where the step last undone or redone began changing the text, as vi puts its cursor there.
  size_t changedAt() const { return changedAt_; }

  // Counts every change to the text, undo and redo included, and tells this document from any
  // other, as a clipboard edit finishing later checks the text it was taken from is unchanged.
  // `generation` counts resets, after which an editor starts again at the top.
  uint64_t revision() const { return revision_; }
  uint64_t identity() const { return identity_; }
  uint64_t generation() const { return generation_; }

  // Whether the text differs from what was last saved: changes since, or undoing past it.
  bool modified() const;
  void saved();

  // Says the text differs from what was last saved, though nothing here changed it, as a draft
  // read back does. Undoing cannot make it the saved text again.
  void unsaved();

  // The steps kept to undo; the oldest go first.
  static constexpr size_t kHistory = 1000;

private:
  struct Change {
    size_t at = 0;
    std::string removed, inserted;
  };
  struct Step {
    std::vector<Change> changes;
    Selection before, after;
    uint64_t serial = 0;
  };

  void moveGap(size_t to) const;
  void edit(size_t first, size_t last, std::string_view text);
  void apply(const Change &change, bool forward);
  // Line starts, with a delta waiting to be added to those from index `pendingFrom_` on.
  size_t start(size_t index) const {
    return starts_[index] + (index >= pendingFrom_ ? pendingDelta_ : 0);
  }
  void shift(size_t from, ptrdiff_t delta);
  void settle();
  uint64_t top() const;

  mutable std::vector<char> buffer_;
  mutable size_t gapStart_ = 0, gapEnd_ = 0;
  std::vector<size_t> starts_ = {0};
  size_t pendingFrom_ = 0;
  ptrdiff_t pendingDelta_ = 0;

  std::optional<Step> open_;
  std::vector<Step> undo_, redo_;
  uint64_t serials_ = 0;
  uint64_t base_ = 0;  // the serial standing for the text below the oldest step kept
  uint64_t saved_ = 0; // the serial on top when last saved
  uint64_t revision_ = 0;
  uint64_t identity_ = 0;
  uint64_t generation_ = 0;
  size_t changedAt_ = 0;
};
} // namespace desktop::ui::editor
