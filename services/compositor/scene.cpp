/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Compositing a screen out of windows
 *   Desktop Core Program
 **********************************************************/
#include "scene.h"
#include "include/core/SkBlurTypes.h"
#include "include/core/SkImage.h"
#include "include/core/SkRegion.h"
#include "include/core/SkSurface.h"
#include <algorithm>
#include <cmath>
#include <drawing/glass.h>
#include <drawing/pixels.h>

namespace desktop::compositor {
namespace {
constexpr uint64_t kFadeDuration = 120'000;
constexpr uint64_t kLayoutDuration = 120'000;
constexpr uint64_t kHintDuration = 120'000;
constexpr uint64_t kFocusDuration = 120'000;
constexpr uint64_t kDimDuration = 160'000;
constexpr uint64_t kAttentionDuration = 260'000;
constexpr uint64_t kDropDuration = 180'000;

// The pointer's shadow, in its logical units: a light above and to the left of the screen. Drawn
// with or without effects, since it is a few dozen pixels.
constexpr SkVector kCursorShadowOffset = {0.5f, 1.5f};
constexpr float kCursorShadowSigma = 1.25f;
constexpr SkColor kCursorShadowColor = 0x73000000;

// The shade a trusted window casts across the whole output, which no client's window can draw.
constexpr SkColor kTrustedShade = 0x80000000;

// Over the wallpaper where a workspace is pulled away from an edge with none beyond it, so the
// workspace's own wallpaper has an edge there.
constexpr SkColor kEdgeShade = 0x60000000;

// How far the smoked glass beneath the desktop's own surfaces blurs, in logical units.
constexpr float kGlassSigma = 10;

// How much of the light behind the glass its top edge adds to the outline there.
constexpr float kGlint = 0.6f;

// What is outside the selection while one is drawn for a screenshot: light enough to see what to
// select.
constexpr SkColor kSelectingShade = 0x50000000;

Rectangle interpolate(const Rectangle &from, const Rectangle &to, float t) {
  auto between = [t](int32_t a, int32_t b) {
    return static_cast<int32_t>(
        std::lround(static_cast<double>(a) + (static_cast<double>(b) - a) * t));
  };
  auto left = between(from.x, to.x), top = between(from.y, to.y);
  auto right = between(from.right(), to.right()), bottom = between(from.bottom(), to.bottom());
  return {left, top, static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top)};
}

// The pixels of `into` that `what` touches, in the pixels of an image `width` by `height` drawn to
// fill `into`: its edges mapped and rounded outward, as drawing finds them, so no pixel it changed
// is left stale. Empty where it touches none.
Rectangle scaledOut(const Rectangle &asked, uint32_t width, uint32_t height,
                    const Rectangle &into) {
  auto what = asked.meet({0, 0, width, height});
  if (what.empty()) {
    return {};
  }
  auto scale = [](uint32_t value, uint32_t from, uint32_t to, bool up) {
    auto scaled = (static_cast<uint64_t>(value) * to + (up ? from - 1 : 0)) / from;
    return static_cast<uint32_t>(scaled > to ? to : scaled);
  };
  auto left = scale(static_cast<uint32_t>(what.x), width, into.width, false);
  auto top = scale(static_cast<uint32_t>(what.y), height, into.height, false);
  auto right = scale(static_cast<uint32_t>(what.right()), width, into.width, true);
  auto foot = scale(static_cast<uint32_t>(what.bottom()), height, into.height, true);
  if (left >= right || top >= foot) {
    return {};
  }
  return {into.x + static_cast<int32_t>(left), into.y + static_cast<int32_t>(top), right - left,
          foot - top};
}

// `what` and the pixels on each side of it within `width` by `height`, which linear filtering
// blends into the screen pixels beside it.
Rectangle widened(const Rectangle &what, uint32_t width, uint32_t height) {
  if (what.empty()) {
    return {};
  }
  return Rectangle{what.x - 1, what.y - 1, what.width + 2, what.height + 2}.meet(
      {0, 0, width, height});
}

SkIRect irect(const Rectangle &area) {
  return SkIRect::MakeXYWH(area.x, area.y, static_cast<int32_t>(area.width),
                           static_cast<int32_t>(area.height));
}
} // namespace

void Scene::Window::land() {
  frame = placedFrame;
  where = placed;
  motion.set(1);
  held = false;
}

void Scene::Window::follow() {
  // The frame moves and the content keeps the placed insets, so the chrome around it is drawn at
  // its usual thickness throughout.
  frame = Bounds(interpolate(movedFrame, placedFrame, motion.value), placedFrame.shared);
  auto left = placed.x - placedFrame.x, top = placed.y - placedFrame.y;
  auto across = placedFrame.width - placed.width, down = placedFrame.height - placed.height;
  where = frame.width > across && frame.height > down
              ? Rectangle{frame.x + left, frame.y + top, frame.width - across, frame.height - down}
              : Rectangle{};
}

void Scene::settleEffects() {
  finishTransitions();
  damage({0, 0, output_.width, output_.height});
}

void Scene::finishTransitions() {
  settleWorkspace();
  std::erase_if(windows_, [](const Window &window) { return window.closing; });
  for (auto &window : windows_) {
    if (window.motion.start) {
      damage(footprint(window));
      window.land();
      damage(footprint(window));
    }
    window.opacity.set(1);
    window.focus.set(window.chrome.active ? 1 : 0);
    window.dim.set(effects_ && dimmed(window) ? 1 : 0);
    window.attention.set(0);
  }
  hintDrawn_ = hint_;
  hintAlpha_ = 1;
  hintMoving_ = false;
  hintStart_.reset();
  drop_ = {};
  dropFade_.set(0);
}

void Scene::setEffects(bool enabled) {
  if (effects_ == enabled) {
    return;
  }
  effects_ = enabled;
  prepareShadows();
  dropGlass();
  finishTransitions();
  damage({0, 0, output_.width, output_.height});
}

void Scene::dropGlass() {
  for (auto &window : windows_) {
    window.glass.reset();
  }
}

bool Scene::animating() const {
  return effects_ &&
         (workspacePosition_.start || hintMoving_ || dropFade_.start ||
          std::ranges::any_of(windows_, [](const Window &window) {
            return window.shown() &&
                   (window.opacity.value != window.opacity.target || window.motion.start ||
                    (!window.closing &&
                     (window.focus.start || window.dim.start || window.attention.start)));
          }));
}

void Scene::advance(uint64_t now) {
  if (!effects_) {
    return;
  }
  // One held stays until it is moved, which damages it.
  if (workspacePosition_.start) {
    workspacePosition_.sample(now);
    damage(workspaceArea_);
    if (!workspacePosition_.start) {
      settleWorkspace();
    }
  }
  for (size_t index = 0; index < windows_.size(); ++index) {
    auto &window = windows_[index];
    if (!window.shown()) {
      continue;
    }
    if (window.opacity.value != window.opacity.target) {
      window.opacity.sample(now);
      damageAt(index, footprint(window));
    }
    // A window closing while it moves goes on moving as it fades.
    if (window.motion.start) {
      damageAt(index, footprint(window));
      window.motion.sample(now);
      window.follow();
      damageAt(index, footprint(window));
    }
    if (window.closing) {
      continue;
    }
    if (window.focus.start) {
      window.focus.sample(now);
      damageAt(index, frame_.captionOf(window.frame));
    }
    window.dim.to(dimmed(window) ? 1 : 0, now, kDimDuration);
    if (window.dim.start) {
      window.dim.sample(now);
      damageAt(index, window.frame);
    }
    if (window.attention.start) {
      window.attention.sample(now);
      damageAt(index, window.frame);
    }
  }
  std::erase_if(windows_,
                [](const Window &window) { return window.closing && window.opacity.value == 0; });
  advanceHint(now);
  if (dropFade_.start) {
    dropFade_.sample(now);
    mark(drop_);
    if (!dropFade_.start) {
      drop_ = {};
    }
  }
}

bool Scene::dimmed(const Window &window) const {
  return std::ranges::any_of(windows_, [&window](const Window &child) {
    return !child.closing && child.parent == window.identifier && child.shown();
  });
}

