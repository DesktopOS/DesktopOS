#pragma once
#include <memory>
#include <string>
#include <string_view>
#include <ui/controls.h>
#include <ui/editor/editor.h>
#include <vector>

// What the editor's tests share: an editor in a tree, and keys written as vi's documentation writes
// them.
namespace desktop::ui::editor::test {
extern int failures;
void check(bool condition, const char *message);

struct Fixture {
  // An editor `width` by `height` over `text`, focused, with an 8 by 16 cell. The default size
  // leaves 45 columns and 16 rows.
  explicit Fixture(std::string text, Options options = {}, float width = 400, float height = 300);

  std::shared_ptr<Document> document;
  Options options;
  Lifetime lifetime;
  Tree tree;
  std::vector<Request> requests;
  // What a window's clipboard would hold: copies a key asks for are written to it, and pastes read
  // from it, as ui::Input services them.
  std::string clipboard;
  window::ClipboardKeep clipboardKeep = window::ClipboardKeep::kHistory;
  void service();

  const Node &node() const;
  Selection selection() const;
  size_t caret() const;
  std::string text() const;
  std::string mode() const;
  std::string status() const;
  std::pair<size_t, size_t> place() const;
  std::string selected();
  void relayout();

  // Types characters and presses <Esc>, <CR>, <BS>, <C-x>, <M-x>, <S-Tab> and their like.
  void keys(std::string_view written);
  void named(std::string_view name);

  float x(size_t column) const;
  float y(size_t row) const;
};

void vi();
void emacs();
} // namespace desktop::ui::editor::test
