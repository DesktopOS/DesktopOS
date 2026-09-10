#include "drawing.h"
#include "include/core/SkSurface.h"

namespace desktop::demo {
bool paintRaster(SkiaScene &scene, const font::Target &target, const Drawing &drawing,
                 window::Rectangle &moving, bool paths) {
  auto surface = SkSurfaces::WrapPixels(
      SkImageInfo::Make(target.width, target.height, kBGRA_8888_SkColorType, kOpaque_SkAlphaType),
      target.pixels, target.stride);
  return surface &&
         scene.paint(*surface->getCanvas(), drawing, target.width, target.height, moving, paths);
}
} // namespace desktop::demo
