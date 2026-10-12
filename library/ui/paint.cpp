#include "include/core/SkPathBuilder.h"
#include "include/effects/SkGradient.h"
#include <algorithm>
#include <cmath>
#include <drawing/pixels.h>
#include <icons/controls.h>
#include <span>
#include <string>
#include <ui/control.h>
#include <ui/paint.h>
#include <window/geometry.h>

// The controls as library/ui/style.md describes them. Sizes are logical units.
namespace desktop::ui {
namespace {
SkRect rect(Rect r) { return SkRect::MakeXYWH(r.x, r.y, r.width, r.height); }
Rect inset(Rect r, float by) {
  return {r.x + by, r.y + by, std::max(0.0f, r.width - 2 * by), std::max(0.0f, r.height - 2 * by)};
}
void box(SkCanvas &canvas, Rect r, uint32_t color) {
  SkPaint p;
  p.setColor(drawing::opaque(color));
  canvas.drawRect(drawing::PixelGrid(canvas).rect(rect(r)), p);
}
// A pixel-aligned ring inside `r`, light along the top/left and dark along the bottom/right:
// raised as given, sunken with the colors swapped, a rule with both the same.
void ring(SkCanvas &canvas, Rect r, uint32_t light, uint32_t dark) {
  drawing::edge(canvas, rect(r), light, dark);
}
void raise(SkCanvas &canvas, Rect r, const Colors &colors) {
  ring(canvas, r, colors.highlight, colors.raiseShadow);
}
void sink(SkCanvas &canvas, Rect r, const Colors &colors) {
  ring(canvas, r, colors.raiseShadow, colors.highlight);
}
// Focus dots use the same device-pixel width as outlines, with one dot-sized gap.
void dotted(SkCanvas &canvas, Rect r, uint32_t color) {
  drawing::PixelGrid grid(canvas);
  auto bounds = grid.rect(rect(r));
  auto dx = grid.width(), dy = grid.height();
  if (bounds.width() <= dx || bounds.height() <= dy) {
    return;
  }
  SkPaint p;
  p.setColor(drawing::opaque(color));
  for (float x = bounds.left(); x < bounds.right(); x += 2 * dx) {
    auto right = std::min(x + dx, bounds.right());
    canvas.drawRect(SkRect::MakeLTRB(x, bounds.top(), right, bounds.top() + dy), p);
    canvas.drawRect(SkRect::MakeLTRB(x, bounds.bottom() - dy, right, bounds.bottom()), p);
  }
  for (float y = bounds.top(); y < bounds.bottom(); y += 2 * dy) {
    auto bottom = std::min(y + dy, bounds.bottom());
    canvas.drawRect(SkRect::MakeLTRB(bounds.left(), y, bounds.left() + dx, bottom), p);
    canvas.drawRect(SkRect::MakeLTRB(bounds.right() - dx, y, bounds.right(), bottom), p);
  }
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

// Fills a polygon given in units from `x`, `y`, anti-aliased so its slopes are smooth at every
// scale. With `flip`, it is mirrored top to bottom within `height`, so one outline serves for an
// arrow pointing either way.
void polygon(SkCanvas &canvas, float x, float y, std::span<const SkPoint> outline, bool flip,
             float height, uint32_t color) {
  SkPathBuilder path;
  for (size_t i = 0; i < outline.size(); ++i) {
    SkPoint point = {x + outline[i].fX, flip ? y + height - outline[i].fY : y + outline[i].fY};
    i == 0 ? path.moveTo(point) : path.lineTo(point);
  }
  path.close();
  SkPaint p;
  p.setColor(drawing::opaque(color));
  p.setAntiAlias(true);
  canvas.drawPath(path.detach(), p);
}

// A triangle 7 wide and 4 tall pointing down, with its top-left corner at `x`, `y`.
void dropArrow(SkCanvas &canvas, float x, float y, uint32_t color) {
  const SkPoint outline[] = {{0, 0}, {7, 0}, {3.5f, 4}};
  polygon(canvas, x, y, outline, false, 4, color);
}

// A scroll bar's block arrow, 7 wide and 7 tall: a 7 x 4 head over a 3 x 3 stem, pointing up or
// down, with its top-left corner at `x`, `y`.
void blockArrow(SkCanvas &canvas, float x, float y, bool up, uint32_t color) {
  // From the tip: the head widens to 7 over 4, then the stem runs 3 more.
  const SkPoint outline[] = {{3.5f, 0}, {7, 4}, {5, 4}, {5, 7}, {2, 7}, {2, 4}, {0, 4}};
  polygon(canvas, x, y, outline, !up, 7, color);
}

// One line of text in a row `height` tall at `top`, centred on the face's ink and starting at `x`.
// A disabled label is grey over a one-unit highlight, so it reads as embossed.
struct Writer {
  SkCanvas &canvas;
  drawing::Text &text;
  Faces &faces;
  const Colors &colors;
  float scale;

  float width(std::string_view value) const { return text.measure(value) / scale; }
  float baseline(float top, float height) const {
    const auto &metrics = text.metrics();
    float ink = static_cast<float>(metrics.ascent + metrics.descent) / scale;
    return top + (height - ink) / 2 + static_cast<float>(metrics.ascent) / scale;
  }
  void draw(std::string_view value, float x, float top, float height, uint32_t color) {
    SkAutoCanvasRestore restore(&canvas, true);
    canvas.scale(1 / scale, 1 / scale);
    text.draw(canvas, value, static_cast<int32_t>(std::lround(x * scale)),
              static_cast<int32_t>(std::lround(baseline(top, height) * scale)),
              drawing::opaque(color));
  }
  void write(std::string_view value, float x, float top, float height, bool available) {
    if (!available) {
      draw(value, x + 1, top + 1, height, colors.highlight);
    }
    draw(value, x, top, height, available ? colors.text : colors.grayText);
  }
};

void drawScrollBar(SkCanvas &canvas, const Tree &tree, const ScrollBar &bar, const Id &owner,
                   const Colors &colors) {
  paintScrollBar(canvas, bar, colors, tree.scrollPointed() == owner,
                 tree.scrollHeld() == owner ? tree.scrollPart() : ScrollPart::None,
                 tree.arrowSunk());
}

void drawNode(Painter &painter, const Tree &tree, const Node &node, const Id &entered) {
  auto &canvas = painter.canvas;
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(rect(node.clip));
  const auto &e = node.element;
  if (e.control) {
    bool available = enabled(e);
    bool focused = tree.active() && tree.focus() == e.id;
    bool pointed = available && tree.hovered() == e.id;
    bool held = available && tree.held(e.id);
    e.control->paint(painter, tree, node, {available, focused, pointed, held, entered == e.id});
    return;
  }
  for (const auto &child : node.children) {
    drawNode(painter, tree, child, entered);
  }
  if (e.role == Role::Scroll || e.role == Role::Menu) {
    drawScrollBar(canvas, tree, ScrollBar::of(node), e.id, painter.colors);
  }
}
} // namespace

Painter::Painter(SkCanvas &canvas, Faces &faces, const Pictures &pictures, const Colors &colors)
    : canvas(canvas), faces(faces), pictures(pictures), colors(colors),
      scale_(static_cast<float>(faces.scale()) / window::kUnitScale) {}
float Painter::width(std::string_view value) const {
  return Writer{canvas, faces.text(), faces, colors, scale_}.width(value);
}
void Painter::text(std::string_view value, float x, float top, float height, uint32_t color) {
  Writer{canvas, faces.text(), faces, colors, scale_}.draw(value, x, top, height, color);
}
void Painter::label(std::string_view value, float x, float top, float height, bool available) {
  Writer{canvas, faces.text(), faces, colors, scale_}.write(value, x, top, height, available);
}
void Painter::box(Rect r, uint32_t color) { ui::box(canvas, r, color); }
void Painter::ring(Rect r, uint32_t light, uint32_t dark) { ui::ring(canvas, r, light, dark); }
void Painter::raise(Rect r) { ui::raise(canvas, r, colors); }
void Painter::sink(Rect r) { ui::sink(canvas, r, colors); }
void Painter::dotted(Rect r, uint32_t color) { ui::dotted(canvas, r, color); }
void Painter::styled(std::string_view value, float x, float top, float height, uint32_t color,
                     LabelStyle style) {
  auto &face = style == LabelStyle::Heading ? faces.heading() : faces.text();
  Writer{canvas, face, faces, colors, scale_}.draw(value, x, top, height, color);
}
drawing::Palette Painter::palette(uint32_t ink) const { return ui::palette(ink, colors); }
void Painter::picture(const drawing::Icon &icon, Rect r, uint32_t ink) {
  ui::picture(canvas, icon, r, ui::palette(ink, colors));
}
void Painter::dropArrow(float x, float y, uint32_t color) { ui::dropArrow(canvas, x, y, color); }
void Painter::scrollBar(const ScrollBar &bar, bool pointed, ScrollPart part, bool arrowSunk) {
  paintScrollBar(canvas, bar, colors, pointed, part, arrowSunk);
}

// Arrow buttons and a flat thumb on the latched channel, in logical coordinates.
void paintScrollBar(SkCanvas &canvas, const ScrollBar &bar, const Colors &colors, bool pointed,
                    ScrollPart part, bool arrowSunk) {
  if (!bar.shown) {
    return;
  }
  box(canvas, bar.bar, colors.latched);
  for (auto [where, up] : {std::pair{bar.up, true}, std::pair{bar.down, false}}) {
    bool sunk = part == (up ? ScrollPart::Up : ScrollPart::Down) && arrowSunk;
    auto button = inset(where, 1);
    box(canvas, button, colors.face);
    if (sunk) {
      sink(canvas, button, colors);
    } else if (pointed) {
      raise(canvas, button, colors);
    }
    float shift = sunk ? 1 : 0;
    blockArrow(canvas, button.x + std::floor((button.width - 7) / 2) + shift,
               button.y + std::floor((button.height - 7) / 2) + shift, up, colors.text);
  }
  bool dark = pointed || part == ScrollPart::Thumb;
  box(canvas, bar.thumb, dark ? colors.scrollThumbPointed : colors.scrollThumb);
}

Pictures::Pictures(const drawing::Icons &set)
    : battery(set.find(icons::controls::kBattery)),
      brightness(set.find(icons::controls::kBrightness)),
      charging(set.find(icons::controls::kCharging)), check(set.find(icons::controls::kCheck)),
      plug(set.find(icons::controls::kPlug)), power(set.find(icons::controls::kPower)),
      volume(set.find(icons::controls::kVolume)), wireless(set.find(icons::controls::kWireless)),
      wirelessOff(set.find(icons::controls::kWirelessOff)),
      wirelessJoining(set.find(icons::controls::kWirelessJoining)) {}

bool paint(SkCanvas &canvas, const Tree &tree, Faces &faces, const Pictures &pictures,
           const Colors &colors) {
  float scale = static_cast<float>(faces.scale()) / window::kUnitScale;
  if (scale <= 0) {
    return false;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clear(drawing::opaque(colors.face));
  canvas.scale(scale, scale);
  Painter painter(canvas, faces, pictures, colors);
  if (tree.root().element.role == Role::Menu) {
    ring(canvas,
         {0, 0, tree.root().bounds.width + 2 * MenuMetrics::kInset,
          tree.root().bounds.height + 2 * MenuMetrics::kInset},
         colors.shadow, colors.shadow);
  }
  drawNode(painter, tree, tree.root(), tree.entered());
  if (const auto *open = tree.overlay().empty() ? nullptr : tree.find(tree.overlay());
      open && open->element.control) {
    open->element.control->paintOverlay(painter, tree, *open);
  }
  return faces.text().valid() && faces.heading().valid() &&
         (!faces.figures() || faces.figures()->valid());
}
Rect tooltipSize(std::string_view text, Faces &faces) {
  float width = 0;
  unsigned rows = 0;
  while (true) {
    auto end = text.find('\n');
    width = std::max(width, faces.measure(text.substr(0, end)));
    ++rows;
    if (end == std::string_view::npos) {
      break;
    }
    text.remove_prefix(end + 1);
  }
  auto &metrics = faces.text().metrics();
  float line =
      std::ceil(float(metrics.ascent + metrics.descent) * window::kUnitScale / faces.scale()) + 4;
  return {0, 0, std::ceil(width) + 12, rows * line + 8};
}
void paintTooltip(SkCanvas &canvas, std::string_view text, Rect area, Faces &faces,
                  const Colors &colors) {
  SkAutoCanvasRestore restore(&canvas, true);
  float scale = float(faces.scale()) / window::kUnitScale;
  canvas.clear(drawing::opaque(colors.window));
  canvas.scale(scale, scale);
  ring(canvas, area, colors.shadow, colors.shadow);
  canvas.clipRect(rect(inset(area, 1)));
  Writer writer{canvas, faces.text(), faces, colors, scale};
  auto &metrics = faces.text().metrics();
  float line = std::ceil(float(metrics.ascent + metrics.descent) / scale) + 4;
  float top = area.y + 4;
  while (true) {
    auto end = text.find('\n');
    writer.draw(text.substr(0, end), area.x + 6, top, line, colors.text);
    if (end == std::string_view::npos) {
      break;
    }
    text.remove_prefix(end + 1);
    top += line;
  }
}
} // namespace desktop::ui
