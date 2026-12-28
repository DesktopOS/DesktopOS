/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Fitting icons to whole pixels
 *   Desktop Drawing Library
 **********************************************************/
#include <drawing/icons.h>

#include "include/core/SkPathBuilder.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <span>

// Icon::fitted, which does for a picture what hinting does for a letter: moves its straight edges
// onto whole pixels at one scale, and the rest of each shape along with them. See
// library/drawing/README.md#fitted-icons.
//
// Each axis is fitted by itself. The upright edges of the shapes, and the two sides of the straight
// strokes, are the places to move. Whole pixels are chosen for them together, as the choice that
// keeps lines of one width in units one width in pixels first, the gaps between them even second,
// and every edge near where it was third. What lies between two places moves in proportion.
namespace desktop::drawing {
namespace {

// Closer than this, in units, is the same place.
constexpr float kSame = 0.01f;

// A straight edge shorter than this, in units, is a corner's detail and not an edge to fit.
constexpr float kShortest = 0.75f;

// How much a pixel of error costs in the width of a line and of a gap, beside where an edge is.
constexpr float kLineCost = 12, kGapCost = 4;

float across(SkPoint point, int axis) { return axis == 0 ? point.fX : point.fY; }
bool same(float a, float b) { return std::abs(a - b) < kSame; }

// One straight piece of a contour, or the chord of a curved one.
struct Piece {
  SkPoint from, to;
  bool straight;

  // Whether it is an edge at one place on `axis`, running along the other.
  bool upright(int axis) const {
    return straight && same(across(from, axis), across(to, axis)) &&
           std::abs(across(to, 1 - axis) - across(from, 1 - axis)) >= kShortest;
  }
};

struct Contour {
  std::vector<SkPathVerb> verbs;
  std::vector<SkPoint> points;
  std::vector<Piece> pieces;
  bool closed = false;

  bool fits(int axis) const {
    return std::ranges::any_of(pieces, [&](const Piece &piece) { return piece.upright(axis); });
  }
  // Whether it is made of right angles alone.
  bool square() const {
    return std::ranges::all_of(pieces, [](const Piece &piece) {
      return piece.straight &&
             (same(piece.from.fX, piece.to.fX) || same(piece.from.fY, piece.to.fY));
    });
  }
  SkPoint middle() const {
    auto bounds = SkRect::BoundsOrEmpty({points.data(), points.size()});
    return {bounds.centerX(), bounds.centerY()};
  }
};

// An icon's paths hold lines, quadratics and cubics, all the bundle has.
std::vector<Contour> contours(const SkPath &path) {
  std::vector<Contour> result;
  auto walk = path.iter();
  while (auto each = walk.next()) {
    auto points = each->fPoints;
    if (each->fVerb == SkPathVerb::kMove) {
      result.emplace_back();
      result.back().points.push_back(points[0]);
    } else if (each->fVerb == SkPathVerb::kClose) {
      result.back().closed = true;
      result.back().pieces.push_back({points[0], points[1], true});
    } else {
      auto &contour = result.back();
      contour.points.insert(contour.points.end(), points.begin() + 1, points.end());
      contour.pieces.push_back({points[0], points.back(), each->fVerb == SkPathVerb::kLine});
    }
    result.back().verbs.push_back(each->fVerb);
  }
  return result;
}

// A line across an axis, from one side to the other: a stroke, which is drawn `pixels` wide, or the
// two edges of a filled shape, for which that is only the width to prefer.
struct Line {
  float low, high;
  long pixels;
  bool stroke;
};

// Where a place in the icon's units goes, in pixels.
struct Moved {
  float place, pixel;
};

// One axis of one icon at one scale.
class Axis {
public:
  // `length` is how many pixels long the axis has to be, if that is not for solve to choose.
  Axis(float size, float scale, std::optional<int> length)
      : size_(size), scale_(scale), length_(length ? *length : std::lround(size * scale)),
        chosen_(length.has_value()) {}

  long pixels(float units) const { return std::max(1l, std::lround(units * scale_)); }

