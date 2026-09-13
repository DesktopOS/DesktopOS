#include <algorithm>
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
// What a button wears: a flat rule at rest and a raised bevel while the pointer is on it.
void edge(SkCanvas &canvas, Rect r, bool raised) {
  if (raised) {
    bevel(canvas, r, theme::background, theme::shadow);
  } else {
    bevel(canvas, r, theme::outline, theme::outline);
  }
}
// And what a well wears -- the box of a checkbox, and a field. A well cannot be raised: its own
// fill is the highlight colour, so the light half of a bevel on one is a light edge against a light
// interior and nobody can see it. Its rule darkens instead, which is a change in the same unit.
void well(SkCanvas &canvas, Rect r, bool pointed) {
  bevel(canvas, r, pointed ? theme::text : theme::outline, pointed ? theme::text : theme::outline);
}
void drawNode(SkCanvas &canvas, const Tree &tree, const Node &node, drawing::Text &text,
              float scale) {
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
    if (e.checked.get()) {
      SkPaint p;
      p.setColor(drawing::opaque(color));
      p.setStrokeWidth(2);
      canvas.drawLine(b.x + 5, b.y + 15, b.x + 9, b.y + 20, p);
      canvas.drawLine(b.x + 9, b.y + 20, b.x + 15, b.y + 11, p);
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
  case Role::Row:
  case Role::Column:
  case Role::Scroll:
    for (const auto &child : node.children) {
      drawNode(canvas, tree, child, text, scale);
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
bool paint(SkCanvas &canvas, const Tree &tree, drawing::Text &text, float scale) {
  if (scale <= 0) {
    return false;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clear(drawing::opaque(theme::face));
  canvas.scale(scale, scale);
  drawNode(canvas, tree, tree.root(), text, scale);
  return text.valid();
}
} // namespace desktop::ui