void Scene::advanceHint(uint64_t now) {
  if (hintMoving_) {
    mark(hintDrawn_);
    auto t = drawing::eased(now, hintStart_, kHintDuration);
    hintDrawn_ = interpolate(hintFrom_, hint_, t);
    hintAlpha_ = hintFromAlpha_ + (1 - hintFromAlpha_) * t;
    mark(hintDrawn_);
    if (t == 1) {
      hintMoving_ = false;
      hintStart_.reset();
    }
  }
}

Rectangle Scene::shadowBounds(const Rectangle &area) const {
  if (area.empty()) {
    return {};
  }
  // The broad shadow is offset three units down with sigma four. Sixteen units include its
  // three-sigma support and offset, rounded outward and held inside the screen.
  auto margin = static_cast<int32_t>(pixelsFor(16, output_.scale));
  return Rectangle{area.x - margin, area.y - margin, area.width + 2 * margin,
                   area.height + 2 * margin}
      .meet({0, 0, output_.width, output_.height});
}

Rectangle Scene::footprint(const Window &window) const {
  if (window.surface == Surface::kTrusted && !window.frame.empty()) {
    return {0, 0, output_.width, output_.height};
  }
  if (effects_ && window.castsShadow()) {
    return shadowBounds(window.frame);
  }
  return window.frame;
}

void Scene::drawShadow(SkCanvas &canvas, const Rectangle &area, const Rectangle &what) {
  // A content-only redraw would cover every shadow pixel drawn inside the opaque surface.
  // Skip the shadows entirely there, so typing in a floating Terminal does not redraw its shadow.
  if (area.empty() || area.holds(what)) {
    return;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(what));
  // Never under the window itself, which a translucent window would show; an opaque one covers it.
  canvas.clipRect(drawing::rectangle(area), SkClipOp::kDifference);
  SkPaint paint;
  // A normal blur mask on a filled rectangle takes Graphite's analytic rectangle path. Keep the
  // offset in the geometry and the alpha in the paint: an image filter would instead allocate
  // layers and blur their pixels again for each damaged region as the window moves.
  auto rectangle = drawing::rectangle(area);
  auto factor = cursorFactor();
  paint.setColor(0x24000000);
  paint.setMaskFilter(ambientShadow_);
  canvas.drawRect(rectangle.makeOffset(0, 3 * factor), paint);
  paint.setColor(0x30000000);
  paint.setMaskFilter(contactShadow_);
  canvas.drawRect(rectangle.makeOffset(0, factor), paint);
}

void Scene::prepareShadows() {
  contactShadow_.reset();
  ambientShadow_.reset();
  if (effects_) {
    auto factor = cursorFactor();
    contactShadow_ = SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, factor);
    ambientShadow_ = SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, 4 * factor);
  }
}

void Scene::attach(const Output &output, drawing::Text *title, const drawing::Icons *window,
                   const ui::Colors &colors) {
  output_ = output;
  black_ = std::min(black_, output_.height);
  title_ = title;
  frame_ = Frame(output_.scale, title_, window, colors);
  background_ = colors.desktop;
  face_ = colors.face;
  selection_ = colors.selection;
  colors_ = colors;
  tip_.clear();
  tipArea_ = {};
  prepareShadows();
  cursorShadow_ = SkMaskFilter::MakeBlur(kNormal_SkBlurStyle, kCursorShadowSigma);
  // A mode, scale or appearance change redraws at the granted geometry, without replaying an
  // entrance or interpolating hint rectangles from another coordinate space.
  dropGlass();
  finishTransitions();
  damage_.clear();
  damage(Rectangle{0, 0, output_.width, output_.height});
}

Scene::Window *Scene::find(uint32_t window) {
  for (auto &existing : windows_) {
    if (existing.identifier == window && !existing.closing) {
      return &existing;
    }
  }

  return nullptr;
}

void Scene::place(uint32_t window, const Bounds &frame, const Rectangle &content, Surface surface,
                  uint32_t parent, bool stationary, std::optional<uint64_t> ease) {
  stationary |= surface == Surface::kPanel || surface == Surface::kPopup ||
                surface == Surface::kTrusted || surface == Surface::kIcon;
  auto *existing = find(window);
  if (existing == nullptr) {
    windows_.push_back(Window{window, frame, content, {}, {}});
    windows_.back().placedFrame = frame;
    windows_.back().placed = content;
    windows_.back().surface = surface;
    windows_.back().parent = parent;
    windows_.back().stationary = stationary;
    damage(footprint(windows_.back()));
    return;
  }

  if (existing->placedFrame == frame && existing->placedFrame.shared == frame.shared &&
      existing->placed == content && existing->surface == surface && existing->parent == parent &&
      existing->stationary == stationary) {
    return;
  }

  // An overlay whose client has yet to draw this size stays as it is until show() lands it.
  if (existing->shown() && existing->surface == Surface::kPopup && surface == Surface::kPopup &&
      !frame.empty() && !content.empty() &&
      (content.width != existing->fittedWidth || content.height != existing->fittedHeight)) {
    existing->placedFrame = frame;
    existing->placed = content;
    existing->parent = parent;
    existing->held = true;
    return;
  }

  // A tile moves from where it is drawn now, which a move already under way has reached by then.
  auto tile = [](Surface kind, bool fixed) { return kind == Surface::kFlat && !fixed; };
  auto moves = ease && effects_ && existing->shown() && !frame.empty() && !content.empty() &&
               tile(existing->surface, existing->stationary) && tile(surface, stationary);
  if (moves && existing->motion.start) {
    existing->motion.sample(*ease);
    existing->follow();
  }

  // Both, since the pixels it vacated changed as much as those it now covers.
  damage(footprint(*existing));
  existing->placedFrame = frame;
  existing->placed = content;
  if (moves && existing->frame != frame) {
    existing->movedFrame = existing->frame;
    existing->motion.set(0);
    existing->motion.to(1, *ease, kLayoutDuration);
    existing->follow();
  } else {
    existing->land();
  }
  existing->surface = surface;
  existing->parent = parent;
  existing->stationary = stationary;
  if (frame.empty()) {
    existing->opacity.set(1);
    existing->focus.set(existing->chrome.active ? 1 : 0);
    existing->dim.set(0);
    existing->attention.set(0);
  }
  appear(*existing);
  damage(footprint(*existing));
}

void Scene::raise(uint32_t window) { raise(std::span(&window, 1)); }

void Scene::raise(std::span<const uint32_t> windows) {
  // Where a window goes among those raised, or below them all.
  auto rank = [windows](const Window &window) {
    return windows.rend() - std::find(windows.rbegin(), windows.rend(), window.identifier);
  };
  // A closing image keeps its stack position while the live floating windows and overlays are
  // raised. A window below it may rise up to it; one already above it stays above it.
  auto closing = [](const Window &window) { return window.closing; };
  for (auto first = windows_.begin(); first != windows_.end();) {
    auto top = std::find_if(first, windows_.end(), closing);
    std::ranges::subrange stack(first, top);
    if (!std::ranges::is_sorted(stack, {}, rank)) {
      // Only what comes to cover something it was under changes what is drawn.
      for (auto entry = first; entry != top; ++entry) {
        if (std::any_of(entry + 1, top, [&rank, mine = rank(*entry)](const Window &above) {
              return rank(above) < mine;
            })) {
          damage(footprint(*entry));
        }
      }
      std::ranges::stable_sort(stack, {}, rank);
    }
    first = top == windows_.end() ? top : top + 1;
  }
}

void Scene::decorate(uint32_t window, const Chrome &chrome, uint64_t now) {
  auto *existing = find(window);
  if (existing == nullptr || (existing->chromeSet && existing->chrome == chrome)) {
    return;
  }

  if (effects_ && existing->shown() && existing->decorated() && existing->chromeSet) {
    existing->focus.to(chrome.active ? 1 : 0, now, kFocusDuration);
  } else {
    existing->focus.set(chrome.active ? 1 : 0);
  }
  existing->chromeSet = true;
  existing->chrome = chrome;
  if (!existing->decorated()) {
    return;
  }

  // Only the caption. The border does not change with focus or hover, so it is not redrawn.
  damage(frame_.captionOf(existing->frame));
}

