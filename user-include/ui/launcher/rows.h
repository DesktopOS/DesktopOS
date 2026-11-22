#pragma once
#include <cmath>
#include <functional>
#include <icons/controls.h>
#include <memory>
#include <optional>
#include <string>
#include <ui/control.h>
#include <ui/controls.h>
#include <ui/paint.h>

// How a launcher draws a row of its list: a picture, the name, where a search result lives or the
// keys that choose it, and an arrow on a menu, over the selection color when it is selected, and
// grayed when it cannot be chosen. Rows never take keyboard focus, which stays in the search field;
// a click chooses one and the wheel scrolls the list. See library/ui/launcher.md.
namespace desktop::ui::launcher {

// The picture at the start of a row.
enum class Picture : uint8_t { kNone, kApplication, kLauncher, kPower, kWorkspaces, kCheck };

struct Look {
  std::string name;
  std::string detail;
  Picture picture = Picture::kNone;

  // An application's own icon, drawn in place of the generic picture; see
  // apps/shell/launcher.md#icons.
  std::shared_ptr<const drawing::Icon> icon;
  bool menu = false;
  bool selected = false;
  bool confirming = false;

  // An action that cannot run now, drawn grayed, which a click does not choose.
  bool disabled = false;

  // An action that turns something on and off: whether it is on, which the panel shows with the
  // check picture and an accessibility provider as its state. Empty for any other row.
  std::optional<bool> checked;
};

class RowControl : public ui::Control {
public:
  static constexpr float kHeight = 30;

  RowControl(Look look, std::function<bool(float)> wheel)
      : look_(std::move(look)), wheel_(std::move(wheel)) {}

  ui::Role role() const override { return ui::Role::Button; }
  bool focusable() const override { return false; }

  // Chosen without taking focus from the field, by a click or by an accessibility provider.
  ui::Semantics semantics(const ui::Tree &tree, const ui::Node &node) const override {
    auto result = ui::Control::semantics(tree, node);
    if (result.enabled) {
      result.actions = {ui::Act::Activate};
    }
    if (look_.checked) {
      result.checked = *look_.checked ? ui::CheckState::On : ui::CheckState::Off;
    }
    return result;
  }
  bool act(ui::Tree &tree, ui::Node &node, ui::Act act) const override {
    if (act != ui::Act::Activate || !enabled(node.element)) {
      return false;
    }
    activate(tree, node);
    return true;
  }
  ui::Size measure(const ui::Tree &, const ui::Node &, ui::Constraints) const override {
    return {0, kHeight};
  }

  std::optional<bool> wheel(ui::Tree &, ui::Node &, float distance) const override {
    if (!wheel_) {
      return {};
    }
    return wheel_(distance);
  }

  void paint(ui::Painter &p, const ui::Tree &, const ui::Node &node,
             const ui::Shown &shown) const override {
    const auto &colors = p.colors;
    auto b = node.bounds;
    if (look_.selected) {
      p.box(b, colors.selection);
    } else if (shown.pointed) {
      p.box(b, colors.latched);
    }
    auto ink = look_.selected ? colors.selectionText : colors.text;
    auto quiet = look_.selected ? colors.selectionText : colors.secondaryText;
    if (look_.disabled) {
      ink = quiet = colors.secondaryText;
    }

    std::string_view picture;
    switch (look_.picture) {
    case Picture::kApplication:
      picture = icons::controls::kApplication;
      break;
    case Picture::kLauncher:
      picture = icons::controls::kLauncher;
      break;
    case Picture::kPower:
      picture = icons::controls::kPower;
      break;
    case Picture::kWorkspaces:
      picture = icons::controls::kWorkspaces;
      break;
    case Picture::kCheck:
      picture = icons::controls::kCheck;
      break;
    case Picture::kNone:
      break;
    }
    ui::Rect cell{b.x + kInset, b.y + (b.height - kPicture) / 2, kPicture, kPicture};
    if (look_.icon) {
      p.picture(*look_.icon, cell, ink);
    } else if (const auto *found = picture.empty() ? nullptr : p.pictures.find(picture)) {
      p.picture(*found, cell, ink);
    }

    auto right = b.x + b.width - kInset;
    if (look_.menu) {
      auto arrow = std::string("›");
      right -= p.width(arrow);
      p.text(arrow, right, b.y, b.height, ink);
      right -= kGap;
    }
    auto detail = look_.confirming ? std::string("Press Enter again") : look_.detail;
    if (!detail.empty()) {
      right -= p.width(detail);
      p.text(detail, right, b.y, b.height, quiet);
      right -= kGap;
    }

    SkAutoCanvasRestore restore(&p.canvas, true);
    auto left = b.x + kInset + kPicture + kGap;
    p.canvas.clipRect(SkRect::MakeLTRB(left, b.y, std::max(left, right), b.y + b.height));
    auto name = look_.confirming ? look_.name + "?" : look_.name;
    p.text(name, left, b.y, b.height, ink);
  }

private:
  static constexpr float kInset = 10;
  static constexpr float kPicture = 16;
  static constexpr float kGap = 10;

  Look look_;
  std::function<bool(float)> wheel_;
};

// One row of the launcher's list. `chosen` runs when it is clicked; `wheel` scrolls the list.
inline ui::Element row(std::string key, Look look, ui::Action chosen,
                       std::function<bool(float)> wheel) {
  ui::Element element;
  element.key = std::move(key);
  element.label = look.name;
  element.enabled = !look.disabled;
  element.action = std::move(chosen);
  element.height = RowControl::kHeight;
  element.control = std::make_shared<const RowControl>(std::move(look), std::move(wheel));
  return element;
}

} // namespace desktop::ui::launcher
