#include "drawing.h"
#include "include/core/SkSurface.h"

namespace desktop::demo {
bool paintRaster(SkiaScene &scene, const drawing::Raster &target, const Drawing &drawing,
                 window::Rectangle &moving, bool paths) {
  auto surface = drawing::wrapRaster(target);
  return surface &&
         scene.paint(*surface->getCanvas(), drawing, target.width, target.height, moving, paths);
}
} // namespace desktop::demo
