#include <algorithm>
#include <icons/controls.h>
#include <ui/paint.h>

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
// A one-unit ring, light along the top and left and dark along the bottom and right: raised as
// given, sunken with the colours swapped. It sits exactly where the flat outline does, so a control
// under the pointer pops out or sinks without moving or changing size.
void bevel(SkCanvas &canvas, Rect r, uint32_t light, uint32_t dark) {
  if (r.width <= 1 || r.height <= 1) {
    return;
  }
  box(canvas, {r.x, r.y, r.width, 1}, light);
  box(canvas, {r.x, r.y, 1, r.height}, light);
  box(canvas, {r.x, r.y + r.height - 1, r.width, 1}, dark);
  box(canvas, {r.x + r.width - 1, r.y, 1, r.height}, dark);
}
// How a pressable control looks: at rest, under the pointer, or held down with the pointer still on
// it.
enum class Look { Rest, Raised, Sunken };

// A button's edge: a flat rule at rest, a raised bevel under the pointer and a sunken one while
// held.
void edge(SkCanvas &canvas, Rect r, Look look, const Colors &colors) {
  switch (look) {
  case Look::Raised:
    bevel(canvas, r, colors.highlight, colors.raiseShadow);
    break;
  case Look::Sunken:
    bevel(canvas, r, colors.raiseShadow, colors.highlight);
    break;
  case Look::Rest:
    bevel(canvas, r, colors.shadow, colors.shadow);
    break;
  }
}
// A well's edge, used by checkbox boxes and fields. A well cannot be raised: its fill is the
// window color, so a bevel's light half would be invisible against it. Its rule changes colour
// instead: `pointed` is the rule under the pointer.
void well(SkCanvas &canvas, Rect r, bool hovered, uint32_t pointed, const Colors &colors) {
  auto rule = hovered ? pointed : colors.shadow;
  bevel(canvas, r, rule, rule);
}
// The colors for the Controls set's roles. `ink` is the text role's color: the normal text color,
// or the greyed one for a disabled control.
drawing::Palette palette(uint32_t ink, const Colors &colors) {
  return drawing::Palette()
      .set("text", drawing::opaque(ink))
      .set("background", drawing::opaque(colors.window))
      .set("accent", drawing::opaque(colors.selection));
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
             uint32_t color, const Colors &theme) {
  if (!pictures.battery) {
    return;
  }
  auto colors = palette(color, theme);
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
              const Pictures &pictures, const Colors &colors, float scale) {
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
  auto color = enabled(e) || e.role == Role::Label ? colors.text : colors.grayText;
  bool focused = tree.active() && tree.focus() == e.id;
  bool pointed = enabled(e) && tree.hovered() == e.id;
  bool held = enabled(e) && tree.held(e.id);
  auto look = held ? Look::Sunken : pointed ? Look::Raised : Look::Rest;
  // A held button's contents move one unit down and right, so it reads as pushed in.
  float shift = held ? 1 : 0;
  switch (e.role) {
  case Role::Label:
    drawText(e.label, b.x, b.y + 18, color);
    break;
  case Role::Button:
    box(canvas, b, colors.face);
    edge(canvas, b, look, colors);
    drawText(e.label, b.x + 10 + shift, b.y + 21 + shift, color);
    break;
  case Role::Checkbox: {
    // A held box fills with the face colour, as Windows 2000's did.
    box(canvas, {b.x + 2, b.y + 8, 16, 16}, held ? colors.face : colors.window);
    well(canvas, {b.x + 2, b.y + 8, 16, 16}, pointed, colors.pointedRule, colors);
    if (e.checked.get() && pictures.check) {
      picture(canvas, *pictures.check, {b.x + 2, b.y + 8, 16, 16}, palette(color, colors));
    }
    drawText(e.label, b.x + 28, b.y + 21, color);
    break;
  }
  case Role::TextField: {
    if (!e.compact) {
      drawText(e.label, b.x, b.y + 17, color);
    }
    Rect field{b.x, e.compact ? b.y : b.y + 25, b.width, e.compact ? b.height : 32};
    box(canvas, field, colors.window);
    well(canvas, field, pointed, colors.text, colors);
    SkAutoCanvasRestore fieldRestore(&canvas, true);
    canvas.clipRect(rect({field.x + 5, field.y + 2, std::max(0.0f, field.width - 10),
                          std::max(0.0f, field.height - 4)}));
    auto value = e.text.get();
    float caret = text.measure(std::string_view(value).substr(0, node.caret)) / scale;
    float offset = std::max(0.0f, caret - std::max(0.0f, field.width - 14));
    drawText(e.compact && value.empty() ? e.label : value, field.x + 6 - offset,
             field.y + (e.compact ? 21 : 22), color);
    if (focused) {
      box(canvas, {field.x + 6 + caret - offset, field.y + 6, 1, 20}, colors.text);
    }
    break;
  }
  case Role::Icon: {
    // The same ring as a button, so the picture does not move or resize under the pointer, and the
    // same one-unit shift while held. An icon with no action is a status display rather than a
    // control: it has no ring and uses the normal color rather than the greyed one, since greying
    // it would suggest the reading is not valid.
    if (e.action.valid()) {
      edge(canvas, b, look, colors);
    }
    SkAutoCanvasRestore pushed(&canvas, true);
    canvas.translate(shift, shift);

    auto tint = (e.action.valid() && !e.enabled) ? colors.grayText : colors.text;
    if (e.icon == Icon::Battery) {
      battery(canvas, pictures, b, e.value, e.checked.get(), tint, colors);
    } else if (e.icon == Icon::Power && pictures.power) {
      picture(canvas, *pictures.power, b, palette(tint, colors));
    }

    break;
  }
  case Role::Row:
  case Role::Column:
  case Role::Scroll:
    for (const auto &child : node.children) {
      drawNode(canvas, tree, child, text, pictures, colors, scale);
    }
    if (e.role == Role::Scroll && node.contentHeight > b.height && b.height > 0) {
      float height = std::min(b.height, std::max(16.0f, b.height * b.height / node.contentHeight));
      float y = b.y + (b.height - height) * node.offset / (node.contentHeight - b.height);
      box(canvas, {b.x + b.width - 6, b.y, 4, b.height}, colors.latched);
      box(canvas, {b.x + b.width - 6, y, 4, height}, colors.scrollThumb);
    }
    break;
  }
  if (focused) {
    box(canvas, {b.x + 1.5f, b.y + 1.5f, std::max(0.0f, b.width - 3), b.height - 3},
        colors.selection, true);
  }
}
} // namespace

Pictures::Pictures(const drawing::Icons &set)
    : battery(set.find(icons::controls::kBattery)), charging(set.find(icons::controls::kCharging)),
      check(set.find(icons::controls::kCheck)), power(set.find(icons::controls::kPower)) {}

bool paint(SkCanvas &canvas, const Tree &tree, drawing::Text &text, const Pictures &pictures,
           const Colors &colors, float scale) {
  if (scale <= 0) {
    return false;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clear(drawing::opaque(colors.face));
  canvas.scale(scale, scale);
  drawNode(canvas, tree, tree.root(), text, pictures, colors, scale);
  return text.valid();
}
} // namespace desktop::ui
