#include <algorithm>
#include <cmath>
#include <icons/cursors.h>
#include <ui/control.h>
#include <unordered_map>
#include <unordered_set>

namespace desktop::ui {
Element defaultButton(Id id, std::string name, Action action, bool available) {
  auto result = button(std::move(id), std::move(name), std::move(action), available);
  result.isDefault = true;
  return result;
}
float menuHeight(const Element &menu) {
  float height = 2 * MenuMetrics::kInset;
  for (const auto &item : menu.children) {
    height += item.role == Role::Separator ? MenuMetrics::kSeparator : MenuMetrics::kRow;
  }
  return height;
}
float menuWidth(const Element &menu, const std::function<float(std::string_view)> &measure) {
  float width = 0;
  for (const auto &item : menu.children) {
    if (item.role == Role::MenuItem) {
      width =
          std::max(width, measure ? measure(item.label) +
                                        (item.shortcut.empty() ? 0 : 20 + measure(item.shortcut))
                                  : 0);
    }
  }
  return std::ceil(width) + MenuMetrics::kGutter + 8 + 2 * MenuMetrics::kInset;
}
CheckState checkboxState(const Element &element) {
  return element.checkState.valid() ? element.checkState.get()
         : element.checked.get()    ? CheckState::On
                                    : CheckState::Off;
}
Element spacer(Id id) {
  auto result = label(std::move(id), {});
  result.width = fill();
  return result;
}
Popup popup(Id id, Element content, float width, float height, Action dismissed) {
  Popup made;
  made.id = std::move(id);
  made.content = std::move(content);
  made.width = width;
  made.height = height;
  made.dismissed = std::move(dismissed);
  return made;
}
Popup dialog(Id id, std::string title, Element content, float width, float height,
             Action dismissed) {
  auto made = popup(std::move(id), std::move(content), width, height, std::move(dismissed));
  made.kind = PopupKind::Dialog;
  made.title = std::move(title);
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
    // Greedily, a word at a time: a line takes the next word while it still fits.
    size_t start = 0;
    while (true) {
      size_t stop = paragraph.find(' ', start);
      size_t fits = stop;
      while (stop != std::string_view::npos) {
        auto next = paragraph.find_first_not_of(' ', stop);
        if (next == std::string_view::npos) {
          break;
        }
        auto after = paragraph.find(' ', next);
        if (measure(paragraph.substr(
                start, (after == std::string_view::npos ? paragraph.size() : after) - start)) >
            width) {
          break;
        }
        stop = after;
        fits = stop;
      }
      if (fits == std::string_view::npos) {
        lines.push_back(paragraph.substr(start));
        break;
      }
      lines.push_back(paragraph.substr(start, fits - start));
      start = paragraph.find_first_not_of(' ', fits);
      if (start == std::string_view::npos) {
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
// The innermost enabled control a point is on (Control::hits).
Node *hit(const Tree &tree, Node &node, float x, float y) {
  if (!node.clip.contains(x, y)) {
    return nullptr;
  }
  for (auto &child : node.children) {
    if (auto found = hit(tree, child, x, y)) {
      return found;
    }
  }
  return enabled(node.element) && node.element.control->hits(tree, node, x, y) ? &node : nullptr;
}
// The nodes whose clips hold a point, from the root in.
void under(Node &node, float x, float y, std::vector<Node *> &nodes) {
  if (!node.clip.contains(x, y)) {
    return;
  }
  nodes.push_back(&node);
  for (auto &child : node.children) {
    if (child.clip.contains(x, y)) {
      under(child, x, y, nodes);
      return;
    }
  }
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
  if (root.role == Role::MenuItem || root.role == Role::Separator) {
    return false;
  }
  std::unordered_set<Id> ids;
  std::vector<const Element *> radios;
  auto valid = [](const Length &length) {
    return std::isfinite(length.value) && length.value >= 0 && std::isfinite(length.minimum) &&
           length.minimum >= 0 && !std::isnan(length.maximum) && length.minimum <= length.maximum;
  };
  auto validate = [&](auto &&self, const Element &e) -> bool {
    if (e.id.empty() || !ids.insert(e.id).second || !valid(e.width) || !valid(e.height) ||
        !std::isfinite(e.gap) || e.gap < 0) {
      return false;
    }
    if (e.role == Role::Checkbox && e.checked.valid() && e.checkState.valid()) {
      return false;
    }
    if (e.role == Role::RadioButton) {
      for (auto other : radios) {
        if (e.text.same(other->text) && e.choice == other->choice) {
          return false;
        }
      }
      radios.push_back(&e);
    }
    if (!e.children.empty() && !(e.control && e.control->contains())) {
      return false;
    }
    for (const auto &child : e.children) {
      if (child.role == Role::Menu) {
        return false;
      }
      if (e.role == Role::Menu && child.role != Role::MenuItem && child.role != Role::Separator) {
        return false;
      }
      if ((child.role == Role::MenuItem || child.role == Role::Separator) && e.role != Role::Menu) {
        return false;
      }
      if (!self(self, child)) {
        return false;
      }
    }
    return true;
  };
  if (!validate(validate, root)) {
    return false;
  }
  std::unordered_map<Id, Node *> kept;
  visit(root_, [&](Node &n) { kept.emplace(n.element.id, &n); });
  // The declarations controls replaced, by ID, for their updated() once the new tree is in place.
  std::vector<std::pair<Id, Element>> replaced;
  auto build = [&](auto &&self, Element e) -> Node {
    Node node;
    auto children = std::move(e.children);
    e.children.clear();
    // A window host shows declared popups; the tree keeps none of their content.
    e.popups.clear();
    node.element = std::move(e);
    auto previous = kept.find(node.element.id);
    // A control's state stays with its node while the control is the same type.
    if (const auto *control = node.element.control.get()) {
      const auto *old = previous == kept.end() ? nullptr : previous->second;
      const auto *before = old ? old->element.control.get() : nullptr;
      if (before && old->state && typeid(*before) == typeid(*control)) {
        node.state = std::move(previous->second->state);
        replaced.emplace_back(node.element.id, old->element);
      } else {
        node.state = control->created(node);
      }
    }
    for (auto &child : children) {
      node.children.push_back(self(self, std::move(child)));
    }
    return node;
  };
  auto previous = kept.find(focus_);
  auto previousRole = previous == kept.end() ? Role::Label : previous->second->element.role;
  auto pressed = kept.find(pressed_);
  auto pressedRole = pressed == kept.end() ? Role::Label : pressed->second->element.role;
  root_ = build(build, std::move(root));
  auto focused = findMutable(focus_);
  if (!focused || !focusable(focused->element) || previous == kept.end() ||
      previousRole != focused->element.role) {
    focus_.clear();
  }
  auto pointed = findMutable(hovered_);
  if (!pointed || !enabled(pointed->element)) {
    hovered_.clear();
  }
  // A press requires the same enabled role.
  if (!pressed_.empty()) {
    if (auto held = findMutable(pressed_);
        !held || !enabled(held->element) || held->element.role != pressedRole) {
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
void Tree::layout(float width, float height, float padding) {
  padding_ = root_.element.role == Role::Menu ? MenuMetrics::kInset : std::max(0.0f, padding);
  width_ = std::max(0.0f, width);
  height_ = std::max(0.0f, height);
  Rect bounds{padding_, padding_, std::max(0.0f, width_ - 2 * padding_),
              std::max(0.0f, height_ - 2 * padding_)};
  place(root_, bounds, bounds);
  visit(root_, [&](Node &node) {
    if (node.element.control) {
      node.element.control->arranged(*this, node);
    }
  });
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
  const auto &e = node.element;
  auto content = e.control ? e.control->measure(*this, node, {0, width, 0, kUnbounded}) : Size{};
  float own = e.width.kind == Length::Kind::Fixed     ? e.width.value
              : e.width.kind == Length::Kind::Content ? content.width
                                                      : 0;
  float tall = e.height.kind == Length::Kind::Fixed ? e.height.value : content.height;
  return {own ? e.width.clamp(own) : 0, e.height.clamp(tall)};
}
Node *Tree::findMutable(const Id &id) { return lookup(root_, id); }
const Node *Tree::find(const Id &id) const { return lookup(root_, id); }
void Tree::revealFocus() {
  std::vector<Node *> parents;
  if (focus_.empty() || !path(root_, focus_, parents)) {
    return;
  }
  // Innermost first, each shows as much of the focused control as the container inside it does.
  // Laying out again moves nodes but keeps them where they are in memory.
  const auto &focused = *parents.back();
  for (size_t i = parents.size(); i > 1; --i) {
    auto &parent = *parents[i - 2];
    if (parent.element.control) {
      parent.element.control->reveal(*this, parent,
                                     intersect(focused.bounds, parents[i - 1]->bounds));
    }
  }
}
void Tree::focusWindow(bool focused) {
  active_ = focused;
  if (!focused) {
    closeOverlay();
    captured_.clear();
    interrupt(focus_);
  }
}
bool Tree::menuKey(Key key, bool repeat) {
  if (key == Key::Escape || key == Key::Tab) {
    cancel();
    auto dismiss = root_.element.action;
    dismiss.invoke();
    return true;
  }
  if (key == Key::Enter || key == Key::Space) {
    if (auto node = findMutable(focus_); node && enabled(node->element) && !repeat) {
      activateNode(*node);
      return true;
    }
    return false;
  }
  if (key != Key::Up && key != Key::Down && key != Key::Home && key != Key::End) {
    return false;
  }
  std::vector<Id> order;
  for (auto &child : root_.children) {
    if (focusable(child.element)) {
      order.push_back(child.element.id);
    }
  }
  if (order.empty()) {
    return false;
  }
  cancel();
  hovered_.clear();
  auto found = std::find(order.begin(), order.end(), focus_);
  size_t index = key == Key::End || (key == Key::Up && found == order.end()) ? order.size() - 1 : 0;
  if (found != order.end() && key != Key::Home && key != Key::End) {
    index =
        (size_t(found - order.begin()) + (key == Key::Up ? order.size() - 1 : 1)) % order.size();
  }
  focus_ = order[index];
  revealFocus();
  return true;
}
bool Tree::key(Key key, bool shift, bool repeat, bool control) {
  if (!active_) {
    return false;
  }
  // A key ends a selection drag.
  if (auto *dragged = findMutable(captured_); dragged && dragged->element.role == Role::TextField) {
    captured_.clear();
  }
  // An open overlay takes the keys first. Tab it does not use closes it and moves on.
  if (auto *open = findMutable(overlay_); open && open->element.control) {
    if (open->element.control->overlayKey(*this, *open, {key, shift, control, repeat})) {
      return true;
    }
    if (key != Key::Tab) {
      return false;
    }
    closeOverlay();
  }
  if (control) {
    auto node = findMutable(focus_);
    return node && enabled(node->element) && node->element.control &&
           node->element.control->key(*this, *node, {key, shift, control, repeat});
  }
  if (key == Key::Tab) {
    interrupt(focus_);
  }
  if (root_.element.role == Role::Menu) {
    return menuKey(key, repeat);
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
    focus_ = order[index];
    revealFocus();
    return true;
  }
  if (key == Key::Enter) {
    auto target = findMutable(entered());
    if (!target || repeat) {
      return false;
    }
    activateNode(*target);
    return true;
  }
  auto node = findMutable(focus_);
  if (!node || !enabled(node->element)) {
    return false;
  }
  KeyPress press{key, shift, control, repeat};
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
Id Tree::hitAt(float x, float y) {
  auto *node = hit(*this, root_, x, y);
  return node ? node->element.id : Id{};
}
void Tree::activateNode(Node &node) {
  if (const auto *control = node.element.control.get()) {
    control->activate(*this, node);
  }
}
void Tree::each(const std::function<void(Node &)> &visitor) { visit(root_, visitor); }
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
  // A pressable icon is a toolbar button, so it takes Enter itself too.
  if (const auto *focused = find(focus_);
      focused && (focused->element.role == Role::Button || focused->element.role == Role::Icon) &&
      enabled(focused->element)) {
    return focus_;
  }
  const Node *found = nullptr;
  auto search = [&](auto &&self, const Node &node) -> void {
    if (found) {
      return;
    }
    if (node.element.role == Role::Button && node.element.isDefault) {
      found = &node;
      return;
    }
    for (const auto &child : node.children) {
      self(self, child);
    }
  };
  search(search, root_);
  return found && enabled(found->element) ? found->element.id : Id{};
}
namespace {
Accessible accessibleOf(const Tree &tree, const Node &node) {
  Accessible result{node.element.id, node.bounds, {}, {}};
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
std::optional<Semantics> Tree::semantics(const Id &id) const {
  const auto *node = find(id);
  if (!node || !node->element.control) {
    return {};
  }
  return node->element.control->semantics(*this, *node);
}
bool Tree::act(const Id &id, Act act) {
  auto *node = findMutable(id);
  if (!node || !node->element.control) {
    return false;
  }
  if (act != Act::Focus) {
    return node->element.control->act(*this, *node, act);
  }
  if (!focusable(node->element)) {
    return false;
  }
  if (focus_ != id) {
    interrupt(focus_);
    focus_ = id;
  }
  revealFocus();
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
    activateNode(*node);
  }
  return true;
}
bool Tree::repeating() const {
  for (const auto *id : {&overlay_, &captured_}) {
    const auto *node = id->empty() ? nullptr : find(*id);
    if (node && node->element.control->repeating(*this, *node)) {
      return true;
    }
  }
  return false;
}
bool Tree::repeat() {
  for (const auto *id : {&overlay_, &captured_}) {
    auto *node = id->empty() ? nullptr : findMutable(*id);
    if (node && node->element.control->repeating(*this, *node)) {
      return node->element.control->repeat(*this, *node);
    }
  }
  return false;
}
bool Tree::press(float x, float y, bool extend, unsigned clicks) {
  pointerX_ = x;
  pointerY_ = y;
  // An open overlay takes every press, and closes itself when one lands outside it.
  if (auto *open = findMutable(overlay_); open && open->element.control) {
    return open->element.control->overlayPress(*this, *open, x, y);
  }
  cancel();
  auto node = hit(*this, root_, x, y);
  // A container's own part, such as a scroll bar, takes the press without focus.
  if (node && !node->element.control->focusable()) {
    return grip(*node, {x, y, extend, clicks, false});
  }
  if (root_.element.role == Role::Menu) {
    menuDrag_ = root_.bounds.contains(x, y);
    focus_ = node ? node->element.id : Id{};
    exchangeHover(focus_);
    return true;
  }
  if (!node) {
    return cancel();
  }
  bool sameFocus = focus_ == node->element.id;
  interrupt(focus_);
  focus_ = node->element.id;
  return grip(*node, {x, y, extend, clicks, sameFocus});
}
bool Tree::grip(Node &node, const PointerPress &press) {
  auto id = node.element.id;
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
  if (std::exchange(menuDrag_, false)) {
    if (auto node = hit(*this, root_, x, y); node && focusable(node->element)) {
      activateNode(*node);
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
  if (node && node->element.id == held) {
    activateNode(*node);
  }
  // Hover follows the pointer again, over whatever the action left in the tree.
  hover(x, y);
  return true;
}
bool Tree::cancel() {
  bool dropped = !std::exchange(captured_, {}).empty();
  dropped = std::exchange(menuDrag_, false) || dropped;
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
  // An open overlay follows the pointer itself, and a capture's control drags.
  if (auto *open = findMutable(overlay_); open && open->element.control) {
    return open->element.control->overlayHover(*this, *open, x, y);
  }
  if (!captured_.empty()) {
    auto *node = findMutable(captured_);
    return node && node->element.control && node->element.control->drag(*this, *node, x, y);
  }
  auto node = hit(*this, root_, x, y);
  auto id = node ? node->element.id : Id{};
  if (!pressed_.empty() && !pressedByKey_ && id != pressed_) {
    id.clear();
  }
  // A menu selects the row under the pointer, and none on its bar.
  bool menuChanged = false;
  if (root_.element.role == Role::Menu) {
    auto selected = node && focusable(node->element) ? id : Id{};
    menuChanged = focus_ != selected;
    focus_ = std::move(selected);
  }
  return exchangeHover(std::move(id)) || menuChanged;
}
bool Tree::unhover() {
  bool menuChanged = root_.element.role == Role::Menu && !focus_.empty();
  if (menuChanged) {
    focus_.clear();
  }
  auto *open = findMutable(overlay_);
  const auto *control = open ? open->element.control.get() : nullptr;
  bool overlayChanged = control && control->overlayLeave(*this, *open);
  bool holds = control && control->overlayHolds(*this, *open);
  bool dropped =
      root_.element.role != Role::Menu && !holds && !pressedByKey_ && captured_.empty() && cancel();
  return exchangeHover({}) || menuChanged || dropped || overlayChanged;
}
const Node *Tree::tooltipAt(float x, float y) const {
  if (!pressed_.empty() || !captured_.empty() || !overlay_.empty()) {
    return nullptr;
  }
  auto search = [&](auto &self, const Node &node) -> const Node * {
    if (!node.clip.contains(x, y)) {
      return nullptr;
    }
    for (auto child = node.children.rbegin(); child != node.children.rend(); ++child) {
      if (const auto *found = self(self, *child)) {
        return found;
      }
    }
    return node.bounds.contains(x, y) && !node.element.tooltip.empty() ? &node : nullptr;
  };
  return search(search, root_);
}
std::string_view Tree::cursor() const {
  const auto *pointed = hovered_.empty() ? nullptr : find(hovered_);
  return pointed && pointed->element.control ? pointed->element.control->cursor()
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
    auto id = node.element.id;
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
