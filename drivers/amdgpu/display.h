/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU display
 *   Desktop Drivers
 **********************************************************/
#pragma once
#include "registers.h"

#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <display.rpc.h>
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

// Display for the panel firmware lit. CPU drawing goes to a RAM pageset and flush copies it into
// the scanout, as FirmwareFb does; blank stops the pipe fetching. The GPU is reached through
// accelerator, which hands callers to `gpu`.
class DisplayService final : public rpc::Display::Service {
public:
  // `scanout` is the CPU's write-combining view of the surface `mode` describes.
  DisplayService(base::Executor &executor, const Mmio &mmio, Scanout mode,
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
