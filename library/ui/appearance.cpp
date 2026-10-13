#include <algorithm>
#include <settings/store.h>
#include <string_view>
#include <ui/appearance.h>
#include <ui/controls.h>
#include <utility>

namespace desktop::ui {
namespace {
using settings::Store;
using settings::Value;

// `#RRGGBB` to 0x00RRGGBB. The schema's `color` format rejects anything else, so a value that fails
// here came from a store on some other schema, and the default stands.
void color(const Store &store, const std::string &key, uint32_t &into) {
  const Value *value = store.get("colors." + key);
  if (!value || !value->isString()) {
    return;
  }
  if (auto parsed = parseColor(value->asString())) {
    into = *parsed;
  }
}

void font(const Store &store, const std::string &key, Font &into) {
  if (const Value *family = store.get("fonts." + key + ".family"); family && family->isString()) {
    into.family = family->asString();
  }
  if (const Value *size = store.get("fonts." + key + ".size");
      size && size->isInteger() && size->asInteger() > 0) {
    into.size = static_cast<uint32_t>(size->asInteger());
  }
  if (const Value *bold = store.get("fonts." + key + ".bold"); bold && bold->isBoolean()) {
    into.bold = bold->asBoolean();
  }
}
} // namespace

std::string Font::file() const {
  std::string name;
  for (char c : family) {
    if (c != ' ') {
      name += c;
    }
  }
  return name + (bold ? "-Bold" : "-Regular");
}

Colors hudColors(const Colors &colors) {
  const auto &hud = colors.hud;
  Colors made = colors;
  made.face = hud.background;
  made.faceOpacity = static_cast<uint8_t>((std::min<uint32_t>(hud.opacity, 100) * 255 + 50) / 100);
  made.flat = true;
  made.window = hud.field;
  made.text = hud.text;
  made.secondaryText = hud.secondaryText;
  made.grayText = hud.secondaryText;
  made.highlight = hud.field;
  made.shadow = hud.field;
  made.raiseShadow = hud.field;
  made.darkShadow = hud.field;
  made.latched = hud.rule;
  made.pointedRule = hud.selection;
  made.selection = hud.selection;
  made.selectionText = hud.selectionText;
  made.selectionRow = hud.selection;
  made.inactiveSelectionRow = hud.rule;
  made.scrollThumb = hud.rule;
  made.scrollThumbPointed = hud.secondaryText;
  return made;
}

Appearance Appearance::from(const Store &store) {
  Appearance result;
  auto &c = result.colors;
  color(store, "face", c.face);
  color(store, "window", c.window);
  color(store, "text", c.text);
  color(store, "secondaryText", c.secondaryText);
  color(store, "grayText", c.grayText);
  color(store, "highlight", c.highlight);
  color(store, "shadow", c.shadow);
  color(store, "raiseShadow", c.raiseShadow);
  color(store, "darkShadow", c.darkShadow);
  color(store, "latched", c.latched);
  color(store, "pointedRule", c.pointedRule);
  color(store, "selection", c.selection);
  color(store, "selectionText", c.selectionText);
  color(store, "selectionRow", c.selectionRow);
  color(store, "inactiveSelectionRow", c.inactiveSelectionRow);
  color(store, "scrollThumb", c.scrollThumb);
  color(store, "scrollThumbPointed", c.scrollThumbPointed);
  color(store, "desktop", c.desktop);
  color(store, "caption.activeStart", c.caption.activeStart);
  color(store, "caption.activeEnd", c.caption.activeEnd);
  color(store, "caption.activeText", c.caption.activeText);
  color(store, "caption.inactiveStart", c.caption.inactiveStart);
  color(store, "caption.inactiveEnd", c.caption.inactiveEnd);
  color(store, "caption.inactiveText", c.caption.inactiveText);
  color(store, "hud.background", c.hud.background);
  color(store, "hud.field", c.hud.field);
  color(store, "hud.text", c.hud.text);
  color(store, "hud.secondaryText", c.hud.secondaryText);
  color(store, "hud.selection", c.hud.selection);
  color(store, "hud.selectionText", c.hud.selectionText);
  color(store, "hud.rule", c.hud.rule);
  if (const Value *opacity = store.get("colors.hud.opacity");
      opacity && opacity->isInteger() && opacity->asInteger() >= 0 && opacity->asInteger() <= 100) {
    c.hud.opacity = static_cast<uint32_t>(opacity->asInteger());
  }
  font(store, "ui", result.ui);
  font(store, "caption", result.caption);
  font(store, "monospace", result.monospace);
  if (const Value *image = store.get("wallpaper.image"); image && image->isString()) {
    result.wallpaper.image = image->asString();
  }
  if (const Value *placement = store.get("wallpaper.placement");
      placement && placement->isString()) {
    using Placement = Wallpaper::Placement;
    static constexpr std::pair<std::string_view, Placement> kPlacements[] = {
        {"fill", Placement::kFill},       {"fit", Placement::kFit},
        {"stretch", Placement::kStretch}, {"center", Placement::kCenter},
        {"tile", Placement::kTile},
    };
    for (auto [name, value] : kPlacements) {
      if (placement->asString() == name) {
        result.wallpaper.placement = value;
      }
    }
  }
  return result;
}
} // namespace desktop::ui