  void line(float low, float high, long pixels, bool stroke) {
    for (auto &each : lines_) {
      if (same(each.low, low) && same(each.high, high)) {
        if (stroke && !each.stroke) {
          each = {low, high, pixels, true};
        }
        return;
      }
    }
    lines_.push_back({low, high, pixels, stroke});
  }
  void edge(float place) { places_.push_back(place); }

  // A straight stroke along the other axis, its middle at `place`.
  void stroke(float place, float width) {
    line(place - width / 2, place + width / 2, pixels(width), true);
    strokes_.push_back({place, place - width / 2, pixels(width)});
  }
  // The end of a stroke along this axis, which its cap carries `cap` units on, less than none
  // toward the start of the axis.
  void end(float place, float cap) {
    places_.push_back(place + cap);
    auto half = static_cast<float>(pixels(2 * std::abs(cap))) / 2;
    ends_.push_back({place, place + cap, cap < 0 ? half : -half});
  }

  // Chooses the pixels. A symmetric icon is fitted by its first half, and the second mirrors it, at
  // whichever length nearby suits the lines across its middle: one an odd number of pixels wide
  // needs an odd length to be in the middle of.
  void solve() {
    for (const auto &each : lines_) {
      places_.push_back(each.low);
      places_.push_back(each.high);
    }
    std::ranges::sort(places_);
    auto repeated = std::ranges::unique(places_, same);
    places_.erase(repeated.begin(), repeated.end());
    // A place inside a stroke follows it.
    std::erase_if(places_, [&](float place) {
      return std::ranges::any_of(lines_, [&](const Line &each) {
        return each.stroke && place > each.low + kSame && place < each.high - kSame;
      });
    });
    if (places_.empty()) {
      return;
    }

    if (!symmetric()) {
      auto [cost, chosen] = choose(places_, length_, false);
      keep(chosen);
      return;
    }
    std::vector<float> half;
    for (auto place : places_) {
      if (place < size_ / 2) {
        half.push_back(place);
      }
    }
    auto best = std::numeric_limits<float>::infinity();
    std::vector<long> chosen;
    auto ideal = size_ * scale_;
    auto longest = chosen_ ? length_ : std::max(1l, std::lround(std::ceil(ideal - kSame)));
    for (auto length = chosen_ ? length_ : std::max(1l, longest - 1); length <= longest; ++length) {
      auto [cost, pixels] = choose(half, length, true);
      auto off = static_cast<float>(length) - ideal;
      cost += kGapCost * off * off;
      if (cost < best - 0.001f) {
        best = cost;
        chosen = std::move(pixels);
        length_ = length;
      }
    }
    places_ = half;
    for (auto place : half) {
      places_.push_back(size_ - place);
    }
    std::ranges::sort(places_);
    for (size_t index = chosen.size(); index-- > 0;) {
      chosen.push_back(length_ - chosen[index]);
    }
    keep(chosen);
  }

  // Where `place` goes.
  float at(float place) const {
    if (moved_.empty()) {
      return place * scale_ + (static_cast<float>(length_) - size_ * scale_) / 2;
    }
    if (place <= moved_.front().place) {
      return moved_.front().pixel + (place - moved_.front().place) * scale_;
    }
    if (place >= moved_.back().place) {
      return moved_.back().pixel + (place - moved_.back().place) * scale_;
    }
    auto after = std::ranges::lower_bound(moved_, place, {}, &Moved::place);
    if (same(after->place, place)) {
      return after->pixel;
    }
    auto before = after - 1;
    return before->pixel + (after->pixel - before->pixel) * (place - before->place) /
                               (after->place - before->place);
  }

  long length() const { return length_; }

private:
  // A stroke's middle, its low side, and how many pixels wide it is drawn.
  struct Stroke {
    float place, low;
    long pixels;
  };
  // A capped stroke's last point, how far its cap reaches, and how many pixels back from there the
  // point is.
  struct End {
    float place, reach, back;
  };

  // An edge in the very middle has no mirror to be placed by, so an icon with one is not.
  bool symmetric() const {
    return std::ranges::all_of(places_,
                               [&](float place) {
                                 return !same(place, size_ / 2) &&
                                        std::ranges::any_of(places_, [&](float other) {
                                          return same(other, size_ - place);
                                        });
                               }) &&
           std::ranges::all_of(lines_, [&](const Line &each) {
             return !each.stroke || std::ranges::any_of(lines_, [&](const Line &other) {
               return other.stroke && same(other.low, size_ - each.high) &&
                      same(other.high, size_ - each.low);
             });
           });
  }

