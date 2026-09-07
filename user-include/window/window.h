/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Drawing into a window
 *   Desktop Window Library
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/vmar.h>
#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <memory>
#include <vector>
#include <window/geometry.h>

// The client half of services/compositor/window.capnp: opening the compositor, making a window,
// holding memory to draw into, and saying what changed in it.
//
// libwindow.so, which a program that draws links. The interface it speaks is inside that object, so
// a client needs the generated schema only if it means to speak it directly.
namespace desktop::window {

// What a window is told about the keyboard and the pointer. The same set
// services/compositor/window.capnp carries, named again so that a program drawing into a window
// does not have to have the generated schema -- the arrangement every other library here has.
enum class Input {
  kKey,
  kMotion,
  kButton,
  kScroll,
  kEnter,
  kLeave,
  kFocused,
  kUnfocused,

  // Somebody pressed close on the frame the compositor draws around this window. The window is
  // gone by the time this is read and every call on it fails from here; what it buys is shutting
  // down knowing why rather than finding out from an error.
  kClose,
};

// One of them, in this window's own logical units.
//
// `key` and `button` are the ordinals of the enums drivers/keyboard.capnp and drivers/pointer.capnp
// declare, carried as numbers for the reason above. A program that already has those schemas casts
// them back; one that does not can still tell a press from a release.
struct Event {
  Input kind = Input::kMotion;
  int32_t x = 0;
  int32_t y = 0;
  uint16_t key = 0;
  uint8_t keyAction = 0;
  uint16_t button = 0;
  uint8_t buttonAction = 0;
  int32_t scrollVertical = 0;
  int32_t scrollHorizontal = 0;
};

// What the compositor said this window is. Logical units and a scale, never pixels -- how big a
// window is and how many pixels it is made of are two different questions.
struct Configuration {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t scale = kUnitScale;
  uint32_t generation = 0;

  uint32_t pixelWidth() const { return pixelsFor(width, scale); }
  uint32_t pixelHeight() const { return pixelsFor(height, scale); }
};

// The memory this window draws into, mapped and the size the configuration asks for.
struct Surface {
  uint32_t *pixels = nullptr;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0; // bytes between rows

  bool valid() const { return pixels != nullptr; }

  uint32_t *rowAt(uint32_t y) const {
    return reinterpret_cast<uint32_t *>(reinterpret_cast<unsigned char *>(pixels) +
                                        static_cast<size_t>(y) * stride);
  }
};

// One window.
//
// **One buffer.** This keeps the frame it drew and draws into it again, which is what a program
// that changes a little of its picture at a time wants and is what the console had when it owned
// the framebuffer. What it gives up is that the compositor may be reading while it writes; what it
// saves is copying the last frame forward every time one character changed. A program that wants
// two buffers and no tearing speaks the schema directly -- commit's answer names what it may draw
// into next, and that is the whole of what double buffering needs.
class Export Window {
public:
  explicit Window(base::Executor &executor);
  ~Window();

  // Lets go of the compositor: the window is destroyed, which is what closing its channel means.
  //
  // Every call still outstanding is answered as a failure, but not here -- stopping a transport
  // queues its waiters rather than resuming them, so they are resumed by the next Executor::run.
  // Everything those coroutines name has to still exist then, which is why this is two calls and
  // not one: stop, run the executor once more so those come back, then close.
  void stop();
  void close();

  Window(const Window &) = delete;
  Window &operator=(const Window &) = delete;

  // Opens the compositor, makes a window, and takes its first configuration and a buffer to match.
  base::Async<bool> open(const char *title);

  bool valid() const { return surface_.valid(); }
  const Configuration &configuration() const { return configuration_; }
  const Surface &surface() const { return surface_; }

  // Shows what has been drawn, saying which of the buffer's pixels changed. Answered when it has
  // reached the screen, which is also the cue to draw the next frame.
  base::Async<bool> commit(const Rectangle *damage, size_t count);

  // Pending until the compositor says this window is a different size or density, and then takes a
  // buffer to match. False when the compositor has gone.
  base::Async<bool> reconfigured();

  // What has happened to this window since it last asked. Pending while nothing has, so a caller
  // loops on it rather than polling. `into` is cleared first, and is empty only on failure.
  base::Async<bool> input(std::vector<Event> &into);

private:
  // A buffer of the configuration's pixel size, and the old one on its way back.
  base::Async<bool> take();

  // Memory this has finished with and the compositor has not. It refuses to take back the buffer
  // on the screen, so a retired one goes back at the next attempt rather than at the first.
  struct Retired {
    uint32_t buffer = 0;
    base::Pageset pages;
    base::Vmar mapping;
  };

  base::Async<bool> retire();

  struct State;

  base::Executor &executor_;
  std::unique_ptr<State> state_;

  Configuration configuration_;
  Surface surface_;
  base::Pageset pages_;
  base::Vmar mapping_;
  uint32_t buffer_ = 0;
  std::vector<Retired> retired_;
};
} // namespace desktop::window
