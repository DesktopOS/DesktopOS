#pragma once
#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"
#include <string>
#include <ui/controls.h>

// Pictures an application has in hand, as a decoded file is, rather than the framework's own icons.
// Separate from controls.h, which names no Skia type. See library/ui/README.md#images.
namespace desktop::ui {

// A picture drawn as large as the room it is given allows, keeping its proportions and centered in
// it, but at no more than one of its pixels to a logical unit, so a small one is not blown up; or
// nothing while it is null. Its content length is its size in logical units, so it fills only when
// declared to, and shrinks to fit when it must. `name` says what it shows, for an accessibility
// provider, which sees an icon that does nothing.
Export Element image(std::string key, sk_sp<SkImage> picture, std::string name);

} // namespace desktop::ui
