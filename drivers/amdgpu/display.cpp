/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU display
 *   Desktop Drivers
 **********************************************************/
#include "display.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace desktop::amdgpu {
namespace {
constexpr size_t kPageSize = 4096;

// How long hubp1_set_blank waits for the pipe's outstanding requests to drain.
constexpr auto kBlankDrain = std::chrono::microseconds(200);

// The writes are complete, and the caller may reuse its source, once they leave the processor's
// write-combining buffers.
void completeWrites() { asm volatile("sfence" ::: "memory"); }
} // namespace

std::optional<Scanout> Scanout::read(const Mmio &mmio, uint64_t base, uint64_t size,
                                     const char *&reason) {
  auto viewport = mmio.read(kHubp0PriViewportDimension);
  Scanout found;
  found.width = viewport & kViewportWidthMask;
  found.height = (viewport & kViewportHeightMask) >> kViewportHeightShift;
  // The pitch as firmware wrote it: 0x780 for its 1920-pixel rows, which the firmware handoff
  // reports as 7680 bytes. Taking it as the pitch less one, as amdgpu's hubp1_program_size writes
  // it (0x77f for its own 1920-pixel buffers in the laptop trace), sheared every row by a pixel.
  found.pitch = mmio.read(kHubp0SurfacePitch) & kSurfacePitchMask;
  found.address =
      (uint64_t{mmio.read(kHubp0SurfaceAddressHigh)} << 32) | mmio.read(kHubp0SurfaceAddress);

  if (!found.width || !found.height || (found.pitch < found.width)) {
    reason = "the first pipe has no surface";
  } else if ((mmio.read(kHubp0SurfaceConfig) & kSurfacePixelFormatMask) != kSurfaceFormatArgb8888) {
    reason = "the first pipe's surface is not 32-bit ARGB";
  } else if (mmio.read(kHubp0TilingConfig) & kTilingSwModeMask) {
    reason = "the first pipe's surface is tiled";
  } else if ((found.address < base) || (found.address - base > size) ||
             (found.bytes() > size - (found.address - base))) {
    reason = "the first pipe's surface is outside the frame buffer";
  } else {
    return found;
  }
  return std::nullopt;
}

DisplayService::DisplayService(base::Executor &executor, const Mmio &mmio, Scanout mode,
                               volatile uint8_t *scanout, rpc::Gpu::Service &gpu)
    : executor_(executor), mmio_(mmio), mode_(mode), scanout_(scanout), gpu_(gpu) {
  frameSize_ = (size_t{mode_.width} * mode_.height * 4 + kPageSize - 1) & ~(kPageSize - 1);
  frame_ = base::PagesetRef::create(frameSize_);
  frame_.alloc(0, frameSize_);
  frameMapping_ = base::Vmar::reserve(kCurrentAddressSpace, frameSize_);
  pixels_ = reinterpret_cast<uint32_t *>(
      frameMapping_.map(frame_, frameSize_, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                        0, frameMapping_.start()));

  // What firmware left on the screen becomes the first frame, so nothing changes until a caller
  // draws.
  for (uint32_t row = 0; row < mode_.height; ++row) {
    auto *from = reinterpret_cast<const volatile uint32_t *>(scanout_) + size_t{row} * mode_.pitch;
    for (uint32_t column = 0; column < mode_.width; ++column) {
      pixels_[size_t{row} * mode_.width + column] = from[column] & 0xffffff;
    }
  }
}

template <typename Context> void DisplayService::answer(Context &context) const {
  context.results().setWidth(mode_.width);
  context.results().setHeight(mode_.height);
  context.results().setStride(mode_.width * 4);
  context.results().setGeneration(1);
  context.reply();
}

base::rpc::Handled DisplayService::mode(ModeContext context) {
  answer(context);
  co_return;
}

base::rpc::Handled DisplayService::frame(FrameContext context) {
  auto pages =
      frame_.duplicate(PagesetRights::kTransfer | PagesetRights::kRead | PagesetRights::kWrite |
                       PagesetRights::kDuplicate | PagesetRights::kObserve);
  context.handles.pages = pages.release();
  context.results().setSize(frameSize_);
  context.reply();
  co_return;
}

// Copies the clipped rectangle into the scanout. The top byte is written as zero, as FirmwareFb
// writes it, so the pipe's alpha never depends on what a caller left there.
void DisplayService::copy(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  if ((x >= mode_.width) || (y >= mode_.height)) {
    return;
  }
  width = std::min(width, mode_.width - x);
  height = std::min(height, mode_.height - y);
  for (uint32_t row = y; row < y + height; ++row) {
    auto *to = reinterpret_cast<volatile uint32_t *>(scanout_) + size_t{row} * mode_.pitch + x;
    const auto *from = pixels_ + size_t{row} * mode_.width + x;
    for (uint32_t column = 0; column < width; ++column) {
      to[column] = from[column] & 0xffffff;
    }
  }
  completeWrites();
}

// The copy is made even while blanked: the pipe is not reading the scanout then, and unblanking
// shows it as it is.
base::rpc::Handled DisplayService::flush(FlushContext context) {
  auto rectangle = context.params();
  copy(rectangle.getX(), rectangle.getY(), rectangle.getWidth(), rectangle.getHeight());
  context.reply();
  co_return;
}

base::rpc::Handled DisplayService::watch(WatchContext context) {
  if (context.params().getSince() != 1) {
    answer(context);
  } else {
    watchers_.push_back(std::move(context));
  }
  co_return;
}

base::rpc::Handled DisplayService::accelerator(AcceleratorContext context) {
  std::erase_if(accelerators_, [](const auto &server) { return server->finished(); });
  auto pair = base::Channel::create();
  auto server = std::make_unique<rpc::Gpu::Server>(executor_, pair.first.handle(), gpu_);
  server->start();
  (void)pair.first.release();
  accelerators_.push_back(std::move(server));
  context.handles.gpu = pair.second.release();
  context.reply();
  co_return;
}

// hubp1_set_blank: the pipe stops fetching, and outstanding requests are given a moment to drain.
// The panel shows black while firmware's timing keeps running; the backlight stays on.
base::rpc::Handled DisplayService::blank(BlankContext context) {
  auto blanked = context.params().getBlanked();
  if (blanked != blanked_) {
    blanked_ = blanked;
    mmio_.modify(kHubp0Cntl, kHubpBlankEnable | kHubpTtuDisable,
                 blanked ? (kHubpBlankEnable | kHubpTtuDisable) : 0);
    if (blanked) {
      auto deadline = std::chrono::steady_clock::now() + kBlankDrain;
      while (!(mmio_.read(kHubp0Cntl) & kHubpNoOutstandingRequest) &&
             (std::chrono::steady_clock::now() < deadline)) {
      }
    }
  }
  context.reply();
  co_return;
}
} // namespace desktop::amdgpu
