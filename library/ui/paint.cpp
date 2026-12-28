#include "include/core/SkImage.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkRRect.h"
#include "include/core/SkTextBlob.h"
#include "include/effects/SkGradient.h"
#include "include/utils/SkNoDrawCanvas.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <drawing/pixels.h>
#include <icons/controls.h>
#include <span>
#include <string>
#include <ui/control.h>
#include <ui/paint.h>
#include <vector>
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
// The one-unit rule around the edge of a `width` x `height` pixel window, drawn in logical units,
// when its palette asks for one (Colors::outline).
void outline(SkCanvas &canvas, int width, int height, float scale, const Colors &colors) {
  if (colors.outline) {
    ring(canvas, {0, 0, static_cast<float>(width) / scale, static_cast<float>(height) / scale},
         colors.latched, colors.latched);
  }
}
void raise(SkCanvas &canvas, Rect r, const Colors &colors) {
  ring(canvas, r, colors.highlight, colors.raiseShadow);
}
void sink(SkCanvas &canvas, Rect r, const Colors &colors) {
  ring(canvas, r, colors.raiseShadow, colors.highlight);
}
// The colors for the Controls set's roles. `ink` is the text role's color: the normal text color,
// or the grayed one for a disabled control.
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
// down, or in a bar across, left or right, with its top-left corner at `x`, `y`.
void blockArrow(SkCanvas &canvas, float x, float y, bool up, Orientation bar, uint32_t color) {
  // From the tip: the head widens to 7 over 4, then the stem runs 3 more.
  SkPoint outline[] = {{3.5f, 0}, {7, 4}, {5, 4}, {5, 7}, {2, 7}, {2, 4}, {0, 4}};
  if (bar == Orientation::Horizontal) {
    for (auto &point : outline) {
      point = {up ? point.fY : 7 - point.fY, point.fX};
    }
    polygon(canvas, x, y, outline, false, 7, color);
    return;
  }
  polygon(canvas, x, y, outline, !up, 7, color);
}

// One line of text in a row `height` tall at `top`, centered on the face's ink and starting at `x`.
// A disabled label is gray, over a one-unit highlight so it reads as embossed unless the scheme
// draws it flat.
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
    if (!available && colors.emboss) {
      draw(value, x + 1, top + 1, height, colors.highlight);
    }
    draw(value, x, top, height, available ? colors.text : colors.grayText);
  }
};

drawing::Text &faceFor(Faces &faces, LabelStyle style) {
  return style == LabelStyle::Heading   ? faces.heading()
         : style == LabelStyle::Tabular ? faces.tabular()
         : style == LabelStyle::Display ? faces.display()
                                        : faces.text();
}
} // namespace

Painter::Painter(SkCanvas &canvas, Faces &faces, const Pictures &pictures, const Colors &colors)
    : canvas(canvas), faces(faces), pictures(pictures), colors(colors),
      scale_(static_cast<float>(faces.scale()) / window::kUnitScale) {}
