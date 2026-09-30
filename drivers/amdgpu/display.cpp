/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD GPU display
 *   Desktop Drivers
 **********************************************************/
#include "display.h"

#include <algorithm>
#include <base/log.h>
#include <base/timer.h>
#include <chrono>
#include <cstring>
#include <drm-uapi/drm_fourcc.h>
#include <string>

namespace desktop::amdgpu {
namespace {
constexpr size_t kPageSize = 4096;

// How long hubp1_set_blank waits for the pipe's outstanding requests to drain.
constexpr auto kBlankDrain = std::chrono::microseconds(200);

// How long a flip may wait for its interrupt before the pipe's own state is believed instead:
// several frames at 60 Hz.
constexpr uint64_t kFlipWatchMicroseconds = 100000;

// The writes are complete, and the caller may reuse its source, once they leave the processor's
// write-combining buffers.
void completeWrites() { asm volatile("sfence" ::: "memory"); }

// How long optc1_lock waits for the timing generator to confirm its update lock.
constexpr auto kUpdateLockTimeout = std::chrono::microseconds(100);

// TILING_CONFIG's dimension type, 2D, which firmware's linear surface and amdgpu's tiled ones set.
constexpr uint32_t kTilingDimension2d = 0x00000080;

// The rows a 64K_S_X swath covers at 32 bits a pixel, as SWATH_HEIGHT's power of two: 8, the
// height of a 256-byte block, as amdgpu's request sizing chose for Hyprland's buffers.
constexpr uint32_t kTiledSwathHeight = 3;

// Underflows are logged each time up to this many, then once for each this many more.
constexpr uint64_t kUnderflowsLogged = 5;
constexpr uint64_t kUnderflowLogInterval = 600;

// The first pipe's registers from its surface configuration to its deadlines, which say how
// firmware set the pipe up.
constexpr uint32_t kHubpDumpFirst = 0x0559;
constexpr uint32_t kHubpDumpLast = 0x05cc;

uint32_t field(uint32_t value, unsigned shift, uint32_t mask) { return (value >> shift) & mask; }

void dumpHubp(const Mmio &mmio) {
  base::logInfo("The first pipe as firmware left it, from DCE register %x:", kHubpDumpFirst);
  std::string line;
  for (auto offset = kHubpDumpFirst; offset <= kHubpDumpLast; ++offset) {
    char word[12];
    snprintf(word, sizeof(word), " %08x", mmio.read(Register{Block::kDce, 2, offset, "HUBP0"}));
    line += word;
    if (((offset - kHubpDumpFirst) % 8 == 7) || (offset == kHubpDumpLast)) {
      base::logInfo("  %04x:%s", offset - ((offset - kHubpDumpFirst) % 8), line.c_str());
      line.clear();
    }
  }
}
} // namespace

TiledFormat::TiledFormat(uint32_t gbAddrConfig) {
  auto pipes = field(gbAddrConfig, kAddrNumPipesShift, 7);
  auto banks = field(gbAddrConfig, kAddrNumBanksShift, 7);
  auto engines = field(gbAddrConfig, kAddrNumShaderEnginesShift, 3);
  auto pipeXorBits = std::min(pipes + engines, 8u);
  auto bankXorBits = std::min(banks, 8u - pipeXorBits);
  modifier = AMD_FMT_MOD | AMD_FMT_MOD_SET(TILE, AMD_FMT_MOD_TILE_GFX9_64K_S_X) |
             AMD_FMT_MOD_SET(TILE_VERSION, AMD_FMT_MOD_TILE_VER_GFX9) |
             AMD_FMT_MOD_SET(PIPE_XOR_BITS, pipeXorBits) |
             AMD_FMT_MOD_SET(BANK_XOR_BITS, bankXorBits);

  // The pipes and shader engines the XOR bits imply, the banks, and the rest from the GPU. The
  // pipe interleave is GB_ADDR_CONFIG's field as it is: hubp1_program_tiling writes the size in
  // bytes into the two-bit field, which keeps only the zero a 256-byte interleave gives.
  auto pipesLog2 = std::min(5u, pipeXorBits);
  addrConfig =
      pipesLog2 | (bankXorBits << 3) | (field(gbAddrConfig, kAddrPipeInterleaveShift, 3) << 6) |
      ((pipeXorBits - pipesLog2) << 8) | (field(gbAddrConfig, kAddrNumRbPerSeShift, 3) << 10) |
      (field(gbAddrConfig, kAddrMaxCompressedFragsShift, 3) << 12);
}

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

Presenter::Presenter(base::Executor &executor, const Mmio &mmio, Scanout mode)
    : executor_(executor), mmio_(mmio), mode_(mode), shown_(mode.address) {
  linear_ = {mmio.read(kHubp0AddrConfig), mmio.read(kHubp0TilingConfig),
             mmio.read(kHubp0SurfacePitch), mmio.read(kHubp0RequestSizeConfig)};
  programmed_ = linear_;
  dumpHubp(mmio);
  checkUnderflow();
}

SurfaceLayout Presenter::tiled(const TiledFormat &format, uint32_t pitch) const {
  SurfaceLayout layout = linear_;
  layout.addrConfig = format.addrConfig;
  layout.tilingConfig = kSwizzle64KbSX | kTilingDimension2d;
  layout.pitch = (linear_.pitch & ~kSurfacePitchMask) | ((pitch - 1) & kSurfacePitchMask);
  layout.requestSize = (linear_.requestSize & ~kSwathHeightMask) | kTiledSwathHeight;
  return layout;
}

// optc1_lock, then the registers hubp1_program_surface_config and hubp1_program_size write, and
// the address, then optc1_unlock: all take effect at the vertical update after the lock is
// released, which is also when the flip happens.
void Presenter::program(uint64_t address, const SurfaceLayout &layout) {
  mmio_.write(kOtg0GlobalControl0, 0);
  mmio_.write(kOtg0MasterUpdateLock, kOtgUpdateLock);
  auto deadline = std::chrono::steady_clock::now() + kUpdateLockTimeout;
  while (!(mmio_.read(kOtg0MasterUpdateLock) & kOtgUpdateLockStatus)) {
    if (std::chrono::steady_clock::now() >= deadline) {
      base::logWarning("The timing generator did not confirm its update lock.");
      break;
    }
  }
  mmio_.write(kHubp0AddrConfig, layout.addrConfig);
  mmio_.write(kHubp0TilingConfig, layout.tilingConfig);
  mmio_.write(kHubp0SurfacePitch, layout.pitch);
  mmio_.write(kHubp0RequestSizeConfig, layout.requestSize);
  mmio_.write(kHubp0SurfaceAddressHigh, static_cast<uint32_t>(address >> 32));
  mmio_.write(kHubp0SurfaceAddress, static_cast<uint32_t>(address));
  mmio_.write(kOtg0MasterUpdateLock, 0);
  programmed_ = layout;

  if (layout.tiled() && !announcedTiled_) {
    announcedTiled_ = true;
    base::logInfo("The first pipe scans out a tiled surface: tiling %08x, address %08x, pitch "
                  "%08x, request size %08x.",
                  layout.tilingConfig, layout.addrConfig, layout.pitch, layout.requestSize);
  }
}

// hubp1_get_underflow_status and hubp1_clear_underflow. The status covers everything fetched since
// it was last cleared, so it is checked as each flip completes.
void Presenter::checkUnderflow() {
  auto control = mmio_.read(kHubp0Cntl);
  if (!(control & kHubpUnderflowStatus)) {
    return;
  }
  ++underflows_;
  if ((underflows_ <= kUnderflowsLogged) || !(underflows_ % kUnderflowLogInterval)) {
    base::logError("The first pipe underflowed showing GPU %llx, a %s surface; %llu underflows so "
                   "far.",
                   static_cast<unsigned long long>(shown_), shownTiled_ ? "tiled" : "linear",
                   static_cast<unsigned long long>(underflows_));
  }
  mmio_.write(kHubp0Cntl, control | kHubpUnderflowClear);
}

bool Presenter::holds(const void *owner, uint64_t begin, uint64_t end) const {
  auto within = [&](uint64_t address) { return (address >= begin) && (address < end); };
  return ((shownOwner_ == owner) && owner && within(shown_)) ||
         (pending_ && (pending_->owner == owner) && owner && within(pending_->address));
}

// In the layout the pipe already has, the address alone: the high word first, since writing the
// low word latches the flip, as amdgpu's hubp1_program_surface_flip_and_addr does.
base::Async<bool> Presenter::show(uint64_t address, const SurfaceLayout &layout, const void *owner,
                                  std::function<void()> done) {
  while (pending_) {
    co_await settled_.wait();
  }
  pending_ = Flip{address, layout.tiled(), owner, std::move(done)};
  if (layout == programmed_) {
    mmio_.write(kHubp0SurfaceAddressHigh, static_cast<uint32_t>(address >> 32));
    mmio_.write(kHubp0SurfaceAddress, static_cast<uint32_t>(address));
  } else {
    program(address, layout);
  }
  executor_.spawn(watch(flips_));
  co_return true;
}

base::Async<bool> Presenter::showSurface() {
  if (pending_ ? (pending_->address == mode_.address) : (shown_ == mode_.address)) {
    co_return true;
  }
  co_return co_await show(mode_.address, linear_, nullptr, {});
}

base::Async<bool> Presenter::release(const void *owner, uint64_t begin, uint64_t end) {
  if (!holds(owner, begin, end)) {
    co_return true;
  }
  co_await show(mode_.address, linear_, nullptr, {});
  while (pending_ || holds(owner, begin, end)) {
    co_await settled_.wait();
  }
  co_return true;
}

void Presenter::flipped() {
  if (!pending_) {
    return;
  }
  auto flip = std::move(*pending_);
  pending_.reset();
  checkUnderflow();
  ++flips_;
  shown_ = flip.address;
  shownTiled_ = flip.tiled;
  shownOwner_ = flip.owner;
  settled_.wake(executor_);
  if (flip.done) {
    flip.done();
  }
}

// Completes a flip whose interrupt has not come once the pipe says it is no longer pending, so a
// lost interrupt cannot stop the display.
base::Task Presenter::watch(uint64_t generation) {
  auto timer = base::Timer::create();
  for (;;) {
    timer.set(kSystemCallTimerRelative, kFlipWatchMicroseconds);
    (void)co_await base::Awaitable(executor_, timer.handle());
    if (!pending_ || (flips_ != generation)) {
      co_return;
    }
    if (!(mmio_.read(kHubp0FlipControl) & kFlipPending)) {
      base::logWarning("A flip to GPU %llx completed without its interrupt.",
                       static_cast<unsigned long long>(pending_->address));
      flipped();
      co_return;
    }
  }
}

DisplayService::DisplayService(base::Executor &executor, const Mmio &mmio, Presenter &presenter,
                               volatile uint8_t *scanout, rpc::Gpu::Service &gpu)
    : executor_(executor), mmio_(mmio), presenter_(presenter), mode_(presenter.mode()),
      scanout_(scanout), gpu_(gpu) {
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
// shows it as it is. A client's presented buffer gives way to the CPU surface at the next vertical
// sync; the reply does not wait for it.
base::rpc::Handled DisplayService::flush(FlushContext context) {
  auto rectangle = context.params();
  copy(rectangle.getX(), rectangle.getY(), rectangle.getWidth(), rectangle.getHeight());
  co_await presenter_.showSurface();
  context.reply();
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
    presenter_.setBlanked(blanked);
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
