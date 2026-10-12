#include <algorithm>
#include <cmath>
#include <ui/control.h>
#include <ui/paint.h>
#include <window/geometry.h>

// The combo box: a field showing a binding's value, whose list of choices drops below it as the
// tree's overlay, or into a popup a ControlPopup hosts. See library/ui/README.md#checkboxes-and-
// radio-groups for how it is operated.
namespace desktop::ui {
namespace {
SkRect rect(Rect r) { return SkRect::MakeXYWH(r.x, r.y, r.width, r.height); }

struct ComboState : ControlState {
  size_t highlight = 0; // the row Enter would choose
  size_t first = 0;     // the first choice the list shows
  // A press on the list's scroll bar: which part it holds, how far along the thumb it took hold,
  // and whether the held arrow is under the pointer.
  ScrollPart part = ScrollPart::None;
  float grab = 0;
  bool sunk = false;
  bool pointed = false; // the pointer is on the list's bar
};

class ComboControl : public Control {
public:
  ComboControl(std::vector<std::string> choices, Binding<std::string> value)
      : choices_(std::move(choices)), value_(std::move(value)) {}
  Role role() const override { return Role::ComboBox; }
  bool enabled(const Element &e) const override {
    return e.enabled && value_.valid() && !choices_.empty();
  }
  std::unique_ptr<ControlState> created(const Node &) const override {
    return std::make_unique<ComboState>();
  }
  void updated(Tree &tree, Node &node, const Element &) const override {
    if (tree.overlay() != node.element.id) {
      return;
    }
    if (!enabled(node.element)) {
      tree.closeOverlay();
    } else {
      auto &state = *stateOf<ComboState>(node);
      state.highlight = std::min(state.highlight, of(node).choices_.size() - 1);
    }
  }

  // Its choice and choices, and whether its list is open.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    const auto &e = node.element;
    result.value = value_.get();
    result.options = choices_;
    result.expanded = tree.overlay() == e.id;
    if (result.focusable) {
      result.actions = {Act::Focus, Act::Activate, result.expanded ? Act::Collapse : Act::Expand};
    }
    return result;
  }
  // Activate and Expand open its list, and Collapse closes it without choosing.
  bool act(Tree &tree, Node &node, Act act) const override {
    bool opened = tree.overlay() == node.element.id;
    if (!enabled(node.element)) {
      return false;
    }
    if ((act == Act::Activate || act == Act::Expand) && !opened) {
      return open(tree, node);
    }
    return act == Act::Collapse && opened && tree.closeOverlay();
  }

  // Its widest choice with room for its text inset, its drop button and its ring, at least 72,
  // once there is a text measure.
  Size measure(const Tree &tree, const Node &node, Constraints) const override {
    const auto &measure = tree.measurer();
    if (!measure) {
      return {0, 22};
    }
    float widest = 0;
    for (const auto &choice : of(node).choices_) {
      widest = std::max(widest, measure(choice));
    }
    // 4 before the text, 4 between it and the 11-unit button, and the 2-unit ring after it.
    return {std::max(72.0f, std::ceil(widest) + 4 + 4 + 11 + 2), 22};
  }

  // Office 2000's: the field's two-unit ring of face, which sinks under the pointer, with focus or
  // while the list is open; and an 11 x 18 drop button flush inside it, whose one-unit edge is the
  // field's white at rest, raises under the pointer and sinks while the list is open.
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    const auto &e = node.element;
    const auto b = node.bounds;
    const auto &colors = p.colors;
    bool open = tree.overlay() == e.id;
    p.box(b, colors.face);
    p.box(inset(b, 2), colors.window);
    if (shown.pointed || shown.focused || open) {
      p.sink(b);
    }
    Rect drop{b.x + b.width - 2 - 11, b.y + 2, 11, std::max(0.0f, b.height - 4)};
    p.box(drop, colors.face);
    if (open) {
      p.sink(drop);
    } else if (shown.pointed) {
      p.raise(drop);
    } else {
      p.ring(drop, colors.window, colors.window);
    }
    float press = open ? 1 : 0;
    p.dropArrow(drop.x + 2 + press, drop.y + std::floor((drop.height - 4) / 2) + press,
                shown.available ? colors.text : colors.grayText);

