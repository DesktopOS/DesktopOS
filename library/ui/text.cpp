#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <drawing/pixels.h>
#include <drawing/text.h>
#include <icons/cursors.h>
#include <text/utf8.h>
#include <ui/control.h>

// The single-line text field: caret, selection, undo and clipboard targets, and the spin box and
// path field made of one. See library/ui/README.md#text-editing.
namespace desktop::ui {
namespace {
struct TextState : ContextMenuState {
  size_t caret = 0, anchor = 0;
  float offset = 0; // how far the value is scrolled left to keep the caret in view
  TextHistory editing;
  uint64_t asked = 0; // FieldOptions::asked when it last took the keyboard

  // A selection drag: one, two or three clicks selecting by character, word or line, and the
  // range the press selected, which a word drag extends from.
  unsigned clicks = 1;
  size_t first = 0, last = 0;

  // A spin box's arrows: which a press holds, whether the pointer is still on it, and which the
  // pointer was over when it last moved: 1 for up, -1 for down, 0 for neither.
  int arrow = 0, pointedArrow = 0;
  bool arrowSunk = false;

  // The edit target an open context menu was opened for, or an empty one for a menu of a path's
  // parts, and what guards its items.
  TextTarget menuTarget;
  Lifetime menuLifetime;

  // The part of a path a press holds, whether the pointer is still on it, and which the pointer was
  // over when it last moved, as PathControl::partAt numbers them.
  std::optional<size_t> part, pointedPart;
  bool partSunk = false;
};

// Gives each value a field has an identity, so a clipboard edit captured for one can tell it has
// been replaced, even by an equal value. All trees share it, on the UI thread.
uint64_t nextIdentity = 1;

// The boundary before and after `at` in a sorted boundary list.
size_t before(const std::vector<size_t> &list, size_t at) {
  auto found = std::lower_bound(list.begin(), list.end(), at);
  return found == list.begin() ? 0 : *(found - 1);
}
size_t after(const std::vector<size_t> &list, size_t at) {
  auto found = std::upper_bound(list.begin(), list.end(), at);
  return found == list.end() ? list.back() : *found;
}

// Words are Unicode's word segments (UAX #29): a word, a run of white space, or a punctuation mark.
// A gap is a segment of white space alone.
struct Segments {
  drawing::Breaks breaks;

  explicit Segments(std::string_view value) : breaks(drawing::breaks(value)) {}

  bool gap(size_t first) const { return first < breaks.space.size() && breaks.space[first]; }

  // The segment holding the character at `at`, or the last one at the end.
  std::pair<size_t, size_t> around(size_t at) const {
    const auto &words = breaks.words;
    if (words.size() < 2) {
      return {0, 0};
    }
    at = std::min(at, words.back() - 1);
    auto last = after(words, at);
    return {before(words, last), last};
  }

  // Back over any gap, then over the word before it.
  size_t left(size_t at) const {
    if (!at) {
      return 0;
    }
    auto segment = around(at - 1);
    if (gap(segment.first) && segment.first) {
      segment = around(segment.first - 1);
    }
    return segment.first;
  }

  // Past any gap at `at`, then to the end of the word after it.
  size_t end(size_t at) const {
    const auto end = breaks.words.back();
    while (at < end && gap(at)) {
      at = around(at).second;
    }
    return at < end ? around(at).second : at;
  }
};

std::pair<size_t, size_t> wordRange(std::string_view value, size_t at) {
  return value.empty() ? std::pair<size_t, size_t>{0, 0} : Segments(value).around(at);
}
size_t wordLeft(std::string_view value, size_t at) { return Segments(value).left(at); }
size_t wordEnd(std::string_view value, size_t at) { return Segments(value).end(at); }

// The grapheme boundary before and after `at`: Left, Right, Backspace and Delete move by the
// character a person sees, not by byte or code point.
size_t previousCharacter(std::string_view value, size_t at) {
  return before(drawing::breaks(value).graphemes, at);
}
size_t nextCharacter(std::string_view value, size_t at) {
  return after(drawing::breaks(value).graphemes, at);
}

// What a field accepts: well-formed UTF-8 without control characters, since it holds one line.
bool typable(std::string_view value) {
  if (!text::valid(value)) {
    return false;
  }
  for (size_t offset = 0; offset < value.size();) {
    auto character = text::next(value, offset);
    if (character < 0x20 || (character >= 0x7f && character < 0xa0)) {
      return false;
    }
  }
  return true;
}
void remember(std::vector<TextSnapshot> &history, TextSnapshot snapshot) {
  constexpr size_t kMaximumHistory = 100;
  if (history.size() == kMaximumHistory) {
    history.erase(history.begin());
  }
  history.push_back(std::move(snapshot));
}

Rect inset(Rect r, float by) {
  return {r.x + by, r.y + by, std::max(0.0f, r.width - 2 * by), std::max(0.0f, r.height - 2 * by)};
}
SkRect rect(Rect r) { return SkRect::MakeXYWH(r.x, r.y, r.width, r.height); }

class FieldControl : public ContextMenuControl {
public:
  FieldControl(Binding<std::string> value, FieldOptions options)
      : value_(std::move(value)), options_(options) {}
  Role role() const override { return Role::TextField; }
  bool enabled(const Element &e) const override { return e.enabled && value_.valid(); }
  // A field with an action takes Enter for it, as an address bar goes where it was told, rather
  // than leaving it to the default button.
  bool enters(const Element &e, bool focused) const override { return focused && e.action.valid(); }

