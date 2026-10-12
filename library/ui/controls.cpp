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
Element label(Id id, std::string text, LabelStyle style) {
  Element result;
  result.id = std::move(id);
  result.label = std::move(text);
  result.labelStyle = style;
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
Element comboBox(Id id, std::vector<std::string> choices, Binding<std::string> value,
                 Action changed) {
  Element result;
  result.id = std::move(id);
  result.role = Role::ComboBox;
  result.choices = std::move(choices);
  result.text = std::move(value);
  result.action = std::move(changed);
  return result;
}
Element colorPicker(Id id, std::string name, Binding<std::string> value, Action changed) {
  auto picker = label(id, name);
  picker.role = Role::ColorPicker;
  picker.text = value;
  picker.action = std::move(changed);
  picker.width = 44;
  auto hex = field(id + "-hex", std::move(name), value, true);
  hex.maxLength = 7;
  hex.width = 90;
  return row(id + "-color", {std::move(picker), std::move(hex)});
}
std::optional<uint32_t> parseColor(std::string_view hex) {
  if (hex.size() != 7 || hex.front() != '#') {
    return {};
  }
  uint32_t rgb = 0;
  for (char c : hex.substr(1)) {
    int digit = c >= '0' && c <= '9'   ? c - '0'
                : c >= 'a' && c <= 'f' ? c - 'a' + 10
                : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                       : -1;
    if (digit < 0) {
      return {};
    }
    rgb = (rgb << 4) | static_cast<uint32_t>(digit);
  }
  return rgb;
}
std::string formatColor(uint32_t rgb) {
  std::string hex = "#000000";
  constexpr char digits[] = "0123456789ABCDEF";
  for (size_t i = 1; i < hex.size(); ++i) {
    hex[i] = digits[(rgb >> ((6 - i) * 4)) & 15];
  }
  return hex;
}
ColorHSV ColorHSV::fromRGB(uint32_t rgb) {
  float r = ((rgb >> 16) & 255) / 255.0f;
  float g = ((rgb >> 8) & 255) / 255.0f;
  float b = (rgb & 255) / 255.0f;
  float high = std::max({r, g, b}), low = std::min({r, g, b}), delta = high - low;
  ColorHSV color{0, high > 0 ? delta / high : 0, high};
  if (delta > 0) {
    float sector = high == r   ? (g - b) / delta
                   : high == g ? (b - r) / delta + 2
                               : (r - g) / delta + 4;
    color.hue = sector / 6;
    if (color.hue < 0) {
      color.hue += 1;
    }
  }
  return color;
}
uint32_t ColorHSV::rgb() const {
  float h = std::clamp(hue, 0.0f, 1.0f) * 6;
  float s = std::clamp(saturation, 0.0f, 1.0f), v = std::clamp(brightness, 0.0f, 1.0f);
  float chroma = v * s, x = chroma * (1 - std::abs(std::fmod(h, 2.0f) - 1)), m = v - chroma;
  float r = 0, g = 0, b = 0;
  switch (static_cast<int>(h) % 6) {
  case 0:
    r = chroma;
    g = x;
    break;
  case 1:
    r = x;
    g = chroma;
    break;
  case 2:
    g = chroma;
    b = x;
    break;
  case 3:
    g = x;
    b = chroma;
    break;
  case 4:
    r = x;
    b = chroma;
    break;
  case 5:
    r = chroma;
    b = x;
    break;
  }
  auto byte = [m](float channel) {
    return static_cast<uint32_t>(std::lround((channel + m) * 255));
  };
  return (byte(r) << 16) | (byte(g) << 8) | byte(b);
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
Element slider(Id id, std::string name, Binding<float> value, float minimum, float maximum,
               float step, float page, Action changed) {
  auto result = label(std::move(id), std::move(name));
  result.role = Role::Slider;
  result.number = std::move(value);
  result.minimum = minimum;
  result.maximum = std::max(minimum, maximum);
  result.step = step > 0 ? step : 1;
  result.page = page > 0 ? page : result.step;
  result.action = std::move(changed);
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
// label with 8 either side, or a combo box's widest choice with room for its text inset, its
// drop button and its ring.
// Buttons and combo boxes have a minimum of 72.
// Zero for other controls, and when there is nothing to measure with, which leaves them taking the
// width they are given.
float natural(const Element &element, const Measure &measure) {
  if (element.width != 0 || !measure) {
    return 0;
  }
  if (element.role == Role::Checkbox || element.role == Role::RadioButton) {
    return std::ceil(measure(element.label)) + 22; // Leave room for the label focus rule.
  }
  if (element.role == Role::Button) {
    return std::max(72.0f, std::ceil(measure(element.label)) + 16);
  }
  if (element.role == Role::ComboBox) {
    float widest = 0;
    for (const auto &choice : element.choices) {
      widest = std::max(widest, measure(choice));
    }
    // 4 before the text, 4 between it and the 11-unit button, and the 2-unit ring after it.
    return std::max(72.0f, std::ceil(widest) + 4 + 4 + 11 + 2);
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
// A slider's value kept to its range and to whole steps from its minimum.
float kept(const Element &slider, float value) {
  if (!std::isfinite(value)) {
    value = slider.minimum;
  }
  if (value <= slider.minimum || value >= slider.maximum) {
    return std::clamp(value, slider.minimum, slider.maximum);
  }
  auto steps = std::round((value - slider.minimum) / slider.step);
  return std::clamp(slider.minimum + steps * slider.step, slider.minimum, slider.maximum);
}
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
  auto build = [&](auto &&self, Element e) -> Node {
    Node node;
    auto children = std::move(e.children);
    e.children.clear();
    // A window host shows declared popups; the tree keeps none of their content.
    e.popups.clear();
    node.element = std::move(e);
    auto previous = kept.find(node.element.id);
    if (previous != kept.end() && previous->second->element.role == node.element.role) {
      auto &old = *previous->second;
      node.caret = old.caret;
      node.anchor = old.anchor;
      node.offset = old.offset;
      node.textOffset = old.textOffset;
      if (old.element.text.same(node.element.text) &&
          old.element.maxLength == node.element.maxLength &&
          old.element.secret == node.element.secret) {
        node.editing = std::move(old.editing);
      }
    } else {
      node.caret = node.anchor = node.element.text.get().size();
    }
    if (node.element.role == Role::TextField) {
      syncText(node);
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
  auto pressedOrientation =
      pressed == kept.end() ? Orientation::Horizontal : pressed->second->element.orientation;
  auto pressedBinding = pressed == kept.end() ? Binding<float>{} : pressed->second->element.number;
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
  // A press requires the same enabled role; slider grabs also require the same binding and axis.
  // A list or scroll drag belongs to other controls and outlives an update that keeps them.
  if (!pressed_.empty()) {
    if (auto held = findMutable(pressed_);
        !held || !enabled(held->element) || held->element.role != pressedRole ||
        (pressedRole == Role::Slider && (held->element.orientation != pressedOrientation ||
                                         !held->element.number.same(pressedBinding)))) {
      pressed_.clear();
      pressedByKey_ = false;
    }
  }
  if (!findMutable(scrollHeld_)) {
    dropScroll();
  }
  if (auto combo = findMutable(opened_); !combo || !enabled(combo->element)) {
    close();
  } else {
    highlight_ = std::min(highlight_, combo->element.choices.size() - 1);
  }
  if (!findMutable(scrollPointed_)) {
    scrollPointed_.clear();
  }
  if (auto dragging = findMutable(textDrag_);
      !dragging || !enabled(dragging->element) || dragging->element.role != Role::TextField) {
    textDrag_.clear();
  }
  if (!colorOpened_.empty()) {
    auto picker = find(colorOpened_);
    if (!picker || picker->element.role != Role::ColorPicker || !enabled(picker->element) ||
        !picker->element.text.same(colorBinding_)) {
      closeColor();
    } else {
      syncColor();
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
    if (node.element.role == Role::TextField) {
      syncText(node);
      revealCaret(node);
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
    closeColor();
    textDrag_.clear();
    if (auto node = findMutable(focus_)) {
      node->editing.group = TextEdit::None;
    }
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
      activate(*node);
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
  textDrag_.clear();
  if (!colorOpened_.empty()) {
    if (key != Key::Tab) {
      return colorKey(key, control, repeat);
    }
    closeColor();
  }
  if (control) {
    auto node = findMutable(focus_);
    return node && enabled(node->element) && node->element.role == Role::TextField &&
           textKey(*node, key, shift, true);
  }
  if (auto node = findMutable(focus_); node && key == Key::Tab) {
    node->editing.group = TextEdit::None;
  }
  if (root_.element.role == Role::Menu) {
    return menuKey(key, repeat);
  }
  // An open list takes the keys that move and choose in it; Tab closes it and moves on.
  if (!opened_.empty()) {
    if (repeat && (key == Key::Enter || key == Key::Space)) {
      return false;
    }
    bool handled = comboKey(key);
    if (handled || key != Key::Tab) {
      return handled;
    }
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
    activate(*target);
    return true;
  }
  auto node = findMutable(focus_);
  if (!node || !enabled(node->element)) {
    return false;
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
    activate(*findMutable(focus_));
    return true;
  }
  if (role == Role::ColorPicker && key == Key::Space) {
    return !repeat && openColor(*node);
  }
  if (role == Role::Slider) {
    auto &e = node->element;
    auto value = e.number.get();
    switch (key) {
    case Key::Up:
    case Key::Right:
      return slide(*node, value + e.step);
    case Key::Down:
    case Key::Left:
      return slide(*node, value - e.step);
    case Key::PageUp:
      return slide(*node, value + e.page);
    case Key::PageDown:
      return slide(*node, value - e.page);
    case Key::Home:
      return slide(*node, e.minimum);
    case Key::End:
      return slide(*node, e.maximum);
    default:
      return false;
    }
  }
  if (role == Role::ComboBox) {
    auto &choices = node->element.choices;
    auto found = std::find(choices.begin(), choices.end(), node->element.text.get());
    size_t at = static_cast<size_t>(found - choices.begin());
    bool chosen = found != choices.end();
    switch (key) {
    case Key::Space:
      return !repeat && open(*node);
    case Key::Up:
      return chosen && at > 0 && choose(*node, at - 1);
    case Key::Down:
      return (!chosen || at + 1 < choices.size()) && choose(*node, chosen ? at + 1 : 0);
    case Key::Home:
      return choose(*node, 0);
    case Key::End:
      return choose(*node, choices.size() - 1);
    default:
      break;
    }
  }
  if (key == Key::Space && role != Role::TextField) {
    if (repeat) {
      return false;
    }
    pressed_ = node->element.id;
    pressedByKey_ = true;
    return true;
  }
  if (key == Key::Up || key == Key::Down || key == Key::PageUp || key == Key::PageDown) {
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
  }
  if (role != Role::TextField) {
    return false;
  }
  return textKey(*node, key, shift, false);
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
    activate(*node);
  }
  return true;
}
bool Tree::text(std::string value) {
  auto target = textTarget();
  if (!target || value.empty()) {
    return false;
  }
  auto node = findMutable(target->id);
  textDrag_.clear();
  return edit(*node, std::min(node->caret, node->anchor), std::max(node->caret, node->anchor),
              std::move(value), TextEdit::Insert);
}
Rect Tree::textBox(const Node &node) {
  auto b = node.bounds;
  return {b.x, node.element.compact ? b.y : b.y + b.height - 22, b.width, 22};
}
void Tree::syncText(Node &node) {
  auto value = node.element.text.get();
  if (!node.editing.identity || value != node.editing.value) {
    auto revision = node.editing.revision + 1;
    node.editing = {};
    node.editing.identity = nextTextIdentity_++;
    node.editing.revision = revision;
    node.editing.value = std::move(value);
  }
  node.caret = std::min(node.caret, node.editing.value.size());
  node.anchor = std::min(node.anchor, node.editing.value.size());
}
void Tree::revealCaret(Node &node) {
  auto width = [&](std::string_view text) {
    return measure_ ? measure_(text) : static_cast<float>(text.size()) * 8;
  };
  auto displayed = node.element.displayText();
  auto value = std::string_view(displayed);
  float visible = std::max(0.0f, textBox(node).width - 9);
  float caret = width(value.substr(0, node.caret));
  // Keep the viewport stable until the active end crosses an edge, including after resize.
  node.textOffset = std::clamp(node.textOffset, 0.0f, std::max(0.0f, width(value) - visible));
  node.textOffset = std::max(0.0f, std::clamp(node.textOffset, caret - visible, caret));
}
size_t Tree::caretAt(const Node &node, float x) const {
  auto displayed = node.element.displayText();
  auto value = std::string_view(displayed);
  auto width = [&](size_t count) {
    return measure_ ? measure_(value.substr(0, count)) : static_cast<float>(count) * 8;
  };
  float along = x - textBox(node).x - 4 + node.textOffset;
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
namespace {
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
} // namespace
bool Tree::edit(Node &node, size_t first, size_t last, std::string value, TextEdit kind) {
  if (!std::all_of(value.begin(), value.end(),
                   [](unsigned char c) { return c >= 32 && c <= 126; })) {
    return false;
  }
  auto &state = node.editing;
  auto next = state.value;
  next.replace(first, last - first, value);
  if (!value.empty() && next.size() > node.element.maxLength) {
    return false;
  }
  if (next == state.value) {
    bool changed = node.caret != first + value.size() || node.anchor != first + value.size();
    node.caret = node.anchor = first + value.size();
    state.group = TextEdit::None;
    revealCaret(node);
    return changed;
  }
  bool grouped = kind != TextEdit::None && kind == state.group && node.caret == node.anchor;
  // Bulk insertions and selection replacements are separate undo steps.
  if (kind == TextEdit::Insert && (value.size() != 1 || first != last)) {
    grouped = false;
    kind = TextEdit::None;
  }
  if (!grouped) {
    remember(state.undo, {state.value, node.caret, node.anchor});
  }
  state.redo.clear();
  state.group = kind;
  state.value = std::move(next);
  ++state.revision;
  node.caret = node.anchor = first + value.size();
  node.element.text.set(state.value);
  revealCaret(node);
  return true;
}
bool Tree::textKey(Node &node, Key key, bool shift, bool control) {
  syncText(node);
  auto &state = node.editing;
  size_t first = std::min(node.caret, node.anchor), last = std::max(node.caret, node.anchor);
  if (key == Key::Undo || key == Key::Redo) {
    state.group = TextEdit::None;
    auto &from = key == Key::Undo ? state.undo : state.redo;
    auto &to = key == Key::Undo ? state.redo : state.undo;
    if (from.empty()) {
      return false;
    }
    remember(to, {state.value, node.caret, node.anchor});
    auto snapshot = std::move(from.back());
    from.pop_back();
    state.value = std::move(snapshot.value);
    node.caret = snapshot.caret;
    node.anchor = snapshot.anchor;
    ++state.revision;
    node.element.text.set(state.value);
    revealCaret(node);
    return true;
  }
  if (key == Key::Backspace || key == Key::Delete) {
    if (first == last) {
      if (key == Key::Backspace) {
        first = control ? wordLeft(state.value, first) : (first ? first - 1 : 0);
      } else {
        last = control ? wordRight(state.value, last) : std::min(last + 1, state.value.size());
      }
    }
    return edit(node, first, last, {},
                control || node.caret != node.anchor ? TextEdit::None
                : key == Key::Backspace              ? TextEdit::Backspace
                                                     : TextEdit::Delete);
  }
  size_t next = node.caret;
  switch (key) {
  case Key::Left:
    next = !shift && first != last ? first
           : control               ? wordLeft(state.value, next)
                                   : (next ? next - 1 : 0);
    break;
  case Key::Right:
    next = !shift && first != last ? last
           : control               ? wordRight(state.value, next)
                                   : std::min(next + 1, state.value.size());
    break;
  case Key::Home:
    next = 0;
    break;
  case Key::End:
    next = state.value.size();
    break;
  case Key::SelectAll:
    node.anchor = 0;
    next = state.value.size();
    shift = true;
    break;
  default:
    state.group = TextEdit::None;
    return false;
  }
  state.group = TextEdit::None;
  node.caret = next;
  if (!shift) {
    node.anchor = next;
  }
  revealCaret(node);
  return true;
}
std::optional<TextTarget> Tree::textTarget() {
  auto node = findMutable(focus_);
  if (!active_ || !node || !enabled(node->element) || node->element.role != Role::TextField) {
    return {};
  }
  syncText(*node);
  return TextTarget{focus_,
                    node->editing.identity,
                    node->editing.revision,
                    {node->editing.value, node->caret, node->anchor},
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
  textDrag_.clear();
  return edit(*node, std::min(node->caret, node->anchor), std::max(node->caret, node->anchor),
              std::move(value), TextEdit::None);
}
std::optional<TextTarget> Tree::contextText(float x, float y) {
  if (!active_ || !opened_.empty() || !colorOpened_.empty()) {
    return {};
  }
  auto node = hit(root_, x, y, false);
  if (!node || node->element.role != Role::TextField) {
    return {};
  }
  cancel();
  syncText(*node);
  if (auto previous = findMutable(focus_)) {
    previous->editing.group = TextEdit::None;
  }
  focus_ = node->element.id;
  node->editing.group = TextEdit::None;
  auto at = caretAt(*node, x);
  auto first = std::min(node->caret, node->anchor);
  auto last = std::max(node->caret, node->anchor);
  auto width = [&](size_t count) {
    return measure_ ? measure_(std::string_view(node->editing.value).substr(0, count))
                    : float(count) * 8;
  };
  float along = x - textBox(*node).x - 4 + node->textOffset;
  if (first == last || along < width(first) || along >= width(last)) {
    node->caret = node->anchor = at;
  }
  hovered_ = focus_;
  revealCaret(*node);
  return textTarget();
}
bool Tree::dragText(float x) {
  auto node = findMutable(textDrag_);
  if (!node) {
    return false;
  }
  syncText(*node);
  size_t previous = node->caret;
  auto at = caretAt(*node, x);
  if (textClicks_ == 2) {
    auto range = wordRange(node->editing.value, at);
    node->anchor = at < textFirst_ ? textLast_ : textFirst_;
    node->caret = at < textFirst_ ? range.first : std::max(textLast_, range.second);
  } else if (textClicks_ == 1) {
    node->caret = at;
  }
  revealCaret(*node);
  return previous != node->caret;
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
Trackbar Trackbar::of(const Node &slider) {
  Trackbar result;
  const auto &e = slider.element;
  const auto b = slider.bounds;
  float range = e.maximum - e.minimum;
  float fraction = range > 0 ? (kept(e, e.number.get()) - e.minimum) / range : 0;
  bool horizontal = e.orientation == Orientation::Horizontal;
  result.start = horizontal ? b.x : b.y;
  result.travel = std::max(0.0f, (horizontal ? b.width : b.height) - kThumbHeight);
  float position =
      result.start + std::round((horizontal ? fraction : 1 - fraction) * result.travel);
  if (horizontal) {
    result.thumb = {position, b.y + std::floor((b.height - kThumbWidth) / 2), kThumbHeight,
                    kThumbWidth};
    result.channel = {b.x + 5, result.thumb.y + std::floor((kThumbWidth - kChannelWidth) / 2),
                      std::max(0.0f, b.width - 10), kChannelWidth};
  } else {
    result.thumb = {b.x + std::floor((b.width - kThumbWidth) / 2), position, kThumbWidth,
                    kThumbHeight};
    result.channel = {result.thumb.x + std::floor((kThumbWidth - kChannelWidth) / 2), b.y + 5,
                      kChannelWidth, std::max(0.0f, b.height - 10)};
  }
  return result;
}
float Trackbar::valueAt(const Element &slider, const Trackbar &bar, float position) {
  if (bar.travel <= 0) {
    return slider.minimum;
  }
  float fraction = std::clamp((position - bar.start) / bar.travel, 0.0f, 1.0f);
  if (slider.orientation == Orientation::Vertical) {
    fraction = 1 - fraction;
  }
  return kept(slider, slider.minimum + fraction * (slider.maximum - slider.minimum));
}
// Moves a slider to `value`, kept to its range and steps, and runs its action if that changed it.
// The action runs last, since it may replace the tree.
bool Tree::slide(Node &slider, float value) {
  auto &e = slider.element;
  auto next = kept(e, value);
  if (next == e.number.get()) {
    return false;
  }
  auto action = e.action;
  e.number.set(next);
  action.invoke();
  return true;
}
namespace {
// Which part of `bar` a point on it is: an arrow, the thumb, or the channel on one side of it.
ScrollPart partAt(const ScrollBar &bar, float x, float y) {
  if (bar.up.contains(x, y)) {
    return ScrollPart::Up;
  }
  if (bar.down.contains(x, y)) {
    return ScrollPart::Down;
  }
  if (bar.thumb.contains(x, y)) {
    return ScrollPart::Thumb;
  }
  return y < bar.thumb.y ? ScrollPart::PageUp : ScrollPart::PageDown;
}
} // namespace
// A press on a scroll bar: an arrow moves a row and the channel either side of the thumb a page,
// each held so repeat() can move more, and the thumb is held for dragging.
bool Tree::pressBar(float x, float y) {
  auto node = barAt(root_, x, y);
  if (!node) {
    return false;
  }
  auto bar = ScrollBar::of(*node);
  scrollHeld_ = node->element.id;
  scrollPart_ = partAt(bar, x, y);
  if (scrollPart_ == ScrollPart::Thumb) {
    grab_ = y - bar.thumb.y;
  } else {
    step();
  }
  return true;
}
// The bar a press is holding: an open list's, or a scroll region's.
ScrollBar Tree::heldBar() const {
  if (!opened_.empty() && scrollHeld_ == opened_) {
    return dropDown().bar;
  }
  const auto *node = find(scrollHeld_);
  return node ? ScrollBar::of(*node) : ScrollBar{};
}
// Moves what the held arrow or channel scrolls by one step: a row or a page of an open list, or
// kLine units or a page of a region. Returns whether it moved, which it does not at either end.
bool Tree::step() {
  bool up = scrollPart_ == ScrollPart::Up || scrollPart_ == ScrollPart::PageUp;
  bool page = scrollPart_ == ScrollPart::PageUp || scrollPart_ == ScrollPart::PageDown;
  if (!opened_.empty() && scrollHeld_ == opened_) {
    auto shown = dropDown();
    const size_t limit = find(opened_)->element.choices.size() - shown.count;
    const size_t by = !page ? 1 : shown.count > 1 ? shown.count - 1 : 1;
    first_ = up ? shown.first - std::min(shown.first, by) : std::min(limit, shown.first + by);
    return first_ != shown.first;
  }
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
// A held arrow repeats while the pointer is on it; a held channel while the pointer is in the
// channel on the same side of the thumb, so the thumb stops when it reaches the pointer.
bool Tree::repeat() {
  if (scrollPart_ == ScrollPart::Up || scrollPart_ == ScrollPart::Down) {
    return arrowSunk() && step();
  }
  if (!repeating()) {
    return false;
  }
  auto bar = heldBar();
  return bar.channel.contains(pointerX_, pointerY_) &&
         partAt(bar, pointerX_, pointerY_) == scrollPart_ && step();
}
bool Tree::dropScroll() {
  if (scrollHeld_.empty()) {
    return false;
  }
  scrollHeld_.clear();
  scrollPart_ = ScrollPart::None;
  return true;
}
DropDown Tree::dropDown() const {
  DropDown result;
  const auto *combo = find(opened_);
  if (!combo || combo->element.choices.empty() ||
      (listInPopup() && (listArea_.width <= 0 || listArea_.height <= 0))) {
    return result;
  }
  const auto &b = combo->bounds;
  const size_t total = combo->element.choices.size();
  const float top = listInPopup() ? listArea_.y : b.y + b.height;
  const float room = listInPopup() ? listArea_.height - 2 : height_ - top - 2;
  const size_t fits = room >= DropDown::kRow ? static_cast<size_t>(room / DropDown::kRow) : 1;
  result.count = std::min(total, fits);
  result.first = std::min(first_, total - result.count);
  result.list = {listInPopup() ? listArea_.x : b.x, top, listInPopup() ? listArea_.width : b.width,
                 listInPopup() ? listArea_.height
                               : static_cast<float>(result.count) * DropDown::kRow + 2};
  result.bar = ScrollBar::in(
      {result.list.x + 1, result.list.y + 1, result.list.width - 2, result.list.height - 2},
      static_cast<float>(total) * DropDown::kRow,
      static_cast<float>(result.first) * DropDown::kRow);
  result.shown = true;
  return result;
}
void Tree::listViewport(Rect area) {
  listArea_ = area;
  revealHighlight();
}
bool Tree::open(Node &combo) {
  auto &choices = combo.element.choices;
  if (choices.empty()) {
    return false;
  }
  focus_ = combo.element.id;
  opened_ = combo.element.id;
  if (hovered_ != opened_) {
    hovered_.clear();
  }
  auto found = std::find(choices.begin(), choices.end(), combo.element.text.get());
  highlight_ = found == choices.end() ? 0 : static_cast<size_t>(found - choices.begin());
  first_ = highlight_;
  revealHighlight();
  return true;
}
bool Tree::close() {
  if (opened_.empty()) {
    return false;
  }
  if (scrollHeld_ == opened_) {
    dropScroll();
  }
  if (scrollPointed_ == opened_) {
    scrollPointed_.clear();
  }
  opened_.clear();
  return true;
}
// A press on an open list's scroll bar, which scrolls the rows as a region's bar scrolls content:
// an arrow moves a row and the channel a page, each held to repeat, and the thumb is held for
// dragging. The highlight stays.
bool Tree::pressListBar(float x, float y) {
  auto shown = dropDown();
  const auto &bar = shown.bar;
  if (!bar.shown || !bar.bar.contains(x, y)) {
    return false;
  }
  scrollHeld_ = opened_;
  scrollPart_ = partAt(bar, x, y);
  if (scrollPart_ == ScrollPart::Thumb) {
    grab_ = y - bar.thumb.y;
    first_ = shown.first;
  } else {
    step();
  }
  return true;
}
// Scrolls the open list the least that shows the highlighted row.
void Tree::revealHighlight() {
  auto shown = dropDown();
  if (!shown.shown) {
    return;
  }
  if (highlight_ < shown.first) {
    first_ = highlight_;
  } else if (highlight_ >= shown.first + shown.count) {
    first_ = highlight_ + 1 - shown.count;
  } else {
    first_ = shown.first;
  }
}
// Sets a combo box to a choice and closes its list. The action runs only if the value changed, and
// runs last, since it may replace the tree.
bool Tree::choose(Node &combo, size_t index) {
  auto &e = combo.element;
  if (index >= e.choices.size()) {
    return false;
  }
  bool changed = e.text.get() != e.choices[index];
  auto action = e.action;
  e.text.set(e.choices[index]);
  if (opened_ == e.id) {
    close();
  }
  if (changed) {
    action.invoke();
  }
  return true;
}
bool Tree::comboKey(Key key) {
  auto combo = findMutable(opened_);
  if (!combo) {
    close();
    return false;
  }
  const size_t count = combo->element.choices.size();
  const auto shown = dropDown();
  const size_t page = shown.count > 1 ? shown.count - 1 : 1;
  switch (key) {
  case Key::Up:
    highlight_ -= highlight_ > 0 ? 1 : 0;
    break;
  case Key::Down:
    highlight_ += highlight_ + 1 < count ? 1 : 0;
    break;
  case Key::PageUp:
    highlight_ -= std::min(highlight_, page);
    break;
  case Key::PageDown:
    highlight_ = std::min(count - 1, highlight_ + page);
    break;
  case Key::Home:
    highlight_ = 0;
    break;
  case Key::End:
    highlight_ = count - 1;
    break;
  case Key::Enter:
  case Key::Space:
    return choose(*combo, highlight_);
  case Key::Escape:
    return close();
  case Key::Tab:
    close();
    return false;
  default:
    return false;
  }
  revealHighlight();
  return true;
}
bool Tree::openColor(Node &picker) {
  close();
  colorOpened_ = picker.element.id;
  colorBinding_ = picker.element.text;
  colorValue_.clear();
  color_ = {};
  colorDrag_ = ColorDrag::None;
  syncColor();
  hovered_ = colorOpened_;
  return true;
}
bool Tree::closeColor() {
  if (colorOpened_.empty()) {
    return false;
  }
  colorOpened_.clear();
  colorBinding_ = {};
  colorDrag_ = ColorDrag::None;
  hovered_.clear();
  return true;
}
void Tree::syncColor() {
  auto value = colorBinding_.get();
  if (value != colorValue_) {
    colorValue_ = value;
    color_ = ColorHSV::fromRGB(parseColor(value).value_or(0));
  }
}
ColorPanel Tree::colorPanel() const {
  ColorPanel result;
  auto picker = find(colorOpened_);
  if (!picker || !enabled(picker->element)) {
    return result;
  }
  float width = std::min(220.0f, width_), height = std::min(206.0f, height_);
  float x = std::clamp(picker->bounds.x, 0.0f, width_ - width);
  float below = picker->bounds.y + picker->bounds.height;
  float y = below + height <= height_ ? below : picker->bounds.y - height;
  y = std::clamp(y, 0.0f, height_ - height);
  result.shown = true;
  result.panel = {x, y, width, height};
  float inside = std::max(0.0f, width - 16), spectrumHeight = std::max(0.0f, height - 78);
  result.spectrum = {x + 8, y + 8, inside, spectrumHeight};
  result.hue = {x + 8, y + 16 + spectrumHeight, inside,
                std::clamp(height - spectrumHeight - 24, 0.0f, 16.0f)};
  result.color = color_;
  return result;
}
bool Tree::writeColor() {
  auto picker = findMutable(colorOpened_);
  if (!picker || !enabled(picker->element)) {
    return closeColor();
  }
  auto value = formatColor(color_.rgb());
  if (value == colorBinding_.get()) {
    return false;
  }
  colorValue_ = value;
  colorBinding_.set(std::move(value));
  auto action = picker->element.action;
  action.invoke();
  return true;
}
bool Tree::dragColor(float x, float y) {
  if (colorDrag_ == ColorDrag::None) {
    return false;
  }
  auto panel = colorPanel();
  auto area = colorDrag_ == ColorDrag::Hue ? panel.hue : panel.spectrum;
  if (!panel.shown || area.width <= 0 || area.height <= 0) {
    return false;
  }
  auto before = color_;
  float along = std::clamp((x - area.x) / area.width, 0.0f, 1.0f);
  if (colorDrag_ == ColorDrag::Hue) {
    color_.hue = along;
  } else {
    color_.saturation = along;
    color_.brightness = 1 - std::clamp((y - area.y) / area.height, 0.0f, 1.0f);
  }
  bool changed = before.hue != color_.hue || before.saturation != color_.saturation ||
                 before.brightness != color_.brightness;
  return writeColor() || changed;
}
bool Tree::colorKey(Key key, bool control, bool repeat) {
  if (key == Key::Escape || key == Key::Enter || key == Key::Space) {
    return !repeat && closeColor();
  }
  auto before = color_;
  if (control && (key == Key::Left || key == Key::Right)) {
    color_.hue = std::fmod(color_.hue + (key == Key::Left ? -1.0f : 1.0f) / 360 + 1, 1.0f);
  } else if (!control) {
    switch (key) {
    case Key::Left:
      color_.saturation = std::max(0.0f, color_.saturation - 0.01f);
      break;
    case Key::Right:
      color_.saturation = std::min(1.0f, color_.saturation + 0.01f);
      break;
    case Key::Down:
      color_.brightness = std::max(0.0f, color_.brightness - 0.01f);
      break;
    case Key::Up:
      color_.brightness = std::min(1.0f, color_.brightness + 0.01f);
      break;
    default:
      return false;
    }
  } else {
    return false;
  }
  bool changed = before.hue != color_.hue || before.saturation != color_.saturation ||
                 before.brightness != color_.brightness;
  return writeColor() || changed;
}
bool Tree::press(float x, float y, bool extend, unsigned clicks) {
  pointerX_ = x;
  pointerY_ = y;
  if (!colorOpened_.empty()) {
    auto panel = colorPanel();
    if (panel.spectrum.contains(x, y)) {
      colorDrag_ = ColorDrag::Spectrum;
      dragColor(x, y);
    } else if (panel.hue.contains(x, y)) {
      colorDrag_ = ColorDrag::Hue;
      dragColor(x, y);
    } else if (!panel.panel.contains(x, y)) {
      closeColor();
    }
    return true;
  }
  // With a list open, a press on the list is chosen by its release, a press on the box closes the
  // list again, and a press anywhere else only closes it.
  if (!opened_.empty()) {
    if (pressListBar(x, y)) {
      return true;
    }
    auto shown = dropDown();
    if (shown.shown && shown.list.contains(x, y)) {
      return true;
    }
    close();
    return true;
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
  if (auto previous = findMutable(focus_)) {
    previous->editing.group = TextEdit::None;
  }
  focus_ = node->element.id;
  if (node->element.role == Role::ColorPicker) {
    return openColor(*node);
  }
  if (node->element.role == Role::ComboBox) {
    return open(*node);
  }
  if (node->element.role == Role::Slider) {
    // Held by the point it was taken by, or by its middle after jumping to a press beside it.
    pressed_ = node->element.id;
    pressedByKey_ = false;
    hovered_ = pressed_;
    auto bar = Trackbar::of(*node);
    bool horizontal = node->element.orientation == Orientation::Horizontal;
    float position = horizontal ? x : y;
    if (bar.thumb.contains(x, y)) {
      grab_ = position - (horizontal ? bar.thumb.x : bar.thumb.y);
    } else {
      grab_ = Trackbar::kThumbHeight / 2;
      slide(*node, Trackbar::valueAt(node->element, bar, position - grab_));
    }
    return true;
  }
  if (node->element.role == Role::TextField) {
    syncText(*node);
    node->editing.group = TextEdit::None;
    node->caret = caretAt(*node, x);
    if (!extend || !sameFocus) {
      node->anchor = node->caret;
    }
    textClicks_ = std::clamp(clicks, 1u, 3u);
    if (textClicks_ == 2) {
      auto range = wordRange(node->editing.value, node->caret);
      node->anchor = range.first;
      node->caret = range.second;
    } else if (textClicks_ == 3) {
      node->anchor = 0;
      node->caret = node->editing.value.size();
    }
    textFirst_ = std::min(node->caret, node->anchor);
    textLast_ = std::max(node->caret, node->anchor);
    textDrag_ = node->element.id;
    hovered_ = textDrag_;
    revealCaret(*node);
  } else {
    pressed_ = node->element.id;
    pressedByKey_ = false;
    hovered_ = pressed_;
  }
  return true;
}
bool Tree::release(float x, float y) {
  if (!colorOpened_.empty()) {
    bool dragged = colorDrag_ != ColorDrag::None;
    bool changed = dragColor(x, y);
    colorDrag_ = ColorDrag::None;
    return dragged || changed;
  }
  if (!textDrag_.empty()) {
    dragText(x);
    textDrag_.clear();
    hover(x, y);
    return true;
  }
  if (dropScroll()) {
    return true;
  }
  if (std::exchange(menuDrag_, false)) {
    if (auto node = hit(root_, x, y, false)) {
      activate(*node);
    }
    hover(x, y);
    return true;
  }
  // A release on a row of an open list chooses it, including one ending a drag from the box, as in
  // Windows. A release anywhere else leaves the list open.
  if (!opened_.empty()) {
    auto shown = dropDown();
    for (size_t row = 0; row < shown.count; ++row) {
      if (shown.row(row).contains(x, y)) {
        return choose(*findMutable(opened_), shown.first + row);
      }
    }
    return false;
  }
  if (pressed_.empty() || pressedByKey_) {
    return false;
  }
  auto held = std::move(pressed_);
  pressed_.clear();
  // A slider moved as it was dragged, so letting go of it does nothing more.
  auto holding = findMutable(held);
  auto node = hit(root_, x, y, false);
  if (node && node->element.id == held && holding->element.role != Role::Slider) {
    activate(*node);
  }
  // Hover follows the pointer again, over whatever the action left in the tree.
  hover(x, y);
  return true;
}
bool Tree::cancel() {
  bool dropped = !textDrag_.empty();
  textDrag_.clear();
  dropped = std::exchange(menuDrag_, false) || dropped;
  dropped = dropScroll() || dropped;
  dropped = close() || dropped;
  dropped = closeColor() || dropped;
  if (pressed_.empty()) {
    return dropped;
  }
  pressed_.clear();
  pressedByKey_ = false;
  return true;
}
bool Tree::hover(float x, float y) {
  if (!colorOpened_.empty()) {
    pointerX_ = x;
    pointerY_ = y;
    bool changed = dragColor(x, y);
    auto picker = find(colorOpened_);
    Id hovered = picker && picker->clip.contains(x, y) ? colorOpened_ : Id{};
    return exchangeHover(std::move(hovered)) || changed;
  }
  if (!textDrag_.empty()) {
    pointerX_ = x;
    pointerY_ = y;
    return dragText(x);
  }
  // A held arrow sinks and repeats only while the pointer is over it, so moving on or off it
  // repaints.
  bool wasSunk = arrowSunk();
  pointerX_ = x;
  pointerY_ = y;
  bool sunkChanged = arrowSunk() != wasSunk;
  // A held thumb follows the pointer, keeping the point it was taken by under it. The compositor
  // keeps sending the motion while the button is down, wherever the pointer goes.
  bool slid = false;
  if (!pressed_.empty() && !pressedByKey_) {
    if (auto node = findMutable(pressed_); node && node->element.role == Role::Slider) {
      float position = node->element.orientation == Orientation::Horizontal ? x : y;
      slid = slide(*node, Trackbar::valueAt(node->element, Trackbar::of(*node), position - grab_));
    }
  }
  // A dragged thumb follows the pointer, keeping the point it was taken by under it. An open list's
  // thumb moves its rows, a whole row at a time.
  if (scrollPart_ == ScrollPart::Thumb && !opened_.empty() && scrollHeld_ == opened_) {
    auto shown = dropDown();
    float travel = shown.bar.channel.height - shown.bar.thumb.height;
    if (travel > 0) {
      float along = std::clamp(y - grab_ - shown.bar.channel.y, 0.0f, travel);
      auto hidden = static_cast<float>(find(opened_)->element.choices.size() - shown.count);
      first_ = static_cast<size_t>(std::lround(along / travel * hidden));
    }
    return true;
  }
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

  // The row under the pointer is the highlighted one while a list is open.
  bool listChanged = false;
  if (!opened_.empty()) {
    auto shown = dropDown();
    for (size_t row = 0; row < shown.count; ++row) {
      if (shown.row(row).contains(x, y) && highlight_ != shown.first + row) {
        highlight_ = shown.first + row;
        first_ = shown.first;
        listChanged = true;
      }
    }
  }

  auto region = barAt(root_, x, y);
  auto pointed = region ? region->element.id : Id{};
  if (!opened_.empty()) {
    auto shown = dropDown();
    pointed = shown.bar.shown && shown.bar.bar.contains(x, y) ? opened_ : Id{};
  }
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
  // An open list is drawn over the controls and takes every press, so only its own box, which a
  // press closes it on, can be hovered.
  if (!opened_.empty() && id != opened_) {
    id.clear();
  }
  bool menuChanged = root_.element.role == Role::Menu && focus_ != id;
  if (menuChanged) {
    focus_ = id;
  }
  return exchangeHover(std::move(id)) || menuChanged || barChanged || listChanged || sunkChanged ||
         slid;
}
bool Tree::unhover() {
  bool menuChanged = root_.element.role == Role::Menu && !focus_.empty();
  if (menuChanged) {
    focus_.clear();
  }
  auto held = find(pressed_);
  bool sliderDrag = held && held->element.role == Role::Slider;
  bool dropped = root_.element.role != Role::Menu && !listInPopup() && !pressedByKey_ &&
                 !sliderDrag && textDrag_.empty() && colorDrag_ == ColorDrag::None && cancel();
  bool barChanged = !scrollPointed_.empty();
  scrollPointed_.clear();
  return exchangeHover({}) || menuChanged || dropped || barChanged;
}
const Node *Tree::tooltipAt(float x, float y) const {
  if (!pressed_.empty() || !opened_.empty() || !colorOpened_.empty()) {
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
  if (!colorOpened_.empty()) {
    // Dismiss before scrolling so the panel cannot drift away from its swatch.
    return closeColor();
  }
  // Adds the distance to what the same control was given before, and returns how many whole steps
  // of `step` units that makes, keeping the rest.
  auto steps = [this, distance](const Id &target, float step) {
    if (wheeled_ != target) {
      wheeled_ = target;
      wheelCarried_ = 0;
    }
    wheelCarried_ += distance;
    auto whole = static_cast<long>(wheelCarried_ / step);
    wheelCarried_ -= static_cast<float>(whole) * step;
    return whole;
  };

  // Over an open list, the wheel scrolls its rows.
  if (auto shown = dropDown(); shown.shown && shown.list.contains(x, y)) {
    auto combo = find(opened_);
    auto rows = steps(opened_, DropDown::kRow);
    auto limit = static_cast<long>(combo->element.choices.size() - shown.count);
    first_ = static_cast<size_t>(std::clamp(static_cast<long>(shown.first) + rows, 0L, limit));
    return rows != 0;
  }
  // Over a slider, each detent is a step: away from the user is up.
  if (auto slider = hit(root_, x, y, false); slider && slider->element.role == Role::Slider) {
    auto &e = slider->element;
    auto moved = steps(slider->element.id, kWheelDetent);
    return moved != 0 && slide(*slider, e.number.get() - static_cast<float>(moved) * e.step);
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