void Scene::emphasize(uint32_t window, uint64_t now) {
  if (auto *existing = find(window);
      effects_ && existing && existing->shown() &&
      (existing->surface == Surface::kDialog || existing->surface == Surface::kTrusted)) {
    existing->attention.set(1);
    existing->attention.to(0, now, kAttentionDuration);
    damage(existing->frame);
  }
}

size_t Scene::windows() const {
  return std::ranges::count_if(windows_, [](const Window &window) { return !window.closing; });
}

void Scene::forget(uint32_t window, uint64_t now) {
  for (auto entry = windows_.begin(); entry != windows_.end(); ++entry) {
    if (entry->identifier != window || entry->closing) {
      continue;
    }

    damage(footprint(*entry));
    if (effects_ && entry->shown() && entry->surface != Surface::kPanel &&
        entry->surface != Surface::kIcon) {
      entry->opacity.to(0, now, kFadeDuration);
      if (entry->opacity.value > 0) {
        entry->closing = true;
        return;
      }
    }
    windows_.erase(entry);
    return;
  }
}

void Scene::appear(Window &window) {
  if (window.appeared || !window.shown()) {
    return;
  }
  window.appeared = true;
  if (effects_ && window.surface != Surface::kPanel && window.surface != Surface::kIcon) {
    window.opacity.set(0);
    window.opacity.target = 1;
    window.opacity.duration = kFadeDuration;
    // Sampling starts the entrance clock at the first composition pass.
  }
}

std::pair<Scene::Window *, Scene::Embedded *> Scene::findEmbedded(uint32_t surface) {
  for (auto &window : windows_) {
    if (window.closing) {
      continue;
    }
    for (auto &embedded : window.embedded) {
      if (embedded.identifier == surface && !embedded.gone) {
        return {&window, &embedded};
      }
    }
  }
  return {nullptr, nullptr};
}

Rectangle Scene::embeddedOn(const Window &window, const Rectangle &area) const {
  const auto &buffer = window.buffer;
  if (!buffer.image || area.empty()) {
    return {};
  }
  const auto &where = window.where;
  if (!window.resampled()) {
    return {where.x + area.x, where.y + area.y, area.width, area.height};
  }
  return scaledOut(area, buffer.width(), buffer.height(),
                   {where.x, where.y, window.fittedWidth, window.fittedHeight});
}

void Scene::embed(uint32_t window, uint32_t surface, const Rectangle &area) {
  auto *owner = find(window);
  if (!owner) {
    return;
  }
  auto found = std::ranges::find_if(owner->embedded, [surface](const Embedded &each) {
    return each.identifier == surface && !each.gone;
  });
  if (found == owner->embedded.end()) {
    owner->embedded.push_back({surface, {}, {}});
    found = owner->embedded.end() - 1;
  }
  if (found->area == area) {
    return;
  }
  // What it covered shows the window's own buffer again, and what it covers now shows it.
  if (found->shown()) {
    damage(embeddedOn(*owner, found->area).meet(owner->where));
  }
  found->area = area;
  if (found->shown()) {
    damage(embeddedOn(*owner, found->area).meet(owner->where));
  }
}

void Scene::unembed(uint32_t surface) {
  auto [owner, embedded] = findEmbedded(surface);
  if (!owner) {
    return;
  }
  // One showing a buffer stays until the window's next, which draws what is to be there instead;
  // taken away at once, it would leave what is beneath the window showing through until then.
  if (embedded->shown()) {
    embedded->gone = true;
    return;
  }
  std::erase_if(owner->embedded,
                [surface](const Embedded &each) { return each.identifier == surface; });
}

void Scene::show(uint32_t window, const Buffer &buffer) {
  // An embedded surface's buffer: its commit's damage says what to draw, and its first commit
  // damages all of it.
  if (auto [owner, embedded] = findEmbedded(window); embedded) {
    embedded->buffer = buffer;
    return;
  }

  auto *existing = find(window);
  if (existing == nullptr) {
    return;
  }

  // Nothing is damaged for a window already being drawn. A commit reports which pixels changed and
  // the caller passes that to damageWindow; a window swapping to another buffer with identical
  // content changed nothing.
  //
  // A first buffer is different. Until one arrives the window is skipped entirely, chrome included,
  // so the damage that placed it was spent painting background, and the following commit damages
  // only the content. The frame must be marked when there is first something to draw it around, or
  // the window never gets its borders.
  auto drawn = existing->shown();
  auto outdated = existing->outdated();

  // Surfaces whose channels have closed go now, and what they covered shows the new buffer.
  std::erase_if(existing->embedded, [this, existing](const Embedded &embedded) {
    if (embedded.gone) {
      damage(embeddedOn(*existing, embedded.area).meet(existing->where));
    }
    return embedded.gone;
  });
  // A held overlay goes where it was placed with the buffer for it, leaving where it was.
  if (existing->held) {
    damage(footprint(*existing));
    existing->land();
    damage(footprint(*existing));
  }
  existing->buffer = buffer;
  existing->fittedWidth = existing->placed.width;
  existing->fittedHeight = existing->placed.height;
  appear(*existing);

  // Whatever an outdated buffer left uncovered or cropped must now be drawn by the client, and a
  // commit's damage only reports changes since its previous frame.
  if (drawn && outdated) {
    damage(existing->where);
  }

  if (existing->shown() != drawn) {
    damage(footprint(*existing));
  }
}

void Scene::damage(const Rectangle &what) {
  // Beneath everything, so all glass over it looks again.
  mark(what);
  for (size_t index = 0; effects_ && index < windows_.size(); ++index) {
    lookAgain(index, what);
  }
}

void Scene::damageAt(size_t index, const Rectangle &what) {
  mark(what);
  for (auto over = index + 1; effects_ && over < windows_.size(); ++over) {
    lookAgain(over, what);
  }
}

void Scene::lookAgain(size_t index, const Rectangle &what) {
  auto &window = windows_[index];
  // The blur spreads a change over all of the glass, though not past it, since glass sees only what
  // is straight behind it. Glass over that glass looks again in its turn.
  if (!window.glass || expanded(what).meet(window.where).empty()) {
    return;
  }
  window.glass.reset();
  if (window.shown()) {
    damageAt(index, window.where);
  }
}

Rectangle Scene::expanded(const Rectangle &what) const {
  // A workspace out of its place, and what is beside it, are not where the damage says.
  return sliding() && !what.meet(workspaceArea_).empty() ? what.join(workspaceArea_) : what;
}

void Scene::mark(const Rectangle &what) {
  auto within = expanded(what).meet(Rectangle{0, 0, output_.width, output_.height});
  if (within.empty()) {
    return;
  }

  // Redraw the whole cursor when damage crosses it: splitting an antialiased path at a damage
  // edge can rasterize its boundary differently. Expand before the backend records image ages.
  auto arrow = cursor();
  if (!within.meet(arrow).empty()) {
    within = within.join(arrow);
  }

  for (auto &existing : damage_) {
    if (existing.holds(within)) {
      return;
    }
  }

  // Those it holds are dropped, so no pixel is drawn and flushed twice: a window's old frame
  // arriving after the rectangles now inside it would otherwise add to them.
  std::erase_if(damage_, [&within](const Rectangle &existing) { return within.holds(existing); });

  if (damage_.size() >= kMaximumDamage) {
    auto all = within;
    for (const auto &existing : damage_) {
      all = all.join(existing);
    }

    damage_.clear();
    damage_.push_back(all);
    return;
  }

  damage_.push_back(within);
}

void Scene::setSmoothResampling(bool smooth) {
  if (smooth == smoothResampling_) {
    return;
  }
  smoothResampling_ = smooth;
  for (const auto &window : windows_) {
    if (window.shown() && window.resampled()) {
      damage(window.where);
    }
  }
}