  // A new field puts its caret at the end of its value, or selects what its options say.
  std::unique_ptr<ControlState> created(const Node &) const override {
    auto state = std::make_unique<TextState>();
    auto size = value_.get().size();
    state->caret = state->anchor = size;
    if (options_.selected) {
      state->anchor = std::min(options_.selected->first, size);
      state->caret = std::clamp(options_.selected->last, state->anchor, size);
    }
    sync(*state);
    return state;
  }
  // The caret and scroll stay; the undo history stays only for the same binding, length limit and
  // masking.
  void updated(Tree &tree, Node &node, const Element &previous) const override {
    auto &state = *stateOf<TextState>(node);
    const auto &before = static_cast<const FieldControl &>(*previous.control);
    if (!before.value_.same(value_) || before.options_.maxLength != options_.maxLength ||
        before.options_.secret != options_.secret) {
      state.editing = {};
    }
    sync(state);
    // A menu opened for a value or selection that has since changed would act on the wrong text.
    if (state.menu && tree.overlay() == node.id && !state.menuTarget.id.empty() &&
        !tree.matches(state.menuTarget)) {
      tree.closeOverlay();
    }
  }
  // A compact field is its box; a captioned one is its caption, a gap and the box. The caption's
  // line and the box grow with the text.
  Size measure(const Tree &tree, const Node &, Constraints) const override {
    auto growth = tree.textGrowth();
    return {0, options_.compact ? 22 + growth : 18 + growth + 4 + 22 + growth};
  }
  void arranged(Tree &tree, Node &node) const override {
    auto &state = *stateOf<TextState>(node);
    sync(state);
    if (std::exchange(state.asked, options_.asked) != options_.asked && options_.asked) {
      tree.focusOn(node.id);
      state.anchor = 0;
      state.caret = state.editing.value.size();
    }
    reveal(tree, node);
  }
  // An edit is finished once focus is elsewhere. Copied first, since it may replace the tree.
  void left(Tree &, Node &) const override {
    auto finished = options_.finished;
    finished.invoke();
  }

  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    const auto &e = node.element;
    const auto b = node.bounds;
    const auto &colors = p.colors;
    const auto &state = *stateOf<TextState>(node);
    if (!options_.compact) {
      p.label(e.label, b.x, b.y, 18 + tree.textGrowth(), true);
    }
    // 22 tall: a two-unit ring of face around the white field, so at rest no rule shows unless the
    // scheme rules fields. Under the pointer or with the caret, the ring's outer unit sinks.
    Rect field = box(tree, node);
    p.well(field, shown.pointed || shown.focused);
    SkAutoCanvasRestore fieldRestore(&p.canvas, true);
    auto inner = inset(field, 2);
    inner.width = std::max(0.0f, inner.width - trailing());
    p.canvas.clipRect(rect(inner));
    auto value = masked();
    std::string_view edited = state.editing.value;
    float caret = p.width(asDrawn(edited, state.caret));
    // Text starts 4 in. An empty compact field shows its label as a grey hint.
    float x = field.x + 4 - state.offset;
    size_t first = std::min(state.caret, state.anchor), last = std::max(state.caret, state.anchor);
    float left = p.width(asDrawn(edited, first));
    // The selection and caret leave 4 above and below them.
    Rect selection{x + left, field.y + 4, p.width(asDrawn(edited, last)) - left,
                   std::max(0.0f, field.height - 8)};
    bool selected = first != last && tree.focus() == node.id && shown.available;
    if (selected) {
      p.box(selection, shown.focused ? colors.selection : colors.inactiveSelectionRow);
    }
    if (options_.compact && value.empty()) {
      p.text(e.label, x, field.y, field.height, colors.grayText);
    } else {
      p.text(value, x, field.y, field.height, shown.available ? colors.text : colors.grayText);
    }
    if (selected && shown.focused) {
      SkAutoCanvasRestore selectionRestore(&p.canvas, true);
      p.canvas.clipRect(rect(selection));
      p.text(value, x, field.y, field.height, colors.selectionText);
    }
    if (shown.focused) {
      drawing::PixelGrid grid(p.canvas);
      p.box({grid.x(x + caret), field.y + 4, grid.width(), std::max(0.0f, field.height - 8)},
            colors.text);
    }
  }

  // Its value, masked when secret. A provider focuses it or sets its text, and activating one with
  // an action runs that, as Enter in it does.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    result.value = masked();
    result.secret = options_.secret;
    result.settable = result.enabled;
    if (result.focusable) {
      result.actions = {Act::Focus};
      if (node.element.action.valid()) {
        result.actions.push_back(Act::Activate);
      }
    }
    return result;
  }
  bool act(Tree &tree, Node &node, Act act) const override {
    if (act != Act::Activate || !enabled(node.element) || !node.element.action.valid()) {
      return false;
    }
    activate(tree, node);
    return true;
  }
  // Replaces the whole text, as selecting it all and typing would, in one undo step, with the caret
  // after it. Refused past the length limit, or with a character a field cannot hold, such as a
  // newline.
  bool set(Tree &tree, Node &node, std::string_view value) const override {
    if (!typable(value) || value.size() > options_.maxLength) {
      return false;
    }
    auto &state = *stateOf<TextState>(node);
    sync(state);
    if (tree.captured() == node.id) {
      tree.dropCapture();
    }
    state.editing.group = TextEdit::None;
    replace(tree, node, 0, state.editing.value.size(), std::string(value), TextEdit::None);
    return true;
  }

