/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU display
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"
#include "waiters.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <cstdint>
#include <display.rpc.h>
#include <functional>
#include <gpu.rpc.h>
#include <memory>
#include <optional>
#include <vector>

namespace desktop::amdgpu {

// What the first pipe scans out, as firmware left it: a linear 32-bit surface at a GPU address in
// the frame buffer. The mode, one pipe and one format stay as firmware set them; see
// drivers/presentation-proposal.md.
struct Scanout {
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t pitch = 0; // In pixels.
  uint64_t address = 0;

  // The first pipe's surface, if it is one this driver can show: linear, 32-bit ARGB, and its
  // rows inside the frame buffer that starts at GPU `base` and is `size` bytes long.
  static std::optional<Scanout> read(const Mmio &mmio, uint64_t base, uint64_t size,
                                     const char *&reason);

  size_t bytes() const { return size_t{pitch} * height * 4; }
};

// What the first pipe shows: the CPU surface Display draws into, or a buffer a client presented.
// One flip is in flight at a time. It is written, the pipe takes it at the next vertical sync, and
// it completes when the flip interrupt arrives, which calls flipped(). A buffer the pipe has
// flipped away from is no longer read. See drivers/presentation-proposal.md.
class Presenter {
public:
  // The pipe starts showing `mode`'s surface, which is the CPU surface.
  Presenter(base::Executor &executor, const Mmio &mmio, Scanout mode);

  const Scanout &mode() const { return mode_; }

  // While blanked, presenting is refused; Display.blank sets it.
  bool blanked() const { return blanked_; }
  void setBlanked(bool blanked) { blanked_ = blanked; }

  // Flips to `address` once any flip in flight has completed, and returns once it is written.
  // `done` runs when it completes. `owner` names whose buffer it is, for release(). Always true.
  base::Async<bool> show(uint64_t address, const void *owner, std::function<void()> done);

  // Flips back to the CPU surface unless it is shown or on its way. Always true.
  base::Async<bool> showSurface();

  // Returns once nothing of `owner`'s between GPU addresses `begin` and `end` is shown or on its
  // way, flipping back to the CPU surface first if something is. Always true.
  base::Async<bool> release(const void *owner, uint64_t begin = 0, uint64_t end = UINT64_MAX);

  // The flip interrupt arrived: the flip in flight, if any, has completed.
  void flipped();

private:
  struct Flip {
    uint64_t address;
    const void *owner;
    std::function<void()> done;
  };

  bool holds(const void *owner, uint64_t begin, uint64_t end) const;
  base::Task watch(uint64_t generation);

  base::Executor &executor_;
  const Mmio &mmio_;
  Scanout mode_;
  uint64_t shown_;
  const void *shownOwner_ = nullptr;
  std::optional<Flip> pending_;
  uint64_t flips_ = 0;
  bool blanked_ = false;
  Waiters settled_;
};

// Display for the panel firmware lit. CPU drawing goes to a RAM pageset and flush copies it into
// the scanout, as FirmwareFb does, flipping back to it if a client's buffer is shown; blank stops
// the pipe fetching. The GPU is reached through accelerator, which hands callers to `gpu`.
class DisplayService final : public rpc::Display::Service {
public:
  // `scanout` is the CPU's write-combining view of the surface `presenter` starts showing.
  DisplayService(base::Executor &executor, const Mmio &mmio, Presenter &presenter,
                 volatile uint8_t *scanout, rpc::Gpu::Service &gpu);

  base::rpc::Handled mode(ModeContext context) override;
  base::rpc::Handled frame(FrameContext context) override;
  base::rpc::Handled flush(FlushContext context) override;
  base::rpc::Handled watch(WatchContext context) override;
  base::rpc::Handled accelerator(AcceleratorContext context) override;
  base::rpc::Handled blank(BlankContext context) override;

private:
  template <typename Context> void answer(Context &context) const;
  void copy(uint32_t x, uint32_t y, uint32_t width, uint32_t height);

  base::Executor &executor_;
  const Mmio &mmio_;
  Presenter &presenter_;
  Scanout mode_;
  volatile uint8_t *scanout_;
  rpc::Gpu::Service &gpu_;
  base::Pageset frame_;
  base::Vmar frameMapping_;
  uint32_t *pixels_ = nullptr;
  size_t frameSize_ = 0;
  bool blanked_ = false;
  std::vector<WatchContext> watchers_;
  std::vector<std::unique_ptr<rpc::Gpu::Server>> accelerators_;
};
} // namespace desktop::amdgpu
