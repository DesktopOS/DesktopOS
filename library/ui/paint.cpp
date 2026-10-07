#include "include/core/SkPathBuilder.h"
#include "include/effects/SkGradient.h"
#include <algorithm>
#include <cmath>
#include <drawing/pixels.h>
#include <icons/controls.h>
#include <span>
#include <string>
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

// What a battery shows in its middle, centred on the rectangle its picture reserves for the level:
// the percentage in the figures face, or a bolt or a plug drawn in the battery's own cell. Nothing
// for a percentage when there is no reading or no figures face.
void supply(SkCanvas &canvas, const Pictures &pictures, Faces &faces, SkRect area, float level,
            Supply shown, uint32_t ink, const Colors &theme) {
  if (shown == Supply::Charging || shown == Supply::Mains) {
    const auto &glyph = (shown == Supply::Charging) ? pictures.charging : pictures.plug;
    if (glyph) {
      glyph->draw(canvas, palette(ink, theme));
    }
    return;
  }
  auto *figures = faces.figures();
  if (level < 0 || !figures) {
    return;
  }

  auto percent = std::to_string(static_cast<int>(std::lround(std::min(level, 1.0f) * 100)));
  float scale = static_cast<float>(faces.scale()) / window::kUnitScale;
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.scale(1 / scale, 1 / scale);
  auto left =
      std::lround(area.x() * scale + (area.width() * scale - figures->measure(percent)) / 2);
  auto baseline = std::lround(area.y() * scale + (area.height() * scale + faces.figureTop()) / 2);
  figures->draw(canvas, percent, static_cast<int32_t>(left), static_cast<int32_t>(baseline),
                drawing::opaque(ink));
}