  // The keys that edit and move; Up, Down and the page keys go on to the region around it. A key
  // ends a selection drag.
  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    if (tree.captured() == node.id) {
      tree.dropCapture();
    }
    return edit(tree, node, command(press), press.shift);
  }
  // Moving and deleting by a word are the field's before they are a command's, as Alt+Left is
  // Back's.
  bool claims(const Tree &, const Node &, const KeyPress &press) const override {
    return press.byWord();
  }
  bool undo(Tree &tree, Node &node, bool redo) const override {
    if (tree.captured() == node.id) {
      tree.dropCapture();
    }
    return edit(tree, node, {redo ? Command::Redo : Command::Undo}, false);
  }
  bool selectAll(Tree &tree, Node &node) const override {
    if (tree.captured() == node.id) {
      tree.dropCapture();
    }
    auto &state = *stateOf<TextState>(node);
    of(node).sync(state);
    state.editing.group = TextEdit::None;
    state.anchor = 0;
    state.caret = state.editing.value.size();
    reveal(tree, node);
    return true;
  }
  void interrupted(Tree &tree, Node &node) const override {
    if (tree.captured() == node.id) {
      tree.dropCapture();
    }
    stateOf<TextState>(node)->editing.group = TextEdit::None;
  }

  // Places the caret at the nearest measured boundary; Shift extends the selection, a second click
  // selects a word and a third the whole value. The pointer is captured to drag the selection.
  Grip press(Tree &tree, Node &node, const PointerPress &press) const override {
    auto &state = *stateOf<TextState>(node);
    sync(state);
    state.editing.group = TextEdit::None;
    state.caret = caretAt(tree, node, press.x);
    if (!press.extend || !press.focused) {
      state.anchor = state.caret;
    }
    state.clicks = std::clamp(press.clicks, 1u, 3u);
    if (state.clicks == 2) {
      auto range = wordRange(state.editing.value, state.caret);
      state.anchor = range.first;
      state.caret = range.second;
    } else if (state.clicks == 3) {
      state.anchor = 0;
      state.caret = state.editing.value.size();
    }
    state.first = std::min(state.caret, state.anchor);
    state.last = std::max(state.caret, state.anchor);
    reveal(tree, node);
    return Grip::Capture;
  }
  bool drag(Tree &tree, Node &node, float x, float) const override {
    auto &state = *stateOf<TextState>(node);
    sync(state);
    size_t previous = state.caret;
    auto at = caretAt(tree, node, x);
    if (state.clicks == 2) {
      auto range = wordRange(state.editing.value, at);
      state.anchor = at < state.first ? state.last : state.first;
      state.caret = at < state.first ? range.first : std::max(state.last, range.second);
    } else if (state.clicks == 1) {
      state.caret = at;
    }
    reveal(tree, node);
    return previous != state.caret;
  }
  bool release(Tree &tree, Node &node, float x, float y) const override {
    return drag(tree, node, x, y);
  }
  std::string_view cursor(const Tree &, const Node &) const override {
    return icons::cursors::kText;
  }

  // A secondary press places the caret as a click does, keeping a selection it lands in, without
  // starting a drag, and opens Cut, Copy and Paste at the pointer. Cut and Copy need a selection.
  // Past the text is its end, so a selection that reaches the end, as Select All's does, is kept.
  bool context(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<TextState>(node);
    sync(state);
    state.editing.group = TextEdit::None;
    auto at = caretAt(tree, node, x);
    auto first = std::min(state.caret, state.anchor);
    auto last = std::max(state.caret, state.anchor);
    auto width = [&](size_t count) {
      return tree.measureText(std::string_view(state.editing.value).substr(0, count));
    };
    float along = x - box(tree, node).x - 4 + state.offset;
    bool beyond = along >= width(last) && last < state.editing.value.size();
    if (first == last || along < width(first) || beyond) {
      state.caret = state.anchor = at;
    }
    tree.hoverOn(node.id);
    reveal(tree, node);
    auto target = tree.textTarget();
    if (!target) {
      return true;
    }
    // Each item asks whatever reads the window's input for its edit.
    auto choose = [&](Tree::Edit edit) {
      return Action{state.menuLifetime.token(), [&tree, edit] { tree.requestEdit(edit); }};
    };
    bool selected = !target->selected.empty();
    state.menuTarget = std::move(*target);
    openMenu(
        tree, node, x, y,
        {menuItem("cut", "Cut", choose(Tree::Edit::Cut), selected, MenuMark::None, "Super+X"),
         menuItem("copy", "Copy", choose(Tree::Edit::Copy), selected, MenuMark::None, "Super+C"),
         menuItem("paste", "Paste", choose(Tree::Edit::Paste), true, MenuMark::None, "Super+V")});
    return true;
  }

  // As it is painted: a unit wide, 4 in from the field's top and bottom.
  std::optional<Rect> caret(const Tree &tree, const Node &node) const override {
    const auto &state = *stateOf<TextState>(node);
    auto field = box(tree, node);
    auto along = tree.measureText(asDrawn(state.editing.value, state.caret));
    return Rect{field.x + 4 - state.offset + along, field.y + 4, 1,
                std::max(0.0f, field.height - 8)};
  }
  // Its selection for the clipboard, none in a secret field, and all of its value for
  // Super+Shift+O when nothing is selected, as an address bar's.
  std::optional<TextTarget> target(Tree &, Node &node) const override {
    auto &state = *stateOf<TextState>(node);
    sync(state);
    TextTarget result{node.id, state.editing.identity, state.editing.revision, state.caret,
                      state.anchor};
    result.secret = options_.secret;
    if (!options_.secret) {
      auto first = std::min(state.caret, state.anchor);
      result.selected =
          state.editing.value.substr(first, std::max(state.caret, state.anchor) - first);
      result.plumbed = result.selected.empty() ? state.editing.value : result.selected;
    }
    return result;
  }
  // A cut deletes the selection; a paste takes the clipboard's first line, with tabs as spaces, and
  // leaves the selection when there is none, or when it holds what the field refuses.
  bool edit(Tree &tree, Node &node, Tree::Edit edit,
            std::optional<std::string> text) const override {
    auto &state = *stateOf<TextState>(node);
    tree.dropCapture();
    if (edit == Tree::Edit::Copy) {
      return false;
    }
    std::string value;
    if (edit == Tree::Edit::Paste) {
      if (!text) {
        return false;
      }
      value = std::move(*text);
      if (auto end = value.find_first_of("\r\n"); end != std::string::npos) {
        value.resize(end);
      }
      std::replace(value.begin(), value.end(), '\t', ' ');
      if (value.empty()) {
        return false;
      }
    }
    return replace(tree, node, std::min(state.caret, state.anchor),
                   std::max(state.caret, state.anchor), std::move(value), TextEdit::None);
  }
  bool text(Tree &tree, Node &node, std::string_view value) const override {
    auto &state = *stateOf<TextState>(node);
    sync(state);
    tree.dropCapture();
    return replace(tree, node, std::min(state.caret, state.anchor),
                   std::max(state.caret, state.anchor), std::string(value), TextEdit::Insert);
  }

  // The field a node with text state declares.
  static const FieldControl &of(const Node &node) {
    return static_cast<const FieldControl &>(*node.element.control);
  }
  // The box the value is edited in, 22 units and the text's growth: the top of the field when
  // compact, otherwise below its caption.
  static Rect box(const Tree &tree, const Node &node) {
    auto b = node.bounds;
    auto height = std::min(b.height, 22 + tree.textGrowth());
    return {b.x, of(node).options_.compact ? b.y : b.y + b.height - height, b.width, height};
  }
  // Its value as drawn: an asterisk per character when secret.
  std::string masked() const {
    auto value = value_.get();
    return options_.secret ? std::string(drawing::breaks(value).graphemes.size() - 1, '*') : value;
  }
  // The first `bytes` of the value as drawn: in a secret field, an asterisk per character in them.
  std::string asDrawn(std::string_view value, size_t bytes) const {
    if (!options_.secret) {
      return std::string(value.substr(0, bytes));
    }
    const auto graphemes = drawing::breaks(value).graphemes;
    auto count = std::lower_bound(graphemes.begin(), graphemes.end(), bytes) - graphemes.begin();
    return std::string(static_cast<size_t>(count), '*');
  }
  bool secret() const { return options_.secret; }

  void sync(TextState &state) const {
    auto value = value_.get();
    if (!state.editing.identity || value != state.editing.value) {
      auto revision = state.editing.revision + 1;
      state.editing = {};
      state.editing.identity = nextIdentity++;
      state.editing.revision = revision;
      state.editing.value = std::move(value);
    }
    state.caret = std::min(state.caret, state.editing.value.size());
    state.anchor = std::min(state.anchor, state.editing.value.size());
  }
  // Keeps the viewport stable until the active end crosses an edge, including after a resize.
  static void reveal(const Tree &tree, Node &node) {
    auto &state = *stateOf<TextState>(node);
    const auto &field = of(node);
    float visible = std::max(0.0f, box(tree, node).width - 9 - field.trailing());
    float caret = tree.measureText(field.asDrawn(state.editing.value, state.caret));
    state.offset =
        std::clamp(state.offset, 0.0f, std::max(0.0f, tree.measureText(field.masked()) - visible));
    state.offset = std::max(0.0f, std::clamp(state.offset, caret - visible, caret));
  }
  // The character boundary nearest `x`, found by measuring the value up to each.
  static size_t caretAt(const Tree &tree, const Node &node, float x) {
    const auto &state = *stateOf<TextState>(node);
    const auto &field = of(node);
    std::string_view value = state.editing.value;
    const auto boundaries = drawing::breaks(value).graphemes;
    auto width = [&](size_t index) {
      return tree.measureText(
          field.asDrawn(value, boundaries[std::min(index, boundaries.size() - 1)]));
    };
    float along = x - box(tree, node).x - 4 + state.offset;
    size_t first = 0, last = boundaries.size() - 1;
    while (first < last) {
      size_t middle = first + (last - first) / 2;
      if (along < (width(middle) + width(middle + 1)) / 2) {
        last = middle;
      } else {
        first = middle + 1;
      }
    }
    return boundaries[first];
  }
  // Replaces [first, last) with text a field accepts (typable), within the length limit, grouping
  // adjacent typing and ordinary deletions into one undo step.
  static bool replace(const Tree &tree, Node &node, size_t first, size_t last, std::string value,
                      TextEdit kind) {
    if (!typable(value)) {
      return false;
    }
    auto &state = *stateOf<TextState>(node);
    auto &editing = state.editing;
    auto next = editing.value;
    next.replace(first, last - first, value);
    const auto &field = of(node);
    if (!value.empty() && next.size() > field.options_.maxLength) {
      return false;
    }
    if (next == editing.value) {
      bool changed = state.caret != first + value.size() || state.anchor != first + value.size();
      state.caret = state.anchor = first + value.size();
      editing.group = TextEdit::None;
      reveal(tree, node);
      return changed;
    }
    bool grouped = kind != TextEdit::None && kind == editing.group && state.caret == state.anchor;
    // Bulk insertions and selection replacements are separate undo steps.
    if (kind == TextEdit::Insert &&
        (drawing::breaks(value).graphemes.size() != 2 || first != last)) {
      grouped = false;
      kind = TextEdit::None;
    }
    if (!grouped) {
      remember(editing.undo, {editing.value, state.caret, state.anchor});
    }
    editing.redo.clear();
    editing.group = kind;
    editing.value = std::move(next);
    ++editing.revision;
    state.caret = state.anchor = first + value.size();
    field.value_.set(editing.value);
    reveal(tree, node);
    field.tell();
    return true;
  }
  // Runs FieldOptions::changed, copied first since it may replace the tree.
  void tell() const {
    auto changed = options_.changed;
    changed.invoke();
  }
  // What a key does: a key of its own, by a word where `word`, or one of the chords: the keys
  // Control with a letter stands for (KeyPress::motion and deletion), Control+K to delete what
  // follows the caret, Control+Z to undo, and Control+Y or Control+Shift+Z to redo.
  enum class Command { None, Key, DeleteRest, Undo, Redo };
  struct Commanded {
    Command command = Command::None;
    Key key = Key::Character;
    bool word = false;
  };
  static Commanded command(const KeyPress &press) {
    if (press.byWord()) {
      return {Command::Key, press.key, true};
    }
    if (press.alt) {
      return {};
    }
    if (press.key != Key::Character) {
      return {Command::Key, press.key, press.control};
    }
    if (!press.control) {
      return {};
    }
    if (auto motion = press.motion()) {
      return {Command::Key, *motion};
    }
    if (auto deletion = press.deletion()) {
      return {Command::Key, *deletion};
    }
    if (press.deletesLine()) {
      return {Command::DeleteRest};
    }
    if (press.letter('z')) {
      return {press.shift ? Command::Redo : Command::Undo};
    }
    if (press.letter('y')) {
      return {Command::Redo};
    }
    return {};
  }
  static bool edit(const Tree &tree, Node &node, Commanded commanded, bool shift) {
    auto &state = *stateOf<TextState>(node);
    of(node).sync(state);
    auto &editing = state.editing;
    size_t first = std::min(state.caret, state.anchor), last = std::max(state.caret, state.anchor);
    auto key = commanded.key;
    auto word = commanded.word;
    if (commanded.command == Command::None) {
      editing.group = TextEdit::None;
      return false;
    }
    if (commanded.command == Command::Undo || commanded.command == Command::Redo) {
      editing.group = TextEdit::None;
      bool undoing = commanded.command == Command::Undo;
      auto &from = undoing ? editing.undo : editing.redo;
      auto &to = undoing ? editing.redo : editing.undo;
      if (from.empty()) {
        return false;
      }
      remember(to, {editing.value, state.caret, state.anchor});
      auto snapshot = std::move(from.back());
      from.pop_back();
      editing.value = std::move(snapshot.value);
      state.caret = snapshot.caret;
      state.anchor = snapshot.anchor;
      ++editing.revision;
      of(node).value_.set(editing.value);
      reveal(tree, node);
      of(node).tell();
      return true;
    }
    // With a selection, only what is selected.
    if (commanded.command == Command::DeleteRest) {
      return replace(tree, node, first, first == last ? editing.value.size() : last, {},
                     TextEdit::None);
    }
    if (key == Key::Backspace || key == Key::Delete) {
      if (first == last) {
        if (key == Key::Backspace) {
          first = word ? wordLeft(editing.value, first) : previousCharacter(editing.value, first);
        } else {
          last = word ? wordEnd(editing.value, last) : nextCharacter(editing.value, last);
        }
      }
      return replace(tree, node, first, last, {},
                     word || state.caret != state.anchor ? TextEdit::None
                     : key == Key::Backspace             ? TextEdit::Backspace
                                                         : TextEdit::Delete);
    }
    // Without Shift a selection ends at its edge, and a move by a word goes on from there.
    size_t next = state.caret;
    bool ending = !shift && first != last;
    switch (key) {
    case Key::Left:
      next = ending ? first : next;
      next = word     ? wordLeft(editing.value, next)
             : ending ? next
                      : previousCharacter(editing.value, next);
      break;
    case Key::Right:
      next = ending ? last : next;
      next = word     ? wordEnd(editing.value, next)
             : ending ? next
                      : nextCharacter(editing.value, next);
      break;
    case Key::Home:
      next = 0;
      break;
    case Key::End:
      next = editing.value.size();
      break;
    default:
      editing.group = TextEdit::None;
      return false;
    }
    editing.group = TextEdit::None;
    state.caret = next;
    if (!shift) {
      state.anchor = next;
    }
    reveal(tree, node);
    return true;
  }