float Painter::width(std::string_view value, LabelStyle style) const {
  return Writer{canvas, faceFor(faces, style), faces, colors, scale_}.width(value);
}
void Painter::text(std::string_view value, float x, float top, float height, uint32_t color,
                   LabelStyle style) {
  Writer{canvas, faceFor(faces, style), faces, colors, scale_}.draw(value, x, top, height, color);
}
void Painter::label(std::string_view value, float x, float top, float height, bool available,
                    LabelStyle style) {
  Writer{canvas, faceFor(faces, style), faces, colors, scale_}.write(value, x, top, height,
                                                                     available);
}
void Painter::box(Rect r, uint32_t color) { ui::box(canvas, r, color); }
void Painter::ring(Rect r, uint32_t light, uint32_t dark) { ui::ring(canvas, r, light, dark); }
void Painter::raise(Rect r) { ui::raise(canvas, r, colors); }
void Painter::sink(Rect r) { ui::sink(canvas, r, colors); }
void Painter::well(Rect r, bool sunk) {
  ui::box(canvas, r, colors.face);
  ui::box(canvas, inset(r, 2), colors.window);
  if (sunk) {
    ui::sink(canvas, r, colors);
  } else if (colors.fieldRule) {
    ui::ring(canvas, r, *colors.fieldRule, *colors.fieldRule);
  }
}
void Painter::focus(Rect r) {
  auto color = colors.flat ? colors.selection : colors.pointedRule;
  ui::ring(canvas, r, color, color);
}
void Painter::styled(std::string_view value, float x, float top, float height, uint32_t color,
                     LabelStyle style) {
  Writer{canvas, faceFor(faces, style), faces, colors, scale_}.draw(value, x, top, height, color);
}
drawing::Palette Painter::palette(uint32_t ink) const { return ui::palette(ink, colors); }
void Painter::picture(const drawing::Icon &icon, Rect r, uint32_t ink) {
  ui::picture(canvas, icon, r, ui::palette(ink, colors));
}
void Painter::dropArrow(float x, float y, uint32_t color) { ui::dropArrow(canvas, x, y, color); }
void Painter::riseArrow(float x, float y, uint32_t color) {
  const SkPoint outline[] = {{0, 0}, {7, 0}, {3.5f, 4}};
  polygon(canvas, x, y, outline, true, 4, color);
}
void Painter::spinArrow(float x, float y, bool up, uint32_t color) {
  const SkPoint outline[] = {{0, 0}, {5, 0}, {2.5f, 3}};
  polygon(canvas, x, y, outline, up, 3, color);
}
void Painter::sideArrow(float x, float y, uint32_t color) {
  const SkPoint outline[] = {{0, 0}, {4, 3.5f}, {0, 7}};
  polygon(canvas, x, y, outline, false, 7, color);
}
void Painter::scrollBar(const ScrollBar &bar, bool pointed, ScrollPart part, bool arrowSunk) {
  paintScrollBar(canvas, bar, colors, pointed, part, arrowSunk);
}
void Painter::node(const Tree &tree, const Node &node) {
  const auto &e = node.element;
  if (!e.control || (alone_ && alone_ != &node)) {
    return;
  }
  if (auto own = e.control->palette(colors)) {
    Painter inner(canvas, faces, pictures, *own);
    inner.entered_ = entered_;
    inner.alone_ = alone_;
    inner.paintNode(tree, node);
    entered_ = inner.entered_;
    return;
  }
  paintNode(tree, node);
}
void Painter::paintNode(const Tree &tree, const Node &node) {
  const auto &e = node.element;
  if (!entered_) {
    entered_ = tree.active() ? tree.entered() : Id{};
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clipRect(rect(node.clip));
  bool available = enabled(e);
  bool focused = tree.active() && tree.focus() == node.id;
  bool pointed = available && tree.hovered() == node.id;
  bool held = available && tree.held(node.id);
  e.control->paint(*this, tree, node, {available, focused, pointed, held, *entered_ == node.id});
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
               button.y + std::floor((button.height - 7) / 2) + shift, up, bar.orientation,
               colors.text);
  }
  bool dark = pointed || part == ScrollPart::Thumb;
  box(canvas, bar.thumb, dark ? colors.scrollThumbPointed : colors.scrollThumb);
}

// The set's icons, sorted by name as the set holds them.
struct Pictures::Table {
  std::vector<std::pair<std::string, drawing::Icon>> icons;
};

Pictures::Pictures(const drawing::Icons &set) {
  auto table = std::make_shared<Table>();
  table->icons.reserve(set.count());
  for (size_t i = 0; i < set.count(); i++) {
    auto name = set.name(i);
    if (auto icon = set.find(name)) {
      table->icons.emplace_back(std::string(name), std::move(*icon));
    }
  }
  table_ = std::move(table);
}