void Scene::damageWindow(uint32_t window, const Rectangle &what) {
  if (auto [owner, embedded] = findEmbedded(window); embedded) {
    const auto &buffer = embedded->buffer;
    if (!embedded->shown() || !owner->shown()) {
      return;
    }
    auto target = embeddedOn(*owner, embedded->area);
    auto changed = smoothResampling_ ? widened(what, buffer.width(), buffer.height()) : what;
    damageAt(indexOf(*owner),
             scaledOut(changed, buffer.width(), buffer.height(), target).meet(owner->where));
    return;
  }

  const auto *existing = find(window);
  if (existing == nullptr || existing->where.empty()) {
    return;
  }

  // Drawn from the content's top-left corner at the size it was shown for, which equals the drawn
  // one except during a move. See drawBuffer().
  const auto &origin = existing->where;
  const auto &buffer = existing->buffer;

  // An unscaled buffer maps rectangles directly. For a resampled one, the affected screen pixels
  // are found as draw() finds them, by mapping the edges and rounding outward, so no screen pixel
  // is left stale.
  if (buffer.image == nullptr || !existing->resampled()) {
    damageAt(indexOf(*existing),
             Rectangle{origin.x + what.x, origin.y + what.y, what.width, what.height});
    return;
  }

  if (buffer.width() == 0 || buffer.height() == 0) {
    return;
  }

  // Linear filtering blends each screen pixel from the two nearest buffer pixels in each
  // direction, so a changed buffer pixel also changes the screen pixels sampled up to one buffer
  // pixel beyond it.
  auto changed = smoothResampling_ ? widened(what, buffer.width(), buffer.height()) : what;
  damageAt(indexOf(*existing),
           scaledOut(changed, buffer.width(), buffer.height(),
                     {origin.x, origin.y, existing->fittedWidth, existing->fittedHeight})
               .meet(origin));
}

void Scene::fill(SkCanvas &canvas, const Rectangle &what, uint32_t color) {
  SkPaint paint;
  paint.setColor(drawing::opaque(color));
  canvas.drawRect(drawing::rectangle(what), paint);
}

void Scene::setWallpaper(sk_sp<SkImage> wallpaper) {
  wallpaper_ = std::move(wallpaper);
  damage(Rectangle{0, 0, output_.width, output_.height});
}

void Scene::blacken(uint32_t rows) {
  rows = std::min(rows, output_.height);
  if (rows != black_) {
    damage(Rectangle{0, 0, output_.width, std::max(rows, black_)});
    black_ = rows;
  }
}

void Scene::drawBackground(SkCanvas &canvas, const SkRegion &everywhere) {
  auto black = SkIRect::MakeWH(static_cast<int>(output_.width), static_cast<int>(black_));
  auto where = everywhere;
  if (black_ && where.op(black, SkRegion::kIntersect_Op)) {
    canvas.drawRegion(where, SkPaint());
  }
  where = everywhere;
  if (!where.op(black, SkRegion::kDifference_Op)) {
    return;
  }

  auto reach = wallpaper_ ? SkIRect::MakeSize(wallpaper_->dimensions()) : SkIRect::MakeEmpty();
  if (!reach.contains(where.getBounds())) {
    SkPaint paint;
    paint.setColor(drawing::opaque(background_));
    auto beyond = where;
    beyond.op(reach, SkRegion::kDifference_Op);
    canvas.drawRegion(beyond, paint);
  }
  // A rectangle at a time rather than clipping to the region, since a region clip ignores the
  // translation a workspace slide draws under. Opaque and unscaled, so each is a copy.
  for (SkRegion::Iterator part(where); !part.done(); part.next()) {
    if (auto shown = part.rect(); shown.intersect(reach)) {
      auto rectangle = SkRect::Make(shown);
      canvas.drawImageRect(wallpaper_, rectangle, rectangle, SkSamplingOptions(), nullptr,
                           SkCanvas::kFast_SrcRectConstraint);
    }
  }
}

void Scene::draw(SkCanvas &canvas, const Window &window, const Rectangle &what) {
  // Chrome first, since it fills the part of the window the client's buffer does not. Nothing is
  // drawn twice: the content comes from the buffer below.
  if (window.decorated()) {
    frame_.paint(canvas, window.frame, window.chrome, what,
                 effects_ ? window.focus.value : (window.chrome.active ? 1 : 0));
  }

  // The area inside the chrome. A damage rectangle covers the frame, so the buffer is copied only
  // into the part the content occupies.
  auto part = window.where.meet(what);
  if (part.empty()) {
    return;
  }
  drawBuffer(canvas, window, part);
}

void Scene::drawBuffer(SkCanvas &canvas, const Window &window, Rectangle part) {
  const auto &buffer = window.buffer;
  const auto &where = window.where;

  // A resampled buffer fills the size it was shown for, and any other is copied unscaled, both from
  // the top-left corner of where the content is drawn. Only a move draws that at another size than
  // placed, cropping the buffer or filling the uncovered area with the face color, as an outdated
  // buffer is drawn. The uncovered area lies right of the buffer and below it, and is filled
  // around the surfaces beneath it rather than over them. A translucent window's own face is not
  // that color, so what is beneath the window shows there instead.
  auto target = where;
  target.width = window.resampled() ? window.fittedWidth : buffer.width();
  target.height = window.resampled() ? window.fittedHeight : buffer.height();
  if (target != where && (!buffer.translucent || buffer.opaqueAround)) {
    auto right = static_cast<int64_t>(target.x) + target.width;
    auto bottom = static_cast<int64_t>(target.y) + target.height;
    auto partRight = static_cast<int64_t>(part.x) + part.width;
    auto partBottom = static_cast<int64_t>(part.y) + part.height;
    if (partRight > right) {
      auto from = std::max<int64_t>(part.x, right);
      fill(canvas,
           {static_cast<int32_t>(from), part.y, static_cast<uint32_t>(partRight - from),
            part.height},
           face_);
    }
    if (partBottom > bottom) {
      auto from = std::max<int64_t>(part.y, bottom);
      auto across = std::min(partRight, right) - part.x;
      if (across > 0) {
        fill(canvas,
             {part.x, static_cast<int32_t>(from), static_cast<uint32_t>(across),
              static_cast<uint32_t>(partBottom - from)},
             face_);
      }
    }
  }
  drawEmbedded(canvas, window, part);
  if (target != where) {
    part = part.meet(target);
    if (part.empty()) {
      return;
    }
  }

  auto sampling = SkSamplingOptions(
      smoothResampling_ && window.resampled() ? SkFilterMode::kLinear : SkFilterMode::kNearest);
  auto draw = [&](const SkIRect &clip, SkBlendMode mode) {
    SkAutoCanvasRestore restore(&canvas, true);
    canvas.clipRect(SkRect::Make(clip));
    SkPaint paint;
    paint.setBlendMode(mode);
    paint.setColorFilter(paintingStill_ ? buffer.stillToneMap : buffer.toneMap);
    canvas.drawImageRect(buffer.image, drawing::rectangle(target), sampling, &paint);
  };
  if (!buffer.translucent || !buffer.opaqueAround) {
    draw(irect(part), buffer.translucent ? SkBlendMode::kSrcOver : SkBlendMode::kSrc);
    return;
  }
  // Blended over its surfaces where they lie beneath it, and copied as opaque pixels elsewhere,
  // whatever their alpha, a rectangle at a time.
  SkRegion blended;
  for (const auto &[hole, embedded] : holes(window)) {
    blended.op(irect(hole.meet(part)), SkRegion::kUnion_Op);
  }
  SkRegion copied(irect(part));
  copied.op(blended, SkRegion::kDifference_Op);
  for (SkRegion::Iterator each(copied); !each.done(); each.next()) {
    draw(each.rect(), SkBlendMode::kSrc);
  }
  for (SkRegion::Iterator each(blended); !each.done(); each.next()) {
    draw(each.rect(), SkBlendMode::kSrcOver);
  }
}

// Beneath the window's buffer, so an opaque one replaces what is below the window, and the window
// draws over it.
void Scene::drawEmbedded(SkCanvas &canvas, const Window &window, const Rectangle &part) {
  for (const auto &embedded : window.embedded) {
    if (!embedded.shown()) {
      continue;
    }
    auto target = embeddedOn(window, embedded.area);
    auto piece = target.meet(part);
    if (piece.empty()) {
      continue;
    }
    const auto &buffer = embedded.buffer;
    auto resampled = buffer.width() != target.width || buffer.height() != target.height;
    SkAutoCanvasRestore restore(&canvas, true);
    canvas.clipRect(drawing::rectangle(piece));
    SkPaint paint;
    paint.setBlendMode(buffer.translucent ? SkBlendMode::kSrcOver : SkBlendMode::kSrc);
    paint.setColorFilter(paintingStill_ ? buffer.stillToneMap : buffer.toneMap);
    canvas.drawImageRect(buffer.image, drawing::rectangle(target),
                         SkSamplingOptions(smoothResampling_ && resampled ? SkFilterMode::kLinear
                                                                          : SkFilterMode::kNearest),
                         &paint);
  }
}