  // What it costs for the space between two neighboring places to be `pixels`.
  float spacing(float low, float high, long pixels) const {
    auto ideal = (high - low) * scale_;
    auto wide = static_cast<float>(pixels);
    for (const auto &each : lines_) {
      if (same(each.low, low) && same(each.high, high)) {
        auto off = static_cast<float>(pixels - each.pixels);
        return kLineCost * off * off * (each.stroke ? 100 : 1) + (pixels < 1 ? 1000 : 0);
      }
    }
    // A gap that closes joins what it held apart.
    return kGapCost * (wide - ideal) * (wide - ideal) + (pixels < 1 && ideal > 0.6f ? 100 : 0);
  }

  // The cheapest whole pixels for `places`, which are in order, in an icon `length` pixels long,
  // and what they cost. When `mirrored`, they are the first half of a symmetric icon's.
  std::pair<float, std::vector<long>> choose(const std::vector<float> &places, long length,
                                             bool mirrored) const {
    if (places.empty()) {
      return {0.0f, {}};
    }
    struct Option {
      long pixel;
      float cost;
      size_t before;
    };
    std::vector<std::vector<Option>> options(places.size());
    auto shift = (static_cast<float>(length) - size_ * scale_) / 2;
    for (size_t index = 0; index < places.size(); ++index) {
      // An edge halfway between two pixels goes outward, the same on either side of the icon.
      auto outward = places[index] < size_ / 2 ? -0.01f : 0.01f;
      auto ideal = places[index] * scale_ + shift + outward;
      for (auto pixel = std::lround(ideal) - 2; pixel <= std::lround(ideal) + 2; ++pixel) {
        if (pixel < 0 || pixel > length) {
          continue;
        }
        auto off = static_cast<float>(pixel) - ideal;
        Option option{pixel, std::numeric_limits<float>::infinity(), 0};
        if (index == 0) {
          option.cost = 0;
        } else {
          for (size_t before = 0; before < options[index - 1].size(); ++before) {
            const auto &from = options[index - 1][before];
            if (from.pixel > pixel) {
              continue;
            }
            auto cost = from.cost + spacing(places[index - 1], places[index], pixel - from.pixel);
            if (cost < option.cost) {
              option.cost = cost;
              option.before = before;
            }
          }
        }
        option.cost += off * off;
        if (mirrored && index + 1 == places.size()) {
          auto middle = length - 2 * pixel;
          option.cost += middle < 0 ? std::numeric_limits<float>::infinity()
                                    : spacing(places[index], size_ - places[index], middle);
        }
        options[index].push_back(option);
      }
    }

    auto last = std::ranges::min_element(options.back(), {}, &Option::cost);
    std::pair<float, std::vector<long>> result{std::numeric_limits<float>::infinity(), {}};
    if (last == options.back().end() || !std::isfinite(last->cost)) {
      return result;
    }
    result.first = last->cost;
    result.second.resize(places.size());
    auto at = static_cast<size_t>(last - options.back().begin());
    for (size_t index = places.size(); index-- > 0;) {
      result.second[index] = options[index][at].pixel;
      at = options[index][at].before;
    }
    return result;
  }