    // The value starts 4 in. With focus and the list closed it is highlighted, as a Windows
    // drop-down list's is, so the box reads as focused without a dotted rectangle.
    SkAutoCanvasRestore valueRestore(&p.canvas, true);
    p.canvas.clipRect(rect({b.x + 2, b.y + 2, std::max(0.0f, drop.x - b.x - 2), b.height - 4}));
    auto value = value_.get();
    auto ink = shown.available ? colors.text : colors.grayText;
    if (shown.focused && !open && shown.available) {
      p.box({b.x + 3, b.y + 3, std::min(p.width(value) + 2, drop.x - b.x - 4), 16},
            colors.selection);
      ink = colors.selectionText;
    }
    p.text(value, b.x + 4, b.y, b.height, ink);
  }

  // On a closed box, Space opens the list and the arrows, Home and End choose at once.
  bool key(Tree &tree, Node &node, const KeyPress &press) const override {
    if (press.control) {
      return false;
    }
    const auto &choices = of(node).choices_;
    auto found = std::find(choices.begin(), choices.end(), of(node).value_.get());
    size_t at = static_cast<size_t>(found - choices.begin());
    bool chosen = found != choices.end();
    switch (press.key) {
    case Key::Space:
      return !press.repeat && open(tree, node);
    case Key::Up:
      return chosen && at > 0 && choose(tree, node, at - 1);
    case Key::Down:
      return (!chosen || at + 1 < choices.size()) && choose(tree, node, chosen ? at + 1 : 0);
    case Key::Home:
      return choose(tree, node, 0);
    case Key::End:
      return choose(tree, node, choices.size() - 1);
    default:
      return false;
    }
  }
  Grip press(Tree &tree, Node &node, const PointerPress &) const override {
    open(tree, node);
    return Grip::Taken;
  }

  // An open list's: a one-unit rule in the text color around 18-unit rows, the highlighted one in
  // the selection colors, drawn over everything else unless a popup hosts it.
  void paintOverlay(Painter &p, const Tree &tree, const Node &node) const override {
    if (!tree.listInPopup()) {
      drawList(p, tree, node, false);
    }
  }
  bool overlayKey(Tree &tree, Node &node, const KeyPress &press) const override {
    if (press.control || (press.repeat && (press.key == Key::Enter || press.key == Key::Space))) {
      return false;
    }
    auto &state = *stateOf<ComboState>(node);
    const size_t count = of(node).choices_.size();
    const auto shown = list(tree, node);
    const size_t page = shown.count > 1 ? shown.count - 1 : 1;
    auto &highlight = state.highlight;
    switch (press.key) {
    case Key::Up:
      highlight -= highlight > 0 ? 1 : 0;
      break;
    case Key::Down:
      highlight += highlight + 1 < count ? 1 : 0;
      break;
    case Key::PageUp:
      highlight -= std::min(highlight, page);
      break;
    case Key::PageDown:
      highlight = std::min(count - 1, highlight + page);
      break;
    case Key::Home:
      highlight = 0;
      break;
    case Key::End:
      highlight = count - 1;
      break;
    case Key::Enter:
    case Key::Space:
      return choose(tree, node, highlight);
    case Key::Escape:
      return tree.closeOverlay();
    case Key::Tab:
      tree.closeOverlay();
      return false;
    default:
      return false;
    }
    reveal(tree, node);
    return true;
  }