float Scene::cursorFactor() const {
  auto factor = static_cast<float>(output_.scale) /
                static_cast<float>(picture_ ? picture_->scale : kUnitScale);
  return factor > 0 ? factor : 1;
}

SkIRect Scene::cursorExtent() const {
  // Rounded outward so the damaged rectangle is never smaller than the arrow; a missed pixel would
  // leave part of an old arrow on screen. The hotspot is the pointer position, so the image extends
  // up and to the left of it by the hotspot offset.
  auto factor = cursorFactor();
  SkRect covered;
  SkPoint hotspot;
  if (picture_) {
    covered = SkRect::MakeIWH(picture_->image->width(), picture_->image->height());
    hotspot = SkPoint::Make(static_cast<float>(picture_->hotspotX),
                            static_cast<float>(picture_->hotspotY));
  } else {
    covered = arrow_->bounds;
    hotspot = arrow_->icon.hotspot();
  }
  return SkIRect::MakeLTRB(
      static_cast<int32_t>(std::floor((covered.left() - hotspot.x()) * factor)),
      static_cast<int32_t>(std::floor((covered.top() - hotspot.y()) * factor)),
      static_cast<int32_t>(std::ceil((covered.right() - hotspot.x()) * factor)),
      static_cast<int32_t>(std::ceil((covered.bottom() - hotspot.y()) * factor)));
}

Rectangle Scene::cursor() const {
  if (cursorOnDisplay_ || !cursorShown_ || (!arrow_ && !picture_)) {
    return {};
  }

  auto extent = cursorExtent();
  auto left = static_cast<float>(cursorX_ + extent.left());
  auto top = static_cast<float>(cursorY_ + extent.top());
  auto right = static_cast<float>(cursorX_ + extent.right());
  auto bottom = static_cast<float>(cursorY_ + extent.bottom());

  left = std::max(left, 0.0f);
  top = std::max(top, 0.0f);
  if (right <= left || bottom <= top) {
    return {};
  }

  return Rectangle{static_cast<int32_t>(left), static_cast<int32_t>(top),
                   static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top)}
      .meet({0, 0, output_.width, output_.height});
}

Scene::Cursor::Cursor(drawing::Icon icon) : icon(std::move(icon)), shadow(this->icon.silhouette()) {
  auto cast = shadow.getBounds().makeOffset(kCursorShadowOffset);
  // A normal blur reaches three standard deviations past the shape.
  cast.outset(3 * kCursorShadowSigma, 3 * kCursorShadowSigma);
  bounds = SkRect::MakeSize(this->icon.size());
  if (!shadow.isEmpty()) {
    bounds.join(cast);
  }
  bounds = SkRect::Make(bounds.roundOut());
}

void Scene::setCursor(std::optional<Cursor> cursor) {
  mark(this->cursor());
  arrow_ = std::move(cursor);
  picture_.reset();
  mark(this->cursor());
}

void Scene::setCursor(std::shared_ptr<const Picture> picture) {
  mark(cursor());
  arrow_.reset();
  picture_ = picture && picture->image && picture->scale ? std::move(picture) : nullptr;
  mark(cursor());
}

void Scene::hint(const Rectangle &area, uint64_t now) {
  if (area == hint_) {
    return;
  }

  if (!area.empty()) {
    mark(drop_);
    drop_ = {};
    dropFade_.set(0);
    advanceHint(now);
  }
  mark(hintDrawn_);
  auto first = hint_.empty();
  hint_ = area;
  hintStart_ = now;
  hintMoving_ = effects_ && !area.empty();
  if (!hintMoving_ || first) {
    hintDrawn_ = area;
    hintAlpha_ = hintMoving_ ? 0 : 1;
  }
  hintFrom_ = hintDrawn_;
  hintFromAlpha_ = hintAlpha_;
  mark(hintDrawn_);
}

void Scene::confirmDrop(const Rectangle &area, uint64_t now) {
  if (!effects_ || area.empty()) {
    return;
  }
  mark(drop_);
  drop_ = area.meet({0, 0, output_.width, output_.height});
  if (drop_.empty()) {
    dropFade_.set(0);
    return;
  }
  dropFade_.set(1);
  dropFade_.to(0, now, kDropDuration);
  mark(drop_);
}

void Scene::highlight(const Rectangle &area) {
  auto clipped = area.meet({0, 0, output_.width, output_.height});
  if (clipped.empty()) {
    clipped = {};
  }
  if (clipped == highlight_) {
    return;
  }
  mark(highlight_);
  highlight_ = clipped;
  mark(highlight_);
}

void Scene::tip(std::string_view text, int32_t x, int32_t y) {
  auto padding = static_cast<int32_t>(pixelsFor(6, output_.scale));
  std::string shown;
  Rectangle area;
  if (!text.empty() && title_ && output_.width > 2 * static_cast<uint32_t>(padding)) {
    shown = Frame::shortened(*title_, text, output_.width - 2 * static_cast<uint32_t>(padding));
    const auto &metrics = title_->metrics();
    area.width = static_cast<uint32_t>(title_->measure(shown) + 2 * padding);
    area.height =
        static_cast<uint32_t>(metrics.ascent + metrics.descent) + 2 * pixelsFor(4, output_.scale);
    area.x = std::max(0, std::min(x, static_cast<int32_t>(output_.width - area.width)));
    area.y = y;
  }
  if (shown == tip_ && area == tipArea_) {
    return;
  }
  mark(tipArea_);
  tip_ = std::move(shown);
  tipArea_ = area;
  mark(tipArea_);
}

void Scene::drawTip(SkCanvas &canvas, const Rectangle &what) {
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(what));
  // As the toolkit draws a tooltip.
  SkPaint fill;
  fill.setColor(drawing::opaque(colors_.window));
  canvas.drawRect(drawing::rectangle(tipArea_), fill);
  auto edge = colors_.flat ? colors_.latched : colors_.shadow;
  drawing::edge(canvas, drawing::rectangle(tipArea_), edge, edge,
                static_cast<float>(std::max(1u, pixelsFor(1, output_.scale))));
  auto baseline = tipArea_.y + static_cast<int32_t>(pixelsFor(4, output_.scale)) +
                  static_cast<int32_t>(title_->metrics().ascent);
  title_->draw(canvas, tip_, tipArea_.x + static_cast<int32_t>(pixelsFor(6, output_.scale)),
               baseline, drawing::opaque(colors_.text));
}

Rectangle Scene::ruled(const Rectangle &selection) const {
  if (selection.empty()) {
    return {};
  }
  auto rule = std::max(1u, pixelsFor(2, output_.scale));
  return {selection.x - static_cast<int32_t>(rule), selection.y - static_cast<int32_t>(rule),
          selection.width + 2 * rule, selection.height + 2 * rule};
}

void Scene::select(const Rectangle &area) {
  auto clipped = area.meet({0, 0, output_.width, output_.height});
  if (selecting_ && *selecting_ == clipped) {
    return;
  }
  if (selecting_) {
    mark(ruled(*selecting_).join(ruled(clipped)));
  } else {
    mark(Rectangle{0, 0, output_.width, output_.height});
  }
  selecting_ = clipped;
}

void Scene::stopSelecting() {
  if (selecting_) {
    selecting_.reset();
    mark(Rectangle{0, 0, output_.width, output_.height});
  }
}

void Scene::drawSelecting(SkCanvas &canvas, const Rectangle &what) {
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(what));
  if (!selecting_->empty()) {
    // The selection itself is as it will be in the picture.
    canvas.clipRect(drawing::rectangle(*selecting_), SkClipOp::kDifference);
  }
  SkPaint shade;
  shade.setColor(kSelectingShade);
  canvas.drawRect(drawing::rectangle(what), shade);
  drawOutline(canvas, ruled(*selecting_), 1);
}

bool Scene::shows(const Still &still, const Window &window) {
  return !window.closing && std::ranges::contains(still.windows, window.identifier) == still.only;
}

