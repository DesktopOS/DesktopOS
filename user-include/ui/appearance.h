#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace desktop::base {
class Executor;
}

namespace desktop::settings {
class Store;
class Watcher;
} // namespace desktop::settings

namespace desktop::ui {

// The colors of one scheme of the system.appearance settings domain, whose schema is
// library/ui/appearance.json; library/ui/style.md says where each is used. Colors are 0x00RRGGBB,
// as drawing::opaque takes them.
//
// The defaults are the Standard scheme's, so a program that cannot read the settings draws as one
// that can. The `declarative controls` host test checks that they match the schema, and that the
// colors marked "from the accent" are what accented() makes of `accent`.
struct Colors {
  // The scheme's one chosen color, which the colors marked "from the accent" are made from unless
  // the scheme sets them; see accented().
  uint32_t accent = 0x000a246a;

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
  // The rule around a field, combo box or spin box at rest, or none, which leaves only the face
  // around its well.
  std::optional<uint32_t> fieldRule;
  uint32_t pointedRule = 0x007588ad; // from the accent
  uint32_t selection = 0x000a246a;   // from the accent
  uint32_t selectionText = 0x00ffffff;
  uint32_t selectionRow = 0x00c8d3e8; // from the accent
  uint32_t inactiveSelectionRow = 0x00e4e2dd;
  uint32_t scrollThumb = 0x00ada9a0;
  uint32_t scrollThumbPointed = 0x00404040;
  uint32_t desktop = 0x0027313b;

  // Whether disabled text is embossed: drawn over a one-unit offset in `highlight`, as Windows 2000
  // draws it. Without, it is flat in `grayText`.
  bool emboss = true;

  // How opaque the face a window is cleared with is, out of 255. Below 255 only in a palette made
  // for a translucent window, such as hudColors() makes, whose host then acquires translucent
  // buffers.
  uint8_t faceOpacity = 0xff;

  // What window::Window::setBackdrop is given for a window in this palette, whose face then lets
  // more through than its opacity alone would: with the plain color beneath it, the face is as
  // opaque as the scheme makes one with nothing blurred behind it.
  std::optional<uint32_t> backdrop;

  // Whether controls are flat plates rather than bevels: true only in a palette hudColors() makes,
  // whose dark surface a bevel drawn in its colors would not show.
  bool flat = false;

  // Whether ui::paint rules a one-unit `latched` outline around the window's edge, over what the
  // tree draws: true only in a palette hudColors() makes for a popup or a panel, which have no
  // frame.
  bool outline = false;

  // The desktop's own surfaces: the bar, the launcher, menus and notifications. Dark and
  // translucent, the one deliberate departure from the classic look; see
  // library/ui/style.md#hud-surfaces.
  struct Hud {
    uint32_t background = 0x00181e2a; // from the accent
    uint32_t opacity = 88;            // percent, the bar's
    uint32_t popupOpacity = 95;       // percent, the launcher's, menus' and notifications'
    uint32_t glassOpacity = 75;       // percent, the bar's and those' over glass; 100 for none
    uint32_t panelOpacity = 75;       // percent, a HUD panel's within a window, as over a film
    uint32_t field = 0x00272e3b;      // from the accent
    uint32_t text = 0x00eef1f5;
    uint32_t secondaryText = 0x0098a2b0;
    uint32_t selection = 0x00375db7; // from the accent
    uint32_t selectionText = 0x00ffffff;
    uint32_t rule = 0x00383e4c; // from the accent

    bool operator==(const Hud &) const = default;
  } hud;

  struct Caption {
    uint32_t activeStart = 0x000a246a; // from the accent
    uint32_t activeEnd = 0x00546fa7;   // from the accent
    uint32_t activeText = 0x00ffffff;
    uint32_t inactiveStart = 0x00b0ada6;
    uint32_t inactiveEnd = 0x00d4d0c8;
    uint32_t inactiveText = 0x003c3b38;

    bool operator==(const Caption &) const = default;
  } caption;

  bool operator==(const Colors &) const = default;
};

// `colors` with each color marked "from the accent" made from `colors.accent`. Each is the accent's
// hue at a fixed fraction of its chroma, in the OKLCH color space, and at a fixed lightness or one
// a fixed step from `colors.window`'s, so every accent gives a family whose contrasts are those of
// the Standard scheme's: the selection and the focused title bar's left end are the accent itself,
// its right end is lighter, the pointed rule is a grayer mid tone, the selection row is a tint of
// the window toward the accent, the HUD's selection is a brighter accent for a dark surface, and
// the HUD's background, field and rules are near-grays leaning toward it. See
// library/ui/style.md#schemes.
Export Colors accented(Colors colors);

// Which of the desktop's own surfaces a HUD palette is for.
enum class HudSurface : uint8_t {
  Bar,   // The panel, at `hud.opacity`, which draws its own rule along its bottom edge.
  Popup, // What opens over windows: at `hud.popupOpacity`, outlined (Colors::outline).
  Panel, // A panel within a window, as over a film (ui::hud): at `hud.panelOpacity`, outlined.
};

// A palette for one of the desktop's own surfaces, from `colors.hud`: the face is the HUD's
// background at the surface's opacity, text and selections are the HUD's, a field's well is the
// search field color with its bevel drawn in the same color and no field rule, rules and `latched`
// are `hud.rule`, and buttons, icons and sliders are drawn flat (Colors::flat). See
// library/ui/style.md#hud-surfaces.
Export Colors hudColors(const Colors &colors, HudSurface surface);

struct Export Font {
  std::string family = "Noto Sans";
  uint32_t size = 13; // logical units
  bool bold = false;

  bool operator==(const Font &) const = default;
};

// The picture on the desktop, from `wallpaper`. The compositor draws it; see
// services/windows.md#the-desktop.
struct Wallpaper {
  // How the picture covers the screen, as the schema's `placement` describes.
  enum class Placement { kFill, kFit, kStretch, kCenter, kTile };

  // A path to an image file, or empty for none. The default is the boot splash's scene, so the
  // desktop continues it.
  std::string image = "/Desktop/Wallpapers/Hills.jpg";
  Placement placement = Placement::kFill;

  bool operator==(const Wallpaper &) const = default;
};

struct Export Appearance {
  Colors colors;
  Font ui;
  Font caption{"Noto Sans", 13, true};
  Font monospace{"JetBrainsMono Nerd Font Mono", 13, false};
  Wallpaper wallpaper;

  // The values a system.appearance store holds: the colors of the scheme `scheme` names, with
  // those it leaves out made from its accent, and the fonts and wallpaper. A scheme name no scheme
  // has gives the built-in colors. A key that is missing, or not the shape the schema declares,
  // keeps its default here, so a store opened on another schema cannot produce a half-read
  // appearance.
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
