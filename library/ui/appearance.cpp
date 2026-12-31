#include <algorithm>
#include <array>
#include <cmath>
#include <settings/store.h>
#include <string_view>
#include <ui/appearance.h>
#include <ui/controls.h>
#include <utility>

namespace desktop::ui {
namespace {
using settings::Store;
using settings::Value;

// `#RRGGBB` to 0x00RRGGBB, from a scheme's `key`. The schema's `color` format rejects anything
// else, so a value that fails here came from a store on some other schema, and `into` stands. False
// if the scheme does not set the key.
bool color(const Value &scheme, std::string_view key, uint32_t &into) {
  const Value *value = scheme.atPath(key);
  if (!value || !value->isString()) {
    return false;
  }
  if (auto parsed = parseColor(value->asString())) {
    into = *parsed;
  }
  return true;
}

// A color from a scheme's `key` that it may leave out, meaning none.
void optionalColor(const Value &scheme, std::string_view key, std::optional<uint32_t> &into) {
  uint32_t value = 0;
  if (color(scheme, key, value)) {
    into = value;
  }
}

// A percentage from a scheme's `key`, when it sets one from 0 to 100.
void percent(const Value &scheme, std::string_view key, uint32_t &into) {
  if (const Value *value = scheme.atPath(key);
      value && value->isInteger() && value->asInteger() >= 0 && value->asInteger() <= 100) {
    into = static_cast<uint32_t>(value->asInteger());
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

// OKLab, as https://bottosson.github.io/posts/oklab/ defines it, over sRGB.
struct Lab {
  double lightness, a, b;
};

double linear(uint32_t channel) {
  double value = channel / 255.0;
  return value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
}

double encoded(double value) {
  value = std::clamp(value, 0.0, 1.0);
  return value <= 0.0031308 ? value * 12.92 : 1.055 * std::pow(value, 1 / 2.4) - 0.055;
}

Lab lab(uint32_t rgb) {
  double r = linear((rgb >> 16) & 0xff), g = linear((rgb >> 8) & 0xff), b = linear(rgb & 0xff);
  double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
  double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
  double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
  return {0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
          1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
          0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s};
}

// Linear sRGB, which may be outside [0, 1] for a color sRGB cannot show.
std::array<double, 3> rgb(const Lab &color) {
  double l = std::pow(color.lightness + 0.3963377774 * color.a + 0.2158037573 * color.b, 3);
  double m = std::pow(color.lightness - 0.1055613458 * color.a - 0.0638541728 * color.b, 3);
  double s = std::pow(color.lightness - 0.0894841775 * color.a - 1.2914855480 * color.b, 3);
  return {4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s,
          -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s,
          -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s};
}

// The color of this lightness and hue with as much of `chroma` as sRGB can show.
uint32_t lch(double lightness, double chroma, double hue) {
  auto at = [&](double amount) {
    return rgb({lightness, amount * std::cos(hue), amount * std::sin(hue)});
  };
  auto shown = [](const std::array<double, 3> &channels) {
    return std::all_of(channels.begin(), channels.end(),
                       [](double value) { return value >= -1e-6 && value <= 1 + 1e-6; });
  };
  if (!shown(at(chroma))) {
    double low = 0, high = chroma;
    for (int step = 0; step < 24; ++step) {
      double middle = (low + high) / 2;
      (shown(at(middle)) ? low : high) = middle;
    }
    chroma = low;
  }
  uint32_t made = 0;
  for (double channel : at(chroma)) {
    made = made << 8 | static_cast<uint32_t>(std::lround(encoded(channel) * 255));
  }
  return made;
}

// The colors a scheme sets, over the built-in ones, and those it leaves out that come from its
// accent made from it.
Colors schemeColors(const Value &scheme) {
  Colors c;
  color(scheme, "accent", c.accent);
  color(scheme, "face", c.face);
  color(scheme, "window", c.window);
  color(scheme, "text", c.text);
  color(scheme, "secondaryText", c.secondaryText);
  color(scheme, "grayText", c.grayText);
  color(scheme, "highlight", c.highlight);
  color(scheme, "shadow", c.shadow);
  color(scheme, "raiseShadow", c.raiseShadow);
  color(scheme, "darkShadow", c.darkShadow);
  color(scheme, "latched", c.latched);
  optionalColor(scheme, "fieldRule", c.fieldRule);
  color(scheme, "selectionText", c.selectionText);
  color(scheme, "inactiveSelectionRow", c.inactiveSelectionRow);
  color(scheme, "scrollThumb", c.scrollThumb);
  color(scheme, "scrollThumbPointed", c.scrollThumbPointed);
  color(scheme, "desktop", c.desktop);
  if (const Value *emboss = scheme.atPath("emboss"); emboss && emboss->isBoolean()) {
    c.emboss = emboss->asBoolean();
  }
  color(scheme, "caption.activeText", c.caption.activeText);
  color(scheme, "caption.inactiveStart", c.caption.inactiveStart);
  color(scheme, "caption.inactiveEnd", c.caption.inactiveEnd);
  color(scheme, "caption.inactiveText", c.caption.inactiveText);
  color(scheme, "hud.text", c.hud.text);
  color(scheme, "hud.secondaryText", c.hud.secondaryText);
  color(scheme, "hud.selectionText", c.hud.selectionText);
  percent(scheme, "hud.opacity", c.hud.opacity);
  percent(scheme, "hud.popupOpacity", c.hud.popupOpacity);
  percent(scheme, "hud.glassOpacity", c.hud.glassOpacity);
  percent(scheme, "hud.panelOpacity", c.hud.panelOpacity);
  c = accented(c);
  color(scheme, "selection", c.selection);
  color(scheme, "selectionRow", c.selectionRow);
  color(scheme, "pointedRule", c.pointedRule);
  color(scheme, "caption.activeStart", c.caption.activeStart);
  color(scheme, "caption.activeEnd", c.caption.activeEnd);
  color(scheme, "hud.background", c.hud.background);
  color(scheme, "hud.field", c.hud.field);
  color(scheme, "hud.selection", c.hud.selection);
  color(scheme, "hud.rule", c.hud.rule);
  return c;
}
} // namespace

// The lightnesses and shares of the accent's chroma are those that make the Standard scheme's
// colors from its navy; library/ui/style.md#schemes describes the family. The selection row is a
// step from the window's lightness toward the middle, so it is a tint behind text on a light window
// and a shade on a dark one.
Colors accented(Colors colors) {
  const auto accent = lab(colors.accent);
  const double surface = lab(colors.window).lightness;
  const double chroma = std::hypot(accent.a, accent.b);
  const double hue = std::atan2(accent.b, accent.a);
  auto tone = [&](double lightness, double share) { return lch(lightness, chroma * share, hue); };
  colors.selection = colors.accent;
  colors.caption.activeStart = colors.accent;
  colors.caption.activeEnd = tone(std::min(accent.lightness + 0.25, 0.9), 0.74);
  colors.pointedRule = tone(0.625, 0.48);
  colors.selectionRow = tone(surface > 0.5 ? surface - 0.135 : surface + 0.135, 0.25);
  colors.hud.selection = tone(0.5, 1.18);
  colors.hud.background = tone(0.235, 0.2);
  colors.hud.field = tone(0.3, 0.2);
  colors.hud.rule = tone(0.365, 0.2);
  return colors;
}

Colors hudColors(const Colors &colors, HudSurface surface) {
  const auto &hud = colors.hud;
  Colors made = colors;
  made.face = hud.background;
  const auto opacity = std::min<uint32_t>(surface == HudSurface::Bar     ? hud.opacity
                                          : surface == HudSurface::Popup ? hud.popupOpacity
                                                                         : hud.panelOpacity,
                                          100);
  auto face = opacity;
  made.backdrop.reset();
  if (surface != HudSurface::Panel && opacity < 100 && hud.glassOpacity < 100) {
    face = std::min(opacity, hud.glassOpacity);
    // What the face lets through, the plain color covers enough of to leave what `opacity` does.
    auto plain = 255 - ((100 - opacity) * 255 + (100 - face) / 2) / (100 - face);
    made.backdrop = plain << 24 | hud.background;
  }
  made.faceOpacity = static_cast<uint8_t>((face * 255 + 50) / 100);
  made.flat = true;
  made.fieldRule.reset();
  made.outline = surface != HudSurface::Bar;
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
  const Value *name = store.get("scheme");
  const Value *schemes = store.get("schemes");
  const Value *scheme = name && name->isString() && schemes && schemes->isObject()
                            ? schemes->find(name->asString())
                            : nullptr;
  if (scheme && scheme->isObject()) {
    result.colors = schemeColors(*scheme);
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