protected:
  // How much of the field's right end something else draws on, which its text keeps clear of.
  virtual float trailing() const { return 0; }

  Binding<std::string> value_;
  FieldOptions options_;
};

// A field whose text is a number, with two 11 x 9 arrows stacked inside its right edge. See
// library/ui/README.md#spin-boxes.
class SpinControl final : public FieldControl {
public:
  SpinControl(Binding<std::string> value, SpinOptions options)
      : FieldControl(std::move(value),
                     {.compact = true, .maxLength = 32, .finished = options.finished}),
        spin_(options) {}

  Role role() const override { return Role::SpinBox; }
  // Enter goes on to the default button; the element's action is what a step runs.
  bool enters(const Element &, bool) const override { return false; }
  Size measure(const Tree &tree, const Node &, Constraints) const override {
    return {72, 22 + tree.textGrowth()};
  }

  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    FieldControl::paint(p, tree, node, shown);
    const auto &state = *stateOf<TextState>(node);
    const auto &colors = p.colors;
    bool holding = tree.captured() == node.id && state.arrowSunk;
    for (int arrow : {1, -1}) {
      auto r = arrowRect(tree, node, arrow);
      bool sunk = holding && state.arrow == arrow;
      p.box(r, colors.face);
      if (sunk) {
        p.sink(r);
      } else if (shown.available && shown.pointed && r.contains(tree.pointerX(), tree.pointerY())) {
        p.raise(r);
      } else {
        p.ring(r, colors.window, colors.window);
      }
      float press = sunk ? 1 : 0;
      p.spinArrow(r.x + 3 + press, r.y + std::floor((r.height - 3) / 2) + press, arrow > 0,
                  shown.available ? colors.text : colors.grayText);
    }
  }

  // Its range and value, and that it can be moved a step either way.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = FieldControl::semantics(tree, node);
    result.minimum = static_cast<float>(spin_.minimum);
    result.maximum = static_cast<float>(spin_.maximum);
    result.current = static_cast<float>(number().value_or(spin_.minimum));
    if (result.focusable) {
      result.actions = {Act::Focus, Act::Increment, Act::Decrement};
    }
    return result;
  }
  bool act(Tree &tree, Node &node, Act act) const override {
    if (!enabled(node.element) || (act != Act::Increment && act != Act::Decrement)) {
      return false;
    }
    return step(tree, node, act == Act::Increment ? spin_.step : -spin_.step);
  }
  // A number within its range, written as it was given, as typing it would.
  bool set(Tree &tree, Node &node, std::string_view value) const override {
    std::string text(value);
    char *end = nullptr;
    const double parsed = std::strtod(text.c_str(), &end);
    if (text.empty() || text.find_first_not_of("0123456789-.") != text.npos || *end != '\0' ||
        !std::isfinite(parsed) || parsed < spin_.minimum || parsed > spin_.maximum) {
      return false;
    }
    return FieldControl::set(tree, node, value);
  }

  // Up and Down step it, as Control+P and Control+N do, and the page keys step it further; anything
  // else edits it as a field.
  // They do not go on to the region around it at either end of the range.
  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    auto motion = press.motion();
    if (motion || (!press.control && !press.alt)) {
      auto key = motion.value_or(press.key);
      double by = key == Key::Up         ? spin_.step
                  : key == Key::Down     ? -spin_.step
                  : key == Key::PageUp   ? spin_.page
                  : key == Key::PageDown ? -spin_.page
                                         : 0;
      if (by != 0) {
        step(tree, node, by);
        return true;
      }
    }
    return FieldControl::key(tree, node, press);
  }
  bool text(Tree &tree, Node &node, std::string_view value) const override {
    if (value.find_first_not_of("0123456789-.") != value.npos) {
      return false;
    }
    return FieldControl::text(tree, node, value);
  }

  // The arrows are held to repeat, as a scroll bar's are; the rest of it is a field.
  Grip press(Tree &tree, Node &node, const PointerPress &press) const override {
    auto &state = *stateOf<TextState>(node);
    state.arrow = arrowAt(tree, node, press.x, press.y);
    state.arrowSunk = state.arrow != 0;
    if (!state.arrow) {
      return FieldControl::press(tree, node, press);
    }
    step(tree, node, state.arrow * spin_.step);
    return Grip::Capture;
  }
  bool drag(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<TextState>(node);
    if (!state.arrow) {
      return FieldControl::drag(tree, node, x, y);
    }
    bool sunk = arrowAt(tree, node, x, y) == state.arrow;
    return std::exchange(state.arrowSunk, sunk) != sunk;
  }
  bool release(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<TextState>(node);
    if (!state.arrow) {
      return FieldControl::release(tree, node, x, y);
    }
    state.arrow = 0;
    state.arrowSunk = false;
    return true;
  }
  bool repeating(const Tree &tree, const Node &node) const override {
    return FieldControl::repeating(tree, node) ||
           (tree.captured() == node.id && stateOf<TextState>(node)->arrow != 0);
  }
  bool repeat(Tree &tree, Node &node) const override {
    if (FieldControl::repeating(tree, node)) {
      return FieldControl::repeat(tree, node);
    }
    auto &state = *stateOf<TextState>(node);
    return state.arrowSunk && step(tree, node, state.arrow * spin_.step);
  }
  bool moved(Tree &tree, Node &node, float x, float y) const override {
    auto arrow = arrowAt(tree, node, x, y);
    return std::exchange(stateOf<TextState>(node)->pointedArrow, arrow) != arrow;
  }
  std::string_view cursor(const Tree &tree, const Node &node) const override {
    return arrowAt(tree, node, tree.pointerX(), tree.pointerY()) ? icons::cursors::kArrow
                                                                 : FieldControl::cursor(tree, node);
  }

  // The wheel is left to the region around it unless it has focus.
  std::optional<bool> wheel(Tree &tree, Node &node, float distance) const override {
    if (tree.focus() != node.id) {
      return {};
    }
    auto moved = tree.wheelSteps(node.id, distance, kWheelDetent);
    return moved != 0 && step(tree, node, -static_cast<double>(moved) * spin_.step);
  }

  // A number typed out of range is brought to its nearer end; anything else is left for whoever
  // reads the field to refuse.
  void interrupted(Tree &tree, Node &node) const override {
    FieldControl::interrupted(tree, node);
    if (auto typed = number(); typed && (*typed < spin_.minimum || *typed > spin_.maximum)) {
      value_.set(spelled(std::clamp(*typed, spin_.minimum, spin_.maximum)));
    }
  }

