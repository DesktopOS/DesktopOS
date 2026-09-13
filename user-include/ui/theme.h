#pragma once
#include <cstdint>

namespace desktop::ui::theme {
inline constexpr uint32_t face = 0x00d4d0c8;
inline constexpr uint32_t background = 0x00ffffff;
inline constexpr uint32_t shadow = 0x00808080;
inline constexpr uint32_t text = 0x00000000;
inline constexpr uint32_t accent = 0x000a246a;
inline constexpr uint32_t accentEnd = 0x00a6caf0;

// What a control wears at rest. Controls are flat until the pointer reaches one, so a rule in this
// colour stands where a bevel otherwise would: the outline and the raised edge occupy the same
// unit, and a control changes which one it is drawing rather than changing size under the pointer.
inline constexpr uint32_t outline = shadow;
} // namespace desktop::ui::theme
