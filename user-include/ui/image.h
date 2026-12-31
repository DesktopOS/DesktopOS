#pragma once
#include "include/core/SkImage.h"
#include "include/core/SkRefCnt.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <ui/controls.h>
#include <window/geometry.h>

// As <base/channel.h> declares it, which needs the system's headers; the tests built for the build
// machine include this without them.
namespace desktop::base {
template <typename Ref> class Owned;
class ChannelRef;
using Channel = Owned<ChannelRef>;
} // namespace desktop::base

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

// What a table's row shows of the file it stands for (TableRow::thumbnail).
struct Thumbnail {
  sk_sp<SkImage> picture;
};

// A surface embedded, for another program to draw into, in the window of whichever host lays out
// the picture of the image() given it: for a popup's content, the popup's own host, not its
// owner's. The first time a host lays the picture out it embeds a surface in its window
// (window::Window::embed) and gives the surface's channel to `offer`, or an invalid channel where
// its window cannot embed one; then it places the surface beneath the picture wherever its layouts
// put that, and takes it off while none does. Laid out by another host later, it is embedded there
// and offered again. The compositor draws the surface beneath the window, so the host draws into
// translucent buffers while it holds one, and the picture is drawn until the owner says the other
// program's drawing `showing`, and from then on left out, its area transparent for the surface to
// show through and for what the window lays out over the picture to be drawn over it. See
// library/ui/README.md#images.
struct Embedded {
  // Called on the executor's thread, from the host's drawing, so it should start work rather than
  // wait for it.
  std::function<void(base::Channel channel)> offer;

  // The owner's: the other program has shown what it draws on the surface it was offered, so the
  // picture is left out. A host embedding a surface for it again clears it, as the new surface
  // shows nothing yet.
  bool showing = false;

  // The host's: the host it is embedded in and its surface there; where the last layout put the
  // picture, in the window's pixels, if it laid it out; and where the window last placed the
  // surface.
  uint64_t host = 0;
  uint32_t surface = 0;
  window::Rectangle area;
  bool arranged = false;
  window::Rectangle placed;
};

// As image(), with `embedded` placed beneath the picture where it is drawn.
Export Element image(std::string key, sk_sp<SkImage> picture, std::string name, ImageSize size,
                     std::shared_ptr<Embedded> embedded);

} // namespace desktop::ui