protected:
  float trailing() const override { return kArrowWidth + 2; }

private:
  static constexpr float kArrowWidth = 11;

  // The two arrows stacked inside the ring, each half its height: 9 units before the text grows.
  static Rect arrowRect(const Tree &tree, const Node &node, int arrow) {
    auto field = box(tree, node);
    auto height = std::max(0.0f, field.height - 4) / 2;
    return {field.x + field.width - 2 - kArrowWidth, field.y + 2 + (arrow > 0 ? 0 : height),
            kArrowWidth, height};
  }
  static int arrowAt(const Tree &tree, const Node &node, float x, float y) {
    return arrowRect(tree, node, 1).contains(x, y)    ? 1
           : arrowRect(tree, node, -1).contains(x, y) ? -1
                                                      : 0;
  }

  // The number the field holds, if it holds one and nothing else.
  std::optional<double> number() const {
    const auto value = value_.get();
    char *end = nullptr;
    const double parsed = std::strtod(value.c_str(), &end);
    return end != value.c_str() && *end == '\0' && std::isfinite(parsed) ? std::optional(parsed)
                                                                         : std::nullopt;
  }
  // Seven significant digits, which keeps binary fractions out of a stepped decimal value.
  static std::string spelled(double value) {
    char buffer[32];
    std::snprintf(buffer, sizeof buffer, "%.7g", value);
    return buffer;
  }

  // Moves by `by`, to a whole number of steps from the minimum within the range, as an edit undo
  // can take back, and runs the action last if that changed the value. From anything that is not a
  // number, the minimum.
  bool step(Tree &tree, Node &node, double by) const {
    auto &state = *stateOf<TextState>(node);
    sync(state);
    double next = std::clamp(number().value_or(spin_.minimum) + by, spin_.minimum, spin_.maximum);
    if (next != spin_.minimum && next != spin_.maximum) {
      next =
          std::clamp(spin_.minimum + std::round((next - spin_.minimum) / spin_.step) * spin_.step,
                     spin_.minimum, spin_.maximum);
    }
    auto text = spelled(next);
    if (text == state.editing.value) {
      return false;
    }
    auto action = node.element.action;
    replace(tree, node, 0, state.editing.value.size(), std::move(text), TextEdit::None);
    action.invoke();
    return true;
  }

  SpinOptions spin_;
};

