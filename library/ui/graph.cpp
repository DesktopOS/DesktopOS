#include "include/core/SkPathBuilder.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <drawing/pixels.h>
#include <ui/control.h>

// Graphs and meters: readings drawn as a history over time or as a level. See
// library/ui/README.md#graphs-and-meters.
namespace desktop::ui {
namespace {
Rect inset(Rect r, float by) {
  return {r.x + by, r.y + by, std::max(0.0f, r.width - 2 * by), std::max(0.0f, r.height - 2 * by)};
}

// How opaque the tint below a series' line is, out of 255: stronger on the dark field of a flat
// palette, where a light tint would barely show.
constexpr uint8_t kTint = 0x50, kFlatTint = 0xa0;

uint32_t withAlpha(uint32_t color, uint8_t alpha) {
  return (color & 0x00ffffffu) | (static_cast<uint32_t>(alpha) << 24);
}

class GraphControl : public Control {
public:
  explicit GraphControl(Graph graph) : graph_(std::move(graph)) {}
  Role role() const override { return Role::Graph; }
  bool enabled(const Element &) const override { return false; }
  bool valid(const Element &, std::span<const Element *const>) const override {
    return graph_.samples >= 2 && std::isfinite(graph_.maximum) && graph_.maximum > 0;
  }
  Size measure(const Tree &, const Node &, Constraints) const override { return {0, 100}; }
  // A sunken field, or in a flat palette a plain one, with the graph inside its edge.
  void paint(Painter &p, const Tree &, const Node &node, const Shown &) const override {
    const auto b = node.bounds;
    if (p.colors.flat) {
      p.graph(b, graph_);
      return;
    }
    p.graph(inset(b, 1), graph_);
    p.sink(b);
  }
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    result.value = graph_.value;
    result.maximum = graph_.maximum;
    if (!graph_.series.empty() && !graph_.series.front().values.empty()) {
      result.current = graph_.series.front().values.back();
    }
    return result;
  }

private:
  Graph graph_;
};

class MeterControl : public Control {
public:
  MeterControl(float fraction, std::optional<uint32_t> color)
      : fraction_(std::isfinite(fraction) ? std::clamp(fraction, 0.0f, 1.0f) : 0.0f),
        color_(color) {}
  Role role() const override { return Role::Meter; }
  bool enabled(const Element &) const override { return false; }
  Size measure(const Tree &, const Node &, Constraints) const override { return {0, 18}; }
  // A bar 14 units tall, or the height it is given if less, in the middle of its height: a sunken
  // field filled from its left, or in a flat palette a plain one.
  void paint(Painter &p, const Tree &, const Node &node, const Shown &) const override {
    const auto b = node.bounds;
    float height = std::min(kBar, b.height);
    p.meter({b.x, b.y + std::floor((b.height - height) / 2), b.width, height}, fraction_, color_);
  }
  // Its level as a percentage, of a range from 0 to 100.
  Semantics semantics(const Tree &tree, const Node &node) const override {
    auto result = Control::semantics(tree, node);
    result.maximum = 100;
    result.current = std::round(fraction_ * 100);
    char text[16];
    std::snprintf(text, sizeof(text), "%.0f%%", result.current);
    result.value = text;
    return result;
  }

private:
  static constexpr float kBar = 14;
  float fraction_;
  std::optional<uint32_t> color_;
};
} // namespace

void Painter::meter(Rect bar, float fraction, std::optional<uint32_t> color) {
  auto inner = colors.flat ? bar : inset(bar, 1);
  box(inner, colors.window);
  fraction = std::isfinite(fraction) ? std::clamp(fraction, 0.0f, 1.0f) : 0.0f;
  float filled = std::round(inner.width * fraction);
  if (filled > 0) {
    box({inner.x, inner.y, filled, inner.height}, color.value_or(colors.selection));
  }
  if (!colors.flat) {
    sink(bar);
  }
}

