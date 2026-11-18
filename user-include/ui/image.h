#pragma once
#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"
#include <string>
#include <ui/controls.h>

// Pictures an application has in hand, as a decoded file is, rather than the framework's own icons.
// Separate from controls.h, which names no Skia type. See library/ui/README.md#images.
namespace desktop::ui {

// How large a picture may be drawn: at most one of its pixels to a logical unit, so it looks the
// size it would on a display at the unit scale, or to a device pixel, so it shows exactly the
// pixels it has; or as large as the room allows, larger than its pixels where there is more room
// than they fill, as a preview a person has resized does, though its content length is still a
// pixel to a device pixel.
enum class ImageSize : uint8_t { Unit, Pixel, Fit };

// A picture drawn as large as the room it is given allows, keeping its proportions and centered in
// it, but at no more than `size` allows, so a small one is not blown up unless it is to fit; or
// nothing while it is null. Its content length is that largest size in logical units, so it fills
// only when declared to, and shrinks to fit when it must. `name` says what it shows, for an
// accessibility provider, which sees an icon that does nothing.
Export Element image(std::string key, sk_sp<SkImage> picture, std::string name,
                     ImageSize size = ImageSize::Unit);

} // namespace desktop::ui