// A field holding a path, shown as its parts while focus is elsewhere. See
// library/ui/README.md#path-fields.
class PathControl final : public FieldControl {
public:
  PathControl(Binding<std::string> value, Crumbs crumbs, Action finished)
      : FieldControl(std::move(value), {.compact = true,
                                        .changed = std::move(crumbs.changed),
                                        .finished = std::move(finished)}),
        crumbs_(std::move(crumbs)) {}

  void updated(Tree &tree, Node &node, const Element &previous) const override {
    FieldControl::updated(tree, node, previous);
    auto &state = *stateOf<TextState>(node);
    const auto &before = static_cast<const PathControl &>(*previous.control).crumbs_;
    if (!std::ranges::equal(before.parts, crumbs_.parts, {}, &Crumb::name, &Crumb::name)) {
      state.part.reset();
      if (state.menu && tree.overlay() == node.id && state.menuTarget.id.empty()) {
        tree.closeOverlay();
      }
    }
    if (before.edition != crumbs_.edition && (tree.focus() == node.id || tree.focus().empty())) {
      yield(tree);
    }
  }
  // While it is not being edited, all of it is selected, as it is to be when focus comes.
  void arranged(Tree &tree, Node &node) const override {
    if (tree.focus() != node.id) {
      auto &state = *stateOf<TextState>(node);
      sync(state);
      state.anchor = 0;
      state.caret = state.editing.value.size();
    }
    FieldControl::arranged(tree, node);
  }