  // Without a choice, as at a scale too small for the icon's detail, nothing is moved.
  void keep(const std::vector<long> &chosen) {
    if (chosen.size() != places_.size()) {
      return;
    }
    std::vector<Moved> moved;
    for (size_t index = 0; index < chosen.size(); ++index) {
      moved.push_back({places_[index], static_cast<float>(chosen[index])});
    }
    auto find = [&](float place) {
      return std::ranges::find_if(moved,
                                  [&](const Moved &each) { return same(each.place, place); });
    };

    // The points strokes are drawn along: half the width drawn from a side that was placed.
    std::vector<Moved> along;
    for (const auto &each : strokes_) {
      auto half = static_cast<float>(each.pixels) / 2;
      if (auto low = find(each.low); low != moved.end()) {
        along.push_back({each.place, low->pixel + half});
      } else if (auto high = find(2 * each.place - each.low); high != moved.end()) {
        along.push_back({each.place, high->pixel - half});
      }
    }
    for (const auto &each : ends_) {
      if (auto reach = find(each.reach); reach != moved.end()) {
        along.push_back({each.place, reach->pixel + each.back});
      }
    }
    for (const auto &each : along) {
      if (find(each.place) == moved.end()) {
        moved.push_back(each);
      }
    }
    std::ranges::sort(moved, {}, &Moved::place);
    for (size_t index = 1; index < moved.size(); ++index) {
      moved[index].pixel = std::max(moved[index].pixel, moved[index - 1].pixel);
    }
    moved_ = std::move(moved);
  }