void Scene::paintStill(SkCanvas &canvas, const Rectangle &area, const Still &still) {
  paintingStill_ = true;
  paintingAlone_ = still.only;
  drawWindows(canvas, area, std::nullopt, !still.only, &still);
  paintingStill_ = paintingAlone_ = false;

  // The alpha an opaque buffer's pixels hold means nothing, and on the CPU it is copied with them.
  // A picture keeps its alpha, as the screen does not, so it is set wherever something opaque is;
  // adding opaque black changes nothing else.
  SkRegion solid;
  if (still.only) {
    for (const auto &window : windows_) {
      if (shows(still, window)) {
        solid.op(hiding(window), SkRegion::kUnion_Op);
      }
    }
    solid.op(irect(area), SkRegion::kIntersect_Op);
  } else {
    solid.setRect(irect(area));
  }
  SkPaint opaque;
  opaque.setColor(SK_ColorBLACK);
  opaque.setBlendMode(SkBlendMode::kPlus);
  canvas.drawRegion(solid, opaque);
}

Rectangle Scene::extentOf(const std::vector<uint32_t> &windows) const {
  Rectangle extent;
  for (const auto &window : windows_) {
    if (!window.closing && window.shown() && std::ranges::contains(windows, window.identifier)) {
      extent = extent.join(window.frame);
    }
  }
  return extent.meet({0, 0, output_.width, output_.height});
}

void Scene::drawEmphasis(SkCanvas &canvas, const Window &window, const Rectangle &what) {
  if (window.dim.value == 0 && window.attention.value == 0) {
    return;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(what));
  if (window.dim.value > 0) {
    SkPaint shade;
    shade.setColor(
        SkColorSetA(SK_ColorBLACK, static_cast<U8CPU>(std::lround(24 * window.dim.value))));
    canvas.drawRect(drawing::rectangle(window.frame), shade);
  }
  if (window.attention.value > 0) {
    drawOutline(canvas, window.frame, window.attention.value);
  }
}

void Scene::drawHint(SkCanvas &canvas, const Rectangle &what) {
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(what));

  // A quarter opaque, so the windows it would displace still show through.
  SkPaint fill;
  fill.setColor(
      SkColorSetA(drawing::opaque(selection_), static_cast<U8CPU>(std::lround(0x40 * hintAlpha_))));
  canvas.drawRect(drawing::rectangle(hintDrawn_), fill);
  drawOutline(canvas, hintDrawn_, hintAlpha_);
}

void Scene::drawOutline(SkCanvas &canvas, const Rectangle &area, float alpha) {
  auto rule = std::max(1u, pixelsFor(2, output_.scale));
  if (area.width <= 2 * rule || area.height <= 2 * rule) {
    return;
  }

  SkPaint edge;
  edge.setColor(
      SkColorSetA(drawing::opaque(selection_), static_cast<U8CPU>(std::lround(0xff * alpha))));
  auto inset = static_cast<int32_t>(rule);
  const Rectangle sides[] = {
      {area.x, area.y, area.width, rule},
      {area.x, area.bottom() - inset, area.width, rule},
      {area.x, area.y + inset, rule, area.height - 2 * rule},
      {area.right() - inset, area.y + inset, rule, area.height - 2 * rule},
  };
  for (const auto &side : sides) {
    canvas.drawRect(drawing::rectangle(side), edge);
  }
}

void Scene::placeCursor(int32_t x, int32_t y) {
  if (cursorShown_ && cursorX_ == x && cursorY_ == y) {
    return;
  }

  // Both, since the pixels it vacated changed as much as those it now covers.
  mark(cursor());
  cursorX_ = x;
  cursorY_ = y;
  cursorShown_ = true;
  mark(cursor());
}

void Scene::hideCursor() {
  if (!cursorShown_) {
    return;
  }

  mark(cursor());
  cursorShown_ = false;
}

void Scene::setCursorOnDisplay(bool onDisplay) {
  if (cursorOnDisplay_ == onDisplay) {
    return;
  }

  // What is drawn of it goes away, or is drawn again, as a change of its image would do.
  mark(cursor());
  cursorOnDisplay_ = onDisplay;
  mark(cursor());
}

std::optional<Scene::CursorImage> Scene::cursorImage(uint32_t maximumSide, size_t maximumBytes,
                                                     sk_sp<SkColorSpace> space) const {
  if (!arrow_ && !picture_) {
    return std::nullopt;
  }

  // The pointer must be inside the image, for a hot spot in it.
  auto extent = cursorExtent();
  extent.join(SkIRect::MakeWH(1, 1));
  auto width = static_cast<uint32_t>(extent.width());
  auto height = static_cast<uint32_t>(extent.height());
  if ((width > maximumSide) || (height > maximumSide) ||
      (size_t{width} * height * sizeof(uint32_t) > maximumBytes)) {
    return std::nullopt;
  }

  CursorImage image{width, height, static_cast<uint32_t>(-extent.left()),
                    static_cast<uint32_t>(-extent.top()),
                    std::vector<uint32_t>(size_t{width} * height)};
  auto surface = SkSurfaces::WrapPixels(SkImageInfo::Make(extent.width(), extent.height(),
                                                          kBGRA_8888_SkColorType,
                                                          kPremul_SkAlphaType, std::move(space)),
                                        image.pixels.data(), size_t{width} * sizeof(uint32_t));
  if (!surface) {
    return std::nullopt;
  }
  surface->getCanvas()->translate(static_cast<float>(image.hotspotX),
                                  static_cast<float>(image.hotspotY));
  paintCursor(*surface->getCanvas());
  return image;
}

void Scene::drawCursor(SkCanvas &canvas, const Rectangle &what) {
  if (!arrow_ && !picture_) {
    return;
  }

  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(what));
  canvas.translate(static_cast<float>(cursorX_), static_cast<float>(cursorY_));
  paintCursor(canvas);
}

void Scene::paintCursor(SkCanvas &canvas) const {
  SkAutoCanvasRestore restore(&canvas, true);
  auto factor = cursorFactor();
  canvas.scale(factor, factor);
  if (picture_) {
    // A whole number of screen pixels per picture pixel keeps its edges; anything else blends.
    canvas.translate(-static_cast<float>(picture_->hotspotX),
                     -static_cast<float>(picture_->hotspotY));
    auto whole = factor == std::floor(factor);
    canvas.drawImage(picture_->image, 0, 0,
                     SkSamplingOptions(whole ? SkFilterMode::kNearest : SkFilterMode::kLinear));
    return;
  }
  canvas.translate(-arrow_->icon.hotspot().x(), -arrow_->icon.hotspot().y());
  if (!arrow_->shadow.isEmpty()) {
    SkPaint shadow;
    shadow.setAntiAlias(true);
    shadow.setColor(kCursorShadowColor);
    shadow.setMaskFilter(cursorShadow_);
    SkAutoCanvasRestore offset(&canvas, true);
    canvas.translate(kCursorShadowOffset.x(), kCursorShadowOffset.y());
    canvas.drawPath(arrow_->shadow, shadow);
  }
  arrow_->icon.draw(canvas);
}

void Scene::settleWorkspace() {
  damage(workspaceArea_);
  workspaceBefore_.reset();
  workspaceAfter_.reset();
  workspaceArea_ = {};
  workspacePosition_.set(0);
}

void Scene::holdWorkspace(float position, const Rectangle &area) {
  auto within = area.meet({0, 0, output_.width, output_.height});
  if (!effects_ || within.empty() || within != area) {
    return;
  }
  if (area != workspaceArea_) {
    settleWorkspace();
    workspaceArea_ = area;
  } else if (!workspacePosition_.start && workspacePosition_.value == position) {
    return;
  }
  workspacePosition_.set(position);
  damage(workspaceArea_);
}

void Scene::setBeside(bool after, sk_sp<SkImage> picture) {
  if (!sliding() || !picture || picture->width() != static_cast<int>(workspaceArea_.width) ||
      picture->height() != static_cast<int>(workspaceArea_.height)) {
    return;
  }
  (after ? workspaceAfter_ : workspaceBefore_) = std::move(picture);
  damage(workspaceArea_);
}

void Scene::releaseWorkspace(uint64_t now, uint64_t duration) {
  if (!sliding()) {
    return;
  }
  if (workspacePosition_.value == 0) {
    settleWorkspace();
    return;
  }
  workspacePosition_.set(workspacePosition_.value);
  workspacePosition_.to(0, now, duration);
}

