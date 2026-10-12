#include <algorithm>
#include <drawing/pixels.h>
#include <icons/cursors.h>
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
};

// Gives each value a field has an identity, so a clipboard edit captured for one can tell it has
// been replaced, even by an equal value. All trees share it, on the UI thread.
uint64_t nextIdentity = 1;

int wordClass(unsigned char c) {
  if (c == ' ') {
    return 0;
  }
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ? 1
                                                                                                : 2;
}
std::pair<size_t, size_t> wordRange(std::string_view value, size_t at) {
  if (value.empty()) {
    return {0, 0};
  }
  at = std::min(at, value.size() - 1);
  int kind = wordClass(value[at]);
  size_t first = at, last = at + 1;
  while (first && wordClass(value[first - 1]) == kind) {
    --first;
  }
  while (last < value.size() && wordClass(value[last]) == kind) {
    ++last;
  }
  return {first, last};
}
size_t wordLeft(std::string_view value, size_t at) {
  while (at && value[at - 1] == ' ') {
    --at;
  }
  if (at) {
    int kind = wordClass(value[at - 1]);
    while (at && wordClass(value[at - 1]) == kind) {
      --at;
    }
  }
  return at;
}
size_t wordRight(std::string_view value, size_t at) {
  if (at < value.size()) {
    int kind = wordClass(value[at]);
    while (at < value.size() && wordClass(value[at]) == kind) {
      ++at;
    }
  }
  while (at < value.size() && value[at] == ' ') {
    ++at;
  }
  return at;
}
void remember(std::vector<TextSnapshot> &history, TextSnapshot snapshot) {
  constexpr size_t kMaximumHistory = 100;
  if (history.size() == kMaximumHistory) {
    history.erase(history.begin());
  }
  history.push_back(std::move(snapshot));
}

// The 22-unit box the value is edited in: the whole field when compact, otherwise below its
// caption.
Rect fieldBox(const Node &node) {
  auto b = node.bounds;
  return {b.x, node.element.compact ? b.y : b.y + b.height - 22, b.width, 22};
}
Rect inset(Rect r, float by) {
  return {r.x + by, r.y + by, std::max(0.0f, r.width - 2 * by), std::max(0.0f, r.height - 2 * by)};
}
SkRect rect(Rect r) { return SkRect::MakeXYWH(r.x, r.y, r.width, r.height); }

class FieldControl : public Control {
public:
  Role role() const override { return Role::TextField; }
  bool enabled(const Element &e) const override { return e.enabled && e.text.valid(); }

  // A new field puts its caret at the end of its value.
  std::unique_ptr<ControlState> created(const Node &node) const override {
    auto state = std::make_unique<TextState>();
    state->caret = state->anchor = node.element.text.get().size();
    sync(*state, node.element);
    return state;
  }
  // The caret and scroll stay; the undo history stays only for the same binding, length limit and
  // masking.
  void updated(Tree &, Node &node, const Element &previous) const override {
    auto &state = *stateOf<TextState>(node);
    const auto &e = node.element;
    if (!previous.text.same(e.text) || previous.maxLength != e.maxLength ||
        previous.secret != e.secret) {
      state.editing = {};
    }
    sync(state, e);
  }
  // A compact field is its box; a captioned one is its caption, a gap and the box.
  Size measure(const Tree &, const Node &node, Constraints) const override {
    return {0, node.element.compact ? 22.0f : 18 + 4 + 22.0f};
  }
  void arranged(Tree &tree, Node &node) const override {
    sync(*stateOf<TextState>(node), node.element);
    reveal(tree, node);
  }

  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    const auto &e = node.element;
    const auto b = node.bounds;
    const auto &colors = p.colors;
    const auto &state = *stateOf<TextState>(node);
    if (!e.compact) {
      p.label(e.label, b.x, b.y, 18, true);
    }
    // 22 tall: a two-unit ring of face around the white field, so at rest no rule shows. Under the
    // pointer or with the caret, the ring's outer unit sinks.
    Rect field = fieldBox(node);
    p.box(field, colors.face);
    p.box(inset(field, 2), colors.window);
    if (shown.pointed || shown.focused) {
      p.sink(field);
    }
    SkAutoCanvasRestore fieldRestore(&p.canvas, true);
    p.canvas.clipRect(rect(inset(field, 2)));
    auto value = e.displayText();
    std::string_view shownValue(value);
    float caret = p.width(shownValue.substr(0, state.caret));
    // Text starts 4 in. An empty compact field shows its label as a grey hint.
    float x = field.x + 4 - state.offset;
    size_t first = std::min(state.caret, state.anchor), last = std::max(state.caret, state.anchor);
    Rect selection{x + p.width(shownValue.substr(0, first)), field.y + 4,
                   p.width(shownValue.substr(0, last)) - p.width(shownValue.substr(0, first)), 14};
    bool selected = first != last && tree.focus() == e.id && shown.available;
    if (selected) {
      p.box(selection, shown.focused ? colors.selection : colors.inactiveSelectionRow);
    }
    if (e.compact && value.empty()) {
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
    result.value = node.element.displayText();
    result.secret = node.element.secret;
    if (result.focusable) {
      result.actions = {Act::Focus};
    }
    return result;
  }
  bool act(Tree &, Node &, Act) const override { return false; }