  float size_, scale_;
  long length_;
  bool chosen_;
  std::vector<Line> lines_;
  std::vector<Stroke> strokes_;
  std::vector<End> ends_;
  std::vector<float> places_;
  std::vector<Moved> moved_;
};

// How much of `axis` two pieces run along together.
float shared(const Piece &a, const Piece &b, int axis) {
  auto low = [&](const Piece &each) {
    return std::min(across(each.from, axis), across(each.to, axis));
  };
  auto high = [&](const Piece &each) {
    return std::max(across(each.from, axis), across(each.to, axis));
  };
  return std::min(high(a), high(b)) - std::max(low(a), low(b));
}

// The edges of a filled contour, and the lines it is made of: from each edge with the shape after
// it to the nearest edge, beside it, with the shape before it.
void addFilled(const Contour &contour, int axis, Axis &fit) {
  float area = 0;
  for (const auto &piece : contour.pieces) {
    area += piece.from.fX * piece.to.fY - piece.to.fX * piece.from.fY;
  }
  auto run = [&](const Piece &piece) {
    return across(piece.to, 1 - axis) - across(piece.from, 1 - axis);
  };
  auto opens = [&](const Piece &piece) { return (run(piece) * area < 0) == (axis == 0); };

  for (const auto &low : contour.pieces) {
    if (!low.upright(axis)) {
      continue;
    }
    auto place = across(low.from, axis);
    fit.edge(place);
    if (!opens(low)) {
      continue;
    }
    auto nearest = std::numeric_limits<float>::infinity();
    for (const auto &high : contour.pieces) {
      if (!high.upright(axis) || opens(high) || across(high.from, axis) <= place + kSame) {
        continue;
      }
      if (shared(low, high, 1 - axis) > kSame) {
        nearest = std::min(nearest, across(high.from, axis));
      }
    }
    if (std::isfinite(nearest)) {
      fit.line(place, nearest, fit.pixels(nearest - place), false);
    }
  }
}

// The straight parts of a stroked contour, and where they end.
void addStroked(const Contour &contour, const SkPaint &paint, int axis, Axis &fit) {
  auto width = paint.getStrokeWidth();
  for (const auto &piece : contour.pieces) {
    if (piece.upright(axis)) {
      fit.stroke(across(piece.from, axis), width);
    }
  }
  if (contour.closed || contour.pieces.empty()) {
    return;
  }
  auto end = [&](const Piece &piece, SkPoint last, SkPoint before) {
    if (!piece.upright(1 - axis)) {
      return;
    }
    auto place = across(last, axis);
    if (paint.getStrokeCap() == SkPaint::kButt_Cap) {
      fit.edge(place);
    } else {
      fit.end(place, place < across(before, axis) ? -width / 2 : width / 2);
    }
  };
  end(contour.pieces.front(), contour.pieces.front().from, contour.pieces.front().to);
  end(contour.pieces.back(), contour.pieces.back().to, contour.pieces.back().from);
}
} // namespace

Icon Icon::fitted(float scale, std::optional<SkISize> pixels) const {
  if (!(scale > 0) || layers_.empty()) {
    return *this;
  }

  auto along = [&](int32_t length) { return pixels ? std::optional(length) : std::nullopt; };
  Axis axes[] = {{size_.width(), scale, along(pixels.value_or(SkISize{}).width())},
                 {size_.height(), scale, along(pixels.value_or(SkISize{}).height())}};
  std::vector<std::vector<Contour>> shapes;
  for (const auto &layer : layers_) {
    const auto &shape = shapes.emplace_back(contours(layer.path));
    for (const auto &contour : shape) {
      for (int axis : {0, 1}) {
        if (layer.paint.getStyle() == SkPaint::kStroke_Style) {
          addStroked(contour, layer.paint, axis, axes[axis]);
        } else {
          addFilled(contour, axis, axes[axis]);
        }
      }
    }
  }
  for (auto &axis : axes) {
    axis.solve();
  }

  // A contour with no edge to fit, as a circle, keeps its shape and is moved whole.
  auto moved = [&](SkPoint point) {
    return SkPoint{axes[0].at(point.fX) / scale, axes[1].at(point.fY) / scale};
  };
  enum class Which { All, Fitting, Rest };
  auto fitting = [](const Contour &contour) { return contour.fits(0) || contour.fits(1); };
  auto rebuilt = [&](const std::vector<Contour> &shape, SkPathFillType fill, Which which) {
    SkPathBuilder path(fill);
    for (const auto &contour : shape) {
      auto fits = fitting(contour);
      if (which == (fits ? Which::Rest : Which::Fitting)) {
        continue;
      }
      auto by = moved(contour.middle()) - contour.middle();
      auto next = contour.points.begin();
      auto point = [&] {
        auto from = *next++;
        return fits ? moved(from) : from + by;
      };
      for (auto verb : contour.verbs) {
        if (verb == SkPathVerb::kMove) {
          path.moveTo(point());
        } else if (verb == SkPathVerb::kLine) {
          path.lineTo(point());
        } else if (verb == SkPathVerb::kQuad) {
          auto control = point();
          path.quadTo(control, point());
        } else if (verb == SkPathVerb::kCubic) {
          auto first = point();
          auto second = point();
          path.cubicTo(first, second, point());
        } else {
          path.close();
        }
      }
    }
    return path.detach();
  };

  Icon result = *this;
  result.size_ = {static_cast<float>(axes[0].length()) / scale,
                  static_cast<float>(axes[1].length()) / scale};
  result.hotspot_ = moved(hotspot_);
  result.layers_.clear();
  for (size_t index = 0; index < layers_.size(); ++index) {
    const auto &shape = shapes[index];
    auto fill = layers_[index].path.getFillType();
    auto layer = layers_[index];
    // Right angles on whole pixels cover them whole, and what smooths an edge would only blur their
    // corners.
    const auto &paint = layers_[index].paint;
    if (std::ranges::all_of(shape, &Contour::square) &&
        (paint.getStyle() != SkPaint::kStroke_Style ||
         (paint.getStrokeCap() != SkPaint::kRound_Cap &&
          paint.getStrokeJoin() == SkPaint::kMiter_Join))) {
      layer.paint.setAntiAlias(false);
    }
    if (layer.clip) {
      layer.clip = rebuilt(contours(*layer.clip), layer.clip->getFillType(), Which::All);
    }
    if (layer.paint.getStyle() != SkPaint::kStroke_Style || std::ranges::none_of(shape, fitting)) {
      layer.path = rebuilt(shape, fill, Which::All);
      result.layers_.push_back(std::move(layer));
      continue;
    }

    // Only the straight strokes are drawn a whole number of pixels wide: rounding would show in a
    // curve or a slope as a change of weight, and would sharpen nothing.
    if (!std::ranges::all_of(shape, fitting)) {
      layer.path = rebuilt(shape, fill, Which::Rest);
      result.layers_.push_back(layer);
    }
    layer.path = rebuilt(shape, fill, Which::Fitting);
    auto width = static_cast<float>(axes[0].pixels(layer.paint.getStrokeWidth()));
    layer.paint.setStrokeWidth(width / scale);
    result.layers_.push_back(std::move(layer));
  }
  for (auto &[name, area] : result.anchors_) {
    auto corner = moved({area.left(), area.top()}), other = moved({area.right(), area.bottom()});
    area = SkRect::MakeLTRB(corner.fX, corner.fY, other.fX, other.fY);
  }
  return result;
}
} // namespace desktop::drawing