const drawing::Icon *Pictures::find(std::string_view name) const {
  if (!table_) {
    return nullptr;
  }
  const auto &icons = table_->icons;
  auto at =
      std::lower_bound(icons.begin(), icons.end(), name,
                       [](const auto &entry, std::string_view key) { return entry.first < key; });
  return at != icons.end() && at->first == name ? &at->second : nullptr;
}

Pictures Pictures::without(std::string_view name) const {
  Pictures less;
  if (table_) {
    auto table = std::make_shared<Table>(*table_);
    std::erase_if(table->icons, [&](const auto &entry) { return entry.first == name; });
    less.table_ = std::move(table);
  }
  return less;
}

namespace {
// The name in the Controls set of the picture a glyph draws, or empty for one drawn by code.
std::string_view glyphName(Icon glyph) {
  switch (glyph) {
  case Icon::None:
  case Icon::Battery:
    return {};
  case Icon::Power:
    return icons::controls::kPower;
  case Icon::Launcher:
    return icons::controls::kLauncher;
  case Icon::Brightness:
    return icons::controls::kBrightness;
  case Icon::Volume:
    return icons::controls::kVolume;
  case Icon::VolumeMuted:
    return icons::controls::kVolumeMuted;
  case Icon::Wireless:
    return icons::controls::kWireless;
  case Icon::WirelessOff:
    return icons::controls::kWirelessOff;
  case Icon::WirelessJoining:
    return icons::controls::kWirelessJoining;
  case Icon::Bluetooth:
    return icons::controls::kBluetooth;
  case Icon::BluetoothOff:
    return icons::controls::kBluetoothOff;
  case Icon::Folder:
    return icons::controls::kFolder;
  case Icon::File:
    return icons::controls::kFile;
  case Icon::Disk:
    return icons::controls::kDisk;
  case Icon::Share:
    return icons::controls::kShare;
  case Icon::Back:
    return icons::controls::kBack;
  case Icon::Forward:
    return icons::controls::kForward;
  case Icon::Up:
    return icons::controls::kUp;
  case Icon::ViewIcons:
    return icons::controls::kViewIcons;
  case Icon::ViewDetails:
    return icons::controls::kViewDetails;
  case Icon::ViewColumns:
    return icons::controls::kViewColumns;
  case Icon::Play:
    return icons::controls::kPlay;
  case Icon::Pause:
    return icons::controls::kPause;
  case Icon::SkipBack:
    return icons::controls::kSkipBack;
  case Icon::SkipForward:
    return icons::controls::kSkipForward;
  case Icon::Shuffle:
    return icons::controls::kShuffle;
  case Icon::Repeat:
    return icons::controls::kRepeat;
  case Icon::SlideShow:
    return icons::controls::kSlideShow;
  case Icon::Playlist:
    return icons::controls::kPlaylist;
  case Icon::FullScreen:
    return icons::controls::kFullScreen;
  case Icon::LeaveFullScreen:
    return icons::controls::kLeaveFullScreen;
  case Icon::Processor:
    return icons::controls::kProcessor;
  case Icon::Memory:
    return icons::controls::kMemory;
  case Icon::Camera:
    return icons::controls::kCamera;
  case Icon::Microphone:
    return icons::controls::kMicrophone;
  case Icon::MicrophoneMuted:
    return icons::controls::kMicrophoneMuted;
  case Icon::Gpu:
    return icons::controls::kGpu;
  case Icon::Restart:
    return icons::controls::kRestart;
  }
  return {};
}

// The name of the picture a glyph has drawn for 32 units, or empty for one with none.
std::string_view largeName(Icon glyph) {
  switch (glyph) {
  case Icon::Folder:
    return icons::controls::kFolderLarge;
  case Icon::File:
    return icons::controls::kFileLarge;
  case Icon::Share:
    return icons::controls::kShareLarge;
  default:
    return {};
  }
}
} // namespace

const drawing::Icon *Pictures::of(Icon glyph) const {
  auto name = glyphName(glyph);
  return name.empty() ? nullptr : find(name);
}
const drawing::Icon *Pictures::large(Icon glyph) const {
  auto name = largeName(glyph);
  return name.empty() ? nullptr : find(name);
}

