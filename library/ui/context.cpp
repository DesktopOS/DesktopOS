#include <algorithm>
#include <ui/control.h>
#include <utility>

// Context menus: a menu a control opens at the pointer as its overlay. See
// library/ui/README.md#context-menus.
namespace desktop::ui {
ContextMenu::ContextMenu(const Tree &owner, float x, float y, std::vector<Element> items) {
  // Each item records what it would do, which runs once the menu has closed.
  for (auto &item : items) {
    if (item.action.valid()) {
      item.action = {lifetime_.token(),
                     [this, run = std::move(item.action)] { chosen_ = run.callback; }};
    }
  }
  auto menu = ui::menu("context-menu", std::move(items),
                       {lifetime_.token(), [this] { dismissed_ = true; }});
  at_ = {x, y, menuWidth(menu, owner.measurer()), menuHeight(menu, owner.textGrowth())};
  tree_.measure(owner.measurer());
  tree_.textGrowth(owner.textGrowth());
  tree_.update(std::move(menu));
}

Control::OverlayPopup ContextMenu::popup() const {
  return {{at_.x, at_.y, 1, 1}, at_.width, at_.height, false};
}

Rect ContextMenu::area(const Tree &owner) const {
  if (owner.overlayHosted()) {
    return owner.overlayArea();
  }
  auto at = at_;
  auto window = owner.area();
  at.x = std::clamp(at.x, 0.0f, std::max(0.0f, window.width - at.width));
  at.y = std::clamp(at.y, 0.0f, std::max(0.0f, window.height - at.height));
  return at;
}

void ContextMenu::place(const Tree &owner) {
  auto at = area(owner);
  tree_.layout(at.width, at.height);
}

void ContextMenu::paint(Painter &p, const Tree &owner) const {
  auto at = area(owner);
  if (at.width <= 0 || at.height <= 0) {
    return;
  }
  const auto &root = tree_.root();
  SkAutoCanvasRestore restore(&p.canvas, true);
  p.canvas.clipRect(SkRect::MakeXYWH(at.x, at.y, at.width, at.height));
  p.canvas.translate(at.x, at.y);
  p.box({0, 0, at.width, at.height}, p.colors.face);
  Painter inside(p.canvas, p.faces, p.pictures, p.colors);
  root.element.control->paintPadding(inside, tree_, root);
  inside.node(tree_, root);
}

bool ContextMenu::key(Tree &owner, const KeyPress &press) {
  tree_.key(press.key, press.shift, press.repeat, press.control);
  return settle(owner);
}
bool ContextMenu::press(Tree &owner, float x, float y) {
  auto at = area(owner);
  if (!at.contains(x, y)) {
    owner.closeOverlay();
    return true;
  }
  tree_.press(x - at.x, y - at.y);
  return settle(owner);
}
bool ContextMenu::hover(Tree &owner, float x, float y) {
  auto at = area(owner);
  return at.contains(x, y) || !tree_.captured().empty() ? tree_.hover(x - at.x, y - at.y)
                                                        : tree_.unhover();
}
bool ContextMenu::release(Tree &owner, float x, float y) {
  auto at = area(owner);
  bool changed = tree_.release(x - at.x, y - at.y);
  return settle(owner) || changed;
}
std::optional<bool> ContextMenu::wheel(Tree &owner, float x, float y, float distance) {
  auto at = area(owner);
  if (!at.contains(x, y)) {
    return {};
  }
  return tree_.wheel(x - at.x, y - at.y, distance);
}
bool ContextMenu::leave() { return tree_.unhover(); }
bool ContextMenu::repeating() const { return tree_.repeating(); }
bool ContextMenu::repeat() { return tree_.repeat(); }

// Does what an item or the dismissal asked for, now that the menu is not running: closes it, which
// destroys this, and then runs the item chosen.
bool ContextMenu::settle(Tree &owner) {
  if (!chosen_ && !dismissed_) {
    return true;
  }
  auto chosen = std::move(chosen_);
  owner.closeOverlay();
  if (chosen) {
    chosen();
  }
  return true;
}

ContextMenu *ContextMenuControl::menuOf(const Node &node) {
  const auto *state = stateOf<ContextMenuState>(node);
  return state ? state->menu.get() : nullptr;
}

void ContextMenuControl::openMenu(Tree &tree, Node &node, float x, float y,
                                  std::vector<Element> items) {
  auto *state = stateOf<ContextMenuState>(node);
  if (!state) {
    return;
  }
  state->menu = std::make_unique<ContextMenu>(tree, x, y, std::move(items));
  tree.openOverlay(node.id);
  state->menu->place(tree);
}

std::optional<Control::OverlayPopup> ContextMenuControl::overlayPopup(const Tree &,
                                                                      const Node &node) const {
  const auto *menu = menuOf(node);
  return menu ? std::optional(menu->popup()) : std::nullopt;
}
void ContextMenuControl::overlayPlaced(Tree &tree, Node &node) const {
  if (auto *menu = menuOf(node)) {
    menu->place(tree);
  }
}
void ContextMenuControl::paintOverlay(Painter &painter, const Tree &tree, const Node &node) const {
  if (const auto *menu = menuOf(node)) {
    menu->paint(painter, tree);
  }
}
bool ContextMenuControl::overlayKey(Tree &tree, Node &node, const KeyPress &press) const {
  auto *menu = menuOf(node);
  return menu ? menu->key(tree, press) : tree.closeOverlay();
}
bool ContextMenuControl::overlayPress(Tree &tree, Node &node, float x, float y) const {
  auto *menu = menuOf(node);
  return menu ? menu->press(tree, x, y) : tree.closeOverlay();
}
bool ContextMenuControl::overlayHover(Tree &tree, Node &node, float x, float y) const {
  auto *menu = menuOf(node);
  return menu && menu->hover(tree, x, y);
}
bool ContextMenuControl::overlayRelease(Tree &tree, Node &node, float x, float y) const {
  auto *menu = menuOf(node);
  return menu && menu->release(tree, x, y);
}
std::optional<bool> ContextMenuControl::overlayWheel(Tree &tree, Node &node, float x, float y,
                                                     float distance) const {
  auto *menu = menuOf(node);
  return menu ? menu->wheel(tree, x, y, distance) : std::nullopt;
}
bool ContextMenuControl::overlayHolds(const Tree &tree, const Node &) const {
  return tree.overlayHosted();
}
bool ContextMenuControl::overlayLeave(Tree &, Node &node) const {
  auto *menu = menuOf(node);
  return menu && menu->leave();
}
bool ContextMenuControl::repeating(const Tree &, const Node &node) const {
  const auto *menu = menuOf(node);
  return menu && menu->repeating();
}
bool ContextMenuControl::repeat(Tree &, Node &node) const {
  auto *menu = menuOf(node);
  return menu && menu->repeat();
}
void ContextMenuControl::closed(Tree &, Node &node) const {
  if (auto *state = stateOf<ContextMenuState>(node)) {
    state->menu.reset();
  }
}
} // namespace desktop::ui
