#include <algorithm>
#include <cmath>
#include <drawing/text.h>
#include <icons/cursors.h>
#include <ranges>
#include <typeindex>
#include <ui/control.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace desktop::ui {
Popup popup(Id id, Element content, float width, float height, Action dismissed) {
  Popup made;
  made.id = std::move(id);
  made.content = std::move(content);
  made.width = width;
  made.height = height;
  made.dismissed = std::move(dismissed);
  return made;
}
Popup hud(Id id, Element content, float width, float height, HudPlace place, Action dismissed) {
  auto made = popup(std::move(id), std::move(content), width, height, std::move(dismissed));
  made.kind = PopupKind::Hud;
  made.place = place;
  return made;
}
Popup dialog(Id id, std::string title, Element content, float width, float height,
             Action dismissed) {
  auto made = popup(std::move(id), std::move(content), width, height, std::move(dismissed));
  made.kind = PopupKind::Dialog;
  made.title = std::move(title);
  return made;
}
Popup question(Id id, std::string title, std::vector<Element> parts, std::vector<Element> answers,
               Action dismissed, float width) {
  constexpr float kGap = 8;
  answers.insert(answers.begin(), spacer("gap"));
  parts.push_back(row("answer", std::move(answers)));
  auto made =
      dialog(std::move(id), std::move(title), column("asked", std::move(parts), {.gap = kGap}),
             width, 0, std::move(dismissed));
  made.fit = [width](const Room &room) {
    return Size{width, std::min(room.tall(width), room.height)};
  };
  made.focus = true;
  made.escape = true;
  return made;
}
bool Rect::contains(float px, float py) const {
  return px >= x && py >= y && px < x + width && py < y + height;
}
bool enabled(const Element &e) { return e.control && e.control->enabled(e); }
namespace {
// Whether input can move keyboard focus to it.
bool focusable(const Element &e) { return enabled(e) && e.control->focusable(); }
} // namespace
std::vector<std::string_view> wrapLines(std::string_view text, float width,
                                        const std::function<float(std::string_view)> &measure) {
  std::vector<std::string_view> lines;
  while (true) {
    auto end = text.find('\n');
    auto paragraph = text.substr(0, end);
    auto breaks = drawing::breaks(paragraph);

    // A line without the white space it breaks after.
    auto line = [&](size_t first, size_t last) {
      while (last > first && breaks.space[last - 1]) {
        --last;
      }
      return paragraph.substr(first, last - first);
    };

    // The most whole characters from `first` that fit, at least one, where not all up to `last` do.
    auto within = [&](size_t first, size_t last) {
      const auto &characters = breaks.graphemes;
      auto from = std::upper_bound(characters.begin(), characters.end(), first);
      auto to = std::lower_bound(from, characters.end(), last);
      auto fits = std::partition_point(from, to, [&](size_t at) {
        return measure(paragraph.substr(first, at - first)) <= width;
      });
      return fits != from ? *(fits - 1) : from != to ? *from : last;
    };

    // Greedily: a line runs to the furthest break where it still fits, or when nothing does, to
    // within the first word. No room at all, as before a window has its size, breaks no words.
    size_t start = 0;
    while (true) {
      auto next = std::upper_bound(breaks.lines.begin(), breaks.lines.end(), start);
      auto fits = next == breaks.lines.end() ? paragraph.size() : *next;
      if (width > 0 && measure(line(start, fits)) > width) {
        fits = within(start, fits);
      } else {
        while (next != breaks.lines.end() && ++next != breaks.lines.end() &&
               measure(line(start, *next)) <= width) {
          fits = *next;
        }
      }
      lines.push_back(line(start, fits));
      start = fits;
      if (start >= paragraph.size()) {
        break;
      }
    }
    if (end == std::string_view::npos) {
      break;
    }
    text.remove_prefix(end + 1);
  }
  return lines;
}
namespace {
using Measure = std::function<float(std::string_view)>;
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
template <typename N> N *lookup(N &node, const Id &id) {
  if (node.id == id) {
    return &node;
  }
  for (auto &child : node.children) {
    if (auto found = lookup(child, id)) {
      return found;
    }
  }
  return nullptr;
}
// Whether a node's children lie over one another (Control::overlaps), so the last is on top.
bool overlapping(const Node &node) {
  return node.element.control && node.element.control->overlaps();
}
// The innermost enabled control a point is on (Control::hits), the topmost of overlapping ones.
Node *hit(const Tree &tree, Node &node, float x, float y) {
  if (!node.clip.contains(x, y)) {
    return nullptr;
  }
  auto search = [&](auto &&children) -> Node * {
    for (auto &child : children) {
      if (auto found = hit(tree, child, x, y)) {
        return found;
      }
    }
    return nullptr;
  };
  if (auto found =
          overlapping(node) ? search(std::views::reverse(node.children)) : search(node.children)) {
    return found;
  }
  return enabled(node.element) && node.element.control->hits(tree, node, x, y) ? &node : nullptr;
}
// The nodes whose clips hold a point, from the root in, through the topmost of overlapping ones.
template <typename N> void under(N &node, float x, float y, std::vector<N *> &nodes) {
  if (!node.clip.contains(x, y)) {
    return;
  }
  nodes.push_back(&node);
  auto descend = [&](auto &&children) {
    for (auto &child : children) {
      if (child.clip.contains(x, y)) {
        under(child, x, y, nodes);
        return;
      }
    }
  };
  if (overlapping(node)) {
    descend(std::views::reverse(node.children));
  } else {
    descend(node.children);
  }
}
// How a role names the elements of it that have no key of their own: "#" and this, then their
// place among such siblings.
std::string_view roleKey(Role role) {
  switch (role) {
  case Role::Row:
    return "row";
  case Role::Column:
    return "column";
  case Role::Grid:
    return "grid";
  case Role::Scroll:
    return "scroll";
  case Role::List:
    return "list";
  case Role::Table:
    return "table";
  case Role::Label:
    return "label";
  case Role::TextField:
    return "field";
  case Role::Button:
    return "button";
  case Role::Checkbox:
    return "checkbox";
  case Role::RadioButton:
    return "radio";
  case Role::Icon:
    return "icon";
  case Role::ComboBox:
    return "combo";
  case Role::ColorPicker:
    return "color";
  case Role::Slider:
    return "slider";
  case Role::SpinBox:
    return "spin";
  case Role::Menu:
    return "menu";
  case Role::MenuItem:
    return "item";
  case Role::Separator:
    return "separator";
  case Role::StatusBar:
    return "statusbar";
  case Role::Tabs:
    return "tabs";
  case Role::Graph:
    return "graph";
  case Role::Meter:
    return "meter";
  case Role::Splitter:
    return "splitter";
  }
  return "element";
}
// An element's key: its own, or one made from its role and its place among the siblings of that
// role with none.
std::string keyOf(const Element &element, size_t place) {
  return element.key.empty() ? "#" + std::string(roleKey(element.role())) + std::to_string(place)
                             : element.key;
}
std::vector<std::string> keysOf(const std::vector<Element> &elements) {
  std::unordered_map<Role, size_t> unkeyed;
  std::vector<std::string> keys;
  keys.reserve(elements.size());
  for (const auto &element : elements) {
    keys.push_back(keyOf(element, element.key.empty() ? unkeyed[element.role()]++ : 0));
  }
  return keys;
}
Id within(const Id &parent, const std::string &key) {
  return parent.empty() ? key : parent + "/" + key;
}
template <typename N> bool path(N &node, const Id &id, std::vector<N *> &parents) {
  parents.push_back(&node);
  if (node.id == id) {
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

namespace {
bool validLength(const Length &length) {
  return std::isfinite(length.value) && length.value >= 0 && std::isfinite(length.minimum) &&
         length.minimum >= 0 && !std::isnan(length.maximum) && length.minimum <= length.maximum;
}
} // namespace

// A declaration is sound when every element has a control that accepts its children, a key of its
// own has no slash, does not look like a made one and is its siblings' only one, and its control
// finds it valid beside the earlier declarations of its type.
bool Tree::validate(const Element &e, Kinds &kinds) const {
  if (!e.control || e.key.find('/') != std::string::npos || e.key.starts_with('#') ||
      !validLength(e.width) || !validLength(e.height)) {
    return false;
  }
  const auto &control = *e.control;
  auto &earlier = kinds[std::type_index(typeid(control))];
  if (!e.control->valid(e, earlier)) {
    return false;
  }
  earlier.push_back(&e);
  std::unordered_set<std::string_view> keys;
  for (const auto &child : e.children) {
    if (!child.control || !e.control->accepts(child) ||
        (!child.key.empty() && !keys.insert(child.key).second) || !validate(child, kinds)) {
      return false;
    }
  }
  return true;
}

// A node for a declaration at `id`, keeping the state of the node the last tree had there while its
// control is of the same type, and the nodes a control that makes its children made.
Node Tree::build(Element e, Id id, Building &building) {
  Node node;
  node.id = std::move(id);
  auto children = std::move(e.children);
  e.children.clear();
  node.element = std::move(e);
  auto previous = building.kept.find(node.id);
  auto *old = previous == building.kept.end() ? nullptr : previous->second;
  const auto *control = node.element.control.get();
  const auto *before = old ? old->element.control.get() : nullptr;
  bool same = before && typeid(*before) == typeid(*control);
  if (same && old->state) {
    node.state = std::move(old->state);
    building.replaced.emplace_back(node.id, old->element);
  } else {
    node.state = control->created(node);
  }
  if (control->makesChildren()) {
    if (same) {
      node.children = std::move(old->children);
    }
    return node;
  }
  auto keys = keysOf(children);
  for (size_t i = 0; i < children.size(); ++i) {
    node.children.push_back(build(std::move(children[i]), within(node.id, keys[i]), building));
  }
  return node;
}

bool Tree::update(Element root) {
  // A menu's items belong to a menu, which every container but a menu turns away.
  if (!root.control || root.role() == Role::MenuItem || root.role() == Role::Separator) {
    return false;
  }
  Kinds kinds;
  if (!validate(root, kinds)) {
    return false;
  }
  Building building;
  auto &kept = building.kept;
  auto &replaced = building.replaced;
  visit(root_, [&](Node &n) { kept.emplace(n.id, &n); });
  auto previous = kept.find(focus_);
  auto previousRole = previous == kept.end() ? Role::Label : previous->second->element.role();
  auto pressed = kept.find(pressed_);
  auto pressedRole = pressed == kept.end() ? Role::Label : pressed->second->element.role();
  auto key = keyOf(root, 0);
  root_ = build(std::move(root), std::move(key), building);
  auto focused = findMutable(focus_);
  if (!focused || !focusable(focused->element) || previous == kept.end() ||
      previousRole != focused->element.role()) {
    focus_.clear();
  }
  auto pointed = findMutable(hovered_);
  if (!pointed || !enabled(pointed->element)) {
    hovered_.clear();
  }
  // A press requires the same enabled role.
  if (!pressed_.empty()) {
    if (auto held = findMutable(pressed_);
        !held || !enabled(held->element) || held->element.role() != pressedRole) {
      pressed_.clear();
      pressedByKey_ = false;
    }
  }
  // A capture and an overlay go with their node, or with the state its control kept for them.
  auto keptState = [&](const Id &id) {
    return std::any_of(replaced.begin(), replaced.end(),
                       [&](const auto &entry) { return entry.first == id; });
  };
  if (!captured_.empty()) {
    if (auto held = findMutable(captured_);
        !held || !keptState(captured_) || !enabled(held->element)) {
      captured_.clear();
    }
  }
  if (!overlay_.empty() && !keptState(overlay_)) {
    overlay_.clear();
  }
  for (auto &[id, previous] : replaced) {
    if (auto *node = findMutable(id)) {
      node->element.control->updated(*this, *node, previous);
    }
  }
  layout(width_, height_, padding_);
  return true;
}
bool Tree::adopt(Node &parent, std::vector<Element> children) {
  Kinds kinds;
  std::unordered_set<std::string_view> keys;
  for (const auto &child : children) {
    if (!child.control || !parent.element.control->accepts(child) || child.key.empty() ||
        !keys.insert(child.key).second || !validate(child, kinds)) {
      return false;
    }
  }
  Building building;
  for (auto &child : parent.children) {
    visit(child, [&](Node &n) { building.kept.emplace(n.id, &n); });
  }
  std::vector<Node> made;
  made.reserve(children.size());
  for (auto &child : children) {
    auto id = within(parent.id, child.key);
    made.push_back(build(std::move(child), std::move(id), building));
  }
  parent.children = std::move(made);
  // Nodes it dropped may be at the addresses of those it made.
  preferred_.clear();

  // What named a node no longer made, or one whose control's state went, lets it go.
  auto under = parent.id + "/";
  auto gone = [&](const Id &id) { return id.starts_with(under) && !findMutable(id); };
  auto lost = [&](const Id &id) {
    return id.starts_with(under) &&
           std::none_of(building.replaced.begin(), building.replaced.end(),
                        [&](const auto &entry) { return entry.first == id; });
  };
  if (gone(focus_)) {
    focus_.clear();
  }
  if (gone(hovered_)) {
    hovered_.clear();
  }
  if (gone(pressed_)) {
    pressed_.clear();
    pressedByKey_ = false;
  }
  if (lost(captured_)) {
    captured_.clear();
  }
  if (lost(overlay_)) {
    overlay_.clear();
  }
  for (auto &[id, previous] : building.replaced) {
    if (auto *node = findMutable(id)) {
      node->element.control->updated(*this, *node, previous);
    }
  }
  return true;
}
void Tree::layout(float width, float height, float padding) {
  padding_ = root_.element.control ? root_.element.control->padding(padding) : 0;
  width_ = std::max(0.0f, width);
  height_ = std::max(0.0f, height);
  Rect bounds{padding_, padding_, std::max(0.0f, width_ - 2 * padding_),
              std::max(0.0f, height_ - 2 * padding_)};
  bool outer = !std::exchange(laying_, true);
  place(root_, bounds, bounds);
  if (outer) {
    laying_ = false;
    preferred_.clear();
  }
  embedded_.clear();
  visit(root_, [&](Node &node) {
    if (node.element.control) {
      node.element.control->arranged(*this, node);
    }
  });
}
void Tree::frame(uint64_t now, float width, float height, float padding) {
  now_ = now;
  animating_ = false;
  layout(width, height, padding);
  now_.reset();
}
void Tree::bound(Node &node, Rect bounds, Rect clip) {
  node.bounds = bounds;
  node.clip = intersect(bounds, clip);
}
void Tree::place(Node &node, Rect bounds, Rect clip) {
  bound(node, bounds, clip);
  if (node.element.control) {
    node.element.control->arrange(*this, node);
  }
}
Size Tree::preferred(const Node &node, float width) const {
  // Containers ask their children again at each level of a layout, so a pass keeps the answers.
  std::pair<const Node *, float> asked{&node, width};
  if (laying_) {
    if (auto found = preferred_.find(asked); found != preferred_.end()) {
      return found->second;
    }
  }
  auto answer = measured(node, width);
  if (laying_) {
    preferred_.emplace(asked, answer);
  }
  return answer;
}
Size Tree::measured(const Node &node, float width) const {
  const auto &e = node.element;
  auto content = e.control ? e.control->measure(*this, node, {0, width, 0, kUnbounded}) : Size{};
  float own = e.width.kind == Length::Kind::Fixed     ? e.width.value
              : e.width.kind == Length::Kind::Content ? content.width
                                                      : 0;
  float tall = e.height.kind == Length::Kind::Fixed ? e.height.value + e.height.lines * growth_
                                                    : content.height;
  return {own ? e.width.clamp(own) : 0, e.height.clamp(tall)};
}
float Tree::tall(Element root, float width, float padding) const {
  if (!root.control) {
    return 0;
  }
  auto around = 2 * root.control->padding(padding);
  Building building;
  auto key = keyOf(root, 0);
  auto node = build(std::move(root), std::move(key), building);
  return preferred(node, std::max(0.0f, width - around)).height + around;
}
Node *Tree::findMutable(const Id &id) { return lookup(root_, id); }
const Node *Tree::find(std::string_view path) const {
  if (const auto *exact = lookup(root_, Id(path))) {
    return exact;
  }
  const Node *found = nullptr;
  auto search = [&](auto &&self, const Node &node) -> void {
    if (found) {
      return;
    }
    if (names(node.id, path)) {
      found = &node;
      return;
    }
    for (const auto &child : node.children) {
      self(self, child);
    }
  };
  search(search, root_);
  return found;
}
bool names(std::string_view path, std::string_view name) {
  return !name.empty() && path.ends_with(name) &&
         (path.size() == name.size() || path[path.size() - name.size() - 1] == '/');
}
void Tree::revealFocus() {
  std::vector<Node *> parents;
  if (focus_.empty() || !path(root_, focus_, parents)) {
    return;
  }
  // Innermost first, each shows as much of the focused control as the container inside it does.
  // Revealing lays the tree out again, and a container that makes its children may make them anew,
  // so each node is found again by its ID every time.
  std::vector<Id> ids;
  for (const auto *node : parents) {
    ids.push_back(node->id);
  }
  for (size_t i = ids.size(); i > 1; --i) {
    auto *focused = findMutable(focus_);
    auto *inner = findMutable(ids[i - 1]);
    auto *parent = findMutable(ids[i - 2]);
    if (!focused || !inner || !parent) {
      return;
    }
    if (parent->element.control) {
      parent->element.control->reveal(*this, *parent, intersect(focused->bounds, inner->bounds));
    }
  }
}
void Tree::focusWindow(bool focused) {
  active_ = focused;
  if (!focused) {
    closeOverlay();
    captured_.clear();
    interrupt(focus_);
    leave(focus_);
  }
}
bool Tree::key(const KeyPress &press) {
  if (!active_) {
    return false;
  }
  const auto key = press.key;
  const auto shift = press.shift;
  // An open overlay takes the keys first. Tab it does not use closes it and moves on. Alt reaches
  // only a focused control that claims it.
  if (auto *open = findMutable(overlay_); open && open->element.control) {
    if (press.alt) {
      return false;
    }
    if (open->element.control->overlayKey(*this, *open, press)) {
      return true;
    }
    if (key != Key::Tab) {
      return false;
    }
    closeOverlay();
  }
  if (root_.element.control && !press.alt) {
    if (auto taken = root_.element.control->rootKey(*this, root_, press)) {
      return *taken;
    }
  }
  // A control that claims a key has it before Tab, Enter or the containers, and only it hears Alt.
  if (auto *node = findMutable(focus_); node && enabled(node->element) && node->element.control &&
                                        node->element.control->claims(*this, *node, press)) {
    if (pressedByKey_) {
      cancel();
    }
    return node->element.control->key(*this, *node, press);
  }
  if (press.alt) {
    return false;
  }
  if (press.control) {
    auto node = findMutable(focus_);
    return node && enabled(node->element) && node->element.control &&
           node->element.control->key(*this, *node, press);
  }
  if (key == Key::Tab) {
    interrupt(focus_);
  }
  // Any other key abandons a Space hold, so its release does not act on a control the user has
  // moved on from.
  if (pressedByKey_ && key != Key::Space) {
    cancel();
  }
  if (key == Key::Tab) {
    // Each stop once, where it first appears in declaration order.
    std::vector<Id> order;
    visit(root_, [&](Node &n) {
      if (!focusable(n.element)) {
        return;
      }
      auto stop = n.element.control->tabStop(*this, n);
      if (std::find(order.begin(), order.end(), stop) == order.end()) {
        order.push_back(std::move(stop));
      }
    });
    if (order.empty()) {
      return false;
    }
    auto current = focus_;
    if (auto focused = findMutable(focus_); focused && focused->element.control) {
      current = focused->element.control->tabStop(*this, *focused);
    }
    auto found = std::find(order.begin(), order.end(), current);
    size_t index =
        found == order.end()
            ? (shift ? order.size() - 1 : 0)
            : (size_t(found - order.begin()) + (shift ? order.size() - 1 : 1)) % order.size();
    auto left = std::exchange(focus_, order[index]);
    if (left != focus_) {
      leave(left);
    }
    revealFocus();
    return true;
  }
  if (key == Key::Enter) {
    auto target = findMutable(entered());
    if (!target || press.repeat) {
      return false;
    }
    activateNode(*target);
    return true;
  }
  auto node = findMutable(focus_);
  if (!node || !enabled(node->element)) {
    return false;
  }
  if (node->element.control->key(*this, *node, press)) {
    return true;
  }
  // A key it had no use for goes to its containers, innermost first.
  std::vector<Node *> parents;
  path(root_, focus_, parents);
  parents.pop_back();
  for (auto it = parents.rbegin(); it != parents.rend(); ++it) {
    if ((*it)->element.control && (*it)->element.control->key(*this, **it, press)) {
      return true;
    }
  }
  return false;
}
void Tree::interrupt(const Id &id) {
  if (auto *node = findMutable(id); node && node->element.control) {
    node->element.control->interrupted(*this, *node);
  }
}
void Tree::moveFocus(Id id) {
  interrupt(focus_);
  auto left = std::exchange(focus_, std::move(id));
  if (left != focus_) {
    leave(left);
  }
}
void Tree::leave(const Id &id) {
  if (auto *node = findMutable(id); node && node->element.control) {
    node->element.control->left(*this, *node);
  }
}
Node *Tree::at(float x, float y) { return hit(*this, root_, x, y); }
Id Tree::hitAt(float x, float y) {
  auto *node = hit(*this, root_, x, y);
  return node ? node->id : Id{};
}
void Tree::activateNode(Node &node) {
  if (const auto *control = node.element.control.get()) {
    control->activate(*this, node);
  }
}
void Tree::each(const std::function<void(Node &)> &visitor) { visit(root_, visitor); }
void Tree::overlayViewport(Rect area) {
  overlayArea_ = area;
  if (auto *node = overlay_.empty() ? nullptr : findMutable(overlay_); node && node->state) {
    node->element.control->overlayPlaced(*this, *node);
  }
}
bool Tree::context(float x, float y) {
  if (!active_ || !overlay_.empty()) {
    return false;
  }
  pointerX_ = x;
  pointerY_ = y;
  cancel();
  auto *node = hit(*this, root_, x, y);
  if (!node) {
    return false;
  }
  if (node->element.control->focusable() && focus_ != node->id) {
    auto id = node->id;
    moveFocus(id);
    node = findMutable(id);
    if (!node) {
      return false;
    }
  }
  return node->element.control->context(*this, *node, x, y);
}
bool Tree::aside(float x, float y) {
  if (!active_ || !overlay_.empty()) {
    return false;
  }
  pointerX_ = x;
  pointerY_ = y;
  auto *node = hit(*this, root_, x, y);
  return node && node->element.control->aside(*this, *node, x, y);
}
void Tree::openOverlay(const Id &id) {
  if (overlay_ != id) {
    closeOverlay();
    overlay_ = id;
  }
}
bool Tree::closeOverlay() {
  if (overlay_.empty()) {
    return false;
  }
  auto id = std::exchange(overlay_, {});
  if (auto *node = findMutable(id); node && node->element.control && node->state) {
    node->element.control->closed(*this, *node);
  }
  return true;
}
namespace {
// `width`, keeping what it measures, shared by the function so a copy of the tree keeps a cache
// that is right for it; or none.
std::function<float(std::string_view)> kept(std::function<float(std::string_view)> width) {
  if (!width) {
    return {};
  }
  struct Kept {
    std::function<float(std::string_view)> width;
    std::unordered_map<std::string, float> widths;
  };
  auto held = std::make_shared<Kept>();
  held->width = std::move(width);
  return [held](std::string_view text) {
    // Editing measures a field's every prefix, so the cache starts again rather than growing.
    constexpr size_t kMostKept = 2048;
    std::string key(text);
    if (auto found = held->widths.find(key); found != held->widths.end()) {
      return found->second;
    }
    if (held->widths.size() >= kMostKept) {
      held->widths.clear();
    }
    auto measured = held->width(text);
    held->widths.emplace(std::move(key), measured);
    return measured;
  };
}
} // namespace

void Tree::measure(std::function<float(std::string_view)> width) {
  measure_ = kept(std::move(width));
}
void Tree::measureStyle(LabelStyle style, std::function<float(std::string_view)> width) {
  measureStyled_.at(static_cast<size_t>(style)) = kept(std::move(width));
}
float Tree::measureStyled(LabelStyle style, std::string_view text) const {
  const auto &measure = measureStyled_.at(static_cast<size_t>(style));
  return measure ? measure(text) : measureText(text);
}
float Tree::measureText(std::string_view text) const {
  return measure_ ? measure_(text) : static_cast<float>(text.size()) * 8;
}
long Tree::wheelSteps(const Id &target, float distance, float step) {
  if (wheeled_ != target) {
    wheeled_ = target;
    wheelCarried_ = 0;
  }
  wheelCarried_ += distance;
  auto whole = static_cast<long>(wheelCarried_ / step);
  wheelCarried_ -= static_cast<float>(whole) * step;
  return whole;
}

Id Tree::entered() const {
  if (const auto *focused = find(focus_);
      focused && enabled(focused->element) &&
      focused->element.control->enters(focused->element, true)) {
    return focus_;
  }
  const Node *found = nullptr;
  auto search = [&](auto &&self, const Node &node) -> void {
    if (found) {
      return;
    }
    if (node.element.control && node.element.control->enters(node.element, false)) {
      found = &node;
      return;
    }
    for (const auto &child : node.children) {
      self(self, child);
    }
  };
  search(search, root_);
  return found && enabled(found->element) ? found->id : Id{};
}
namespace {
Accessible accessibleOf(const Tree &tree, const Node &node) {
  Accessible result{node.id, node.bounds, {}, {}};
  if (node.element.control) {
    result.semantics = node.element.control->semantics(tree, node);
  }
  for (const auto &child : node.children) {
    result.children.push_back(accessibleOf(tree, child));
  }
  return result;
}
} // namespace
Accessible Tree::accessible() const { return accessibleOf(*this, root_); }
std::optional<Semantics> Tree::semantics(std::string_view path) const {
  const auto *node = find(path);
  if (!node || !node->element.control) {
    return {};
  }
  return node->element.control->semantics(*this, *node);
}
bool Tree::act(std::string_view path, Act act) {
  // The tree's own node, found as a provider names it.
  auto *node = const_cast<Node *>(std::as_const(*this).find(path));
  if (!node || !node->element.control) {
    return false;
  }
  const auto id = node->id;
  if (act != Act::Focus) {
    return node->element.control->act(*this, *node, act);
  }
  if (!focusable(node->element)) {
    return false;
  }
  if (focus_ != id) {
    moveFocus(id);
  }
  revealFocus();
  return true;
}
bool Tree::set(std::string_view path, std::string_view value) {
  auto *node = const_cast<Node *>(std::as_const(*this).find(path));
  if (!node || !node->element.control || !enabled(node->element)) {
    return false;
  }
  return node->element.control->set(*this, *node, value);
}
std::optional<TextTarget> Tree::textTarget() {
  auto *node = active_ ? findMutable(focus_) : nullptr;
  if (!node || !enabled(node->element) || !node->element.control) {
    return std::nullopt;
  }
  return node->element.control->target(*this, *node);
}
std::optional<Rect> Tree::caret() const {
  const auto *node = focus_.empty() ? nullptr : find(focus_);
  if (!node || !enabled(node->element) || !node->element.control) {
    return std::nullopt;
  }
  auto caret = node->element.control->caret(*this, *node);
  if (!caret) {
    return std::nullopt;
  }
  auto shown = intersect(*caret, node->clip);
  return shown.width > 0 && shown.height > 0 ? std::optional(shown) : std::nullopt;
}
bool Tree::matches(const TextTarget &target) {
  auto current = textTarget();
  return current && current->id == target.id && current->identity == target.identity &&
         current->revision == target.revision && current->caret == target.caret &&
         current->anchor == target.anchor;
}
bool Tree::edit(const TextTarget &target, Edit edit, std::optional<std::string> text) {
  if (!matches(target)) {
    return false;
  }
  auto *node = findMutable(target.id);
  return node->element.control->edit(*this, *node, edit, std::move(text));
}
bool Tree::text(std::string value) {
  // An open overlay takes the keys, typing included.
  if (!overlay_.empty() || value.empty() || !active_) {
    return false;
  }
  auto *focused = findMutable(focus_);
  return focused && enabled(focused->element) && focused->element.control &&
         focused->element.control->text(*this, *focused, value);
}
bool Tree::selectAll() {
  if (!overlay_.empty() || !active_) {
    return false;
  }
  auto *focused = findMutable(focus_);
  return focused && enabled(focused->element) && focused->element.control &&
         focused->element.control->selectAll(*this, *focused);
}
bool Tree::undo(bool redo) {
  if (!overlay_.empty() || !active_) {
    return false;
  }
  auto *focused = findMutable(focus_);
  return focused && enabled(focused->element) && focused->element.control &&
         focused->element.control->undo(*this, *focused, redo);
}
bool Tree::search(Search search) {
  if (!overlay_.empty() || !active_) {
    return false;
  }
  auto *focused = findMutable(focus_);
  return focused && enabled(focused->element) && focused->element.control &&
         focused->element.control->search(*this, *focused, search);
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
    activateNode(*node);
  }
  return true;
}
bool Tree::repeating() const {
  for (const auto *id : {&overlay_, &captured_, &dropTarget_}) {
    const auto *node = id->empty() ? nullptr : find(*id);
    if (node && node->element.control->repeating(*this, *node)) {
      return true;
    }
  }
  return false;
}
bool Tree::repeat() {
  for (const auto *id : {&overlay_, &captured_, &dropTarget_}) {
    auto *node = id->empty() ? nullptr : findMutable(*id);
    if (node && node->element.control->repeating(*this, *node)) {
      return node->element.control->repeat(*this, *node);
    }
  }
  return false;
}
bool Tree::press(float x, float y, bool extend, unsigned clicks, bool toggle) {
  pointerX_ = x;
  pointerY_ = y;
  // An open overlay takes every press, and closes itself when one lands outside it.
  if (auto *open = findMutable(overlay_); open && open->element.control) {
    return open->element.control->overlayPress(*this, *open, x, y);
  }
  cancel();
  // The root takes what it wants first. What it holds or captures does not change the hover it
  // chose.
  if (root_.element.control) {
    if (auto taken =
            root_.element.control->rootPress(*this, root_, {x, y, extend, clicks, false, toggle})) {
      if (*taken == Grip::Hold) {
        pressed_ = root_.id;
        pressedByKey_ = false;
      } else if (*taken == Grip::Capture) {
        captured_ = root_.id;
      }
      return true;
    }
  }
  auto node = hit(*this, root_, x, y);
  // A container's own part, such as a scroll bar, takes the press without focus.
  if (node && !node->element.control->focusable()) {
    return grip(*node, {x, y, extend, clicks, false, toggle});
  }
  if (!node) {
    return cancel();
  }
  bool sameFocus = focus_ == node->id;
  auto id = node->id;
  moveFocus(id);
  node = findMutable(id);
  if (!node) {
    return false;
  }
  return grip(*node, {x, y, extend, clicks, sameFocus, toggle});
}
bool Tree::grip(Node &node, const PointerPress &press) {
  auto id = node.id;
  switch (node.element.control->press(*this, node, press)) {
  case Grip::Taken:
    break;
  case Grip::Hold:
    pressed_ = id;
    pressedByKey_ = false;
    hovered_ = pressed_;
    break;
  case Grip::Capture:
    captured_ = id;
    hovered_ = captured_;
    break;
  }
  return true;
}
bool Tree::release(float x, float y) {
  if (auto *open = findMutable(overlay_); open && open->element.control) {
    return open->element.control->overlayRelease(*this, *open, x, y);
  }
  if (!captured_.empty()) {
    auto held = std::exchange(captured_, {});
    if (auto *node = findMutable(held); node && node->element.control) {
      node->element.control->release(*this, *node, x, y);
    }
    hover(x, y);
    return true;
  }
  if (pressed_.empty() || pressedByKey_) {
    return false;
  }
  auto held = std::move(pressed_);
  pressed_.clear();
  auto node = hit(*this, root_, x, y);
  if (node && node->id == held) {
    activateNode(*node);
  }
  // Hover follows the pointer again, over whatever the action left in the tree.
  hover(x, y);
  return true;
}
bool Tree::cancel() {
  bool dropped = !std::exchange(captured_, {}).empty();
  dropped = closeOverlay() || dropped;
  if (pressed_.empty()) {
    return dropped;
  }
  pressed_.clear();
  pressedByKey_ = false;
  return true;
}
bool Tree::hover(float x, float y) {
  pointerX_ = x;
  pointerY_ = y;
  within_ = true;
  // An open overlay follows the pointer itself, and a capture's control drags.
  if (auto *open = findMutable(overlay_); open && open->element.control) {
    return open->element.control->overlayHover(*this, *open, x, y);
  }
  if (!captured_.empty()) {
    auto *node = findMutable(captured_);
    return node && node->element.control && node->element.control->drag(*this, *node, x, y);
  }
  if (root_.element.control) {
    if (auto taken = root_.element.control->rootHover(*this, root_, x, y)) {
      return *taken;
    }
  }
  auto node = hit(*this, root_, x, y);
  auto id = node ? node->id : Id{};
  if (!pressed_.empty() && !pressedByKey_ && id != pressed_) {
    id.clear();
  }
  bool changed = exchangeHover(std::move(id));
  // A control whose parts look different under the pointer, as a table's headers do, hears the
  // pointer move over it.
  if (node && pressed_.empty() && hovered_ == node->id) {
    changed = node->element.control->moved(*this, *node, x, y) || changed;
  }
  // And whatever holds the pointer hears it move over anything in it, as layers do.
  if (pressed_.empty()) {
    std::vector<Node *> holding;
    under(root_, x, y, holding);
    for (auto *each : holding) {
      if (each->element.control) {
        changed = each->element.control->pointing(*this, *each, x, y) || changed;
      }
    }
  }
  return changed;
}
bool Tree::unhover() {
  within_ = false;
  auto *open = findMutable(overlay_);
  const auto *control = open ? open->element.control.get() : nullptr;
  bool overlayChanged = control && control->overlayLeave(*this, *open);
  bool holds = control && control->overlayHolds(*this, *open);
  if (root_.element.control) {
    if (auto taken = root_.element.control->rootLeave(*this, root_)) {
      return *taken || overlayChanged;
    }
  }
  bool dropped = !holds && !pressedByKey_ && captured_.empty() && cancel();
  return exchangeHover({}) || dropped || overlayChanged;
}
std::optional<Tip> Tree::tipAt(float x, float y) const {
  if (!pressed_.empty() || !captured_.empty() || !overlay_.empty()) {
    return std::nullopt;
  }
  auto search = [&](auto &self, const Node &node) -> std::optional<Tip> {
    if (!node.clip.contains(x, y)) {
      return std::nullopt;
    }
    for (auto child = node.children.rbegin(); child != node.children.rend(); ++child) {
      if (auto found = self(self, *child)) {
        return found;
      }
    }
    if (!node.bounds.contains(x, y)) {
      return std::nullopt;
    }
    if (node.element.control) {
      if (auto tip = node.element.control->tip(*this, node, x, y)) {
        return tip;
      }
    }
    if (node.element.tooltip.empty()) {
      return std::nullopt;
    }
    return Tip{.target = node.id, .text = node.element.tooltip, .anchor = node.bounds};
  };
  return search(search, root_);
}
std::string_view Tree::cursor() const {
  const auto &id = captured_.empty() ? hovered_ : captured_;
  const auto *pointed = id.empty() ? nullptr : find(id);
  auto wanted = pointed && pointed->element.control
                    ? pointed->element.control->cursor(*this, *pointed)
                    : icons::cursors::kArrow;
  if (!captured_.empty() || wanted != icons::cursors::kArrow) {
    return wanted;
  }
  // The innermost container around the pointer that wants another over everything in it: around
  // the control under it, or, over none, holding the point, while the pointer is over the window.
  std::vector<const Node *> holding;
  if (pointed) {
    if (path(root_, pointed->id, holding)) {
      holding.pop_back();
    } else {
      holding.clear();
    }
  } else if (within_) {
    under(root_, pointerX_, pointerY_, holding);
  }
  for (auto each = holding.rbegin(); each != holding.rend(); ++each) {
    if ((*each)->children.empty()) {
      continue;
    }
    if (const auto *control = (*each)->element.control.get()) {
      if (auto own = control->cursor(*this, **each); own != icons::cursors::kArrow) {
        return own;
      }
    }
  }
  return wanted;
}
bool Tree::exchangeHover(Id id) {
  if (hovered_ == id) {
    return false;
  }
  hovered_ = std::move(id);
  return true;
}
std::optional<DragOut> Tree::takeDrag() {
  auto out = std::exchange(drag_, std::nullopt);
  // What it carries is this tree's until the drag ends, and only one is under way at a time.
  if (out && (captured_.empty() || dragging_)) {
    return std::nullopt;
  }
  if (out) {
    dragging_ = out->items;
  }
  return out;
}
bool Tree::dragEnded() {
  drag_.reset();
  bool ended = dragging_.has_value();
  dragging_.reset();
  if (captured_.empty()) {
    return ended;
  }
  // The press that began the drag is over, so its control hears its release where the pointer was
  // last seen.
  auto held = std::exchange(captured_, {});
  if (auto *node = findMutable(held); node && node->element.control) {
    node->element.control->release(*this, *node, pointerX_, pointerY_);
  }
  return true;
}
uint8_t Tree::dragOver(float x, float y, const DragOffer &offer, bool &changed) {
  changed = false;
  // The innermost enabled control under the point that answers with an action, or else the
  // nearest container around it that does. One answering none still hears that the drag left it.
  // A drop target is usually not the window being typed at, so it takes drags whether or not the
  // tree is active.
  std::vector<Node *> nodes;
  under(root_, x, y, nodes);
  Id answered;
  uint8_t action = window::kDragNone;
  for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
    auto &node = **it;
    if (!node.element.control || !enabled(node.element)) {
      continue;
    }
    bool looks = false;
    action = node.element.control->dragOver(*this, node, x, y, offer, looks);
    changed = changed || looks;
    if (action != window::kDragNone) {
      answered = node.id;
      break;
    }
    if (node.id == dropTarget_) {
      changed = node.element.control->dragLeave(*this, node) || changed;
      dropTarget_.clear();
    }
  }
  if (answered != dropTarget_) {
    if (auto *previous = dropTarget_.empty() ? nullptr : findMutable(dropTarget_);
        previous && previous->element.control) {
      changed = previous->element.control->dragLeave(*this, *previous) || changed;
    }
    dropTarget_ = std::move(answered);
  }
  return action;
}
bool Tree::dragLeave() {
  auto target = std::exchange(dropTarget_, {});
  auto *node = target.empty() ? nullptr : findMutable(target);
  return node && node->element.control && node->element.control->dragLeave(*this, *node);
}
bool Tree::drop(float x, float y, uint8_t action, std::vector<window::ClipboardItem> items) {
  // Dropped where the target last answered; its action may replace the tree.
  auto target = std::exchange(dropTarget_, {});
  auto *node = target.empty() ? nullptr : findMutable(target);
  if (!node || !node->element.control || !enabled(node->element)) {
    return false;
  }
  return node->element.control->drop(*this, *node, x, y, action, std::move(items));
}
bool Tree::wheel(float x, float y, float distance) {
  if (auto *open = findMutable(overlay_); open && open->element.control) {
    if (auto changed = open->element.control->overlayWheel(*this, *open, x, y, distance)) {
      return *changed;
    }
  }
  // The innermost enabled control that takes it. Its action may replace the tree, so nothing the
  // walk found is used after it.
  std::vector<Node *> nodes;
  under(root_, x, y, nodes);
  for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
    auto &node = **it;
    if (!enabled(node.element)) {
      continue;
    }
    auto id = node.id;
    if (auto changed = node.element.control->wheel(*this, node, distance)) {
      // What one control carried is not another's.
      if (wheeled_ != id) {
        wheeled_.clear();
        wheelCarried_ = 0;
      }
      return *changed;
    }
  }
  return false;
}
} // namespace desktop::ui
