#include <algorithm>
#include <cmath>
#include <icons/cursors.h>
#include <ui/control.h>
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
Element label(Id id, std::string text, LabelStyle style) {
  Element result;
  result.id = std::move(id);
  result.label = std::move(text);
  result.labelStyle = style;
  return result;
}
Element button(Id id, std::string name, Action action, bool available) {
  auto result = label(std::move(id), std::move(name));
  result.role = Role::Button;
  result.action = std::move(action);
  result.enabled = available;
  return result;
}
Element defaultButton(Id id, std::string name, Action action, bool available) {
  auto result = button(std::move(id), std::move(name), std::move(action), available);
  result.isDefault = true;
  return result;
}
Element menu(Id id, std::vector<Element> items, Action dismiss) {
  auto result = column(std::move(id), std::move(items));
  result.role = Role::Menu;
  result.gap = 0;
  result.action = std::move(dismiss);
  return result;
}
Element menuItem(Id id, std::string name, Action action, bool available, MenuMark mark,
                 std::string shortcut) {
  auto result = button(std::move(id), std::move(name), std::move(action), available);
  result.role = Role::MenuItem;
  result.mark = mark;
  result.shortcut = std::move(shortcut);
  return result;
}
Element separator(Id id) {
  auto result = label(std::move(id), {});
  result.role = Role::Separator;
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
Element checkbox(Id id, std::string name, Binding<bool> value, Action changed) {
  auto result = label(std::move(id), std::move(name));
  result.role = Role::Checkbox;
  result.checked = std::move(value);
  result.action = std::move(changed);
  return result;
}
Element checkbox(Id id, std::string name, Binding<CheckState> value, Action changed) {
  auto result = label(std::move(id), std::move(name));
  result.role = Role::Checkbox;
  result.checkState = std::move(value);
  result.action = std::move(changed);
  return result;
}
CheckState checkboxState(const Element &element) {
  return element.checkState.valid() ? element.checkState.get()
         : element.checked.get()    ? CheckState::On
                                    : CheckState::Off;
}
Element radioButton(Id id, std::string name, std::string choice, Binding<std::string> value,
                    Action changed) {
  auto result = label(std::move(id), std::move(name));
  result.role = Role::RadioButton;
  result.choice = std::move(choice);
  result.text = std::move(value);
  result.action = std::move(changed);
  return result;
}
Element icon(Id id, Icon glyph, std::string name, Action action, float value) {
  auto result = label(std::move(id), std::move(name));
  result.role = Role::Icon;
  result.icon = glyph;
  result.action = std::move(action);
  result.value = value;
  // The battery lies on its side, so it is wider than the square the other pictures fit.
  result.width = (glyph == Icon::Battery) ? 30 : 22;
  return result;
}
Element spacer(Id id) { return label(std::move(id), {}); }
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
Element labelled(Id id, Element caption, std::vector<Element> controls) {
  std::vector<Element> children{std::move(caption)};
  for (auto &control : controls) {
    children.push_back(std::move(control));
  }
  auto result = row(std::move(id), std::move(children));
  result.aligned = true;
  return result;
}
bool Rect::contains(float px, float py) const {
  return px >= x && py >= y && px < x + width && py < y + height;
}
bool enabled(const Element &e) {
  if (e.control) {
    return e.control->enabled(e);
  }
  if (!e.enabled) {
    return false;
  }
  switch (e.role) {
  case Role::TextField:
  case Role::ColorPicker:
    return e.text.valid();
  case Role::ComboBox:
    return e.text.valid() && !e.choices.empty();
  case Role::Checkbox:
    return e.checked.valid() || e.checkState.valid();
  case Role::RadioButton:
    return e.text.valid();
  case Role::Button:
  case Role::MenuItem:
  case Role::Icon:
    return e.action.valid();
  case Role::Slider:
    return e.number.valid();
  default:
    return false;
  }
}
namespace {
// Inside captioned fields and between scroll content and its bar. Containers declare their gap.
constexpr float kGap = 4;

// How far an arrow, a key or a line of text scrolls: one 18-unit row.
constexpr float kLine = 18;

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
// Preferred heights from the style: controls 22, labels/check/radio rows 18, and a captioned
// field's label, gap and field. Labels may reserve extra height for section spacing.
float heightOf(const Node &node) {
  if (node.element.control) {
    return node.element.control->height(node);
  }
  switch (node.element.role) {
  case Role::Separator:
    return MenuMetrics::kSeparator;
  case Role::MenuItem:
    return MenuMetrics::kRow;
  case Role::Label:
    return node.element.height > 0 ? node.element.height : 18;
  case Role::Checkbox:
  case Role::RadioButton:
    return 18;
  case Role::TextField:
    return node.element.compact ? 22 : 18 + kGap + 22;
  case Role::Button:
  case Role::Icon:
  case Role::ComboBox:
  case Role::ColorPicker:
    return 22;
  case Role::Scroll:
    return node.element.height > 0 ? node.element.height : 240;
  case Role::Slider:
    return node.element.height > 0                               ? node.element.height
           : node.element.orientation == Orientation::Horizontal ? 22
                                                                 : 100;
  case Role::Row: {
    float height = 0;
    for (const auto &child : node.children) {
      height = std::max(height, heightOf(child));
    }
    return height;
  }
  case Role::Menu:
  case Role::Column: {
    float height = 0;
    for (const auto &child : node.children) {
      height += heightOf(child) + node.element.gap;
    }
    return std::max(0.0f, height - node.element.gap);
  }
  }
  return 0;
}
// A control's own width when it declares none: a check/radio indicator and label, a button's
// label with 8 either side, at least 72, or what a control (ui/control.h) says.
// Zero for other controls, and when there is nothing to measure with, which leaves them taking the
// width they are given.
float natural(const Element &element, const Measure &measure) {
  if (element.width != 0 || !measure) {
    return 0;
  }
  if (element.control) {
    return element.control->width(element, measure);
  }
  if (element.role == Role::Checkbox || element.role == Role::RadioButton) {
    return std::ceil(measure(element.label)) + 22; // Leave room for the label focus rule.
  }
  if (element.role == Role::Button) {
    return std::max(72.0f, std::ceil(measure(element.label)) + 16);
  }
  return 0;
}
void arrange(Node &node, Rect bounds, Rect clip, const Measure &measure) {
  node.bounds = bounds;
  node.clip = intersect(bounds, clip);
  if (node.children.empty()) {
    node.contentHeight = 0;
    node.offset = 0;
    return;
  }
  node.contentHeight = 0;
  auto gap = node.element.gap;
  if (node.element.role == Role::Row) {
    float available = std::max(0.0f, bounds.width - gap * (node.children.size() - 1));
    auto declared = [&](const Node &child) {
      if (child.assigned) {
        return child.assigned;
      }
      return child.element.width ? child.element.width : natural(child.element, measure);
    };
    float fixed = 0;
    size_t flexible = 0;
    for (const auto &child : node.children) {
      fixed += declared(child);
      flexible += declared(child) == 0;
    }
    float share = flexible ? std::max(0.0f, available - fixed) / flexible : 0;
    float x = bounds.x;
    for (auto &child : node.children) {
      float own = declared(child);
      float width = own ? own * (fixed > available ? available / fixed : 1) : share;
      float height =
          node.element.alignTop ? std::min(heightOf(child), bounds.height) : bounds.height;
      arrange(child, {x, bounds.y, width, height}, node.clip, measure);
      x += width + gap;
    }
    node.offset = 0;
    return;
  }
  size_t flexible = 0;
  float fixed = gap * (node.children.size() - 1);
  for (const auto &child : node.children) {
    if (node.element.role == Role::Column && child.element.expand) {
      ++flexible;
    } else {
      fixed += heightOf(child);
    }
  }
  auto share = flexible ? std::max(0.0f, bounds.height - fixed) / flexible : 0;
  node.contentHeight = fixed + share * flexible;
  bool isMenu = node.element.role == Role::Menu;
  bool scrollable = node.element.role == Role::Scroll || isMenu;
  node.offset =
      scrollable ? std::clamp(node.offset, 0.0f, std::max(0.0f, node.contentHeight - bounds.height))
                 : 0;
  float y = bounds.y - node.offset;
  bool bar = scrollable && (!isMenu || node.contentHeight > bounds.height);
  float width = std::max(0.0f, bounds.width - (bar ? ScrollBar::kWidth + (isMenu ? 0 : kGap) : 0));

  // The aligned rows share one label column: the widest of their labels, plus 4.
  auto isAligned = [](const Node &child) {
    return child.element.role == Role::Row && child.element.aligned && !child.children.empty() &&
           child.children.front().element.role == Role::Label;
  };
  float column = 0;
  for (const auto &child : node.children) {
    if (isAligned(child)) {
      const auto &caption = child.children.front().element.label;
      column = std::max(column, measure ? std::ceil(measure(caption)) + 4 : width * 2 / 5);
    }
  }
  for (auto &child : node.children) {
    if (isAligned(child)) {
      child.children.front().assigned = column;
    }
  }
  for (auto &child : node.children) {
    float height =
        node.element.role == Role::Column && child.element.expand ? share : heightOf(child);
    float own = child.element.width ? std::min(child.element.width, width)
                                    : std::min(natural(child.element, measure), width);
    arrange(child, {bounds.x, y, own ? own : width, height}, node.clip, measure);
    y += height + gap;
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
  return (scrolling ? node.element.role == Role::Scroll || node.element.role == Role::Menu
                    : enabled(node.element))
             ? &node
             : nullptr;
}
std::vector<Node *> radioGroup(Node &root, const Element &element) {
  std::vector<Node *> members;
  visit(root, [&](Node &node) {
    if (node.element.role == Role::RadioButton && enabled(node.element) &&
        node.element.text.same(element.text)) {
      members.push_back(&node);
    }
  });
  return members;
}
Node *radioStop(const std::vector<Node *> &members) {
  for (auto member : members) {
    if (member->element.choice == member->element.text.get()) {
      return member;
    }
  }
  return members.empty() ? nullptr : members.front();
}
// What pressing Space on a control, or releasing the pointer on it, does. The action is copied
// before it runs, since it may replace the tree and the node with it.
void activate(Node &node) {
  auto action = node.element.action;
  // Controls activate through Tree::activateNode.
  if (node.element.role == Role::Checkbox) {
    if (node.element.checkState.valid()) {
      node.element.checkState.set(checkboxState(node.element) == CheckState::On ? CheckState::Off
                                                                                : CheckState::On);
    } else {
      node.element.checked.set(!node.element.checked.get());
    }
  } else if (node.element.role == Role::RadioButton) {
    if (node.element.text.get() == node.element.choice) {
      return;
    }
    node.element.text.set(node.element.choice);
  }
  action.invoke();
}
// Which part of a scroll bar a point on it is.
} // namespace
ScrollPart ScrollBar::at(float x, float y) const {
  if (up.contains(x, y)) {
    return ScrollPart::Up;
  }
  if (down.contains(x, y)) {
    return ScrollPart::Down;
  }
  if (thumb.contains(x, y)) {
    return ScrollPart::Thumb;
  }
  return y < thumb.y ? ScrollPart::PageUp : ScrollPart::PageDown;
}
namespace {
// The innermost scroll region whose bar holds a point.
Node *barAt(Node &node, float x, float y) {
  if (!node.clip.contains(x, y)) {
    return nullptr;
  }
  for (auto &child : node.children) {
    if (auto found = barAt(child, x, y)) {
      return found;
    }
  }
  if (node.element.role != Role::Scroll && node.element.role != Role::Menu) {
    return nullptr;
  }
  auto bar = ScrollBar::of(node);
  return bar.shown && bar.bar.contains(x, y) ? &node : nullptr;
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
  auto validate = [&](auto &&self, const Element &e) -> bool {
    if (e.id.empty() || !ids.insert(e.id).second || !std::isfinite(e.height) || e.height < 0 ||
        !std::isfinite(e.width) || e.width < 0 || !std::isfinite(e.gap) || e.gap < 0) {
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
    if (!e.children.empty() && e.role != Role::Row && e.role != Role::Column &&
        e.role != Role::Scroll && e.role != Role::Menu) {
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
    if (previous != kept.end() && previous->second->element.role == node.element.role) {
      node.offset = previous->second->offset;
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
  if (!focused || !enabled(focused->element) || previous == kept.end() ||
      previousRole != focused->element.role) {
    focus_.clear();
  }
  auto pointed = findMutable(hovered_);
  if (!pointed || !enabled(pointed->element)) {
    hovered_.clear();
  }
  // A press requires the same enabled role. A scroll drag belongs to other controls and outlives an
  // update that keeps them.
  if (!pressed_.empty()) {
    if (auto held = findMutable(pressed_);
        !held || !enabled(held->element) || held->element.role != pressedRole) {
      pressed_.clear();
      pressedByKey_ = false;
    }
  }
  if (!findMutable(scrollHeld_)) {
    dropScroll();
  }
  if (!findMutable(scrollPointed_)) {
    scrollPointed_.clear();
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
  arrange(root_, bounds, bounds, measure_);
  visit(root_, [&](Node &node) {
    if (node.element.control) {
      node.element.control->arranged(*this, node);
    }
  });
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
    if (parent.element.role != Role::Scroll && parent.element.role != Role::Menu) {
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
    if (enabled(child.element)) {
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
    std::vector<Id> order;
    visit(root_, [&](Node &n) {
      if (!enabled(n.element)) {
        return;
      }
      if (n.element.role == Role::RadioButton) {
        auto members = radioGroup(root_, n.element);
        if (members.front() == &n) {
          order.push_back(radioStop(members)->element.id);
        }
      } else {
        order.push_back(n.element.id);
      }
    });
    if (order.empty()) {
      return false;
    }
    auto current = focus_;
    if (auto focused = findMutable(focus_); focused && focused->element.role == Role::RadioButton) {
      auto stop = radioStop(radioGroup(root_, focused->element));
      if (stop) {
        current = stop->element.id;
      }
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
  if (const auto *focused = node->element.control.get()) {
    return focused->key(*this, *node, {key, shift, control, repeat});
  }
  auto role = node->element.role;
  if (role == Role::RadioButton &&
      (key == Key::Left || key == Key::Right || key == Key::Up || key == Key::Down)) {
    auto members = radioGroup(root_, node->element);
    auto found = std::find(members.begin(), members.end(), node);
    bool previous = key == Key::Left || key == Key::Up;
    auto index =
        (size_t(found - members.begin()) + (previous ? members.size() - 1 : 1)) % members.size();
    focus_ = members[index]->element.id;
    revealFocus();
    // Activation runs last: its callback can replace the tree.
    activateNode(*findMutable(focus_));
    return true;
  }
  if (key == Key::Space) {
    if (repeat) {
      return false;
    }
    pressed_ = node->element.id;
    pressedByKey_ = true;
    return true;
  }
  return scrollFocused(key);
}
void Tree::interrupt(const Id &id) {
  if (auto *node = findMutable(id); node && node->element.control) {
    node->element.control->interrupted(*this, *node);
  }
}
Id Tree::hitAt(float x, float y) {
  auto *node = hit(root_, x, y, false);
  return node ? node->element.id : Id{};
}
bool Tree::scrollFocused(Key key) {
  if (key != Key::Up && key != Key::Down && key != Key::PageUp && key != Key::PageDown) {
    return false;
  }
  std::vector<Node *> parents;
  path(root_, focus_, parents);
  for (auto it = parents.rbegin(); it != parents.rend(); ++it) {
    if ((*it)->element.role != Role::Scroll) {
      continue;
    }
    float distance = key == Key::PageUp || key == Key::PageDown ? (*it)->bounds.height : kLine;
    (*it)->offset += key == Key::Up || key == Key::PageUp ? -distance : distance;
    layout(width_, height_, padding_);
    return true;
  }
  return false;
}
void Tree::activateNode(Node &node) {
  if (const auto *control = node.element.control.get()) {
    control->activate(*this, node);
  } else {
    activate(node);
  }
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
ScrollBar ScrollBar::of(const Node &region) {
  if (region.element.role != Role::Scroll && region.element.role != Role::Menu) {
    return {};
  }
  return in(region.bounds, region.contentHeight, region.offset);
}
ScrollBar ScrollBar::in(Rect b, float content, float offset) {
  ScrollBar result;
  if (content <= b.height || b.height <= 0 || b.width < kWidth) {
    return result;
  }
  result.shown = true;
  result.bar = {b.x + b.width - kWidth, b.y, kWidth, b.height};
  result.up = {result.bar.x, b.y, kWidth, std::min(kArrow, b.height / 2)};
  result.down = {result.bar.x, b.y + b.height - result.up.height, kWidth, result.up.height};
  result.channel = {result.bar.x, result.up.y + result.up.height, kWidth,
                    std::max(0.0f, b.height - 2 * result.up.height)};
  float length =
      std::min(result.channel.height,
               std::max(kMinimumThumb, std::round(result.channel.height * b.height / content)));
  float travel = result.channel.height - length;
  float top = result.channel.y + std::round(travel * offset / (content - b.height));
  result.thumb = {result.channel.x + 1, top, kWidth - 2, length};
  return result;
}
// A press on a scroll bar: an arrow moves a row and the channel either side of the thumb a page,
// each held so repeat() can move more, and the thumb is held for dragging.
bool Tree::pressBar(float x, float y) {
  auto node = barAt(root_, x, y);
  if (!node) {
    return false;
  }
  auto bar = ScrollBar::of(*node);
  scrollHeld_ = node->element.id;
  scrollPart_ = bar.at(x, y);
  if (scrollPart_ == ScrollPart::Thumb) {
    grab_ = y - bar.thumb.y;
  } else {
    step();
  }
  return true;
}
// The scroll region bar a press is holding.
ScrollBar Tree::heldBar() const {
  const auto *node = find(scrollHeld_);
  return node ? ScrollBar::of(*node) : ScrollBar{};
}
// Moves the region the held arrow or channel scrolls by kLine units or a page. Returns whether it
// moved, which it does not at either end.
bool Tree::step() {
  bool up = scrollPart_ == ScrollPart::Up || scrollPart_ == ScrollPart::PageUp;
  bool page = scrollPart_ == ScrollPart::PageUp || scrollPart_ == ScrollPart::PageDown;
  auto node = findMutable(scrollHeld_);
  if (!node) {
    return false;
  }
  float by = page ? std::max(kLine, node->bounds.height - kLine) : kLine;
  float before = node->offset;
  node->offset += up ? -by : by;
  layout(width_, height_, padding_);
  return node->offset != before;
}
bool Tree::arrowSunk() const {
  if (scrollPart_ != ScrollPart::Up && scrollPart_ != ScrollPart::Down) {
    return false;
  }
  auto bar = heldBar();
  return (scrollPart_ == ScrollPart::Up ? bar.up : bar.down).contains(pointerX_, pointerY_);
}
bool Tree::repeating() const {
  if (const auto *open = overlay_.empty() ? nullptr : find(overlay_);
      open && open->element.control && open->element.control->overlayRepeating(*this, *open)) {
    return true;
  }
  return scrollPart_ != ScrollPart::None && scrollPart_ != ScrollPart::Thumb;
}
// A held arrow repeats while the pointer is on it; a held channel while the pointer is in the
// channel on the same side of the thumb, so the thumb stops when it reaches the pointer.
bool Tree::repeat() {
  if (auto *open = findMutable(overlay_);
      open && open->element.control && open->element.control->overlayRepeating(*this, *open)) {
    return open->element.control->overlayRepeat(*this, *open);
  }
  if (scrollPart_ == ScrollPart::Up || scrollPart_ == ScrollPart::Down) {
    return arrowSunk() && step();
  }
  if (scrollPart_ == ScrollPart::None || scrollPart_ == ScrollPart::Thumb) {
    return false;
  }
  auto bar = heldBar();
  return bar.channel.contains(pointerX_, pointerY_) &&
         bar.at(pointerX_, pointerY_) == scrollPart_ && step();
}
bool Tree::dropScroll() {
  if (scrollHeld_.empty()) {
    return false;
  }
  scrollHeld_.clear();
  scrollPart_ = ScrollPart::None;
  return true;
}
bool Tree::press(float x, float y, bool extend, unsigned clicks) {
  pointerX_ = x;
  pointerY_ = y;
  // An open overlay takes every press, and closes itself when one lands outside it.
  if (auto *open = findMutable(overlay_); open && open->element.control) {
    return open->element.control->overlayPress(*this, *open, x, y);
  }
  cancel();
  if (pressBar(x, y)) {
    return true;
  }
  auto node = hit(root_, x, y, false);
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
  if (const auto *control = node->element.control.get()) {
    auto id = node->element.id;
    switch (control->press(*this, *node, {x, y, extend, clicks, sameFocus})) {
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
  pressed_ = node->element.id;
  pressedByKey_ = false;
  hovered_ = pressed_;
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
  if (dropScroll()) {
    return true;
  }
  if (std::exchange(menuDrag_, false)) {
    if (auto node = hit(root_, x, y, false)) {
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
  auto node = hit(root_, x, y, false);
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
  dropped = dropScroll() || dropped;
  dropped = closeOverlay() || dropped;
  if (pressed_.empty()) {
    return dropped;
  }
  pressed_.clear();
  pressedByKey_ = false;
  return true;
}
bool Tree::hover(float x, float y) {
  // An open overlay follows the pointer itself; no scroll region's bar is pointed at under it.
  if (auto *open = findMutable(overlay_); open && open->element.control) {
    pointerX_ = x;
    pointerY_ = y;
    bool barChanged = !std::exchange(scrollPointed_, {}).empty();
    return open->element.control->overlayHover(*this, *open, x, y) || barChanged;
  }
  if (!captured_.empty()) {
    pointerX_ = x;
    pointerY_ = y;
    auto *node = findMutable(captured_);
    return node && node->element.control && node->element.control->drag(*this, *node, x, y);
  }
  // A held arrow sinks and repeats only while the pointer is over it, so moving on or off it
  // repaints.
  bool wasSunk = arrowSunk();
  pointerX_ = x;
  pointerY_ = y;
  bool sunkChanged = arrowSunk() != wasSunk;
  // A dragged region thumb follows the pointer, keeping the point it was taken by under it.
  if (scrollPart_ == ScrollPart::Thumb) {
    if (auto node = findMutable(scrollHeld_)) {
      auto bar = ScrollBar::of(*node);
      float travel = bar.channel.height - bar.thumb.height;
      if (travel > 0) {
        float along = std::clamp(y - grab_ - bar.channel.y, 0.0f, travel);
        node->offset = along / travel * (node->contentHeight - node->bounds.height);
        layout(width_, height_, padding_);
      }
    }
    return true;
  }

  auto region = barAt(root_, x, y);
  auto pointed = region ? region->element.id : Id{};
  bool barChanged = false;
  if (pointed != scrollPointed_) {
    scrollPointed_ = std::move(pointed);
    barChanged = true;
  }

  auto node = hit(root_, x, y, false);
  auto id = node ? node->element.id : Id{};
  if (!pressed_.empty() && !pressedByKey_ && id != pressed_) {
    id.clear();
  }
  bool menuChanged = root_.element.role == Role::Menu && focus_ != id;
  if (menuChanged) {
    focus_ = id;
  }
  return exchangeHover(std::move(id)) || menuChanged || barChanged || sunkChanged;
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
  bool barChanged = !scrollPointed_.empty();
  scrollPointed_.clear();
  return exchangeHover({}) || menuChanged || dropped || barChanged || overlayChanged;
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
  if (auto *target = hit(root_, x, y, false); target && target->element.control) {
    if (auto changed = target->element.control->wheel(*this, *target, distance)) {
      return *changed;
    }
  }
  wheeled_ = {};
  wheelCarried_ = 0;
  auto node = hit(root_, x, y, true);
  if (!node) {
    return false;
  }
  node->offset += distance;
  layout(width_, height_, padding_);
  return true;
}
} // namespace desktop::ui