// The field, its grid on whole pixels, and each series: a line through its values, newest at the
// right edge, over a tint of its color filled down to the series below it, or to the bottom.
void Painter::graph(Rect area, const Graph &graph) {
  box(area, colors.window);
  if (area.width <= 0 || area.height <= 0 || graph.samples < 2 || !(graph.maximum > 0)) {
    return;
  }
  for (unsigned line = 1; line < graph.lines; ++line) {
    float y = area.y +
              std::round(area.height * static_cast<float>(line) / static_cast<float>(graph.lines));
    box({area.x, y, area.width, 1}, colors.latched);
  }
  float step = area.width / static_cast<float>(graph.samples - 1);
  if (graph.every > 0) {
    for (size_t sample = graph.every; sample < graph.samples; sample += graph.every) {
      float x = std::round(area.x + area.width - static_cast<float>(sample) * step);
      if (x > area.x) {
        box({x, area.y, 1, area.height}, colors.latched);
      }
    }
  }

  SkAutoCanvasRestore clipped(&canvas, true);
  canvas.clipRect(
      drawing::PixelGrid(canvas).rect(SkRect::MakeXYWH(area.x, area.y, area.width, area.height)));
  const float right = area.x + area.width;
  const float bottom = area.y + area.height;
  // What the series drawn so far reach at each sample, counted back from the newest.
  std::vector<float> below(graph.samples, 0);
  for (const auto &series : graph.series) {
    auto count = std::min(series.values.size(), graph.samples);
    if (count == 0) {
      continue;
    }
    std::vector<SkPoint> tops(count), bases(count);
    for (size_t back = 0; back < count; ++back) {
      float value = series.values[series.values.size() - 1 - back];
      value = std::isfinite(value) ? std::clamp(value / graph.maximum, 0.0f, 1.0f) : 0.0f;
      float base = graph.stacked ? below[back] : 0;
      float top = std::min(1.0f, base + value);
      float x = right - static_cast<float>(back) * step;
      tops[count - 1 - back] = {x, bottom - top * area.height};
      bases[count - 1 - back] = {x, bottom - base * area.height};
      if (graph.stacked) {
        below[back] = top;
      }
    }
    // On a flat palette's dark field, a series of the selection color has its line in the text
    // color, which a thin line in the selection color would barely show against.
    auto color = series.color.value_or(colors.selection);
    auto edge = series.color || !colors.flat ? color : colors.text;

    SkPathBuilder fill;
    fill.moveTo(tops.front());
    for (size_t at = 1; at < count; ++at) {
      fill.lineTo(tops[at]);
    }
    for (size_t at = count; at-- > 0;) {
      fill.lineTo(bases[at]);
    }
    fill.close();
    SkPaint tint;
    tint.setAntiAlias(true);
    tint.setColor(withAlpha(color, colors.flat ? kFlatTint : kTint));
    canvas.drawPath(fill.detach(), tint);

    if (count > 1) {
      SkPathBuilder line;
      line.moveTo(tops.front());
      for (size_t at = 1; at < count; ++at) {
        line.lineTo(tops[at]);
      }
      SkPaint stroke;
      stroke.setAntiAlias(true);
      stroke.setStyle(SkPaint::kStroke_Style);
      stroke.setStrokeWidth(1);
      stroke.setStrokeJoin(SkPaint::kRound_Join);
      stroke.setColor(drawing::opaque(edge));
      canvas.drawPath(line.detach(), stroke);
    }
  }
}

Element graph(std::string key, std::string name, Graph graph) {
  Element result;
  result.key = std::move(key);
  result.label = std::move(name);
  result.control = std::make_shared<const GraphControl>(std::move(graph));
  return result;
}

Element meter(std::string key, std::string name, float fraction, std::optional<uint32_t> color) {
  Element result;
  result.key = std::move(key);
  result.label = std::move(name);
  result.control = std::make_shared<const MeterControl>(fraction, color);
  return result;
}
} // namespace desktop::ui
