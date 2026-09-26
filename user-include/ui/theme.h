#pragma once
#include <cstdint>

// Compiled-in colours. The agreed style (library/ui/style.md) replaces these with the settings in
// library/ui/appearance.json.
namespace desktop::ui::theme {
inline constexpr uint32_t face = 0x00d4d0c8;
inline constexpr uint32_t background = 0x00ffffff;
inline constexpr uint32_t shadow = 0x00808080;
inline constexpr uint32_t text = 0x00000000;
inline constexpr uint32_t accent = 0x000a246a;
inline constexpr uint32_t accentEnd = 0x00a6caf0;

// A control's resting outline color. Controls are flat until hovered, so this rule occupies the
// space a bevel would; hovering changes what is drawn there rather than the control's size.
inline constexpr uint32_t outline = shadow;
} // namespace desktop::ui::theme
