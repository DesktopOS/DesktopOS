#include <algorithm>
#include <drawing/pixels.h>
#include <drawing/text.h>
#include <icons/cursors.h>
#include <text/utf8.h>
#include <ui/control.h>

// The single-line text field: caret, selection, undo and clipboard targets. See
// library/ui/README.md#text-editing.
namespace desktop::ui {
namespace {
struct TextState : ControlState {
  size_t caret = 0, anchor = 0;
  float offset = 0; // how far the value is scrolled left to keep the caret in view
  TextHistory editing;

  // A selection drag: one, two or three clicks selecting by character, word or line, and the
  // range the press selected, which a word drag extends from.
  unsigned clicks = 1;
  size_t first = 0, last = 0;

  // An open context menu: a tree of its own holding the menu, where it was opened and how big it
  // is, what its items or dismissal asked for, and the edit target it was opened for.
  struct Menu {
    Tree tree;
    Rect at;
    std::optional<Tree::Edit> chosen;
    bool dismissed = false;
    TextTarget target;
    Lifetime lifetime;
  };
  std::unique_ptr<Menu> menu;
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

  // Past the word at `at`, then past any gap after it.
  size_t right(size_t at) const {
    const auto end = breaks.words.back();
    if (at < end) {
      at = around(at).second;
    }
    while (at < end && gap(at)) {
      at = around(at).second;
    }
    return at;
  }
};

std::pair<size_t, size_t> wordRange(std::string_view value, size_t at) {
  return value.empty() ? std::pair<size_t, size_t>{0, 0} : Segments(value).around(at);
}
size_t wordLeft(std::string_view value, size_t at) { return Segments(value).left(at); }
size_t wordRight(std::string_view value, size_t at) { return Segments(value).right(at); }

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

class FieldControl : public Control {
public:
  FieldControl(Binding<std::string> value, FieldOptions options)
      : value_(std::move(value)), options_(options) {}
  Role role() const override { return Role::TextField; }
  bool enabled(const Element &e) const override { return e.enabled && value_.valid(); }
  // A field with an action takes Enter for it, as an address bar goes where it was told, rather
  // than leaving it to the default button.
  bool enters(const Element &e, bool focused) const override { return focused && e.action.valid(); }

  // A new field puts its caret at the end of its value.
  std::unique_ptr<ControlState> created(const Node &) const override {
    auto state = std::make_unique<TextState>();
    state->caret = state->anchor = value_.get().size();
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
    if (state.menu && tree.overlay() == node.id && !tree.matches(state.menu->target)) {
      tree.closeOverlay();
    }
  }
  // A compact field is its box; a captioned one is its caption, a gap and the box.
  Size measure(const Tree &, const Node &, Constraints) const override {
    return {0, options_.compact ? 22.0f : 18 + 4 + 22.0f};
  }
  void arranged(Tree &tree, Node &node) const override {
    sync(*stateOf<TextState>(node));
    reveal(tree, node);
  }

  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    const auto &e = node.element;
    const auto b = node.bounds;
    const auto &colors = p.colors;
    const auto &state = *stateOf<TextState>(node);
    if (!options_.compact) {
      p.label(e.label, b.x, b.y, 18, true);
    }
    // 22 tall: a two-unit ring of face around the white field, so at rest no rule shows. Under the
    // pointer or with the caret, the ring's outer unit sinks.
    Rect field = box(node);
    p.box(field, colors.face);
    p.box(inset(field, 2), colors.window);
    if (shown.pointed || shown.focused) {
      p.sink(field);
    }
    SkAutoCanvasRestore fieldRestore(&p.canvas, true);
    p.canvas.clipRect(rect(inset(field, 2)));
    auto value = masked();
    std::string_view edited = state.editing.value;
    float caret = p.width(asDrawn(edited, state.caret));
    // Text starts 4 in. An empty compact field shows its label as a grey hint.
    float x = field.x + 4 - state.offset;
    size_t first = std::min(state.caret, state.anchor), last = std::max(state.caret, state.anchor);
    float left = p.width(asDrawn(edited, first));
    Rect selection{x + left, field.y + 4, p.width(asDrawn(edited, last)) - left, 14};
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
      p.box({grid.x(x + caret), field.y + 4, grid.width(), 14}, colors.text);
    }
  }