void Scene::slideWorkspace(sk_sp<SkImage> outgoing, const Rectangle &area, bool forward,
                           uint64_t now, float covered, uint64_t duration) {
  settleWorkspace();
  // Closing workspace windows belong to the captured outgoing view. They must not appear in
  // the live destination, whereas closing global overlays remain stationary and keep fading.
  std::erase_if(windows_, [this](const Window &window) {
    if (!window.closing || window.stationary) {
      return false;
    }
    damage(footprint(window));
    return true;
  });
  auto within = area.meet({0, 0, output_.width, output_.height});
  if (!effects_ || !outgoing || within.empty() || within != area ||
      outgoing->width() != static_cast<int>(area.width) ||
      outgoing->height() != static_cast<int>(area.height)) {
    return;
  }
  // The live workspace starts beyond the outgoing one, which is beside it on the side it leaves by.
  workspaceArea_ = area;
  (forward ? workspaceBefore_ : workspaceAfter_) = std::move(outgoing);
  workspacePosition_.set((forward ? -1.0f : 1.0f) * (1 - std::clamp(covered, 0.0f, 1.0f)));
  workspacePosition_.to(0, now, duration);
  if (!workspacePosition_.start) {
    settleWorkspace();
  }
  // Drop geometry belongs to the workspace being left, not to its replacement.
  hint({}, now);
  mark(drop_);
  drop_ = {};
  dropFade_.set(0);
  damage(workspaceArea_);
}

void Scene::paintHidden(SkCanvas &canvas, const Rectangle &area, std::span<const Unshown> windows) {
  std::vector<Window> placed;
  for (const auto &each : windows) {
    auto *window = find(each.window);
    if (!window || !window->buffer.image) {
      continue;
    }
    window->appeared = true;
    auto &copy = placed.emplace_back(*window);
    copy.placedFrame = each.frame;
    copy.placed = each.content;
    copy.surface = each.surface;
    copy.stationary = false;
    copy.opacity.set(1);
    copy.glass.reset();
    copy.land();
  }
  std::swap(windows_, placed);
  paintWorkspace(canvas, area, true);
  std::swap(windows_, placed);
}

void Scene::paintWorkspace(SkCanvas &canvas, const Rectangle &area, bool atRest) {
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(area));
  if (atRest || !sliding()) {
    drawWindows(canvas, area, false);
    return;
  }

  auto part = area.meet(workspaceArea_);
  canvas.clipRect(drawing::rectangle(part));
  // Integer offsets keep text sharp and the planes meet at exactly the same screen pixel.
  auto width = static_cast<int32_t>(workspaceArea_.width);
  auto offset = -static_cast<int32_t>(std::lround(width * workspacePosition_.value));
  if (offset != 0) {
    auto beside = offset > 0 ? offset - width : offset + width;
    if (const auto &picture = offset > 0 ? workspaceBefore_ : workspaceAfter_) {
      canvas.drawImage(picture, static_cast<float>(workspaceArea_.x + beside),
                       static_cast<float>(workspaceArea_.y));
    } else {
      auto uncovered = workspaceArea_;
      uncovered.x += beside;
      if (uncovered = uncovered.meet(part); !uncovered.empty()) {
        drawBackground(canvas, SkRegion(irect(uncovered)));
        SkPaint shade;
        shade.setColor(kEdgeShade);
        canvas.drawRect(drawing::rectangle(uncovered), shade);
      }
    }
  }
  canvas.translate(static_cast<float>(offset), 0);
  canvas.clipRect(drawing::rectangle(workspaceArea_));
  drawWindows(canvas, workspaceArea_, false);
}

void Scene::drawScene(SkCanvas &canvas, const Rectangle &what, size_t end) {
  if (!sliding()) {
    drawWindows(canvas, what, std::nullopt, true, nullptr, end);
    return;
  }
  {
    SkAutoCanvasRestore restore(&canvas, true);
    canvas.clipRect(drawing::rectangle(workspaceArea_), SkClipOp::kDifference);
    drawWindows(canvas, what, std::nullopt, true, nullptr, end);
  }
  paintWorkspace(canvas, what);
  {
    SkAutoCanvasRestore restore(&canvas, true);
    canvas.clipRect(drawing::rectangle(workspaceArea_));
    drawWindows(canvas, what, true, false, nullptr, end);
  }
}

std::vector<std::pair<Rectangle, const Scene::Embedded *>>
Scene::holes(const Window &window) const {
  std::vector<std::pair<Rectangle, const Embedded *>> found;
  for (const auto &embedded : window.embedded) {
    if (embedded.area.empty()) {
      continue;
    }
    if (auto part = embeddedOn(window, embedded.area).meet(window.where); !part.empty()) {
      found.emplace_back(part, &embedded);
    }
  }
  return found;
}

bool Scene::hides(const Window &window, const Rectangle &what) const {
  if (!window.shown() || window.opacity.value != 1) {
    return false;
  }
  if (window.opaque()) {
    return window.frame.holds(what);
  }
  auto found = holes(window);
  // Opaque around its holes, it hides what is beneath wherever they are filled.
  if (window.buffer.opaqueAround && window.frame.holds(what) &&
      std::ranges::all_of(found, [&what](const auto &hole) {
        return hole.first.meet(what).empty() || hole.second->fills();
      })) {
    return true;
  }
  return std::ranges::any_of(
      found, [&what](const auto &hole) { return hole.second->fills() && hole.first.holds(what); });
}

SkRegion Scene::hiding(const Window &window) const {
  SkRegion region;
  if (!window.shown() || window.opacity.value != 1) {
    return region;
  }
  if (window.opaque()) {
    region.setRect(irect(window.frame));
    return region;
  }
  auto found = holes(window);
  if (window.buffer.opaqueAround) {
    region.setRect(irect(window.frame));
    for (const auto &[part, embedded] : found) {
      if (!embedded->fills()) {
        region.op(irect(part), SkRegion::kDifference_Op);
      }
    }
    return region;
  }
  for (const auto &[part, embedded] : found) {
    if (embedded->fills()) {
      region.op(irect(part), SkRegion::kUnion_Op);
    }
  }
  return region;
}

void Scene::drawWindows(SkCanvas &canvas, const Rectangle &what, std::optional<bool> stationary,
                        bool paintBackground, const Still *still, size_t end) {
  end = std::min(end, windows_.size());
  auto selected = [stationary, still](const Window &window) {
    return (!still || shows(*still, window)) && (!stationary || window.stationary == *stationary);
  };
  auto shadows = !still || !still->only;
  // The lowest window covering this entire rectangle hides everything below it, so drawing starts
  // there and the background is skipped.
  size_t from = 0;
  bool background = paintBackground;

  for (size_t index = end; index > 0; --index) {
    const auto &window = windows_[index - 1];
    if (selected(window) && hides(window, what)) {
      from = index - 1;
      background = false;
      break;
    }
  }

  // Only opaque windows and the opaque surfaces beneath translucent ones hide the background;
  // fading and translucent surfaces blend with what is beneath.
  if (background) {
    SkRegion uncovered(SkIRect::MakeXYWH(static_cast<int32_t>(what.x), static_cast<int32_t>(what.y),
                                         static_cast<int32_t>(what.width),
                                         static_cast<int32_t>(what.height)));
    for (const auto &window : std::span(windows_).first(end)) {
      if (selected(window)) {
        uncovered.op(hiding(window), SkRegion::kDifference_Op);
      }
    }

    drawBackground(canvas, uncovered);
  }

  for (auto index = from; index < end; ++index) {
    const auto &window = windows_[index];
    if (!selected(window) || !window.shown() || window.opacity.value == 0) {
      continue;
    }

    auto covered = footprint(window).meet(what);
    if (covered.empty()) {
      continue;
    }

    SkAutoCanvasRestore restore(&canvas, true);
    canvas.clipRect(drawing::rectangle(what));
    if (window.opacity.value < 1) {
      // Compose group opacity with an independently owned surface. Snapshot ownership preserves
      // the intermediate pixels through deferred GPU sampling, including partial redraws of
      // reused output images. Src replaces pixels inside this transparent image; the snapshot
      // blends over the content beneath the window.
      auto info = canvas.imageInfo()
                      .makeWH(static_cast<int>(covered.width), static_cast<int>(covered.height))
                      .makeAlphaType(kPremul_SkAlphaType);
      if (auto surface = canvas.makeSurface(info)) {
        auto *layer = surface->getCanvas();
        layer->clear(SK_ColorTRANSPARENT);
        layer->translate(-static_cast<float>(covered.x), -static_cast<float>(covered.y));
        drawWindow(*layer, index, covered, shadows);
        if (auto image = surface->makeImageSnapshot()) {
          SkPaint paint;
          paint.setAlphaf(window.opacity.value);
          canvas.drawImage(image, static_cast<float>(covered.x), static_cast<float>(covered.y),
                           SkSamplingOptions(), &paint);
          continue;
        }
      }
      // A canvas without surface allocation still supports the same group opacity contract.
      auto bounds = drawing::rectangle(covered);
      canvas.saveLayerAlphaf(&bounds, window.opacity.value);
    }
    drawWindow(canvas, index, what, shadows);
  }
}

