#pragma once
#include "include/core/SkCanvas.h"
#include "include/core/SkImage.h"
#include "include/core/SkPath.h"
#include <cstdint>
#include <desktop/export.h>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace desktop::drawing {

// The colors a caller gives an icon's roles. A role the palette does not name keeps the color the
// icon was drawn in, so an empty palette draws every icon as its SVG shows it. Roles are declared
// by a set's manifest; see icons/README.md.
class Export Palette {
public:
  Palette &set(std::string_view role, SkColor color);
  std::optional<SkColor> find(std::string_view role) const;

private:
  std::vector<std::pair<std::string, SkColor>> colors_;
};

// A picture an icon is drawn from at one size in pixels: premultiplied BGRA, four bytes a pixel,
// row after row with nothing between, as Skia's kBGRA_8888_SkColorType lays them out. What an icon
// a program gives at run time is made of, such as a web application's, since only the build machine
// compiles SVG. See icons/README.md#pictures.
struct Picture {
  // At most kMaximumPicture pixels a side.
  static constexpr uint32_t kMaximumPicture = 256;

  uint32_t width = 0;
  uint32_t height = 0;
  std::span<const uint8_t> pixels;
};

// One icon, built from a bundle into Skia paths, or pictures, it owns: it does not borrow the
// bundle and can outlive the set it was found in. Cheap to copy, because SkPath and SkImage share
// their storage.
class Export Icon {
public:
  // In the icon's own units, which are its SVG's viewBox and logical units wherever a caller
  // draws one unscaled.
  SkSize size() const { return size_; }

  // The point the icon is positioned by -- a cursor's tip -- in the same units. The origin unless
  // the manifest says otherwise.
  SkPoint hotspot() const { return hotspot_; }

  // A rectangle the icon leaves for its caller to draw into -- a battery's level -- in the same
  // units. Empty for a name the icon does not declare. See icons/README.md.
  std::optional<SkRect> anchor(std::string_view name) const;

  // Draws in the icon's own units with its viewBox's corner at the canvas origin. The caller
  // translates and scales the canvas; nothing here clips to the icon's size. An icon made of
  // pictures draws the smallest at least as many pixels wide as it covers on the canvas's device,
  // or the largest, scaled to its size; a palette changes nothing in a picture.
  void draw(SkCanvas &canvas, const Palette &palette = {}) const;

  // This icon with its straight edges and lines on whole pixels when it is drawn at `scale` pixels
  // to a unit with its corner on a whole pixel, so they are sharp at a fractional scale. Lines of
  // one width stay one width, and what is symmetric stays symmetric. Its size, hotspot and anchors
  // move to match, the size to a whole number of pixels within one of the icon's own. An icon made
  // of pictures is returned as it is. With `pixels`, the size is that, a pixel or so from the
  // icon's own, so that icons drawn over one another keep the same middle. See
  // library/drawing/README.md#fitted-icons.
  Icon fitted(float scale, std::optional<SkISize> pixels = std::nullopt) const;

  // Draws in the middle of `cell`, fitted to the canvas's scale and placed on a whole pixel. How a
  // picture in a user interface is drawn: something that turns or glides, as the pointer does, uses
  // draw. Under a transform that is not one scale and a move, it is drawn unfitted.
  void drawIn(SkCanvas &canvas, SkRect cell, const Palette &palette = {}) const;

  // Everything the icon covers as one filled path, in the same units: each layer's fill or stroke
  // outline within its clip, unioned, or for an icon made of pictures its whole size. What a shadow
  // is cast from. It runs path operations on every call, so a caller that draws it repeatedly keeps
  // the result.
  SkPath silhouette() const;

private:
  friend class Icons;

  struct Layer {
    SkPath path;
    std::optional<SkPath> clip;
    SkPaint paint;
    std::string role; // empty for a color no role names
  };

  SkSize size_ = SkSize::MakeEmpty();
  SkPoint hotspot_ = {0, 0};
  std::vector<Layer> layers_;
  std::vector<std::pair<std::string, SkRect>> anchors_;

  // An icon is made of layers or of pictures, these narrowest first.
  std::vector<sk_sp<SkImage>> pictures_;
};

// A compiled set of icons: one file per set, produced from SVG by tools/mkicons.py. Everything in
// the file is checked when it is opened, so a set that opens draws.
class Export Icons {
public:
  // By the set's name under /Desktop/Icons, without the extension: "Cursors". Mapped read-only, so
  // the pages are the file's and shared by every process that opens it. Null, and logged, for a set
  // that is not installed or does not check -- a caller has to survive that the way it survives a
  // missing font.
  static std::unique_ptr<Icons> open(std::string_view name);

  // By the file's absolute path, as a bundle's own set, <bundle>/Icons.icons, is found. Null, and
  // logged, as open's.
  static std::unique_ptr<Icons> openPath(std::string_view path);

  // A copy of a bundle already in memory. Null when it does not check.
  static std::unique_ptr<Icons> copy(std::span<const uint8_t> bytes);

  // The bytes of a set holding one icon, `name`, `size` units, made of `pictures`, as a program's
  // icon given at run time is kept: each a different width, premultiplied, and at most
  // Picture::kMaximumPicture pixels a side. Empty when a picture is not, or `name` is empty.
  static std::vector<uint8_t> pictured(std::string_view name, SkSize size,
                                       std::span<const Picture> pictures);

  ~Icons();
  Icons(const Icons &) = delete;
  Icons &operator=(const Icons &) = delete;

  // Empty for a name the set does not hold.
  std::optional<Icon> find(std::string_view name) const;

  // The names the set holds, in byte order.
  size_t count() const { return count_; }
  std::string_view name(size_t index) const;

private:
  Icons() = default;
  bool check();

  std::span<const uint8_t> bytes_;
  std::vector<uint8_t> owned_;

  // What to unmap when the bytes are a mapping, rounded to whole pages by the kernel.
  void *mapping_ = nullptr;
  size_t mapped_ = 0;

  size_t count_ = 0;
};
} // namespace desktop::drawing