  // Each part is a toolbar button's: nothing at rest, a raise under the pointer and a sink while
  // held, or in a flat palette a plate.
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    if (!parted(tree, node)) {
      FieldControl::paint(p, tree, node, shown);
      if (completes(tree, node)) {
        const auto field = box(tree, node);
        SkAutoCanvasRestore clipped(&p.canvas, true);
        p.canvas.clipRect(rect(inset(field, 2)));
        const auto &state = *stateOf<TextState>(node);
        // Past the caret, which is a pixel wide.
        p.text(crumbs_.completion.rest,
               field.x + 4 - state.offset + p.width(crumbs_.completion.typed) + 1, field.y,
               field.height, p.colors.grayText);
      }
      return;
    }
    const auto &colors = p.colors;
    const auto &state = *stateOf<TextState>(node);
    Rect field = box(tree, node);
    p.well(field, shown.pointed);
    SkAutoCanvasRestore clipped(&p.canvas, true);
    p.canvas.clipRect(rect(inset(field, 2)));
    const auto ink = shown.available ? colors.text : colors.grayText;
    const bool holding = tree.captured() == node.id && state.part.has_value();
    const auto placed = parts(tree, node);
    for (const auto &part : placed) {
      const auto r = part.area;
      const bool sunk = holding && state.part == part.index && state.partSunk;
      const bool open = part.index == kEarlier && state.menu && state.menuTarget.id.empty();
      const bool raised =
          shown.available && shown.pointed && !holding && state.pointedPart == part.index;
      auto text = ink;
      if (colors.flat) {
        if (sunk || open) {
          p.box(r, colors.selection);
          text = colors.selectionText;
        } else if (raised) {
          p.box(r, colors.latched);
        }
      } else if (sunk || open || raised) {
        p.box(r, colors.face);
        raised && !open ? p.raise(r) : p.sink(r);
      }
      const float shift = !colors.flat && (sunk || open) ? 1 : 0;
      {
        SkAutoCanvasRestore within(&p.canvas, true);
        p.canvas.clipRect(rect(r));
        p.text(nameOf(part.index), r.x + kPartInset + shift, field.y + shift, field.height, text);
      }
      if (part.index != kEarlier && &part != &placed.back()) {
        p.sideArrow(r.x + r.width + (kBetween - 4) / 2,
                    field.y + std::floor((field.height - 7) / 2), ink);
      }
    }
  }

  // Escape stops editing, and Tab, Right and End take what completes the path.
  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    if (press.key == Key::Escape && !press.control && !press.alt) {
      auto after = crumbs_.after;
      return tree.act(after, Act::Focus);
    }
    if (takes(press) && completes(tree, node)) {
      return set(tree, node, std::string(crumbs_.completion.value));
    }
    return FieldControl::key(tree, node, press);
  }
  bool claims(const Tree &tree, const Node &node, const KeyPress &press) const override {
    return (takes(press) && completes(tree, node)) || FieldControl::claims(tree, node, press);
  }

  // A press on a part gives focus back at once, since it does not edit the path, and holds the part
  // until the release. The button for those before them opens its menu. Anywhere else is where a
  // press starts editing, with all of it selected; those after it are a field's.
  Grip press(Tree &tree, Node &node, const PointerPress &press) const override {
    auto &state = *stateOf<TextState>(node);
    state.part.reset();
    if (press.focused) {
      return FieldControl::press(tree, node, press);
    }
    auto part = partAt(tree, node, press.x, press.y);
    if (!part) {
      if (crumbs_.parts.empty()) {
        return FieldControl::press(tree, node, press);
      }
      selectAll(tree, node);
      return Grip::Taken;
    }
    yield(tree);
    if (*part != kEarlier) {
      state.part = part;
      state.partSunk = true;
      return Grip::Capture;
    }
    const auto placed = parts(tree, node);
    std::vector<Element> items;
    for (size_t index = 0; index < placed[1].index; ++index) {
      items.push_back(menuItem(std::to_string(index), nameOf(index), crumbs_.parts[index].action));
    }
    state.menuTarget = {};
    auto field = box(tree, node);
    openMenu(tree, node, placed.front().area.x, field.y + field.height, std::move(items));
    return Grip::Taken;
  }
  bool drag(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<TextState>(node);
    if (!state.part) {
      return FieldControl::drag(tree, node, x, y);
    }
    bool sunk = partAt(tree, node, x, y) == state.part;
    return std::exchange(state.partSunk, sunk) != sunk;
  }
  bool release(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<TextState>(node);
    auto part = std::exchange(state.part, std::nullopt);
    if (!part) {
      return FieldControl::release(tree, node, x, y);
    }
    if (*part < crumbs_.parts.size() && partAt(tree, node, x, y) == part) {
      auto action = crumbs_.parts[*part].action;
      action.invoke();
    }
    return true;
  }
  bool moved(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<TextState>(node);
    auto part = parted(tree, node) ? partAt(tree, node, x, y) : std::nullopt;
    return std::exchange(state.pointedPart, part) != part;
  }
  bool aside(Tree &tree, Node &node, float x, float y) const override {
    auto part = parted(tree, node) ? partAt(tree, node, x, y) : std::nullopt;
    if (!part || *part == kEarlier || !crumbs_.parts[*part].aside.valid()) {
      return false;
    }
    auto aside = crumbs_.parts[*part].aside;
    aside.invoke();
    return true;
  }
  std::string_view cursor(const Tree &tree, const Node &node) const override {
    const auto &state = *stateOf<TextState>(node);
    bool over = state.part || (parted(tree, node) &&
                               partAt(tree, node, tree.pointerX(), tree.pointerY()).has_value());
    return over ? icons::cursors::kArrow : FieldControl::cursor(tree, node);
  }

  // The last part, where even it does not fit.
  std::optional<Tip> tip(const Tree &tree, const Node &node, float x, float y) const override {
    auto part = parted(tree, node) ? partAt(tree, node, x, y) : std::nullopt;
    if (!part || *part == kEarlier) {
      return std::nullopt;
    }
    auto area = parts(tree, node).back().area;
    if (*part + 1 != crumbs_.parts.size() || area.width >= widthOf(tree, *part)) {
      return std::nullopt;
    }
    return Tip{.target = node.id + "#last", .text = nameOf(*part), .anchor = area};
  }