  // A press on the list is chosen by its release, a press on its bar scrolls it, and a press
  // anywhere else, the box included, only closes it.
  bool overlayPress(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<ComboState>(node);
    auto shown = list(tree, node);
    if (shown.bar.shown && shown.bar.bar.contains(x, y)) {
      state.part = shown.bar.at(x, y);
      if (state.part == ScrollPart::Thumb) {
        state.grab = y - shown.bar.thumb.y;
        state.first = shown.first;
      } else {
        state.sunk = state.part == ScrollPart::Up || state.part == ScrollPart::Down;
        step(tree, node);
      }
      return true;
    }
    if (shown.shown && shown.list.contains(x, y)) {
      return true;
    }
    tree.closeOverlay();
    return true;
  }
  bool overlayHover(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<ComboState>(node);
    auto shown = list(tree, node);
    bool sunk = state.part != ScrollPart::None && arrowSunk(tree, node, shown);
    bool sunkChanged = sunk != state.sunk;
    state.sunk = sunk;

    // A dragged thumb moves the rows a whole row at a time, keeping the point it was taken by
    // under the pointer.
    if (state.part == ScrollPart::Thumb) {
      float travel = shown.bar.channel.height - shown.bar.thumb.height;
      if (travel > 0) {
        float along = std::clamp(y - state.grab - shown.bar.channel.y, 0.0f, travel);
        auto hidden = static_cast<float>(of(node).choices_.size() - shown.count);
        state.first = static_cast<size_t>(std::lround(along / travel * hidden));
      }
      return true;
    }

    // The row under the pointer is the highlighted one.
    bool listChanged = false;
    for (size_t row = 0; row < shown.count; ++row) {
      if (shown.row(row).contains(x, y) && state.highlight != shown.first + row) {
        state.highlight = shown.first + row;
        state.first = shown.first;
        listChanged = true;
      }
    }
    bool pointed = shown.bar.shown && shown.bar.bar.contains(x, y);
    bool barChanged = pointed != state.pointed;
    state.pointed = pointed;

    // The list covers what is under it and a press anywhere else only closes it, so only the box
    // can be hovered.
    bool over = node.clip.contains(x, y) && enabled(node.element);
    return tree.hoverOn(over ? node.element.id : Id{}) || barChanged || listChanged || sunkChanged;
  }
  // Letting go of the bar ends its hold. A release on a row chooses it, including one ending a drag
  // from the box, as in Windows; anywhere else leaves the list open.
  bool overlayRelease(Tree &tree, Node &node, float x, float y) const override {
    auto &state = *stateOf<ComboState>(node);
    if (state.part != ScrollPart::None) {
      state.part = ScrollPart::None;
      state.sunk = false;
      return true;
    }
    auto shown = list(tree, node);
    for (size_t row = 0; row < shown.count; ++row) {
      if (shown.row(row).contains(x, y)) {
        return choose(tree, node, shown.first + row);
      }
    }
    return false;
  }
  // Over the list, the wheel scrolls its rows, a row for each row's height.
  std::optional<bool> overlayWheel(Tree &tree, Node &node, float x, float y,
                                   float distance) const override {
    auto shown = list(tree, node);
    if (!shown.shown || !shown.list.contains(x, y)) {
      return {};
    }
    auto &state = *stateOf<ComboState>(node);
    auto rows = tree.wheelSteps(node.element.id, distance, DropDown::kRow);
    auto limit = static_cast<long>(of(node).choices_.size() - shown.count);
    state.first = static_cast<size_t>(std::clamp(static_cast<long>(shown.first) + rows, 0L, limit));
    return rows != 0;
  }
  bool overlayHolds(const Tree &tree, const Node &) const override { return tree.listInPopup(); }
  bool overlayLeave(Tree &, Node &node) const override {
    return std::exchange(stateOf<ComboState>(node)->pointed, false);
  }
  bool repeating(const Tree &, const Node &node) const override {
    auto part = stateOf<ComboState>(node)->part;
    return part != ScrollPart::None && part != ScrollPart::Thumb;
  }
  // A held arrow moves while the pointer is on it, and the channel while the pointer is in it on
  // the side of the thumb the press was.
  bool repeat(Tree &tree, Node &node) const override {
    auto &state = *stateOf<ComboState>(node);
    auto shown = list(tree, node);
    if (state.part == ScrollPart::Up || state.part == ScrollPart::Down) {
      return arrowSunk(tree, node, shown) && step(tree, node);
    }
    return shown.bar.channel.contains(tree.pointerX(), tree.pointerY()) &&
           shown.bar.at(tree.pointerX(), tree.pointerY()) == state.part && step(tree, node);
  }
  void closed(Tree &, Node &node) const override {
    auto &state = *stateOf<ComboState>(node);
    state.part = ScrollPart::None;
    state.sunk = state.pointed = false;
  }