void Scene::drawWindow(SkCanvas &canvas, size_t index, const Rectangle &what, bool cast) {
  const auto &window = windows_[index];
  auto area = window.frame;
  if (window.surface == Surface::kTrusted) {
    SkPaint shade;
    shade.setColor(kTrustedShade);
    canvas.drawRect(drawing::rectangle(what), shade);
  }
  if (effects_ && cast && window.castsShadow()) {
    auto shadow = shadowBounds(area).meet(what);
    if (!shadow.empty()) {
      drawShadow(canvas, area, shadow);
    }
  }
  auto part = area.meet(what);
  if (!part.empty()) {
    if (window.backdrop) {
      drawBackdrop(canvas, index, part);
    }
    draw(canvas, window, part);
    if (effects_) {
      drawGlint(canvas, window, part);
      drawEmphasis(canvas, window, part);
    }
  }
}

void Scene::setBackdrop(uint32_t window, std::optional<uint32_t> plain) {
  auto *existing = find(window);
  if (!existing || existing->backdrop == plain) {
    return;
  }
  existing->backdrop = plain;
  existing->glass.reset();
  damage(existing->where);
}

void Scene::drawBackdrop(SkCanvas &canvas, size_t index, const Rectangle &part) {
  // Over nothing there is nothing to see through the glass, and it would leave the picture emptier
  // than the plain color does.
  auto glass = effects_ && !paintingAlone_ ? glassOf(index, canvas) : nullptr;
  const auto &window = windows_[index];
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(window.where.meet(part)));
  if (!glass) {
    SkPaint plain;
    plain.setColor(*window.backdrop);
    canvas.drawRect(drawing::rectangle(window.where), plain);
    return;
  }
  SkPaint paint;
  paint.setBlendMode(SkBlendMode::kSrc);
  canvas.drawImageRect(glass, drawing::rectangle(window.glassArea),
                       SkSamplingOptions(SkFilterMode::kLinear), &paint);
}

void Scene::drawGlint(SkCanvas &canvas, const Window &window, const Rectangle &part) {
  // What is behind the glass catches its top edge, as a raise's highlight does an opaque one's. The
  // bar's is the screen's edge.
  if (!window.glass || window.surface == Surface::kPanel) {
    return;
  }
  auto edge = window.where;
  edge.height = std::min(edge.height, std::max(1u, pixelsFor(1, output_.scale)));
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(drawing::rectangle(edge.meet(part)));
  SkPaint paint;
  paint.setBlendMode(SkBlendMode::kPlus);
  paint.setAlphaf(kGlint);
  canvas.drawImageRect(window.glass, drawing::rectangle(window.glassArea),
                       SkSamplingOptions(SkFilterMode::kLinear), &paint);
}

sk_sp<SkImage> Scene::glassOf(size_t index, SkCanvas &canvas) {
  auto area = windows_[index].where.meet({0, 0, output_.width, output_.height});
  if (windows_[index].glass && windows_[index].glassArea == area) {
    return windows_[index].glass;
  }
  windows_[index].glass.reset();
  windows_[index].glassArea = area;
  if (area.empty()) {
    return nullptr;
  }
  auto behind =
      canvas.makeSurface(canvas.imageInfo()
                             .makeWH(static_cast<int>(area.width), static_cast<int>(area.height))
                             .makeAlphaType(kOpaque_SkAlphaType));
  if (!behind) {
    return nullptr;
  }
  auto *under = behind->getCanvas();
  under->translate(-static_cast<float>(area.x), -static_cast<float>(area.y));
  if (sliding() && !windows_[index].stationary) {
    // It moves with its workspace, and so does all that is behind it.
    drawWindows(*under, area, false, true, nullptr, index);
  } else {
    drawScene(*under, area, index);
  }
  if (windows_[index].surface == Surface::kTrusted) {
    SkPaint shade;
    shade.setColor(kTrustedShade);
    under->drawRect(drawing::rectangle(area), shade);
  }
  auto glass = drawing::smokedGlass(canvas, behind->makeImageSnapshot(),
                                    kGlassSigma * static_cast<float>(output_.scale) / kUnitScale);
  // A still draws HDR windows otherwise than the screen does.
  if (!paintingStill_) {
    windows_[index].glass = glass;
  }
  return glass;
}

const Buffer *Scene::sole(uint32_t *identifier) const {
  if (animating() || sliding() || !hintDrawn_.empty() || !drop_.empty() || !highlight_.empty() ||
      !tip_.empty() || selecting_ || !cursor().empty()) {
    return nullptr;
  }

  // The topmost window drawn, which must cover everything beneath it pixel for pixel, as the
  // client drew it. Nothing composed over it, not even a shadow, which a window covering the
  // output casts off it.
  Rectangle whole{0, static_cast<int32_t>(black_), output_.width, output_.height - black_};
  for (auto index = windows_.size(); index > 0; --index) {
    const auto &window = windows_[index - 1];
    if (!window.shown() || window.opacity.value == 0) {
      continue;
    }
    auto alone = !window.closing && window.surface != Surface::kTrusted && window.frame == whole &&
                 window.where == whole && window.opaque() && !window.outdated() &&
                 window.buffer.width() == whole.width && window.buffer.height() == whole.height &&
                 window.dim.value == 0 && window.attention.value == 0 &&
                 std::ranges::none_of(window.embedded,
                                      [](const Embedded &embedded) { return embedded.shown(); });
    if (!alone) {
      return nullptr;
    }
    if (identifier) {
      *identifier = window.identifier;
    }
    return &window.buffer;
  }
  return nullptr;
}

std::vector<Rectangle> Scene::composite(SkCanvas &canvas) {
  std::vector<Rectangle> shown;

  for (const auto &what : damage_) {
    drawScene(canvas, what);

    if (!hintDrawn_.empty()) {
      auto part = hintDrawn_.meet(what);
      if (!part.empty()) {
        drawHint(canvas, part);
      }
    }

    if (!drop_.empty()) {
      auto part = drop_.meet(what);
      if (!part.empty()) {
        SkAutoCanvasRestore restore(&canvas, true);
        canvas.clipRect(drawing::rectangle(part));
        drawOutline(canvas, drop_, dropFade_.value);
      }
    }

    if (!highlight_.empty()) {
      auto part = highlight_.meet(what);
      if (!part.empty()) {
        SkAutoCanvasRestore restore(&canvas, true);
        canvas.clipRect(drawing::rectangle(part));
        SkPaint fill;
        fill.setColor(SkColorSetA(drawing::opaque(selection_), 0x40));
        canvas.drawRect(drawing::rectangle(highlight_), fill);
        drawOutline(canvas, highlight_, 1);
      }
    }

    if (!tip_.empty()) {
      auto part = tipArea_.meet(what);
      if (!part.empty()) {
        drawTip(canvas, part);
      }
    }

    if (selecting_) {
      drawSelecting(canvas, what);
    }

    // Last, over everything. Any window redrawn under the arrow drew over it, so the arrow is
    // redrawn in every rectangle it overlaps, not only when it moves.
    if (cursorShown_) {
      auto part = cursor().meet(what);
      if (!part.empty()) {
        drawCursor(canvas, part);
      }
    }

    shown.push_back(what);
  }

  damage_.clear();
  return shown;
}
} // namespace desktop::compositor
