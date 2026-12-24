/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The marks a status is shown by
 *   Desktop Drawing Library
 **********************************************************/
#include "include/core/SkPathBuilder.h"
#include <algorithm>
#include <drawing/status.h>

namespace desktop::drawing {
namespace {

constexpr SkColor kRed = 0xffc42b1c;
constexpr SkColor kAmber = 0xfff5b500;
constexpr SkColor kBlue = 0xff2f7fe0;
constexpr SkColor kRim = 0xffffffff;
constexpr SkColor kOnAmber = 0xff201800;

SkPaint filled(SkColor color) {
  SkPaint paint;
  paint.setAntiAlias(true);
  paint.setColor(color);
  return paint;
}

SkPaint stroked(SkColor color, float width) {
  auto paint = filled(color);
  paint.setStyle(SkPaint::kStroke_Style);
  paint.setStrokeWidth(width);
  paint.setStrokeCap(SkPaint::kRound_Cap);
  paint.setStrokeJoin(SkPaint::kRound_Join);
  return paint;
}

// A disc inside the rim, both within a radius of 6.
void disc(SkCanvas &canvas, SkColor color) {
  canvas.drawCircle(0, 0, 6, filled(kRim));
  canvas.drawCircle(0, 0, 5.2f, filled(color));
}

} // namespace

void drawStatus(SkCanvas &canvas, const SkRect &where, window::StatusState state,
                std::optional<float> progress, uint32_t ink) {
  using window::StatusState;
  auto side = std::min(where.width(), where.height());
  if (state == StatusState::kNone || side <= 0) {
    return;
  }

  // Drawn in a square 12 units a side about its middle.
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.translate(where.centerX(), where.centerY());
  canvas.scale(side / 12, side / 12);

  switch (state) {
  case StatusState::kNone:
    break;
  case StatusState::kCritical:
    disc(canvas, kRed);
    canvas.drawLine(0, -2.8f, 0, 0.6f, stroked(kRim, 1.6f));
    canvas.drawCircle(0, 2.9f, 0.95f, filled(kRim));
    break;
  case StatusState::kWaiting: {
    disc(canvas, kAmber);
    SkPathBuilder mark;
    mark.moveTo(-1.7f, -1.5f);
    mark.cubicTo(-1.7f, -3.9f, 1.8f, -3.9f, 1.8f, -1.6f);
    mark.cubicTo(1.8f, -0.3f, 0, -0.3f, 0, 1.0f);
    canvas.drawPath(mark.detach(), stroked(kOnAmber, 1.3f));
    canvas.drawCircle(0, 3.1f, 0.85f, filled(kOnAmber));
    break;
  }
  case StatusState::kFailed:
    for (const auto &paint : {stroked(kRim, 4.4f), stroked(kRed, 2.4f)}) {
      canvas.drawLine(-3.4f, -3.4f, 3.4f, 3.4f, paint);
      canvas.drawLine(-3.4f, 3.4f, 3.4f, -3.4f, paint);
    }
    break;
  case StatusState::kNew:
    canvas.drawCircle(0, 0, 4.4f, filled(kRim));
    canvas.drawCircle(0, 0, 3.4f, filled(kBlue));
    break;
  case StatusState::kWorking: {
    auto ring = SkRect::MakeLTRB(-4.4f, -4.4f, 4.4f, 4.4f);
    auto color = opaque(ink);
    canvas.drawOval(ring, stroked(SkColorSetA(color, 0x50), 2.2f));
    auto turn = 360 * std::clamp(progress.value_or(0.25f), 0.0f, 1.0f);
    auto paint = stroked(color, 2.2f);
    paint.setStrokeCap(SkPaint::kButt_Cap);
    if (turn >= 360) {
      canvas.drawOval(ring, paint);
    } else if (turn > 0) {
      canvas.drawArc(ring, -90, turn, false, paint);
    }
    break;
  }
  }
}

} // namespace desktop::drawing