  // The open list: below the box inline, or filling a hosted popup's viewport.
  static DropDown list(const Tree &tree, const Node &node) {
    DropDown result;
    const auto *state = stateOf<ComboState>(node);
    bool hosted = tree.listInPopup();
    auto area = tree.listArea();
    if (!state || tree.overlay() != node.element.id || of(node).choices_.empty() ||
        (hosted && (area.width <= 0 || area.height <= 0))) {
      return result;
    }
    const auto &b = node.bounds;
    const size_t total = of(node).choices_.size();
    const float top = hosted ? area.y : b.y + b.height;
    const float room = hosted ? area.height - 2 : tree.area().height - top - 2;
    const size_t fits = room >= DropDown::kRow ? static_cast<size_t>(room / DropDown::kRow) : 1;
    result.count = std::min(total, fits);
    result.first = std::min(state->first, total - result.count);
    result.list = {hosted ? area.x : b.x, top, hosted ? area.width : b.width,
                   hosted ? area.height : static_cast<float>(result.count) * DropDown::kRow + 2};
    result.bar = ScrollBar::in(
        {result.list.x + 1, result.list.y + 1, result.list.width - 2, result.list.height - 2},
        static_cast<float>(total) * DropDown::kRow,
        static_cast<float>(result.first) * DropDown::kRow);
    result.shown = true;
    return result;
  }

  // Scrolls the list the least that shows the highlighted row.
  static void reveal(const Tree &tree, Node &node) {
    auto &state = *stateOf<ComboState>(node);
    auto shown = list(tree, node);
    if (!shown.shown) {
      return;
    }
    if (state.highlight < shown.first) {
      state.first = state.highlight;
    } else if (state.highlight >= shown.first + shown.count) {
      state.first = state.highlight + 1 - shown.count;
    } else {
      state.first = shown.first;
    }
  }

  static void drawList(Painter &p, const Tree &tree, const Node &node, bool local) {
    auto shown = list(tree, node);
    if (!shown.shown) {
      return;
    }
    const auto &state = *stateOf<ComboState>(node);
    if (local) {
      float x = shown.list.x, y = shown.list.y;
      shown.list.x = shown.list.y = 0;
      for (auto *part :
           {&shown.bar.bar, &shown.bar.up, &shown.bar.down, &shown.bar.channel, &shown.bar.thumb}) {
        part->x -= x;
        part->y -= y;
      }
    }
    const auto &colors = p.colors;
    const auto &choices = of(node).choices_;
    p.box(shown.list, colors.window);
    p.ring(shown.list, colors.text, colors.text);
    for (size_t row = 0; row < shown.count; ++row) {
      auto where = shown.row(row);
      auto index = shown.first + row;
      bool lit = index == state.highlight;
      if (lit) {
        p.box(where, colors.selection);
      }
      SkAutoCanvasRestore rowRestore(&p.canvas, true);
      p.canvas.clipRect(rect(where));
      p.text(choices[index], where.x + 3, where.y, where.height,
             lit ? colors.selectionText : colors.text);
    }
    p.scrollBar(shown.bar, state.pointed, state.part, state.sunk);
  }

