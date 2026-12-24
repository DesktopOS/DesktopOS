/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The marks a status is shown by
 *   Desktop Drawing Library
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/export.h>
#include <drawing/skia.h>
#include <optional>
#include <window/status.h>

namespace desktop::drawing {

// Draws the mark of a status inside the largest square centered in `where`, for the compositor's
// tabs and the bar alike. Each state has a shape of its own as well as a color, so neither is
// needed to tell them apart: time-critical is a red disc with an exclamation mark, waiting an amber
// disc with a question mark, failed a red cross, new a blue dot, and working a ring filled
// clockwise as far as the work is, or a quarter turn where that is not known. A light rim keeps
// each legible on any background. `ink` is the color of text there, 0x00RRGGBB, which the ring is
// drawn in. Nothing for kNone. See services/status.md.
Export void drawStatus(SkCanvas &canvas, const SkRect &where, window::StatusState state,
                       std::optional<float> progress, uint32_t ink);

} // namespace desktop::drawing