private:
  // The button that stands for the parts there is no room for, in place of a part's index.
  static constexpr size_t kEarlier = static_cast<size_t>(-1);

  // Either side of a part's name, between two parts, and what is kept free after the last for a
  // press that edits the path.
  static constexpr float kPartInset = 5;
  static constexpr float kBetween = 10;
  static constexpr float kFree = 24;

  struct Part {
    size_t index = 0;
    Rect area;
  };

  // Whether what is typed can be completed now, and whether a key does it.
  bool completes(const Tree &tree, const Node &node) const {
    const auto &state = *stateOf<TextState>(node);
    const auto &completion = crumbs_.completion;
    return tree.focus() == node.id && !completion.rest.empty() &&
           state.editing.value == completion.typed && state.caret == state.anchor &&
           state.caret == completion.typed.size();
  }
  static bool takes(const KeyPress &press) {
    return !press.shift && !press.control && !press.alt &&
           (press.key == Key::Tab || press.key == Key::Right || press.key == Key::End);
  }

  // Gives focus to what the declaration says is after it, without an edit having ended.
  void yield(Tree &tree) const {
    if (const auto *after = tree.find(crumbs_.after)) {
      tree.focusOn(Id(after->id));
    }
  }
  bool parted(const Tree &tree, const Node &node) const {
    return !crumbs_.parts.empty() && tree.focus() != node.id;
  }
  std::string nameOf(size_t index) const {
    return index == kEarlier ? "\u00ab" : crumbs_.parts[index].name;
  }
  float widthOf(const Tree &tree, size_t index) const {
    return std::ceil(tree.measureText(nameOf(index))) + 2 * kPartInset;
  }

  // Where the parts are: as many of the last as fit, after a button for the others if there are
  // any. The last is cut short where it does not fit alone.
  std::vector<Part> parts(const Tree &tree, const Node &node) const {
    std::vector<Part> result;
    if (crumbs_.parts.empty()) {
      return result;
    }
    auto inner = inset(box(tree, node), 2);
    std::vector<float> widths;
    float total = 0;
    for (size_t index = 0; index < crumbs_.parts.size(); ++index) {
      widths.push_back(widthOf(tree, index));
      total += widths.back() + (index ? kBetween : 0);
    }
    const float earlier = widthOf(tree, kEarlier);
    float room = std::max(0.0f, inner.width - kFree);
    size_t first = 0;
    if (total > room) {
      room = std::max(0.0f, room - earlier);
      while (total > room && first + 1 < widths.size()) {
        total -= widths[first++] + kBetween;
      }
    }
    float x = inner.x;
    if (first > 0) {
      result.push_back({kEarlier, {x, inner.y, earlier, inner.height}});
      x += earlier;
    }
    for (size_t index = first; index < widths.size(); ++index) {
      float width = first + 1 == widths.size() ? std::min(widths[index], room) : widths[index];
      result.push_back({index, {x, inner.y, width, inner.height}});
      x += width + kBetween;
    }
    return result;
  }
  // The part a point is on, by its index, or kEarlier, or none.
  std::optional<size_t> partAt(const Tree &tree, const Node &node, float x, float y) const {
    for (const auto &part : parts(tree, node)) {
      if (part.area.contains(x, y)) {
        return part.index;
      }
    }
    return std::nullopt;
  }

  Crumbs crumbs_;
};

} // namespace

size_t TextField::caret(const Node &node) {
  const auto *state = stateOf<TextState>(node);
  return state ? state->caret : 0;
}
size_t TextField::anchor(const Node &node) {
  const auto *state = stateOf<TextState>(node);
  return state ? state->anchor : 0;
}
float TextField::offset(const Node &node) {
  const auto *state = stateOf<TextState>(node);
  return state ? state->offset : 0;
}

Element spinBox(std::string key, std::string name, Binding<std::string> value, SpinOptions options,
                Action changed) {
  options.step = options.step > 0 ? options.step : 1;
  options.maximum = std::max(options.minimum, options.maximum);
  options.page = options.page > 0 ? options.page
                                  : std::min(options.maximum - options.minimum, 10 * options.step);
  Element result;
  result.key = std::move(key);
  result.control = std::make_shared<const SpinControl>(std::move(value), options);
  result.label = std::move(name);
  result.action = std::move(changed);
  return result;
}

Element field(std::string key, std::string name, Binding<std::string> value, FieldOptions options) {
  Element result;
  result.key = std::move(key);
  result.control = std::make_shared<const FieldControl>(std::move(value), options);
  result.label = std::move(name);
  return result;
}

Element pathField(std::string key, std::string name, Binding<std::string> value, Crumbs crumbs,
                  Action finished) {
  Element result;
  result.key = std::move(key);
  result.control =
      std::make_shared<const PathControl>(std::move(value), std::move(crumbs), std::move(finished));
  result.label = std::move(name);
  return result;
}
} // namespace desktop::ui