  static size_t choices(const Node &node) { return of(node).choices_.size(); }

private:
  // The combo box a node with combo state declares.
  static const ComboControl &of(const Node &node) {
    return static_cast<const ComboControl &>(*node.element.control);
  }
  static Rect inset(Rect r, float by) {
    return {r.x + by, r.y + by, std::max(0.0f, r.width - 2 * by),
            std::max(0.0f, r.height - 2 * by)};
  }
  static bool arrowSunk(const Tree &tree, const Node &node, const DropDown &shown) {
    auto part = stateOf<ComboState>(node)->part;
    if (part != ScrollPart::Up && part != ScrollPart::Down) {
      return false;
    }
    return (part == ScrollPart::Up ? shown.bar.up : shown.bar.down)
        .contains(tree.pointerX(), tree.pointerY());
  }
  bool open(Tree &tree, Node &node) const {
    const auto &choices = of(node).choices_;
    if (choices.empty()) {
      return false;
    }
    auto &state = *stateOf<ComboState>(node);
    tree.focusOn(node.element.id);
    tree.openOverlay(node.element.id);
    if (tree.hovered() != node.element.id) {
      tree.hoverOn({});
    }
    auto found = std::find(choices.begin(), choices.end(), of(node).value_.get());
    state.highlight = found == choices.end() ? 0 : static_cast<size_t>(found - choices.begin());
    state.first = state.highlight;
    reveal(tree, node);
    return true;
  }
  // Sets the box to a choice and closes its list. The action runs only if the value changed, and
  // runs last, since it may replace the tree.
  bool choose(Tree &tree, Node &node, size_t index) const {
    const auto &e = node.element;
    if (index >= choices_.size()) {
      return false;
    }
    bool changed = value_.get() != choices_[index];
    auto action = e.action;
    value_.set(choices_[index]);
    if (tree.overlay() == e.id) {
      tree.closeOverlay();
    }
    if (changed) {
      action.invoke();
    }
    return true;
  }
  // Moves the list a row or a page for its held arrow or channel. False at either end.
  bool step(Tree &tree, Node &node) const {
    auto &state = *stateOf<ComboState>(node);
    bool up = state.part == ScrollPart::Up || state.part == ScrollPart::PageUp;
    bool page = state.part == ScrollPart::PageUp || state.part == ScrollPart::PageDown;
    auto shown = list(tree, node);
    const size_t limit = of(node).choices_.size() - shown.count;
    const size_t by = !page ? 1 : shown.count > 1 ? shown.count - 1 : 1;
    state.first = up ? shown.first - std::min(shown.first, by) : std::min(limit, shown.first + by);
    return state.first != shown.first;
  }

  std::vector<std::string> choices_;
  Binding<std::string> value_;
};

const Node *openList(const Tree &tree) {
  const auto *node = tree.overlay().empty() ? nullptr : tree.find(tree.overlay());
  return node && stateOf<ComboState>(*node) ? node : nullptr;
}
} // namespace

const Id &ComboBox::opened(const Tree &tree) {
  static const Id none;
  return openList(tree) ? tree.overlay() : none;
}
size_t ComboBox::highlighted(const Tree &tree) {
  const auto *node = openList(tree);
  return node ? stateOf<ComboState>(*node)->highlight : 0;
}
size_t ComboBox::count(const Tree &tree) {
  const auto *node = openList(tree);
  return node ? ComboControl::choices(*node) : 0;
}
ScrollPart ComboBox::barPart(const Tree &tree) {
  const auto *node = openList(tree);
  return node ? stateOf<ComboState>(*node)->part : ScrollPart::None;
}
bool ComboBox::barPointed(const Tree &tree) {
  const auto *node = openList(tree);
  return node && stateOf<ComboState>(*node)->pointed;
}
DropDown ComboBox::list(const Tree &tree) {
  const auto *node = openList(tree);
  return node ? ComboControl::list(tree, *node) : DropDown{};
}

// Reveals the highlighted row in the viewport a popup host grants.
void Tree::listViewport(Rect area) {
  listArea_ = area;
  if (auto *node = overlay_.empty() ? nullptr : findMutable(overlay_);
      node && stateOf<ComboState>(*node)) {
    ComboControl::reveal(*this, *node);
  }
}

bool paintDropDown(SkCanvas &canvas, const Tree &tree, Faces &faces, const Pictures &pictures,
                   const Colors &colors) {
  const auto *node = openList(tree);
  float scale = static_cast<float>(faces.scale()) / window::kUnitScale;
  if (!node || !ComboControl::list(tree, *node).shown || scale <= 0) {
    return false;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clear(drawing::opaque(colors.window));
  canvas.scale(scale, scale);
  Painter painter(canvas, faces, pictures, colors);
  ComboControl::drawList(painter, tree, *node, true);
  return faces.text().valid();
}

Element comboBox(Id id, std::vector<std::string> choices, Binding<std::string> value,
                 Action changed) {
  Element result;
  result.id = std::move(id);
  result.control = std::make_shared<const ComboControl>(std::move(choices), std::move(value));
  result.action = std::move(changed);
  return result;
}
} // namespace desktop::ui
