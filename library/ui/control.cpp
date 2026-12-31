#include <algorithm>
#include <icons/cursors.h>
#include <ui/control.h>

// What a control does when it does not say otherwise. See ui/control.h.
namespace desktop::ui {
ControlState::~ControlState() = default;
Control::~Control() = default;

bool Control::enabled(const Element &element) const {
  return element.enabled && element.action.valid();
}
bool Control::valid(const Element &, std::span<const Element *const>) const { return true; }
bool Control::focusable() const { return true; }
bool Control::hits(const Tree &, const Node &, float, float) const { return true; }
std::unique_ptr<ControlState> Control::created(const Node &) const { return nullptr; }
void Control::updated(Tree &, Node &, const Element &) const {}
Size Control::measure(const Tree &, const Node &, Constraints) const { return {0, 22}; }
bool Control::accepts(const Element &) const { return false; }
bool Control::makesChildren() const { return false; }
void Control::arrange(Tree &, Node &) const {}
void Control::arranged(Tree &, Node &) const {}
Id Control::tabStop(Tree &, Node &node) const { return node.id; }
bool Control::key(Tree &, Node &, const KeyPress &) const { return false; }
bool Control::claims(const Tree &, const Node &, const KeyPress &) const { return false; }
bool Control::reveal(Tree &, Node &, Rect) const { return false; }
void Control::interrupted(Tree &, Node &) const {}
void Control::left(Tree &, Node &) const {}
Grip Control::press(Tree &, Node &, const PointerPress &) const { return Grip::Hold; }
bool Control::drag(Tree &, Node &, float, float) const { return false; }
bool Control::release(Tree &, Node &, float, float) const { return false; }
bool Control::moved(Tree &, Node &, float, float) const { return false; }
bool Control::pointing(Tree &, Node &, float, float) const { return false; }
bool Control::overlaps() const { return false; }
std::optional<Colors> Control::palette(const Colors &) const { return std::nullopt; }
bool Control::text(Tree &, Node &, std::string_view) const { return false; }
bool Control::selectAll(Tree &, Node &) const { return false; }
bool Control::undo(Tree &, Node &, bool) const { return false; }
bool Control::search(Tree &, Node &, Tree::Search) const { return false; }
std::optional<TextTarget> Control::target(Tree &, Node &) const { return std::nullopt; }
std::optional<Rect> Control::caret(const Tree &, const Node &) const { return std::nullopt; }
bool Control::edit(Tree &, Node &, Tree::Edit, std::optional<std::string>) const { return false; }
void Control::activate(Tree &, Node &node) const {
  auto action = node.element.action;
  action.invoke();
}
bool Control::enters(const Element &, bool) const { return false; }
std::optional<bool> Control::wheel(Tree &, Node &, float) const { return {}; }
bool Control::repeating(const Tree &, const Node &) const { return false; }
bool Control::repeat(Tree &, Node &) const { return false; }
std::string_view Control::cursor(const Tree &, const Node &) const {
  return icons::cursors::kArrow;
}
std::optional<Tip> Control::tip(const Tree &, const Node &, float, float) const { return {}; }

Semantics Control::semantics(const Tree &tree, const Node &node) const {
  const auto &e = node.element;
  Semantics result;
  result.role = role();
  result.name = e.label;
  result.description = e.tooltip;
  result.enabled = enabled(e);
  result.focusable = result.enabled && focusable();
  result.focused = tree.focus() == node.id;
  result.pressed = tree.pressed() == node.id;
  if (result.focusable) {
    result.actions = {Act::Focus, Act::Activate};
  }
  return result;
}
bool Control::act(Tree &tree, Node &node, Act act) const {
  if (act != Act::Activate || !enabled(node.element) || !focusable()) {
    return false;
  }
  activate(tree, node);
  return true;
}

bool Control::set(Tree &, Node &, std::string_view) const { return false; }
std::vector<std::string> Control::lines(const Tree &, const Node &, size_t, size_t) const {
  return {};
}
sk_sp<SkImage> Control::image(const Tree &, const Node &) const { return nullptr; }
bool Control::sort(Tree &, Node &, const description::Order &) const { return false; }

std::vector<description::Row> Control::rows(const Tree &, const Node &, size_t, size_t) const {
  return {};
}

bool Control::context(Tree &, Node &, float, float) const { return false; }
bool Control::aside(Tree &, Node &, float, float) const { return false; }
uint8_t Control::dragOver(Tree &, Node &, float, float, const DragOffer &, bool &) const {
  return window::kDragNone;
}
bool Control::dragLeave(Tree &, Node &) const { return false; }
bool Control::drop(Tree &, Node &, float, float, uint8_t,
                   std::vector<window::ClipboardItem>) const {
  return false;
}
std::optional<Control::OverlayPopup> Control::overlayPopup(const Tree &, const Node &) const {
  return {};
}
void Control::overlayPlaced(Tree &, Node &) const {}
void Control::paintOverlay(Painter &, const Tree &, const Node &) const {}
bool Control::overlayKey(Tree &, Node &, const KeyPress &) const { return false; }
bool Control::overlayPress(Tree &tree, Node &, float, float) const {
  tree.closeOverlay();
  return true;
}
bool Control::overlayHover(Tree &, Node &, float, float) const { return false; }
bool Control::overlayRelease(Tree &, Node &, float, float) const { return false; }
std::optional<bool> Control::overlayWheel(Tree &, Node &, float, float, float) const { return {}; }
bool Control::overlayHolds(const Tree &, const Node &) const { return false; }
bool Control::overlayLeave(Tree &, Node &) const { return false; }
void Control::closed(Tree &, Node &) const {}

std::optional<bool> Control::rootKey(Tree &, Node &, const KeyPress &) const { return {}; }
std::optional<Grip> Control::rootPress(Tree &, Node &, const PointerPress &) const { return {}; }
std::optional<bool> Control::rootHover(Tree &, Node &, float, float) const { return {}; }
std::optional<bool> Control::rootLeave(Tree &, Node &) const { return {}; }
float Control::padding(float requested) const { return std::max(0.0f, requested); }
void Control::paintPadding(Painter &, const Tree &, const Node &) const {}

Role Element::role() const { return control ? control->role() : Role::Label; }
} // namespace desktop::ui
