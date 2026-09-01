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
#include <memory>
#include <vector>
#include <window/geometry.h>

// The client half of services/compositor/window.capnp: opening the compositor, making a window,
// holding memory to draw into, and saying what changed in it.
//
// A source list rather than a library, for the reason library/base-files is one: the schema it
// speaks is generated per program, so it is compiled into each program that draws.
namespace desktop::window {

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
class Window {
public:
  explicit Window(base::Executor &executor);
  ~Window();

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