  // The keys that edit and move; Up, Down and the page keys go on to the region around it.
  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    return edit(tree, node, press.key, press.shift, press.control);
  }
  void interrupted(Tree &, Node &node) const override {
    stateOf<TextState>(node)->editing.group = TextEdit::None;
  }

  // Places the caret at the nearest measured boundary; Shift extends the selection, a second click
  // selects a word and a third the whole value. The pointer is captured to drag the selection.
  Grip press(Tree &tree, Node &node, const PointerPress &press) const override {
    auto &state = *stateOf<TextState>(node);
    sync(state, node.element);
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
    sync(state, node.element);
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

  static void sync(TextState &state, const Element &e) {
    auto value = e.text.get();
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
    auto displayed = node.element.displayText();
    auto value = std::string_view(displayed);
    float visible = std::max(0.0f, fieldBox(node).width - 9);
    float caret = tree.measureText(value.substr(0, state.caret));
    state.offset =
        std::clamp(state.offset, 0.0f, std::max(0.0f, tree.measureText(value) - visible));
    state.offset = std::max(0.0f, std::clamp(state.offset, caret - visible, caret));
  }
  static size_t caretAt(const Tree &tree, const Node &node, float x) {
    const auto &state = *stateOf<TextState>(node);
    auto displayed = node.element.displayText();
    auto value = std::string_view(displayed);
    auto width = [&](size_t count) { return tree.measureText(value.substr(0, count)); };
    float along = x - fieldBox(node).x - 4 + state.offset;
    size_t first = 0, last = value.size();
    while (first < last) {
      size_t middle = first + (last - first) / 2;
      if (along < (width(middle) + width(middle + 1)) / 2) {
        last = middle;
      } else {
        first = middle + 1;
      }
    }
    return first;
  }
  // Replaces [first, last) with printable ASCII, within the length limit, grouping adjacent typing
  // and ordinary deletions into one undo step.
  static bool replace(const Tree &tree, Node &node, size_t first, size_t last, std::string value,
                      TextEdit kind) {
    if (!std::all_of(value.begin(), value.end(),
                     [](unsigned char c) { return c >= 32 && c <= 126; })) {
      return false;
    }
    auto &state = *stateOf<TextState>(node);
    auto &editing = state.editing;
    auto next = editing.value;
    next.replace(first, last - first, value);
    if (!value.empty() && next.size() > node.element.maxLength) {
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
    if (kind == TextEdit::Insert && (value.size() != 1 || first != last)) {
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
    node.element.text.set(editing.value);
    reveal(tree, node);
    return true;
  }
  static bool edit(const Tree &tree, Node &node, Key key, bool shift, bool control) {
    auto &state = *stateOf<TextState>(node);
    sync(state, node.element);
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
      node.element.text.set(editing.value);
      reveal(tree, node);
      return true;
    }
    if (key == Key::Backspace || key == Key::Delete) {
      if (first == last) {
        if (key == Key::Backspace) {
          first = control ? wordLeft(editing.value, first) : (first ? first - 1 : 0);
        } else {
          last =
              control ? wordRight(editing.value, last) : std::min(last + 1, editing.value.size());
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
                                     : (next ? next - 1 : 0);
      break;
    case Key::Right:
      next = !shift && first != last ? last
             : control               ? wordRight(editing.value, next)
                                     : std::min(next + 1, editing.value.size());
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
};

const std::shared_ptr<const FieldControl> &fieldControl() {
  static const auto made = std::make_shared<const FieldControl>();
  return made;
}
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
  FieldControl::sync(*state, node->element);
  return TextTarget{focus_,
                    state->editing.identity,
                    state->editing.revision,
                    {state->editing.value, state->caret, state->anchor},
                    node->element.secret};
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
  auto target = textTarget();
  if (!target || value.empty()) {
    return false;
  }
  auto node = findMutable(target->id);
  const auto &state = *stateOf<TextState>(*node);
  dropCapture();
  return FieldControl::replace(*this, *node, std::min(state.caret, state.anchor),
                               std::max(state.caret, state.anchor), std::move(value),
                               TextEdit::Insert);
}
// A click within the selection keeps it; elsewhere it places the caret, without starting a drag.
std::optional<TextTarget> Tree::contextText(float x, float y) {
  if (!active_ || !overlay_.empty()) {
    return {};
  }
  auto *node = findMutable(hitAt(x, y));
  auto *state = node ? stateOf<TextState>(*node) : nullptr;
  if (!state) {
    return {};
  }
  cancel();
  FieldControl::sync(*state, node->element);
  if (auto *previous = findMutable(focus_); previous && previous->element.control) {
    previous->element.control->interrupted(*this, *previous);
  }
  focus_ = node->element.id;
  state->editing.group = TextEdit::None;
  auto at = FieldControl::caretAt(*this, *node, x);
  auto first = std::min(state->caret, state->anchor);
  auto last = std::max(state->caret, state->anchor);
  auto width = [&](size_t count) {
    return measureText(std::string_view(state->editing.value).substr(0, count));
  };
  float along = x - fieldBox(*node).x - 4 + state->offset;
  if (first == last || along < width(first) || along >= width(last)) {
    state->caret = state->anchor = at;
  }
  hovered_ = focus_;
  FieldControl::reveal(*this, *node);
  return textTarget();
}

Element field(Id id, std::string name, Binding<std::string> value, bool compact) {
  auto result = label(std::move(id), std::move(name));
  result.width = content();
  result.role = Role::TextField;
  result.control = fieldControl();
  result.text = std::move(value);
  result.compact = compact;
  return result;
}
} // namespace desktop::ui
