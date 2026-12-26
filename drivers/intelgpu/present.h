/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Presenting clients' buffers on the display
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "plan.h"

#include <base/async.h>
#include <base/system/systemcall.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace desktop::intel_gpu {

// What the GPU service's presenting needs of the display: an output's plane showing a client's
// buffer, and letting go of a context's buffers. See README.md#presenting-from-the-gpu.
class Presenting {
public:
  // A picture's size in pixels: an output's mode, or zero by zero while it is not lit.
  struct Size {
    uint32_t width = 0;
    uint32_t height = 0;
    bool operator==(const Size &) const = default;
  };

  // A client's buffer, mapped into the GGTT or through a display page table, as the plane scans it
  // out, which must be the output's size. `keep` holds its memory and mapping for as long as the
  // plane may read them; `owner` names the context that presented it, which Output.showing reports.
  struct Image {
    Surface surface;
    Size size;
    std::shared_ptr<void> keep;
    const void *owner = nullptr;
  };

  // Output `output`'s size, or nothing where the display has no such output.
  virtual std::optional<Size> size(uint32_t output) const = 0;

  // Flips output `output` to `image` from the next frame, once any flip of it in flight has landed,
  // and returns once it is written. `done` runs once the plane scans it out. While the machine is
  // suspended to idle it is kept instead, and `done` runs once waking lights the output with it, or
  // once something replaces it first. kNotReady while the output is blanked, is not lit, or
  // is no longer the image's size, and kNoCall where the display shows nothing of the GPU's.
  virtual base::Async<SystemCallError> present(uint32_t output, Image image,
                                               std::function<void()> done) = 0;

  // Returns once nothing of `owner`'s is shown or on its way, flipping each output that shows
  // something of it back to its own surface first. Always true.
  virtual base::Async<bool> release(const void *owner) = 0;

  // Enables the display's interrupts, which the GPU's carries once its own are running, and
  // answers whether it did. Before then, and where this answers false, the display polls.
  virtual bool takeInterrupts() { return false; }

  // Reads and acknowledges what the display raised, from the GPU's interrupt handler with its
  // master off. Called only after takeInterrupts answered true.
  virtual void displayInterrupt() {}

protected:
  ~Presenting() = default;
};
} // namespace desktop::intel_gpu
