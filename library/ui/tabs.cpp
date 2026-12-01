#include <algorithm>
#include <cmath>
#include <ui/control.h>

// The tab control: a strip of tabs over the page the chosen one shows. See
// library/ui/README.md#tab-controls.
namespace desktop::ui {
namespace {
Rect inset(Rect r, float by) {
  return {r.x + by, r.y + by, std::max(0.0f, r.width - 2 * by), std::max(0.0f, r.height - 2 * by)};
}

class TabsControl : public Control {
public:
  TabsControl(std::vector<TabPage> pages, Binding<std::string> chosen)
      : pages_(std::move(pages)), chosen_(std::move(chosen)) {}
  Role role() const override { return Role::Tabs; }
  bool enabled(const Element &e) const override {
    return e.enabled && chosen_.valid() && !pages_.empty();
  }
  // Keys unique and present, and the page's content its one child.
  bool valid(const Element &element, std::span<const Element *const>) const override {
    for (size_t i = 0; i < pages_.size(); ++i) {
      if (pages_[i].key.empty()) {
        return false;
      }
      for (size_t j = 0; j < i; ++j) {
        if (pages_[j].key == pages_[i].key) {
          return false;
        }
      }
    }
    return element.children.size() == 1;
  }
  bool accepts(const Element &child) const override {
    auto role = child.role();
    return role != Role::Menu && role != Role::MenuItem && role != Role::Separator;
  }
  // Only the tabs take presses; the page's are its content's.
  bool hits(const Tree &tree, const Node &node, float x, float y) const override {
    return TabStrip::of(tree, node).at(x, y).has_value();
  }

  // No natural width; as tall as the strip, the page's edges and margins, and the content at the
  // width the page gives it.
  Size measure(const Tree &tree, const Node &node, Constraints constraints) const override {
    float around = 2 + 2 * TabStrip::kMargin;
    float height = 0;
    if (!node.children.empty()) {
      float width = std::isfinite(constraints.maxWidth)
                        ? std::max(0.0f, constraints.maxWidth - around)
                        : 0.0f;
      height = tree.preferred(node.children.front(), width).height;
    }
    return {0, TabStrip::kStrip + tree.textGrowth() - 1 + around + height};
  }
  void arrange(Tree &tree, Node &node) const override {
    if (node.children.empty()) {
      return;
    }
    auto strip = TabStrip::of(tree, node);
    tree.place(node.children.front(), strip.content, node.clip);
  }

  // The page in a raised edge, the tabs behind the chosen one raised along their tops and sides,
  // each with a corner cut from its top, and the chosen one standing 2 units taller and wider,
  // open to the page below it. Focus (Painter::focus) is inside the chosen tab.
  void paint(Painter &p, const Tree &tree, const Node &node, const Shown &shown) const override {
    const auto &colors = p.colors;
    auto strip = TabStrip::of(tree, node);
    p.raise(strip.page);
    for (size_t i = 0; i < strip.tabs.size(); ++i) {
      if (i != strip.chosen) {
        tab(p, strip.tabs[i], pages_[i].title, false, shown.available);
      }
    }
    if (strip.chosen < strip.tabs.size()) {
      const auto chosen = strip.tabs[strip.chosen];
      // Over the page's top edge below it, so the tab opens onto the page.
      p.box(chosen, colors.face);
      tab(p, chosen, pages_[strip.chosen].title, true, shown.available);
      if (shown.focused) {
        p.focus({chosen.x + 3, chosen.y + 3, std::max(0.0f, chosen.width - 6), 15});
      }
    }
    for (const auto &child : node.children) {
      p.node(tree, child);
    }
  }

  bool key(Tree &, Node &node, const KeyPress &press) const override {
    auto at = chosenIndex();
    auto last = pages_.size() - 1;
    if (press.control) {
      bool forward = (press.key == Key::Tab && !press.shift) || press.key == Key::PageDown;
      bool backward = (press.key == Key::Tab && press.shift) || press.key == Key::PageUp;
      if (forward) {
        return choose(node, at == last ? 0 : at + 1);
      }
      if (backward) {
        return choose(node, at == 0 ? last : at - 1);
      }
      return false;
    }
    switch (press.key) {
    case Key::Left:
      return at > 0 && choose(node, at - 1);
    case Key::Right:
      return at < last && choose(node, at + 1);
    case Key::Home:
      return choose(node, 0);
    case Key::End:
      return choose(node, last);
    default:
      return false;
    }
  }
  // A press on a tab chooses it at once, as Windows does, rather than on its release.
  Grip press(Tree &tree, Node &node, const PointerPress &press) const override {
    if (auto at = TabStrip::of(tree, node).at(press.x, press.y)) {
      choose(node, *at);
    }
    return Grip::Taken;
  }

