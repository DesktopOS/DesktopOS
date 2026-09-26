#include <algorithm>
#include <cmath>
#include <icons/cursors.h>
#include <ui/controls.h>
#include <unordered_map>
#include <unordered_set>

namespace desktop::ui {
Element column(Id id, std::vector<Element> children) {
  Element result;
  result.id = std::move(id);
  result.role = Role::Column;
  result.children = std::move(children);
  return result;
}
Element row(Id id, std::vector<Element> children) {
  auto result = column(std::move(id), std::move(children));
  result.role = Role::Row;
  return result;
}
Element scroll(Id id, std::vector<Element> children, float height) {
  auto result = column(std::move(id), std::move(children));
  result.role = Role::Scroll;
  result.height = height;
  return result;
}
Element label(Id id, std::string text) {
  Element result;
  result.id = std::move(id);
  result.label = std::move(text);
  return result;
}
Element field(Id id, std::string name, Binding<std::string> value, bool compact) {
  auto result = label(std::move(id), std::move(name));
  result.role = Role::TextField;
  result.text = std::move(value);
  result.compact = compact;
  return result;
}
Element button(Id id, std::string name, Action action, bool available) {
  auto result = label(std::move(id), std::move(name));
  result.role = Role::Button;
  result.action = std::move(action);
  result.enabled = available;
  return result;
}
Element checkbox(Id id, std::string name, Binding<bool> value) {
  auto result = label(std::move(id), std::move(name));
  result.role = Role::Checkbox;
  result.checked = std::move(value);
  return result;
}
Element icon(Id id, Icon glyph, std::string name, Action action, float value) {
  auto result = label(std::move(id), std::move(name));
  result.role = Role::Icon;
  result.icon = glyph;
  result.action = std::move(action);
  result.value = value;
  result.width = 32;
  return result;
}
Element spacer(Id id) { return label(std::move(id), {}); }
bool Rect::contains(float px, float py) const {
  return px >= x && py >= y && px < x + width && py < y + height;
}
bool enabled(const Element &e) {
  if (!e.enabled) {
    return false;
  }
  switch (e.role) {
  case Role::TextField:
    return e.text.valid();
  case Role::Checkbox:
    return e.checked.valid();
  case Role::Button:
  case Role::Icon:
    return e.action.valid();
  default:
    return false;
  }
}
namespace {
constexpr float kGap = 8;
Rect intersect(Rect a, Rect b) {
  float x = std::max(a.x, b.x), y = std::max(a.y, b.y);
  return {x, y, std::max(0.0f, std::min(a.x + a.width, b.x + b.width) - x),
          std::max(0.0f, std::min(a.y + a.height, b.y + b.height) - y)};
}
template <typename F> void visit(Node &node, F &&fn) {
  fn(node);
  for (auto &child : node.children) {
    visit(child, fn);
  }
}
float measure(const Node &node) {
  switch (node.element.role) {
  case Role::Label:
    return 24;
  case Role::TextField:
    return node.element.compact ? 32 : 60;
  case Role::Button:
  case Role::Checkbox:
  case Role::Icon:
    return 32;
  case Role::Scroll:
    return node.element.height > 0 ? node.element.height : 240;
  case Role::Row: {
    float height = 0;
    for (const auto &child : node.children) {
      height = std::max(height, measure(child));
    }
    return height;
  }
  case Role::Column: {
    float height = 0;
    for (const auto &child : node.children) {
      height += measure(child) + kGap;
    }
    return std::max(0.0f, height - kGap);
  }
  }
  return 0;
}
void arrange(Node &node, Rect bounds, Rect clip) {
  node.bounds = bounds;
  node.clip = intersect(bounds, clip);
  if (node.children.empty()) {
    node.contentHeight = 0;
    node.offset = 0;
    return;
  }
  node.contentHeight = 0;
  if (node.element.role == Role::Row) {
    float available = std::max(0.0f, bounds.width - kGap * (node.children.size() - 1));
    float fixed = 0;
    size_t flexible = 0;
    for (const auto &child : node.children) {
      fixed += child.element.width;
      flexible += child.element.width == 0;
    }
    float share = flexible ? std::max(0.0f, available - fixed) / flexible : 0;
    float x = bounds.x;
    for (auto &child : node.children) {
      float width = child.element.width
                        ? child.element.width * (fixed > available ? available / fixed : 1)
                        : share;
      arrange(child, {x, bounds.y, width, bounds.height}, node.clip);
      x += width + kGap;
    }
    node.offset = 0;
    return;
  }
  for (const auto &child : node.children) {
    node.contentHeight += measure(child) + kGap;
  }
  node.contentHeight -= kGap;
  bool scrollable = node.element.role == Role::Scroll;
  node.offset =
      scrollable ? std::clamp(node.offset, 0.0f, std::max(0.0f, node.contentHeight - bounds.height))
                 : 0;
  float y = bounds.y - node.offset;
  float width = std::max(0.0f, bounds.width - (scrollable ? 12 : 0));
  for (auto &child : node.children) {
    float height = measure(child);
    arrange(child, {bounds.x, y, width, height}, node.clip);
    y += height + kGap;
  }
}
template <typename N> N *lookup(N &node, const Id &id) {
  if (node.element.id == id) {
    return &node;
  }
  for (auto &child : node.children) {
    if (auto found = lookup(child, id)) {
      return found;
    }
  }
  return nullptr;
}
Node *hit(Node &node, float x, float y, bool scrolling) {
  if (!node.clip.contains(x, y)) {
    return nullptr;
  }
  for (auto &child : node.children) {
    if (auto found = hit(child, x, y, scrolling)) {
      return found;
    }
  }
  return (scrolling ? node.element.role == Role::Scroll : enabled(node.element)) ? &node : nullptr;
}
// What pressing Space on a control, or releasing the pointer on it, does. The action is copied
// before it runs, since it may replace the tree and the node with it.
void activate(Node &node) {
  auto action = node.element.action;
  if (node.element.role == Role::Checkbox) {
    node.element.checked.set(!node.element.checked.get());
  }
  action.invoke();
}
bool path(Node &node, const Id &id, std::vector<Node *> &parents) {
  parents.push_back(&node);
  if (node.element.id == id) {
    return true;
  }
  for (auto &child : node.children) {
    if (path(child, id, parents)) {
      return true;
    }
  }
  parents.pop_back();
  return false;
}
} // namespace

bool Tree::update(Element root) {
  std::unordered_set<Id> ids;
  auto validate = [&](auto &&self, const Element &e) -> bool {
    if (e.id.empty() || !ids.insert(e.id).second || !std::isfinite(e.height) || e.height < 0 ||
        !std::isfinite(e.width) || e.width < 0) {
      return false;
    }
    if (!e.children.empty() && e.role != Role::Row && e.role != Role::Column &&
        e.role != Role::Scroll) {
      return false;
    }
    for (const auto &child : e.children) {
      if (!self(self, child)) {
        return false;
      }
    }
    return true;
  };
  if (!validate(validate, root)) {
    return false;
  }
  struct Kept {
    Role role;
    size_t caret;
    float offset;
  };
  std::unordered_map<Id, Kept> kept;
  visit(root_,
        [&](Node &n) { kept.emplace(n.element.id, Kept{n.element.role, n.caret, n.offset}); });
  auto build = [&](auto &&self, Element e) -> Node {
    Node node;
    auto children = std::move(e.children);
    e.children.clear();
    node.element = std::move(e);
    auto previous = kept.find(node.element.id);
    if (previous != kept.end() && previous->second.role == node.element.role) {
      node.caret = previous->second.caret;
      node.offset = previous->second.offset;
    } else {
      node.caret = node.element.text.get().size();
    }
    node.caret = std::min(node.caret, node.element.text.get().size());
    for (auto &child : children) {
      node.children.push_back(self(self, std::move(child)));
    }
    return node;
  };
  auto previous = kept.find(focus_);
  root_ = build(build, std::move(root));
  auto focused = findMutable(focus_);
  if (!focused || !enabled(focused->element) || previous == kept.end() ||
      previous->second.role != focused->element.role) {
    focus_.clear();
  }
  auto pointed = findMutable(hovered_);
  if (!pointed || !enabled(pointed->element)) {
    hovered_.clear();
  }
  auto held = findMutable(pressed_);
  if (!held || !enabled(held->element)) {
    cancel();
  }
  layout(width_, height_, padding_);
  return true;
}
void Tree::layout(float width, float height, float padding) {
  padding_ = std::max(0.0f, padding);
  width_ = std::max(0.0f, width);
  height_ = std::max(0.0f, height);
  Rect bounds{padding_, padding_, std::max(0.0f, width_ - 2 * padding_),
              std::max(0.0f, height_ - 2 * padding_)};
  arrange(root_, bounds, bounds);
}
Node *Tree::findMutable(const Id &id) { return lookup(root_, id); }
const Node *Tree::find(const Id &id) const { return lookup(root_, id); }
void Tree::revealFocus() {
  std::vector<Node *> parents;
  if (focus_.empty() || !path(root_, focus_, parents)) {
    return;
  }
  for (size_t i = parents.size(); i > 1; --i) {
    auto &parent = *parents[i - 2];
    if (parent.element.role != Role::Scroll) {
      continue;
    }
    auto focused = findMutable(focus_);
    auto visible = intersect(focused->bounds, parents[i - 1]->bounds);
    float delta =
        visible.y < parent.bounds.y
            ? visible.y - parent.bounds.y
            : std::max(0.0f, visible.y + visible.height - parent.bounds.y - parent.bounds.height);
    parent.offset += delta;
    layout(width_, height_, padding_);
  }
}
void Tree::focusWindow(bool focused) { active_ = focused; }
bool Tree::key(Key key, bool reverse, bool repeat) {
  if (!active_) {
    return false;
  }
  // Any other key abandons a Space hold, so its release does not act on a control the user has
  // moved on from.
  if (pressedByKey_ && key != Key::Space) {
    cancel();
  }
  if (key == Key::Tab) {
    std::vector<Id> order;
    visit(root_, [&](Node &n) {
      if (enabled(n.element)) {
        order.push_back(n.element.id);
      }
    });
    if (order.empty()) {
      return false;
    }
    auto found = std::find(order.begin(), order.end(), focus_);
    size_t index =
        found == order.end()
            ? (reverse ? order.size() - 1 : 0)
            : (size_t(found - order.begin()) + (reverse ? order.size() - 1 : 1)) % order.size();
    focus_ = order[index];
    revealFocus();
    return true;
  }
  auto node = findMutable(focus_);
  if (!node || !enabled(node->element)) {
    return false;
  }
  auto role = node->element.role;
  if ((key == Key::Space || key == Key::Enter) && role != Role::TextField) {
    if (repeat) {
      return false;
    }
    if (key == Key::Space) {
      pressed_ = node->element.id;
      pressedByKey_ = true;
      return true;
    }
    activate(*node);
    return true;
  }
  if (key == Key::Up || key == Key::Down || key == Key::PageUp || key == Key::PageDown) {
    std::vector<Node *> parents;
    path(root_, focus_, parents);
    for (auto it = parents.rbegin(); it != parents.rend(); ++it) {
      if ((*it)->element.role != Role::Scroll) {
        continue;
      }
      float distance = key == Key::PageUp || key == Key::PageDown ? (*it)->bounds.height : 40;
      (*it)->offset += key == Key::Up || key == Key::PageUp ? -distance : distance;
      layout(width_, height_, padding_);
      return true;
    }
  }
  if (role != Role::TextField) {
    return false;
  }
  auto value = node->element.text.get();
  auto &caret = node->caret;
  caret = std::min(caret, value.size());
  switch (key) {
  case Key::Left:
    if (caret) {
      --caret;
    }
    break;
  case Key::Right:
    caret = std::min(caret + 1, value.size());
    break;
  case Key::Home:
    caret = 0;
    break;
  case Key::End:
    caret = value.size();
    break;
  case Key::Backspace:
    if (caret) {
      value.erase(--caret, 1);
    }
    break;
  case Key::Delete:
    if (caret < value.size()) {
      value.erase(caret, 1);
    }
    break;
  default:
    return false;
  }
  node->element.text.set(std::move(value));
  return true;
}
bool Tree::keyUp(Key key) {
  if (key != Key::Space || !pressedByKey_) {
    return false;
  }
  auto held = std::move(pressed_);
  pressed_.clear();
  pressedByKey_ = false;
  auto node = findMutable(held);
  if (node && enabled(node->element) && focus_ == held) {
    activate(*node);
  }
  return true;
}
bool Tree::text(std::string value) {
  auto node = findMutable(focus_);
  if (!active_ || !node || !enabled(node->element) || node->element.role != Role::TextField ||
      value.empty() || !std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return c >= 32 && c <= 126;
      })) {
    return false;
  }
  auto current = node->element.text.get();
  if (current.size() + value.size() > 64) {
    return false;
  }
  node->caret = std::min(node->caret, current.size());
  current.insert(node->caret, value);
  node->caret += value.size();
  node->element.text.set(std::move(current));
  return true;
}
bool Tree::press(float x, float y) {
  auto node = hit(root_, x, y, false);
  if (!node) {
    return cancel();
  }
  focus_ = node->element.id;
  if (node->element.role == Role::TextField) {
    node->caret = node->element.text.get().size();
    cancel();
  } else {
    pressed_ = node->element.id;
    pressedByKey_ = false;
    hovered_ = pressed_;
  }
  return true;
}
bool Tree::release(float x, float y) {
  if (pressed_.empty() || pressedByKey_) {
    return false;
  }
  auto held = std::move(pressed_);
  pressed_.clear();
  auto node = hit(root_, x, y, false);
  if (node && node->element.id == held) {
    activate(*node);
  }
  // Hover follows the pointer again, over whatever the action left in the tree.
  hover(x, y);
  return true;
}
bool Tree::cancel() {
  if (pressed_.empty()) {
    return false;
  }
  pressed_.clear();
  pressedByKey_ = false;
  return true;
}
bool Tree::hover(float x, float y) {
  auto node = hit(root_, x, y, false);
  auto id = node ? node->element.id : Id{};
  if (!pressed_.empty() && !pressedByKey_ && id != pressed_) {
    id.clear();
  }
  return exchangeHover(std::move(id));
}
bool Tree::unhover() {
  bool dropped = !pressedByKey_ && cancel();
  return exchangeHover({}) || dropped;
}
std::string_view Tree::cursor() const {
  const auto *pointed = hovered_.empty() ? nullptr : find(hovered_);
  return pointed && pointed->element.role == Role::TextField ? icons::cursors::kText
                                                             : icons::cursors::kArrow;
}
bool Tree::exchangeHover(Id id) {
  if (hovered_ == id) {
    return false;
  }
  hovered_ = std::move(id);
  return true;
}
bool Tree::wheel(float x, float y, float distance) {
  auto node = hit(root_, x, y, true);
  if (!node) {
    return false;
  }
  node->offset += distance;
  layout(width_, height_, padding_);
  return true;
}
} // namespace desktop::ui
