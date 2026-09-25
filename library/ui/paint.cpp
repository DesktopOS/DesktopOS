#include <algorithm>
#include <icons/controls.h>
#include <ui/paint.h>
#include <ui/theme.h>

namespace desktop::ui {
namespace {
SkRect rect(Rect r) { return SkRect::MakeXYWH(r.x, r.y, r.width, r.height); }
void box(SkCanvas &canvas, Rect r, uint32_t color, bool stroke = false) {
  SkPaint p;
  p.setColor(drawing::opaque(color));
  p.setStyle(stroke ? SkPaint::kStroke_Style : SkPaint::kFill_Style);
  p.setStrokeWidth(1);
  canvas.drawRect(rect(r), p);
}
// A one-unit ring that reads as raised: light along the top and left, dark along the bottom and
// right. It sits exactly where the flat outline does, so a control under the pointer pops out
// without moving or changing size.
void bevel(SkCanvas &canvas, Rect r, uint32_t light, uint32_t dark) {
  if (r.width <= 1 || r.height <= 1) {
    return;
  }
  box(canvas, {r.x, r.y, r.width, 1}, light);
  box(canvas, {r.x, r.y, 1, r.height}, light);
  box(canvas, {r.x, r.y + r.height - 1, r.width, 1}, dark);
  box(canvas, {r.x + r.width - 1, r.y, 1, r.height}, dark);
}
// A button's edge: a flat rule at rest and a raised bevel while the pointer is over it.
void edge(SkCanvas &canvas, Rect r, bool raised) {
  if (raised) {
    bevel(canvas, r, theme::background, theme::shadow);
  } else {
    bevel(canvas, r, theme::outline, theme::outline);
  }
}
// A well's edge, used by checkbox boxes and fields. A well cannot be raised: its fill is the
// highlight color, so a bevel's light half would be invisible against it. Its rule darkens instead.
void well(SkCanvas &canvas, Rect r, bool pointed) {
  bevel(canvas, r, pointed ? theme::text : theme::outline, pointed ? theme::text : theme::outline);
}
// The colors for the Controls set's roles. `ink` is the text role's color: the normal text color,
// or the greyed one for a disabled control.
drawing::Palette palette(uint32_t ink) {
  return drawing::Palette()
      .set("text", drawing::opaque(ink))
      .set("background", drawing::opaque(theme::background))
      .set("accent", drawing::opaque(theme::accent));
}

// Translates the canvas so an icon at its logical size is centered in `r`.
void centre(SkCanvas &canvas, const drawing::Icon &icon, Rect r) {
  canvas.translate(r.x + (r.width - icon.size().width()) / 2,
                   r.y + (r.height - icon.size().height()) / 2);
}

void picture(SkCanvas &canvas, const drawing::Icon &icon, Rect r, const drawing::Palette &colors) {
  SkAutoCanvasRestore restore(&canvas, true);
  centre(canvas, icon, r);
  icon.draw(canvas, colors);
}

// A battery, filled in proportion to `level` across the rectangle its picture reserves. A negative
// level leaves it empty: the firmware did not report a level, which must not look like a flat
// battery. The charging bolt is drawn over the fill so it reads against both the filled and empty
// parts.
void battery(SkCanvas &canvas, const Pictures &pictures, Rect r, float level, bool charging,
             uint32_t color) {
  if (!pictures.battery) {
    return;
  }
  auto colors = palette(color);
  SkAutoCanvasRestore restore(&canvas, true);
  centre(canvas, *pictures.battery, r);
  pictures.battery->draw(canvas, colors);

  auto area = pictures.battery->anchor(icons::controls::anchors::kLevel);
  if (area && level > 0) {
    auto filled = *area;
    filled.fRight = filled.fLeft + std::min(level, 1.0f) * area->width();
    SkPaint p;
    p.setColor(drawing::opaque(color));
    canvas.drawRect(filled, p);
  }

  if (charging && pictures.charging) {
    pictures.charging->draw(canvas, colors);
  }
}

void drawNode(SkCanvas &canvas, const Tree &tree, const Node &node, drawing::Text &text,
              const Pictures &pictures, float scale) {
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(rect(node.clip));
  const auto &e = node.element;
  const auto b = node.bounds;
  auto drawText = [&](std::string_view value, float x, float baseline, uint32_t color) {
    SkAutoCanvasRestore textRestore(&canvas, true);
    canvas.scale(1 / scale, 1 / scale);
    text.draw(canvas, value, static_cast<int32_t>(x * scale),
              static_cast<int32_t>(baseline * scale), drawing::opaque(color));
  };
  auto color = enabled(e) || e.role == Role::Label ? theme::text : theme::shadow;
  bool focused = tree.active() && tree.focus() == e.id;
  bool raised = enabled(e) && tree.hovered() == e.id;
  switch (e.role) {
  case Role::Label:
    drawText(e.label, b.x, b.y + 18, color);
    break;
  case Role::Button:
    box(canvas, b, theme::face);
    edge(canvas, b, raised);
    drawText(e.label, b.x + 10, b.y + 21, color);
    break;
  case Role::Checkbox: {
    box(canvas, {b.x + 2, b.y + 8, 16, 16}, theme::background);
    well(canvas, {b.x + 2, b.y + 8, 16, 16}, raised);
    if (e.checked.get() && pictures.check) {
      picture(canvas, *pictures.check, {b.x + 2, b.y + 8, 16, 16}, palette(color));
    }
    drawText(e.label, b.x + 28, b.y + 21, color);
    break;
  }
  case Role::TextField: {
    if (!e.compact) {
      drawText(e.label, b.x, b.y + 17, color);
    }
    Rect field{b.x, e.compact ? b.y : b.y + 25, b.width, e.compact ? b.height : 32};
    box(canvas, field, theme::background);
    well(canvas, field, raised);
    SkAutoCanvasRestore fieldRestore(&canvas, true);
    canvas.clipRect(rect({field.x + 5, field.y + 2, std::max(0.0f, field.width - 10),
                          std::max(0.0f, field.height - 4)}));
    auto value = e.text.get();
    float caret = text.measure(std::string_view(value).substr(0, node.caret)) / scale;
    float offset = std::max(0.0f, caret - std::max(0.0f, field.width - 14));
    drawText(e.compact && value.empty() ? e.label : value, field.x + 6 - offset,
             field.y + (e.compact ? 21 : 22), color);
    if (focused) {
      box(canvas, {field.x + 6 + caret - offset, field.y + 6, 1, 20}, theme::text);
    }
    break;
  }
  case Role::Icon: {
    // The same raised ring as a button, so the picture does not move or resize under the pointer.
    // An icon with no action is a status display rather than a control: it has no ring and uses the
    // normal color rather than the greyed one, since greying it would suggest the reading is not
    // valid.
    if (e.action.valid()) {
      edge(canvas, b, raised);
    }

    auto tint = (e.action.valid() && !e.enabled) ? theme::shadow : theme::text;
    if (e.icon == Icon::Battery) {
      battery(canvas, pictures, b, e.value, e.checked.get(), tint);
    } else if (e.icon == Icon::Power && pictures.power) {
      picture(canvas, *pictures.power, b, palette(tint));
    }

    break;
  }
  case Role::Row:
  case Role::Column:
  case Role::Scroll:
    for (const auto &child : node.children) {
      drawNode(canvas, tree, child, text, pictures, scale);
    }
    if (e.role == Role::Scroll && node.contentHeight > b.height && b.height > 0) {
      float height = std::min(b.height, std::max(16.0f, b.height * b.height / node.contentHeight));
      float y = b.y + (b.height - height) * node.offset / (node.contentHeight - b.height);
      box(canvas, {b.x + b.width - 6, b.y, 4, b.height}, theme::face);
      box(canvas, {b.x + b.width - 6, y, 4, height}, theme::shadow);
    }
    break;
  }
  if (focused) {
    box(canvas, {b.x + 1.5f, b.y + 1.5f, std::max(0.0f, b.width - 3), b.height - 3}, theme::accent,
        true);
  }
}
} // namespace

Pictures::Pictures(const drawing::Icons &set)
    : battery(set.find(icons::controls::kBattery)), charging(set.find(icons::controls::kCharging)),
      check(set.find(icons::controls::kCheck)), power(set.find(icons::controls::kPower)) {}

bool paint(SkCanvas &canvas, const Tree &tree, drawing::Text &text, const Pictures &pictures,
           float scale) {
  if (scale <= 0) {
    return false;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clear(drawing::opaque(theme::face));
  canvas.scale(scale, scale);
  drawNode(canvas, tree, tree.root(), text, pictures, scale);
  return text.valid();
}
} // namespace desktop::ui