  // The chosen tab's title is its value, and the titles its options; it takes a title or a key.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    result.value = pages_.empty() ? std::string() : pages_[chosenIndex()].title;
    for (const auto &page : pages_) {
      result.options.push_back(page.title);
    }
    result.minimum = 0;
    result.maximum = pages_.empty() ? 0 : static_cast<float>(pages_.size() - 1);
    result.current = static_cast<float>(chosenIndex());
    result.settable = result.enabled;
    if (result.focusable) {
      result.actions = {Act::Focus, Act::Increment, Act::Decrement};
    }
    return result;
  }
  bool act(Tree &, Node &node, Act act) const override {
    if (!enabled(node.element)) {
      return false;
    }
    auto at = chosenIndex();
    if (act == Act::Increment) {
      return at + 1 < pages_.size() && choose(node, at + 1);
    }
    if (act == Act::Decrement) {
      return at > 0 && choose(node, at - 1);
    }
    return false;
  }
  bool set(Tree &, Node &node, std::string_view value) const override {
    for (size_t i = 0; i < pages_.size(); ++i) {
      if (pages_[i].title == value || pages_[i].key == value) {
        choose(node, i);
        return true;
      }
    }
    return false;
  }

  static const TabsControl *of(const Element &element) {
    return dynamic_cast<const TabsControl *>(element.control.get());
  }
  const std::vector<TabPage> &pages() const { return pages_; }
  // The chosen tab's index: the one the binding names, or the first.
  size_t chosenIndex() const {
    auto key = chosen_.get();
    for (size_t i = 0; i < pages_.size(); ++i) {
      if (pages_[i].key == key) {
        return i;
      }
    }
    return 0;
  }

private:
  // One tab's edges and title: a highlight up its left and along its top and a shadow down its
  // right, with the corner unit cut from each top corner, and no edge along its bottom, which is
  // the page's. The chosen tab's title sits a unit higher, as the tab stands higher.
  static void tab(Painter &p, Rect r, const std::string &title, bool chosen, bool available) {
    const auto &colors = p.colors;
    p.box({r.x, r.y + 1, 1, r.height - 1}, colors.highlight);
    p.box({r.x + 1, r.y, std::max(0.0f, r.width - 2), 1}, colors.highlight);
    p.box({r.x + r.width - 1, r.y + 1, 1, r.height - 1}, colors.raiseShadow);
    // A title is on a line the height of the tabs behind the chosen one.
    float row = chosen ? r.y + 1 : r.y;
    float line = chosen ? r.height - 3 : r.height;
    float width = p.width(title);
    float x = r.x + std::max(TabStrip::kPadding, std::round((r.width - width) / 2));
    SkAutoCanvasRestore clipped(&p.canvas, true);
    p.canvas.clipRect(SkRect::MakeXYWH(r.x + 1, r.y + 1, std::max(0.0f, r.width - 2), r.height));
    p.label(title, x, row, line, available);
  }

  // Writes the binding and runs the action, if that changes which is chosen. The action runs
  // last, since it may replace the tree.
  bool choose(Node &node, size_t index) const {
    if (index >= pages_.size() || index == chosenIndex()) {
      return false;
    }
    auto action = node.element.action;
    chosen_.set(pages_[index].key);
    action.invoke();
    return true;
  }

  std::vector<TabPage> pages_;
  Binding<std::string> chosen_;
};
} // namespace

std::optional<size_t> TabStrip::at(float x, float y) const {
  if (chosen < tabs.size() && tabs[chosen].contains(x, y)) {
    return chosen;
  }
  for (size_t i = 0; i < tabs.size(); ++i) {
    if (tabs[i].contains(x, y)) {
      return i;
    }
  }
  return std::nullopt;
}

// The tabs start 2 units in, so the chosen one, 2 units wider either side, can reach the edge. Each
// is as wide as its title and its padding, at least kNarrowest, all shrunk alike when they do not
// fit. The page's top edge is the strip's last row, which the tabs stand on and the chosen one
// covers.
TabStrip TabStrip::of(const Tree &tree, const Node &tabs) {
  TabStrip result;
  const auto *control = TabsControl::of(tabs.element);
  if (!control) {
    return result;
  }
  const auto b = tabs.bounds;
  const float strip = kStrip + tree.textGrowth();
  result.strip = {b.x, b.y, b.width, strip};
  result.page = {b.x, b.y + strip - 1, b.width, std::max(0.0f, b.height - strip + 1)};
  result.content = inset(result.page, 1 + kMargin);
  const auto &pages = control->pages();
  std::vector<float> widths;
  float total = 0;
  for (const auto &page : pages) {
    widths.push_back(std::max(kNarrowest, std::ceil(tree.measureText(page.title)) + 2 * kPadding));
    total += widths.back();
  }
  float room = std::max(0.0f, b.width - 4);
  float squeeze = total > room && total > 0 ? room / total : 1;
  result.chosen = control->chosenIndex();
  float x = b.x + 2;
  for (size_t i = 0; i < pages.size(); ++i) {
    float width = std::floor(widths[i] * squeeze);
    if (i == result.chosen) {
      result.tabs.push_back({x - 2, b.y, width + 4, strip});
    } else {
      result.tabs.push_back({x, b.y + 2, width, strip - 3});
    }
    x += width;
  }
  return result;
}

Element tabs(std::string key, std::vector<TabPage> pages, Binding<std::string> chosen,
             Element content, Action changed) {
  Element result;
  result.key = std::move(key);
  result.control = std::make_shared<const TabsControl>(std::move(pages), std::move(chosen));
  result.action = std::move(changed);
  result.children.push_back(std::move(content));
  return result;
}
} // namespace desktop::ui
