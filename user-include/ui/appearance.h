#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <string>

namespace desktop::base {
class Executor;
}

namespace desktop::settings {
class Store;
class Watcher;
} // namespace desktop::settings

namespace desktop::ui {

// The colors, fonts and wallpaper of the system.appearance settings domain, whose schema is
// library/ui/appearance.json; library/ui/style.md says where each is used. Colors are 0x00RRGGBB,
// as drawing::opaque takes them.
//
// The defaults are the schema's, so a program that cannot read the settings draws as one that
// can. The `declarative controls` host test checks that they match.
struct Colors {
  uint32_t face = 0x00d4d0c8;
  uint32_t window = 0x00ffffff;
  uint32_t text = 0x00000000;
  uint32_t secondaryText = 0x00595650;
  uint32_t grayText = 0x00808080;
  uint32_t highlight = 0x00ffffff;
  uint32_t shadow = 0x00808080;
  uint32_t raiseShadow = 0x00606060;
  uint32_t darkShadow = 0x00404040;
  uint32_t latched = 0x00e6e3dd;
  uint32_t pointedRule = 0x007488ad;
  uint32_t selection = 0x000a246a;
  uint32_t selectionText = 0x00ffffff;
  uint32_t selectionRow = 0x00c8d3e8;
  uint32_t inactiveSelectionRow = 0x00e4e2dd;
  uint32_t scrollThumb = 0x00ada9a0;
  uint32_t scrollThumbPointed = 0x00404040;
  uint32_t desktop = 0x0027313b;

  // How opaque the face a window is cleared with is, out of 255. Below 255 only in a palette made
  // for a translucent window, such as hudColors() makes, whose host then acquires translucent
  // buffers.
  uint8_t faceOpacity = 0xff;

  // Whether controls are flat plates rather than bevels: true only in a palette hudColors() makes,
  // whose dark surface a bevel drawn in its colors would not show.
  bool flat = false;

  // HUD surfaces: the launcher and the volume and brightness notifications. Dark and translucent,
  // the one deliberate departure from the classic look; see library/ui/style.md#hud-surfaces.
  struct Hud {
    uint32_t background = 0x001c2026;
    uint32_t opacity = 88; // percent
    uint32_t field = 0x002a3039;
    uint32_t text = 0x00eef1f5;
    uint32_t secondaryText = 0x0098a2b0;
    uint32_t selection = 0x00335fb8;
    uint32_t selectionText = 0x00ffffff;
    uint32_t rule = 0x0038404b;

    bool operator==(const Hud &) const = default;
  } hud;

  struct Caption {
    uint32_t activeStart = 0x000a246a;
    uint32_t activeEnd = 0x004972a5;
    uint32_t activeText = 0x00ffffff;
    uint32_t inactiveStart = 0x00b0ada6;
    uint32_t inactiveEnd = 0x00d4d0c8;
    uint32_t inactiveText = 0x003c3b38;

    bool operator==(const Caption &) const = default;
  } caption;

  bool operator==(const Colors &) const = default;
};

// A palette for a HUD surface, from `colors.hud`: the face is the HUD's background at its opacity,
// text and selections are the HUD's, a field's well is the search field color with its bevel drawn
// in the same color, and buttons, icons and sliders are drawn flat (Colors::flat). See
// library/ui/style.md#hud-surfaces.
Export Colors hudColors(const Colors &colors);

struct Export Font {
  std::string family = "Noto Sans";
  uint32_t size = 12; // logical units
  bool bold = false;

  // The installed file for this family and weight, as font::Font::open names it: the family
  // without spaces, then -Regular or -Bold. "Noto Sans" in bold is NotoSans-Bold.
  std::string file() const;

  bool operator==(const Font &) const = default;
};

// The picture on the desktop, from `wallpaper`. The compositor draws it; see
// services/windows.md#the-desktop.
struct Wallpaper {
  // How the picture covers the screen, as the schema's `placement` describes.
  enum class Placement { kFill, kFit, kStretch, kCenter, kTile };

  // A path to an image file, or empty for none.
  std::string image;
  Placement placement = Placement::kFill;

  bool operator==(const Wallpaper &) const = default;
};

struct Export Appearance {
  Colors colors;
  Font ui;
  Font caption{"Noto Sans", 12, true};
  Font monospace{"JetBrainsMono Nerd Font Mono", 12, false};
  Wallpaper wallpaper;

  // The values a system.appearance store holds. A key that is missing, or not the shape the
  // schema declares, keeps its default here, so a store opened on another schema cannot produce a
  // half-read appearance.
  static Appearance from(const settings::Store &store);

  bool operator==(const Appearance &) const = default;
};

// The installed system.appearance, and changes to it while the program runs.
//
// Settings files that are missing or invalid leave the schema's defaults, and a missing schema
// leaves Appearance's own; either is logged, and neither is a failure. The store and its watcher
// belong to the thread that constructs this.
class Export AppearanceSettings {
public:
  AppearanceSettings();
  ~AppearanceSettings();
  AppearanceSettings(const AppearanceSettings &) = delete;
  AppearanceSettings &operator=(const AppearanceSettings &) = delete;

  const Appearance &current() const { return current_; }

  // Calls `changed` on the executor's thread each time the saved appearance changes, after
  // current() has taken the new values, until this is destroyed. A save that changes several keys
  // calls it once.
  void follow(base::Executor &executor, std::function<void()> changed);

private:
  std::unique_ptr<settings::Store> store_;

  // Declared after the store so it is destroyed first.
  std::unique_ptr<settings::Watcher> watcher_;
  Appearance current_;
};
} // namespace desktop::ui