  // Its value, masked when secret. Activating it does nothing; a provider focuses it instead.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    result.value = masked();
    result.secret = options_.secret;
    if (result.focusable) {
      result.actions = {Act::Focus};
    }
    return result;
  }
  bool act(Tree &, Node &, Act) const override { return false; }

  // The keys that edit and move; Up, Down and the page keys go on to the region around it. A key
  // ends a selection drag.
  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    if (tree.captured() == node.id) {
      tree.dropCapture();
    }
    return edit(tree, node, press.key, press.shift, press.control);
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
  std::string_view cursor() const override { return icons::cursors::kText; }

  // A secondary press places the caret as a click does, keeping a selection it lands in, without
  // starting a drag, and opens Cut, Copy and Paste at the pointer. Cut and Copy need a selection.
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
    float along = x - box(node).x - 4 + state.offset;
    if (first == last || along < width(first) || along >= width(last)) {
      state.caret = state.anchor = at;
    }
    tree.hoverOn(node.id);
    reveal(tree, node);
    auto target = tree.textTarget();
    if (!target) {
      return true;
    }
    auto menu = std::make_unique<TextState::Menu>();
    auto *open = menu.get();
    auto choose = [open](Tree::Edit edit) {
      return Action{open->lifetime.token(), [open, edit] { open->chosen = edit; }};
    };
    bool selected = !target->selected().empty();
    auto items = ui::menu(
        "text-menu",
        {menuItem("cut", "Cut", choose(Tree::Edit::Cut), selected, MenuMark::None, "Super+X"),
         menuItem("copy", "Copy", choose(Tree::Edit::Copy), selected, MenuMark::None, "Super+C"),
         menuItem("paste", "Paste", choose(Tree::Edit::Paste), true, MenuMark::None, "Super+V")},
        {open->lifetime.token(), [open] { open->dismissed = true; }});
    open->target = std::move(*target);
    open->at = {x, y, menuWidth(items, tree.measurer()), menuHeight(items)};
    open->tree.measure(tree.measurer());
    open->tree.update(std::move(items));
    state.menu = std::move(menu);
    tree.openOverlay(node.id);
    place(tree, node);
    return true;
  }

  // The menu hangs from the pointer, and is not a toggle: a press on the field that dismisses it
  // reaches the field.
  std::optional<OverlayPopup> overlayPopup(const Tree &, const Node &node) const override {
    const auto *state = stateOf<TextState>(node);
    if (!state || !state->menu) {
      return {};
    }
    const auto &at = state->menu->at;
    return OverlayPopup{{at.x, at.y, 1, 1}, at.width, at.height, false};
  }
  void overlayPlaced(Tree &tree, Node &node) const override { place(tree, node); }
  void paintOverlay(Painter &p, const Tree &tree, const Node &node) const override {
    const auto *state = stateOf<TextState>(node);
    auto area = menuArea(tree, node);
    if (!state || !state->menu || area.width <= 0 || area.height <= 0) {
      return;
    }
    const auto &menu = state->menu->tree;
    const auto &root = menu.root();
    SkAutoCanvasRestore restore(&p.canvas, true);
    p.canvas.clipRect(rect(area));
    p.canvas.translate(area.x, area.y);
    p.box({0, 0, area.width, area.height}, p.colors.face);
    Painter inside(p.canvas, p.faces, p.pictures, p.colors);
    root.element.control->paintPadding(inside, menu, root);
    inside.node(menu, root);
  }
  // The menu takes every key; what its items or dismissal asked for is done once it returns.
  bool overlayKey(Tree &tree, Node &node, const KeyPress &press) const override {
    if (auto *menu = menuOf(node)) {
      menu->tree.key(press.key, press.shift, press.repeat, press.control);
    }
    return settle(tree, node);
  }
  // A press outside the menu dismisses it.
  bool overlayPress(Tree &tree, Node &node, float x, float y) const override {
    auto *menu = menuOf(node);
    auto area = menuArea(tree, node);
    if (!menu || !area.contains(x, y)) {
      tree.closeOverlay();
      return true;
    }
    menu->tree.press(x - area.x, y - area.y);
    return settle(tree, node);
  }
  bool overlayHover(Tree &tree, Node &node, float x, float y) const override {
    auto *menu = menuOf(node);
    if (!menu) {
      return false;
    }
    auto area = menuArea(tree, node);
    return area.contains(x, y) || !menu->tree.captured().empty()
               ? menu->tree.hover(x - area.x, y - area.y)
               : menu->tree.unhover();
  }
  bool overlayRelease(Tree &tree, Node &node, float x, float y) const override {
    auto *menu = menuOf(node);
    if (!menu) {
      return false;
    }
    auto area = menuArea(tree, node);
    bool changed = menu->tree.release(x - area.x, y - area.y);
    return settle(tree, node) || changed;
  }
  std::optional<bool> overlayWheel(Tree &tree, Node &node, float x, float y,
                                   float distance) const override {
    auto *menu = menuOf(node);
    auto area = menuArea(tree, node);
    if (!menu || !area.contains(x, y)) {
      return {};
    }
    return menu->tree.wheel(x - area.x, y - area.y, distance);
  }
  // A popup showing the menu has the pointer.
  bool overlayHolds(const Tree &tree, const Node &) const override { return tree.overlayHosted(); }
  bool overlayLeave(Tree &, Node &node) const override {
    auto *menu = menuOf(node);
    return menu && menu->tree.unhover();
  }
  bool repeating(const Tree &, const Node &node) const override {
    const auto *state = stateOf<TextState>(node);
    return state && state->menu && state->menu->tree.repeating();
  }
  bool repeat(Tree &, Node &node) const override {
    auto *menu = menuOf(node);
    return menu && menu->tree.repeat();
  }
  void closed(Tree &, Node &node) const override { stateOf<TextState>(node)->menu.reset(); }

  static TextState::Menu *menuOf(Node &node) {
    auto *state = stateOf<TextState>(node);
    return state ? state->menu.get() : nullptr;
  }
  // Where the menu is: the area a popup was granted, or at the pointer, inside the window.
  static Rect menuArea(const Tree &tree, const Node &node) {
    const auto *state = stateOf<TextState>(node);
    if (!state || !state->menu) {
      return {};
    }
    if (tree.overlayHosted()) {
      return tree.overlayArea();
    }
    auto at = state->menu->at;
    auto window = tree.area();
    at.x = std::clamp(at.x, 0.0f, std::max(0.0f, window.width - at.width));
    at.y = std::clamp(at.y, 0.0f, std::max(0.0f, window.height - at.height));
    return at;
  }
  static void place(Tree &tree, Node &node) {
    if (auto *menu = menuOf(node)) {
      auto area = menuArea(tree, node);
      menu->tree.layout(area.width, area.height);
    }
  }
  // Does what the menu's items or dismissal asked for, now that the menu is not running: closes
  // it, and asks for the edit chosen.
  static bool settle(Tree &tree, Node &node) {
    auto *menu = menuOf(node);
    if (!menu) {
      return true;
    }
    if (auto edit = menu->chosen) {
      tree.closeOverlay();
      tree.requestEdit(*edit);
    } else if (menu->dismissed) {
      tree.closeOverlay();
    }
    return true;
  }

  // The field a node with text state declares.
  static const FieldControl &of(const Node &node) {
    return static_cast<const FieldControl &>(*node.element.control);
  }
  // The 22-unit box the value is edited in: the whole field when compact, otherwise below its
  // caption.
  static Rect box(const Node &node) {
    auto b = node.bounds;
    return {b.x, of(node).options_.compact ? b.y : b.y + b.height - 22, b.width, 22};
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
    float visible = std::max(0.0f, box(node).width - 9);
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
    float along = x - box(node).x - 4 + state.offset;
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
    return true;
  }
  static bool edit(const Tree &tree, Node &node, Key key, bool shift, bool control) {
    auto &state = *stateOf<TextState>(node);
    of(node).sync(state);
    auto &editing = state.editing;
    size_t first = std::min(state.caret, state.anchor), last = std::max(state.caret, state.anchor);
    if (key == Key::Undo || key == Key::Redo) {
      editing.group = TextEdit::None;
      auto &from = key == Key::Undo ? editing.undo : editing.redo;
      auto &to = key == Key::Undo ? editing.redo : editing.undo;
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
      return true;
    }
    if (key == Key::Backspace || key == Key::Delete) {
      if (first == last) {
        if (key == Key::Backspace) {
          first =
              control ? wordLeft(editing.value, first) : previousCharacter(editing.value, first);
        } else {
          last = control ? wordRight(editing.value, last) : nextCharacter(editing.value, last);
        }
      }
      return replace(tree, node, first, last, {},
                     control || state.caret != state.anchor ? TextEdit::None
                     : key == Key::Backspace                ? TextEdit::Backspace
                                                            : TextEdit::Delete);
    }
    size_t next = state.caret;
    switch (key) {
    case Key::Left:
      next = !shift && first != last ? first
             : control               ? wordLeft(editing.value, next)
                                     : previousCharacter(editing.value, next);
      break;
    case Key::Right:
      next = !shift && first != last ? last
             : control               ? wordRight(editing.value, next)
                                     : nextCharacter(editing.value, next);
      break;
    case Key::Home:
      next = 0;
      break;
    case Key::End:
      next = editing.value.size();
      break;
    case Key::SelectAll:
      state.anchor = 0;
      next = editing.value.size();
      shift = true;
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

private:
  Binding<std::string> value_;
  FieldOptions options_;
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

std::optional<TextTarget> Tree::textTarget() {
  auto node = findMutable(focus_);
  auto *state = node ? stateOf<TextState>(*node) : nullptr;
  if (!active_ || !state || !enabled(node->element)) {
    return {};
  }
  const auto &field = FieldControl::of(*node);
  field.sync(*state);
  return TextTarget{focus_,
                    state->editing.identity,
                    state->editing.revision,
                    {state->editing.value, state->caret, state->anchor},
                    field.secret()};
}
bool Tree::matches(const TextTarget &target) {
  auto current = textTarget();
  return current && current->id == target.id && current->identity == target.identity &&
         current->revision == target.revision && current->state.value == target.state.value &&
         current->state.caret == target.state.caret && current->state.anchor == target.state.anchor;
}
bool Tree::replace(const TextTarget &target, std::string value) {
  if (!matches(target)) {
    return false;
  }
  auto node = findMutable(target.id);
  const auto &state = *stateOf<TextState>(*node);
  dropCapture();
  return FieldControl::replace(*this, *node, std::min(state.caret, state.anchor),
                               std::max(state.caret, state.anchor), std::move(value),
                               TextEdit::None);
}
bool Tree::text(std::string value) {
  // An open overlay takes the keys, typing included.
  if (!overlay_.empty() || value.empty()) {
    return false;
  }
  auto target = textTarget();
  if (!target) {
    // Typing at a control that is not a field, as a table finds a row by its name.
    auto *focused = active_ ? findMutable(focus_) : nullptr;
    return focused && enabled(focused->element) &&
           focused->element.control->text(*this, *focused, value);
  }
  auto node = findMutable(target->id);
  const auto &state = *stateOf<TextState>(*node);
  dropCapture();
  return FieldControl::replace(*this, *node, std::min(state.caret, state.anchor),
                               std::max(state.caret, state.anchor), std::move(value),
                               TextEdit::Insert);
}
Element field(std::string key, std::string name, Binding<std::string> value, FieldOptions options) {
  Element result;
  result.key = std::move(key);
  result.control = std::make_shared<const FieldControl>(std::move(value), options);
  result.label = std::move(name);
  return result;
}
} // namespace desktop::ui
