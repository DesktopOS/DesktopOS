#include <cstdio>
#include <random>
#include <string>
#include <ui/editor/document.h>
#include <vector>

// The document against a plain string: random changes, undo and redo, with every line start and
// lookup compared after each.
namespace desktop::ui::editor {
namespace {
int failures = 0;
void check(bool condition, const char *message) {
  if (!condition) {
    std::fprintf(stderr, "%s\n", message);
    ++failures;
  }
}

// Whether the document holds `model`, line by line.
bool same(const Document &document, const std::string &model) {
  if (document.text() != model || document.size() != model.size() ||
      std::string(document.view()) != model) {
    return false;
  }
  std::vector<size_t> starts = {0};
  for (size_t at = 0; at < model.size(); ++at) {
    if (model[at] == '\n') {
      starts.push_back(at + 1);
    }
  }
  if (document.lines() != starts.size()) {
    return false;
  }
  for (size_t line = 0; line < starts.size(); ++line) {
    auto end = line + 1 < starts.size() ? starts[line + 1] - 1 : model.size();
    if (document.lineStart(line) != starts[line] || document.lineEnd(line) != end) {
      return false;
    }
  }
  for (size_t at = 0; at <= model.size(); ++at) {
    auto line = document.lineOf(at);
    if (document.lineStart(line) > at || (line + 1 < starts.size() && starts[line + 1] <= at)) {
      return false;
    }
  }
  return true;
}

void basics() {
  Document document("one\ntwo\nthree");
  check(document.lines() == 3 && document.line(1) == "two" && document.lineOf(5) == 1,
        "lines are found by their newlines");
  check(!document.modified() && !document.canUndo(), "a loaded document is saved");
  document.replace(4, 7, "TWO\nAND A HALF", {4, 4});
  check(document.text() == "one\nTWO\nAND A HALF\nthree" && document.lines() == 4,
        "a change adds the lines it brings");
  check(document.modified(), "a change modifies the document");
  document.close({16, 16});
  auto before = document.undo();
  check(before && before->caret == 4 && document.text() == "one\ntwo\nthree",
        "undo gives back the text and the selection before the step");
  check(!document.modified(), "undoing to what was saved is unmodified");
  auto after = document.redo();
  check(after && after->caret == 16 && document.lines() == 4,
        "redo gives back the change and the selection after it");
  document.saved();
  check(!document.modified(), "saving clears modified");
  document.undo();
  check(document.modified(), "undoing past a save modifies the document");
  document.redo();
  document.replace(0, 0, "x", {0, 0});
  document.replace(1, 1, "y", {1, 1});
  document.close({2, 2});
  document.undo();
  check(document.text().starts_with("one"), "changes made before a close undo together");
  document.replace(0, 0, "z", {0, 0});
  check(!document.canRedo(), "a change after undo forgets what could be redone");

  Document empty;
  check(empty.lines() == 1 && empty.lineEnd(0) == 0 && !empty.modified(),
        "an empty document has one empty line");
  empty.replace(0, 0, "\n", {});
  check(empty.lines() == 2 && empty.lineStart(1) == 1, "a final newline ends an empty last line");
}

void random() {
  std::mt19937 random(7);
  Document document;
  std::string model;
  std::vector<std::string> undone;
  const char *pieces[] = {"a", "bc", "\n", "d\ne", "\n\n", "fgh ij", "\xc3\xa9", ""};
  bool good = true;
  for (int round = 0; round < 4000 && good; ++round) {
    auto choice = random() % 10;
    if (choice < 7 || model.empty()) {
      auto first = model.empty() ? 0 : random() % (model.size() + 1);
      auto last = std::min(model.size(), first + random() % 6);
      std::string text = pieces[random() % std::size(pieces)];
      document.replace(first, last, text, {first, first});
      model.replace(first, last - first, text);
      if (random() % 3 == 0) {
        document.close({first, first});
      }
    } else if (choice < 9) {
      auto snapshot = model;
      if (document.undo()) {
        undone.push_back(snapshot);
        model = document.text();
      }
    } else if (!undone.empty() && document.redo()) {
      model = undone.back();
      undone.pop_back();
    }
    if (choice < 7) {
      undone.clear();
    }
    good = same(document, model);
  }
  check(good, "the document matches a string through random changes, undo and redo");
  // Undoing everything gives back the empty text it began with.
  while (document.undo()) {
  }
  check(document.text().empty() && !document.modified(), "undoing everything empties it again");
}
} // namespace
} // namespace desktop::ui::editor

int main() {
  desktop::ui::editor::basics();
  desktop::ui::editor::random();
  if (desktop::ui::editor::failures) {
    std::fprintf(stderr, "%d failures\n", desktop::ui::editor::failures);
    return 1;
  }
  return 0;
}
