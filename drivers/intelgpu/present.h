/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Presenting clients' buffers on the panel
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "engine.h"

#include <base/async.h>
#include <base/system/systemcall.h>
#include <cstdint>
#include <functional>
#include <memory>

namespace desktop::intel_gpu {

// What the GPU service's presenting needs of the display: the panel's plane showing a client's
// buffer, and letting go of a context's buffers. See README.md#presenting-from-the-gpu.
class Presenting {
public:
  // A client's buffer, mapped into the GGTT or through a display page table, as the plane scans it
  // out. `keep` holds its memory and mapping for as long as the plane may read them; `owner` names
  // the context that presented it, which Output.showing reports.
  struct Image {
    Surface surface;
    std::shared_ptr<void> keep;
    const void *owner = nullptr;
  };

  // The panel's mode, which an image must fill.
  virtual uint32_t width() const = 0;
  virtual uint32_t height() const = 0;

  // Flips to `image` from the next frame, once any flip in flight has landed, and returns once it
  // is written. `done` runs once the plane scans it out. While the machine is suspended to idle it
  // is kept instead, and `done` runs once waking lights the panel with it, or once something
  // replaces it first. kNotReady while the panel is blanked or could not be lit, and kNoCall where
  // the display shows nothing of the GPU's.
  virtual base::Async<SystemCallError> present(Image image, std::function<void()> done) = 0;

  // Returns once nothing of `owner`'s is shown or on its way, flipping back to the panel's own
  // surface first if something is. Always true.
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