// A battery, filled in proportion to `level` across the rectangle its picture reserves, with
// `shown` in its middle. A negative level leaves it empty: the firmware did not report a level,
// which must not look like a flat battery. What is in the middle is drawn in the fill's color
// over the empty part and the background's over the filled part, so it reads across both.
void battery(SkCanvas &canvas, const Pictures &pictures, Faces &faces, Rect r, float level,
             Supply shown, uint32_t color, const Colors &theme) {
  if (!pictures.battery) {
    return;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  centre(canvas, *pictures.battery, r);
  pictures.battery->draw(canvas, palette(color, theme));

  auto area = pictures.battery->anchor(icons::controls::anchors::kLevel);
  if (!area) {
    return;
  }
  auto filled = *area;
  filled.fRight = filled.fLeft + std::clamp(level, 0.0f, 1.0f) * area->width();
  if (!filled.isEmpty()) {
    SkPaint p;
    p.setColor(drawing::opaque(color));
    canvas.drawRect(filled, p);
  }

  {
    SkAutoCanvasRestore empty(&canvas, true);
    canvas.clipRect(filled, SkClipOp::kDifference);
    supply(canvas, pictures, faces, *area, level, shown, color, theme);
  }
  if (!filled.isEmpty()) {
    SkAutoCanvasRestore full(&canvas, true);
    canvas.clipRect(filled);
    supply(canvas, pictures, faces, *area, level, shown, theme.window, theme);
  }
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

void drawNode(SkCanvas &canvas, const Tree &tree, const Node &node, Writer &writer,
              const Pictures &pictures, const Colors &colors, const Id &entered) {
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(rect(node.clip));
  const auto &e = node.element;
  const auto b = node.bounds;
  bool available = enabled(e);
  bool focused = tree.active() && tree.focus() == e.id;
  bool pointed = available && tree.hovered() == e.id;
  bool held = available && tree.held(e.id);
  // A held control's contents move one unit down and right, so it reads as pushed in.
  float shift = held ? 1 : 0;
  switch (e.role) {
  case Role::MenuItem: {
    bool selected = available && focused;
    auto ink = selected ? colors.selectionText : available ? colors.text : colors.grayText;
    if (selected) {
      box(canvas, b, colors.selection);
    }
    Rect mark{b.x + 3, b.y + (b.height - 14) / 2, 14, 14};
    if (e.mark == MenuMark::Check && pictures.check) {
      picture(canvas, *pictures.check, mark, palette(ink, colors));
    } else if (e.mark == MenuMark::Radio) {
      SkPaint dot;
      dot.setColor(drawing::opaque(ink));
      dot.setAntiAlias(true);
      canvas.drawCircle(mark.x + 7, mark.y + 7, 2.5f, dot);
    }
    auto textRight = b.x + b.width - 4;
    if (!e.shortcut.empty()) {
      auto x = textRight - writer.width(e.shortcut);
      writer.draw(e.shortcut, x, b.y, b.height, ink);
      textRight = x - 20;
    }
    SkAutoCanvasRestore labelRestore(&canvas, true);
    canvas.clipRect(rect({b.x + MenuMetrics::kGutter, b.y,
                          std::max(0.0f, textRight - b.x - MenuMetrics::kGutter), b.height}));
    writer.draw(e.label, b.x + MenuMetrics::kGutter, b.y, b.height, ink);
    break;
  }
  case Role::Separator: {
    Rect rule{b.x + MenuMetrics::kGutter, b.y + std::floor(b.height / 2),
              std::max(0.0f, b.width - MenuMetrics::kGutter - 4), 1};
    drawing::PixelGrid grid(canvas);
    rule.height = grid.height();
    box(canvas, rule, colors.shadow);
    break;
  }
  case Role::Label: {
    auto &text = e.labelStyle == LabelStyle::Heading ? writer.faces.heading() : writer.text;
    Writer labelWriter{canvas, text, writer.faces, colors, writer.scale};
    labelWriter.draw(e.label, b.x, b.y, b.height,
                     e.labelStyle == LabelStyle::Secondary ? colors.secondaryText : colors.text);
    break;
  }
  case Role::Button: {
    // A rule at rest, a raise under the pointer, a sink while held. The button Enter would press
    // has a darkShadow rule instead, with the raise or sink one unit inside it.
    box(canvas, b, colors.face);
    auto edge = b;
    if (entered == e.id) {
      ring(canvas, b, colors.darkShadow, colors.darkShadow);
      drawing::PixelGrid grid(canvas);
      auto inner = grid.rect(rect(b));
      inner.inset(grid.width(), grid.height());
      edge = {inner.x(), inner.y(), inner.width(), inner.height()};
    }
    if (held) {
      sink(canvas, edge, colors);
    } else if (pointed) {
      raise(canvas, edge, colors);
    } else if (edge.width == b.width) {
      ring(canvas, b, colors.shadow, colors.shadow);
    }
    float x = b.x + (b.width - writer.width(e.label)) / 2;
    writer.write(e.label, x + shift, b.y + shift, b.height, available);
    if (focused) {
      dotted(canvas, inset(b, 4), colors.text);
    }
    break;
  }
  case Role::Checkbox:
  case Role::RadioButton: {
    // A 14-unit indicator on an 18-unit row; its label starts six units after it.
    Rect indicator{b.x, b.y + std::floor((b.height - 14) / 2), 14, 14};
    auto fill = held || !available ? colors.face : colors.window;
    auto rule = pointed ? colors.pointedRule : colors.shadow;
    auto ink = available ? colors.text : colors.grayText;
    if (e.role == Role::RadioButton) {
      drawing::PixelGrid grid(canvas);
      // Filled nested ovals keep the ring inside its bounds with the shared pixel-snapped rule.
      // All radio indicators use the same rounded diameter, independent of their position.
      auto outer = SkRect::MakeXYWH(grid.x(indicator.x), grid.y(indicator.y), grid.width(14),
                                    grid.height(14));
      SkPaint paint;
      paint.setAntiAlias(true);
      paint.setColor(drawing::opaque(rule));
      canvas.drawOval(outer, paint);
      auto inner = outer;
      inner.inset(grid.width(), grid.height());
      paint.setColor(drawing::opaque(fill));
      canvas.drawOval(inner, paint);
      if (e.text.get() == e.choice) {
        auto dot =
            SkRect::MakeXYWH(outer.centerX() - grid.width(6) / 2,
                             outer.centerY() - grid.height(6) / 2, grid.width(6), grid.height(6));
        paint.setColor(drawing::opaque(ink));
        canvas.drawOval(dot, paint);
      }
    } else {
      box(canvas, indicator, fill);
      ring(canvas, indicator, rule, rule);
      auto state = checkboxState(e);
      if (state == CheckState::On && pictures.check) {
        picture(canvas, *pictures.check, indicator, palette(ink, colors));
      } else if (state == CheckState::Mixed) {
        drawing::PixelGrid grid(canvas);
        box(canvas,
            {grid.x(indicator.x + 3), grid.y(indicator.y + 6), grid.width(8), grid.height(2)}, ink);
      }
    }
    float x = b.x + 20;
    writer.write(e.label, x, b.y, b.height, available);
    if (focused) {
      dotted(canvas, {x - 2, b.y + 1, writer.width(e.label) + 4, b.height - 2}, colors.text);
    }
    break;
  }
  case Role::TextField: {
    if (!e.compact) {
      writer.write(e.label, b.x, b.y, 18, true);
    }
    // 22 tall: a two-unit ring of face around the white field, so at rest no rule shows. Under the
    // pointer or with the caret, the ring's outer unit sinks.
    Rect field = Tree::textBox(node);
    box(canvas, field, colors.face);
    box(canvas, inset(field, 2), colors.window);
    if (pointed || focused) {
      sink(canvas, field, colors);
    }
    SkAutoCanvasRestore fieldRestore(&canvas, true);
    canvas.clipRect(rect(inset(field, 2)));
    auto value = e.displayText();
    float caret = writer.width(std::string_view(value).substr(0, node.caret));
    // Text starts 4 in. An empty compact field shows its label as a grey hint.
    float x = field.x + 4 - node.textOffset;
    size_t first = std::min(node.caret, node.anchor), last = std::max(node.caret, node.anchor);
    Rect selection{x + writer.width(std::string_view(value).substr(0, first)), field.y + 4,
                   writer.width(std::string_view(value).substr(0, last)) -
                       writer.width(std::string_view(value).substr(0, first)),
                   14};
    bool selected = first != last && tree.focus() == e.id && available;
    if (selected) {
      box(canvas, selection, focused ? colors.selection : colors.inactiveSelectionRow);
    }
    if (e.compact && value.empty()) {
      writer.draw(e.label, x, field.y, field.height, colors.grayText);
    } else {
      writer.draw(value, x, field.y, field.height, available ? colors.text : colors.grayText);
    }
    if (selected && focused) {
      SkAutoCanvasRestore selectionRestore(&canvas, true);
      canvas.clipRect(rect(selection));
      writer.draw(value, x, field.y, field.height, colors.selectionText);
    }
    if (focused) {
      drawing::PixelGrid grid(canvas);
      box(canvas, {grid.x(x + caret), field.y + 4, grid.width(), 14}, colors.text);
    }
    break;
  }
  case Role::ColorPicker: {
    bool open = tree.colorOpened() == e.id;
    box(canvas, b, colors.face);
    if (open) {
      sink(canvas, b, colors);
    } else if (pointed) {
      raise(canvas, b, colors);
    } else {
      ring(canvas, b, colors.shadow, colors.shadow);
    }
    Rect swatch{b.x + 4, b.y + 4, std::max(0.0f, b.width - 18), std::max(0.0f, b.height - 8)};
    auto rgb = parseColor(e.text.get());
    box(canvas, swatch, available && rgb ? *rgb : colors.face);
    ring(canvas, swatch, colors.shadow, colors.shadow);
    if (!rgb) {
      writer.draw("?", swatch.x + 3, swatch.y, swatch.height, colors.grayText);
    }
    dropArrow(canvas, b.x + b.width - 11, b.y + (b.height - 4) / 2,
              available ? colors.text : colors.grayText);
    if (focused && !open) {
      dotted(canvas, inset(b, 2), colors.text);
    }
    break;
  }
  case Role::ComboBox: {
    // Office 2000's: the field's two-unit ring of face, which sinks under the pointer, with focus
    // or while the list is open; and an 11 x 18 drop button flush inside it, whose one-unit edge is
    // the field's white at rest, raises under the pointer and sinks while the list is open.
    bool open = tree.opened() == e.id;
    box(canvas, b, colors.face);
    box(canvas, inset(b, 2), colors.window);
    if (pointed || focused || open) {
      sink(canvas, b, colors);
    }
    Rect drop{b.x + b.width - 2 - 11, b.y + 2, 11, std::max(0.0f, b.height - 4)};
    box(canvas, drop, colors.face);
    if (open) {
      sink(canvas, drop, colors);
    } else if (pointed) {
      raise(canvas, drop, colors);
    } else {
      ring(canvas, drop, colors.window, colors.window);
    }
    float press = open ? 1 : 0;
    dropArrow(canvas, drop.x + 2 + press, drop.y + std::floor((drop.height - 4) / 2) + press,
              available ? colors.text : colors.grayText);

    // The value starts 4 in. With focus and the list closed it is highlighted, as a Windows
    // drop-down list's is, so the box reads as focused without a dotted rectangle.
    SkAutoCanvasRestore valueRestore(&canvas, true);
    canvas.clipRect(rect({b.x + 2, b.y + 2, std::max(0.0f, drop.x - b.x - 2), b.height - 4}));
    auto value = e.text.get();
    auto ink = available ? colors.text : colors.grayText;
    if (focused && !open && available) {
      box(canvas, {b.x + 3, b.y + 3, std::min(writer.width(value) + 2, drop.x - b.x - 4), 16},
          colors.selection);
      ink = colors.selectionText;
    }
    writer.draw(value, b.x + 4, b.y, b.height, ink);
    break;
  }
  case Role::Icon: {
    // A pressable icon is a toolbar button: nothing at rest, a raise under the pointer, a sink
    // while held. An icon with no action is a reading, drawn in the normal color, since greying it
    // would suggest the reading is not valid.
    if (e.action.valid()) {
      if (held) {
        sink(canvas, b, colors);
      } else if (pointed) {
        raise(canvas, b, colors);
      }
    }
    {
      SkAutoCanvasRestore pushed(&canvas, true);
      canvas.translate(shift, shift);
      auto tint = (e.action.valid() && !e.enabled) ? colors.grayText : colors.text;
      if (e.icon == Icon::Battery) {
        battery(canvas, pictures, writer.faces, b, e.value, e.supply, tint, colors);
      } else if (e.icon == Icon::Power && pictures.power) {
        picture(canvas, *pictures.power, b, palette(tint, colors));
      } else if (e.icon == Icon::Volume && pictures.volume) {
        picture(canvas, *pictures.volume, b, palette(tint, colors));
      } else if (e.icon == Icon::Brightness && pictures.brightness) {
        picture(canvas, *pictures.brightness, b, palette(tint, colors));
      } else if (e.icon == Icon::Wireless && pictures.wireless) {
        picture(canvas, *pictures.wireless, b,
                palette(e.value > 0 ? tint : colors.grayText, colors));
      } else if (e.icon == Icon::WirelessOff && pictures.wirelessOff) {
        picture(canvas, *pictures.wirelessOff, b, palette(tint, colors));
      } else if (e.icon == Icon::WirelessJoining && pictures.wirelessJoining) {
        picture(canvas, *pictures.wirelessJoining, b, palette(tint, colors));
      }
    }
    if (focused) {
      dotted(canvas, inset(b, 3), colors.text);
    }
    break;
  }
  case Role::Slider: {
    // A trackbar with no ticks: a sunken channel in `latched`, and a face-grey thumb with a rule
    // at rest that raises while the pointer is on the slider or holds it. With no ticks on either
    // side, the thumb is square-ended, as Windows draws such a trackbar. Focus is a dotted
    // rectangle around the thumb's row or column.
    auto bar = Trackbar::of(node);
    box(canvas, bar.channel, colors.latched);
    sink(canvas, bar.channel, colors);
    box(canvas, bar.thumb, colors.face);
    if (!available) {
      ring(canvas, bar.thumb, colors.shadow, colors.shadow);
    } else if (pointed || tree.pressed() == e.id) {
      raise(canvas, bar.thumb, colors);
    } else {
      ring(canvas, bar.thumb, colors.shadow, colors.shadow);
    }
    if (focused) {
      auto focus = e.orientation == Orientation::Horizontal
                       ? Rect{b.x, bar.thumb.y - 2, b.width, bar.thumb.height + 4}
                       : Rect{bar.thumb.x - 2, b.y, bar.thumb.width + 4, b.height};
      dotted(canvas, focus, colors.text);
    }
    break;
  }
  case Role::Row:
  case Role::Column:
  case Role::Scroll:
  case Role::Menu:
    for (const auto &child : node.children) {
      drawNode(canvas, tree, child, writer, pictures, colors, entered);
    }
    if (e.role == Role::Scroll || e.role == Role::Menu) {
      drawScrollBar(canvas, tree, ScrollBar::of(node), e.id, colors);
    }
    break;
  }
}
void drawColorPanel(SkCanvas &canvas, const Tree &tree, Writer &writer, const Colors &colors) {
  auto shown = tree.colorPanel();
  if (!shown.shown) {
    return;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(rect(shown.panel));
  box(canvas, shown.panel, colors.face);
  ring(canvas, shown.panel, colors.shadow, colors.shadow);
  auto gradient = [&](Rect area, std::span<const SkColor4f> stops, bool vertical) {
    if (area.width <= 0 || area.height <= 0) {
      return;
    }
    const SkPoint points[] = {
        {area.x, area.y},
        {area.x + (vertical ? 0 : area.width), area.y + (vertical ? area.height : 0)}};
    SkPaint paint;
    paint.setShader(SkShaders::LinearGradient(points, SkGradient({stops, SkTileMode::kClamp}, {})));
    canvas.drawRect(rect(area), paint);
  };
  auto pure = ColorHSV{shown.color.hue, 1, 1}.rgb();
  const SkColor4f saturation[] = {SkColor4f::FromColor(0xffffffff),
                                  SkColor4f::FromColor(drawing::opaque(pure))};
  gradient(shown.spectrum, saturation, false);
  const SkColor4f brightness[] = {SkColor4f::FromColor(0x00000000),
                                  SkColor4f::FromColor(0xff000000)};
  gradient(shown.spectrum, brightness, true);
  const SkColor4f hues[] = {SkColor4f::FromColor(0xffff0000), SkColor4f::FromColor(0xffffff00),
                            SkColor4f::FromColor(0xff00ff00), SkColor4f::FromColor(0xff00ffff),
                            SkColor4f::FromColor(0xff0000ff), SkColor4f::FromColor(0xffff00ff),
                            SkColor4f::FromColor(0xffff0000)};
  gradient(shown.hue, hues, false);
  // Fixed white and black markers stay visible independently of the selected appearance colors.
  if (shown.spectrum.width > 0 && shown.spectrum.height > 0) {
    SkAutoCanvasRestore markerRestore(&canvas, true);
    canvas.clipRect(rect(shown.spectrum));
    float x = shown.spectrum.x + shown.color.saturation * shown.spectrum.width;
    float y = shown.spectrum.y + (1 - shown.color.brightness) * shown.spectrum.height;
    SkPaint marker;
    marker.setAntiAlias(true);
    marker.setStyle(SkPaint::kStroke_Style);
    marker.setStrokeWidth(1);
    marker.setColor(0xff000000);
    canvas.drawCircle(x, y, 4, marker);
    marker.setColor(0xffffffff);
    canvas.drawCircle(x, y, 3, marker);
  }
  if (shown.hue.width > 0 && shown.hue.height > 0) {
    SkAutoCanvasRestore markerRestore(&canvas, true);
    canvas.clipRect(rect(shown.hue));
    float x = shown.hue.x + shown.color.hue * shown.hue.width;
    ring(canvas, {x - 2, shown.hue.y, 5, shown.hue.height}, 0, 0);
    ring(canvas, {x - 1, shown.hue.y + 1, 3, std::max(0.0f, shown.hue.height - 2)}, 0xffffff,
         0xffffff);
  }
  float help = shown.hue.y + shown.hue.height + 6;
  writer.draw("Arrows: saturation / brightness", shown.panel.x + 8, help, 18, colors.text);
  writer.draw("Ctrl+Left/Right: hue", shown.panel.x + 8, help + 18, 18, colors.text);
}
void drawDropDown(SkCanvas &canvas, const Tree &tree, Writer &writer, const Colors &colors,
                  bool local = false) {
  // An open combo box's list, over everything else: a one-unit rule in the text color around
  // 18-unit rows, the highlighted one in the selection colors.
  if (auto shown = tree.dropDown(); shown.shown) {
    if (local) {
      float x = shown.list.x, y = shown.list.y;
      shown.list.x = shown.list.y = 0;
      for (auto *part :
           {&shown.bar.bar, &shown.bar.up, &shown.bar.down, &shown.bar.channel, &shown.bar.thumb}) {
        part->x -= x;
        part->y -= y;
      }
    }
    const auto &choices = tree.find(tree.opened())->element.choices;
    box(canvas, shown.list, colors.window);
    ring(canvas, shown.list, colors.text, colors.text);
    for (size_t row = 0; row < shown.count; ++row) {
      auto where = shown.row(row);
      auto index = shown.first + row;
      bool lit = index == tree.highlighted();
      if (lit) {
        box(canvas, where, colors.selection);
      }
      SkAutoCanvasRestore rowRestore(&canvas, true);
      canvas.clipRect(rect(where));
      writer.draw(choices[index], where.x + 3, where.y, where.height,
                  lit ? colors.selectionText : colors.text);
    }
    drawScrollBar(canvas, tree, shown.bar, tree.opened(), colors);
  }
}
} // namespace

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
  Writer writer{canvas, faces.text(), faces, colors, scale};
  if (tree.root().element.role == Role::Menu) {
    ring(canvas,
         {0, 0, tree.root().bounds.width + 2 * MenuMetrics::kInset,
          tree.root().bounds.height + 2 * MenuMetrics::kInset},
         colors.shadow, colors.shadow);
  }
  drawNode(canvas, tree, tree.root(), writer, pictures, colors, tree.entered());

  if (!tree.listInPopup()) {
    drawDropDown(canvas, tree, writer, colors);
  }
  drawColorPanel(canvas, tree, writer, colors);
  return faces.text().valid() && faces.heading().valid() &&
         (!faces.figures() || faces.figures()->valid());
}
bool paintDropDown(SkCanvas &canvas, const Tree &tree, Faces &faces, const Pictures &,
                   const Colors &colors) {
  auto shown = tree.dropDown();
  float scale = static_cast<float>(faces.scale()) / window::kUnitScale;
  if (!shown.shown || scale <= 0) {
    return false;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clear(drawing::opaque(colors.window));
  canvas.scale(scale, scale);
  Writer writer{canvas, faces.text(), faces, colors, scale};
  drawDropDown(canvas, tree, writer, colors, true);
  return faces.text().valid();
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