bool paint(SkCanvas &canvas, const Tree &tree, Faces &faces, const Pictures &pictures,
           const Colors &colors) {
  float scale = static_cast<float>(faces.scale()) / window::kUnitScale;
  if (scale <= 0) {
    return false;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clear(SkColorSetA(drawing::opaque(colors.face), colors.faceOpacity));
  canvas.scale(scale, scale);
  Painter painter(canvas, faces, pictures, colors);
  if (const auto *control = tree.root().element.control.get()) {
    control->paintPadding(painter, tree, tree.root());
  }
  painter.node(tree, tree.root());
  // A popup showing the overlay paints it instead.
  if (const auto *open = tree.overlay().empty() ? nullptr : tree.find(tree.overlay());
      open && open->element.control && !tree.overlayHosted()) {
    open->element.control->paintOverlay(painter, tree, *open);
  }
  auto size = canvas.getBaseLayerSize();
  outline(canvas, size.width(), size.height(), scale, colors);
  return true;
}
bool paintOverlay(SkCanvas &canvas, const Tree &tree, Faces &faces, const Pictures &pictures,
                  const Colors &colors) {
  const auto *open = tree.overlay().empty() ? nullptr : tree.find(tree.overlay());
  float scale = static_cast<float>(faces.scale()) / window::kUnitScale;
  auto area = tree.overlayArea();
  if (!open || !open->element.control || scale <= 0) {
    return false;
  }
  SkAutoCanvasRestore restore(&canvas, true);
  canvas.clear(drawing::opaque(colors.window));
  canvas.scale(scale, scale);
  canvas.translate(-area.x, -area.y);
  Painter painter(canvas, faces, pictures, colors);
  open->element.control->paintOverlay(painter, tree, *open);
  return true;
}
namespace {
// A canvas that draws nothing, keeping instead a hash of each drawing operation, with the matrix
// and clip it is drawn under, and the pixels it could cover. An operation the controls do not draw
// with, or a paint whose effect the hash cannot see, such as a shader, makes the piece
// incomparable.
class Fingerprint final : public SkNoDrawCanvas {
public:
  struct Piece {
    uint64_t hash = 0;
    SkIRect bounds = SkIRect::MakeEmpty();
    bool comparable = true;
  };

  Fingerprint(int width, int height) : SkNoDrawCanvas(width, height) {}

  void begin() {
    piece_ = {kSeed, SkIRect::MakeEmpty(), true};
    placed_ = false;
  }
  const Piece &end() const { return piece_; }

protected:
  void onDrawPaint(const SkPaint &paint) override { draw(1, paint, nullptr); }
  void onDrawRect(const SkRect &rect, const SkPaint &paint) override {
    add(rect);
    draw(2, paint, &rect);
  }
  void onDrawOval(const SkRect &rect, const SkPaint &paint) override {
    add(rect);
    draw(3, paint, &rect);
  }
  void onDrawRRect(const SkRRect &rrect, const SkPaint &paint) override {
    add(rrect.rect());
    for (auto corner : {SkRRect::kUpperLeft_Corner, SkRRect::kUpperRight_Corner,
                        SkRRect::kLowerRight_Corner, SkRRect::kLowerLeft_Corner}) {
      add(rrect.radii(corner).fX);
      add(rrect.radii(corner).fY);
    }
    draw(4, paint, &rrect.rect());
  }
  // By its geometry, since the controls build their arrows' paths afresh each frame.
  void onDrawPath(const SkPath &path, const SkPaint &paint) override {
    add(static_cast<uint64_t>(path.getFillType()));
    for (const auto &point : path.points()) {
      add(point.fX);
      add(point.fY);
    }
    for (auto verb : path.verbs()) {
      add(static_cast<uint64_t>(verb));
    }
    auto bounds = path.getBounds();
    draw(5, paint, &bounds);
  }
  // By identity, since pictures are kept between frames.
  void onDrawImage2(const SkImage *image, SkScalar x, SkScalar y, const SkSamplingOptions &,
                    const SkPaint *paint) override {
    add(static_cast<uint64_t>(image->uniqueID()));
    add(x);
    add(y);
    auto area = SkRect::MakeXYWH(x, y, static_cast<float>(image->width()),
                                 static_cast<float>(image->height()));
    draw(6, paint ? *paint : SkPaint(), &area);
  }
  void onDrawImageRect2(const SkImage *image, const SkRect &source, const SkRect &area,
                        const SkSamplingOptions &, const SkPaint *paint,
                        SrcRectConstraint) override {
    add(static_cast<uint64_t>(image->uniqueID()));
    add(source);
    add(area);
    draw(7, paint ? *paint : SkPaint(), &area);
  }

  // By identity too: drawing::Text keeps what it has shaped, so the same text in the same font is
  // the same blob from frame to frame. Its bounds are conservative, covering every glyph's box.
  void onDrawTextBlob(const SkTextBlob *blob, SkScalar x, SkScalar y,
                      const SkPaint &paint) override {
    add(static_cast<uint64_t>(blob->uniqueID()));
    add(x);
    add(y);
    auto area = blob->bounds().makeOffset(x, y);
    draw(8, paint, &area);
  }

  void onDrawBehind(const SkPaint &) override { unknown(); }
  void onDrawDRRect(const SkRRect &, const SkRRect &, const SkPaint &) override { unknown(); }
  void onDrawArc(const SkRect &, SkScalar, SkScalar, bool, const SkPaint &) override { unknown(); }
  void onDrawRegion(const SkRegion &, const SkPaint &) override { unknown(); }
  void onDrawPatch(const SkPoint[12], const SkColor[4], const SkPoint[4], SkBlendMode,
                   const SkPaint &) override {
    unknown();
  }
  void onDrawPoints(PointMode, size_t, const SkPoint[], const SkPaint &) override { unknown(); }
  void onDrawImageLattice2(const SkImage *, const Lattice &, const SkRect &, SkFilterMode,
                           const SkPaint *) override {
    unknown();
  }
  void onDrawAtlas2(const SkImage *, const SkRSXform[], const SkRect[], const SkColor[], int,
                    SkBlendMode, const SkSamplingOptions &, const SkRect *,
                    const SkPaint *) override {
    unknown();
  }
  void onDrawVerticesObject(const SkVertices *, SkBlendMode, const SkPaint &) override {
    unknown();
  }
  void onDrawShadowRec(const SkPath &, const SkDrawShadowRec &) override { unknown(); }
  void onDrawDrawable(SkDrawable *, const SkMatrix *) override { unknown(); }
  void onDrawPicture(const SkPicture *, const SkMatrix *, const SkPaint *) override { unknown(); }
  void onDrawEdgeAAQuad(const SkRect &, const SkPoint[4], QuadAAFlags, const SkColor4f &,
                        SkBlendMode) override {
    unknown();
  }
  void onDrawEdgeAAImageSet2(const ImageSetEntry[], int, const SkPoint[], const SkMatrix[],
                             const SkSamplingOptions &, const SkPaint *,
                             SrcRectConstraint) override {
    unknown();
  }
  // The matrix and clip change rarely between operations, so they are hashed again only then.
  void willRestore() override { placed_ = false; }
  void didConcat44(const SkM44 &) override { placed_ = false; }
  void didSetM44(const SkM44 &) override { placed_ = false; }
  void didTranslate(SkScalar, SkScalar) override { placed_ = false; }
  void didScale(SkScalar, SkScalar) override { placed_ = false; }
  void onClipRect(const SkRect &rect, SkClipOp op, ClipEdgeStyle style) override {
    placed_ = false;
    SkNoDrawCanvas::onClipRect(rect, op, style);
  }
  void onResetClip() override {
    placed_ = false;
    SkNoDrawCanvas::onResetClip();
  }
  // Only rectangles are clips the device clip's bounds describe.
  void onClipRRect(const SkRRect &rrect, SkClipOp op, ClipEdgeStyle style) override {
    placed_ = false;
    piece_.comparable = false;
    SkNoDrawCanvas::onClipRRect(rrect, op, style);
  }
  void onClipPath(const SkPath &path, SkClipOp op, ClipEdgeStyle style) override {
    placed_ = false;
    piece_.comparable = false;
    SkNoDrawCanvas::onClipPath(path, op, style);
  }
  void onClipShader(sk_sp<SkShader> shader, SkClipOp op) override {
    placed_ = false;
    piece_.comparable = false;
    SkNoDrawCanvas::onClipShader(std::move(shader), op);
  }
  void onClipRegion(const SkRegion &region, SkClipOp op) override {
    placed_ = false;
    piece_.comparable = false;
    SkNoDrawCanvas::onClipRegion(region, op);
  }

private:
  static constexpr uint64_t kSeed = 0xcbf29ce484222325;

  void add(uint64_t value) {
    piece_.hash = (piece_.hash ^ value) * 0x100000001b3;
    piece_.hash ^= piece_.hash >> 29;
  }
  void add(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    add(static_cast<uint64_t>(bits));
  }
  void add(const SkRect &rect) {
    add(rect.fLeft);
    add(rect.fTop);
    add(rect.fRight);
    add(rect.fBottom);
  }
  // An operation of kind `op` with `paint`, covering `area` before the matrix, or the whole clip.
  void draw(uint64_t op, const SkPaint &paint, const SkRect *area) {
    add(op);
    // The matrix and clip, hashed when they changed since the last operation in the piece. Each
    // change is hashed where it happened, which is all a piece's hash needs.
    if (!placed_) {
      placed_ = true;
      matrix_ = getTotalMatrix();
      clip_ = getDeviceClipBounds();
      for (int index = 0; index < 9; ++index) {
        add(matrix_[index]);
      }
      for (auto edge : {clip_.fLeft, clip_.fTop, clip_.fRight, clip_.fBottom}) {
        add(static_cast<uint64_t>(static_cast<uint32_t>(edge)));
      }
    }
    const auto &matrix = matrix_;
    const auto &clip = clip_;
    auto color = paint.getColor4f();
    for (auto channel : {color.fR, color.fG, color.fB, color.fA}) {
      add(channel);
    }
    add(static_cast<uint64_t>(paint.getStyle()));
    add(paint.getStrokeWidth());
    add(paint.getStrokeMiter());
    add(static_cast<uint64_t>(paint.getStrokeCap()));
    add(static_cast<uint64_t>(paint.getStrokeJoin()));
    add(static_cast<uint64_t>(paint.isAntiAlias()) | static_cast<uint64_t>(paint.isDither()) << 1);
    auto mode = paint.asBlendMode();
    add(mode ? static_cast<uint64_t>(*mode) + 1 : 0);
    if (!mode || paint.getShader() || paint.getColorFilter() || paint.getImageFilter() ||
        paint.getMaskFilter() || paint.getPathEffect()) {
      piece_.comparable = false;
    }
    auto covered = clip;
    if (area && paint.canComputeFastBounds()) {
      SkRect storage;
      covered =
          matrix.mapRect(paint.computeFastBounds(*area, &storage)).roundOut().makeOutset(1, 1);
      if (!covered.intersect(clip)) {
        covered.setEmpty();
      }
    }
    piece_.bounds.join(covered);
  }
  void unknown() {
    piece_.comparable = false;
    piece_.bounds.join(getDeviceClipBounds());
  }

  Piece piece_;
  bool placed_ = false;
  SkMatrix matrix_;
  SkIRect clip_ = SkIRect::MakeEmpty();
};
} // namespace

SkRegion Damage::changed(const Tree &tree, Faces &faces, const Pictures &pictures,
                         const Colors &colors, int width, int height, const Decorate &decorate) {
  pending_.clear();
  pendingWidth_ = width;
  pendingHeight_ = height;
  pendingScale_ = faces.scale();
  auto whole = SkIRect::MakeWH(width, height);
  float scale = static_cast<float>(faces.scale()) / window::kUnitScale;
  if (width <= 0 || height <= 0 || scale <= 0) {
    return SkRegion(whole);
  }

  // Each piece as paint draws it, from a fresh save, with what it draws in logical units scaled.
  Fingerprint canvas(width, height);
  Painter painter(canvas, faces, pictures, colors);
  auto piece = [&](const Id &id, bool scaled, const auto &draw) {
    canvas.begin();
    {
      SkAutoCanvasRestore restore(&canvas, true);
      if (scaled) {
        canvas.scale(scale, scale);
      }
      draw();
    }
    const auto &drawn = canvas.end();
    pending_[id] = {drawn.hash, drawn.bounds, drawn.comparable};
  };
  // A slash starts no node's path, so these names are no node's.
  piece("/background", false,
        [&] { canvas.clear(SkColorSetA(drawing::opaque(colors.face), colors.faceOpacity)); });
  const auto &root = tree.root();
  if (root.element.control) {
    piece("/padding", true, [&] { root.element.control->paintPadding(painter, tree, root); });
  }
  // Each node alone, in the palette paint draws it in: its own, or the nearest it is within.
  auto visit = [&](auto &&self, const Node &node, Painter &with) -> void {
    piece(node.id, true, [&] {
      with.alone_ = &node;
      with.node(tree, node);
    });
    with.alone_ = nullptr;
    auto own = node.element.control ? node.element.control->palette(with.colors) : std::nullopt;
    std::optional<Painter> inner;
    if (own) {
      inner.emplace(canvas, faces, pictures, *own);
    }
    for (const auto &child : node.children) {
      self(self, child, inner ? *inner : with);
    }
  };
  visit(visit, root, painter);
  if (const auto *open = tree.overlay().empty() ? nullptr : tree.find(tree.overlay());
      open && open->element.control && !tree.overlayHosted()) {
    piece("/overlay", true, [&] { open->element.control->paintOverlay(painter, tree, *open); });
  }
  piece("/outline", true, [&] { outline(canvas, width, height, scale, colors); });
  if (decorate) {
    piece("/decoration", false, [&] { decorate(canvas); });
  }

  if (shown_.empty() || width != width_ || height != height_ || pendingScale_ != scale_) {
    return SkRegion(whole);
  }
  SkRegion result;
  auto mark = [&](const SkIRect &area) { result.op(area, SkRegion::kUnion_Op); };
  for (const auto &[id, now] : pending_) {
    auto before = shown_.find(id);
    if (before == shown_.end()) {
      mark(now.bounds);
      continue;
    }
    const auto &was = before->second;
    if (!now.comparable || !was.comparable || now.fingerprint != was.fingerprint ||
        now.bounds != was.bounds) {
      mark(now.bounds);
      mark(was.bounds);
    }
  }
  for (const auto &[id, was] : shown_) {
    if (!pending_.contains(id)) {
      mark(was.bounds);
    }
  }
  result.op(whole, SkRegion::kIntersect_Op);
  return result;
}

SkRegion Damage::stale(const SkRegion &changed, uint32_t age) const {
  auto whole = SkIRect::MakeWH(pendingWidth_, pendingHeight_);
  if (age == 0 || age - 1 > history_.size() || pendingWidth_ != width_ ||
      pendingHeight_ != height_ || pendingScale_ != scale_) {
    return SkRegion(whole);
  }
  auto result = changed;
  for (size_t index = 0; index + 1 < age; ++index) {
    result.op(history_[index], SkRegion::kUnion_Op);
  }
  return result;
}

void Damage::presented(SkRegion changed) {
  if (pendingWidth_ != width_ || pendingHeight_ != height_ || pendingScale_ != scale_) {
    history_.clear();
  }
  shown_ = std::move(pending_);
  pending_.clear();
  width_ = pendingWidth_;
  height_ = pendingHeight_;
  scale_ = pendingScale_;
  history_.push_front(std::move(changed));
  if (history_.size() > kHistory) {
    history_.pop_back();
  }
}

void Damage::reset() {
  shown_.clear();
  pending_.clear();
  history_.clear();
  width_ = height_ = 0;
  scale_ = 0;
}

// Tooltip text wraps to keep a tooltip at most this wide, in logical units, borders included.
constexpr float kTooltipWidth = 320;
Rect tooltipSize(std::string_view text, Faces &faces) {
  auto measure = [&](std::string_view line) { return faces.measure(line); };
  float width = 0;
  auto lines = wrapLines(text, kTooltipWidth - 12, measure);
  for (auto line : lines) {
    width = std::max(width, measure(line));
  }
  auto &metrics = faces.text().metrics();
  float line =
      std::ceil(float(metrics.ascent + metrics.descent) * window::kUnitScale / faces.scale()) + 4;
  return {0, 0, std::ceil(width) + 12, static_cast<float>(lines.size()) * line + 8};
}
void paintTooltip(SkCanvas &canvas, std::string_view text, Rect area, Faces &faces,
                  const Colors &colors) {
  SkAutoCanvasRestore restore(&canvas, true);
  float scale = float(faces.scale()) / window::kUnitScale;
  canvas.clear(drawing::opaque(colors.window));
  canvas.scale(scale, scale);
  // A flat palette's shadow is its field color, which would not show around a tooltip filled with
  // it.
  auto edge = colors.flat ? colors.latched : colors.shadow;
  ring(canvas, area, edge, edge);
  canvas.clipRect(rect(inset(area, 1)));
  Writer writer{canvas, faces.text(), faces, colors, scale};
  auto &metrics = faces.text().metrics();
  float line = std::ceil(float(metrics.ascent + metrics.descent) / scale) + 4;
  float top = area.y + 4;
  // Wrapped as tooltipSize wrapped it: at its width, which no line it made is wider than.
  for (auto row : wrapLines(text, std::min(area.width, kTooltipWidth) - 12,
                            [&](std::string_view part) { return faces.measure(part); })) {
    writer.draw(row, area.x + 6, top, line, colors.text);
    top += line;
  }
}
Rect inPlaceTipCorner(const Tip &tip) {
  return {std::floor(tip.anchor.x - kInPlaceInset), std::floor(tip.anchor.y), 0, 0};
}
Rect inPlaceTipSize(const Tip &tip, Faces &faces) {
  auto scale = float(faces.scale()) / window::kUnitScale;
  auto width = faceFor(faces, tip.style).measure(tip.text) / scale;
  auto corner = inPlaceTipCorner(tip);
  // From the popup's left edge, past the text, to an inset beyond it, as tall as the line.
  auto right = tip.anchor.x + width + kInPlaceInset;
  auto bottom = tip.anchor.y + tip.anchor.height;
  return {0, 0, std::ceil(right - corner.x), std::ceil(bottom - corner.y)};
}
void paintInPlaceTip(SkCanvas &canvas, const Tip &tip, Rect area, Faces &faces,
                     const Colors &colors) {
  SkAutoCanvasRestore restore(&canvas, true);
  float scale = float(faces.scale()) / window::kUnitScale;
  canvas.clear(drawing::opaque(colors.window));
  canvas.scale(scale, scale);
  auto edge = colors.flat ? colors.latched : colors.shadow;
  ring(canvas, area, edge, edge);
  canvas.clipRect(rect(inset(area, 1)));
  // Where it was drawn, relative to where the popup was asked to go.
  auto corner = inPlaceTipCorner(tip);
  Writer writer{canvas, faceFor(faces, tip.style), faces, colors, scale};
  writer.draw(tip.text, area.x + tip.anchor.x - corner.x, area.y + tip.anchor.y - corner.y,
              tip.anchor.height, colors.text);
}
} // namespace desktop::ui
