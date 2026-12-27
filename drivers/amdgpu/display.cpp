/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD GPU display
 *   Desktop Drivers
 **********************************************************/
#include "display.h"

#include "dcn.h"
#include "modeset.h"

#include <algorithm>
#include <base/log.h>
#include <base/timer.h>
#include <chrono>
#include <cstring>
#include <display/edid.h>
#include <optional>
#include <string>
#include <vector>

namespace desktop::amdgpu {
namespace {
constexpr size_t kPageSize = 4096;

// How long hubp1_set_blank waits for the pipe's outstanding requests to drain.
constexpr auto kBlankDrain = std::chrono::microseconds(200);

// How long a flip may wait for its interrupt before the pipe's own state is believed instead:
// several frames at 60 Hz. Blanking and unblanking wait as long for the timing generator.
constexpr uint64_t kFlipWatchMicroseconds = 100000;

// How often blanking and unblanking look at the timing generator while they wait for it.
constexpr uint64_t kBlankPollMicroseconds = 1000;

// The frames the pipe fetches behind the timing generator's black before unblanking lets them
// out: the one it restarted in, which may have begun part way down, and a whole one.
constexpr uint32_t kUnblankFrames = 2;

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

const char *nameOf(SurfaceTiling tiling) {
  switch (tiling) {
  case SurfaceTiling::kLinear:
    return "linear";
  case SurfaceTiling::kTiled:
    return "tiled";
  case SurfaceTiling::kCompressed:
    return "compressed";
  }
  return "unknown";
}

// Whether Output.setCursor's picture fits a pipe's cursor, with its hot spot inside it.
template <typename Parameters> bool cursorFits(const Parameters &parameters) {
  auto width = parameters.getWidth();
  auto height = parameters.getHeight();
  return width && height && (width <= kCursorSide) && (height <= kCursorSide) &&
         (parameters.getPixels().size() == size_t{width} * height * 4) &&
         (parameters.getHotspotX() < width) && (parameters.getHotspotY() < height);
}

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

Presenter::Presenter(base::Executor &executor, const Mmio &mmio, unsigned instance)
    : executor_(executor), mmio_(mmio), instance_(instance) {}

Register Presenter::hubp(const Register &first) const { return at(first, instance_, kHubpStride); }
Register Presenter::otg(const Register &first) const { return at(first, instance_, kOtgStride); }
Register Presenter::dpp(const Register &first) const { return at(first, instance_, kDppStride); }

// The MPC's CUR<n>_VUPDATE_LOCK_SET0, by the output pipe the pipe feeds, which is its own.
Register Presenter::cursorLock() const { return at(kCursor0VupdateLock, instance_, 1); }

void Presenter::setPixelClock(uint32_t pixelClockKhz) {
  pixelClockKhz_ = pixelClockKhz;
  auto frame = uint64_t{(mmio_.read(otg(kOtg0HTotal)) & kOtgTotalMask) + 1} *
               ((mmio_.read(otg(kOtg0VTotal)) & kOtgTotalMask) + 1);
  refreshMillihertz_ = static_cast<uint32_t>(uint64_t{pixelClockKhz_} * 1'000'000 / frame);
}

SurfaceLayout Presenter::readLinear() const {
  return {mmio_.read(hubp(kHubp0AddrConfig)),
          mmio_.read(hubp(kHubp0TilingConfig)),
          mmio_.read(hubp(kHubp0SurfacePitch)) & ~kMetaPitchMask,
          mmio_.read(hubp(kHubp0RequestSizeConfig)),
          mmio_.read(hubp(kHubp0SurfaceControl)) & ~kSurfaceDcc,
          mmio_.read(hubp(kHubp0SurfaceConfig)) & kSurfacePixelFormatMask};
}

void Presenter::start(Scanout mode, uint32_t pixelClockKhz) {
  mode_ = mode;
  linear_ = readLinear();
  programmed_ = linear_;
  shown_ = mode.address;
  shownMetadata_ = 0;
  shownTiling_ = SurfaceTiling::kLinear;
  shownOwner_ = nullptr;
  pending_.reset();
  deferred_.reset();
  blanked_ = false;
  pixelClockKhz_ = pixelClockKhz;
  auto frame = uint64_t{(mmio_.read(otg(kOtg0HTotal)) & kOtgTotalMask) + 1} *
               ((mmio_.read(otg(kOtg0VTotal)) & kOtgTotalMask) + 1);
  refreshMillihertz_ = static_cast<uint32_t>(uint64_t{pixelClockKhz_} * 1'000'000 / frame);
  if (instance_ == 0) {
    dumpHubp(mmio_);
  }
  if (underflowed()) {
    base::logError("Pipe %u underflowed before it was given to the Presenter.", instance_);
  }
  enableFlipInterrupt();
  lit_ = true;

  // A pipe lit afresh has the cursor's registers at their defaults, and its color blocks bypassed
  // (Pipe::showPlane), or as firmware left them; a conversion given before it was lit is
  // programmed now.
  cursorProgrammed_ = false;
  programCursor();
  loadedDegamma_ = {};
  loadedRegamma_ = {};
  if (!color_.bypassed()) {
    programColor();
  }
  settled_.notify();
}

// Firmware's flips leave the status raised, and enabling the interrupt over it raises one at once:
// the first pipe starts at bind, before the IH ring is up, which then lost that interrupt, and with
// its status never cleared, no flip raised another on the laptop (2026-11-17). So the status is
// cleared first, as the handler clears it.
void Presenter::enableFlipInterrupt() {
  mmio_.modify(hubp(kHubp0FlipInterrupt), 0, kFlipInterruptClear);
  mmio_.modify(hubp(kHubp0FlipInterrupt), 0, kFlipInterruptEnable);
}

base::Async<bool> Presenter::stop() {
  if (!lit_) {
    co_return true;
  }
  co_await showSurface();
  while (pending_ || changing_) {
    co_await settled_;
  }
  lit_ = false;
  cursorProgrammed_ = false;
  settled_.notify();
  co_return true;
}

SurfaceLayout Presenter::fromLinear(uint32_t addrConfig, uint32_t pitch, uint32_t metaPitch) const {
  SurfaceLayout layout = linear_;
  layout.addrConfig = addrConfig;
  layout.tilingConfig = kSwizzle64KbSX | kTilingDimension2d;
  layout.pitch =
      (linear_.pitch & ~(kSurfacePitchMask | kMetaPitchMask)) | surfacePitch(pitch, metaPitch);
  layout.requestSize = (linear_.requestSize & ~kSwathHeightMask) | kTiledSwathHeight;
  if (metaPitch) {
    layout.control |= kSurfaceDcc;
  }
  return layout;
}

SurfaceLayout Presenter::tiled(const TiledFormat &format, uint32_t pitch) const {
  return fromLinear(format.addrConfig, pitch, 0);
}

SurfaceLayout Presenter::compressed(const TiledFormat &format, uint32_t pitch,
                                    uint32_t metaPitch) const {
  return fromLinear(format.addrConfig, pitch, metaPitch);
}

SurfaceLayout Presenter::relayout(const SurfaceLayout &layout) const {
  auto pitch = (layout.pitch & kSurfacePitchMask) + 1;
  switch (layout.tiling()) {
  case SurfaceTiling::kLinear:
    return linear_;
  case SurfaceTiling::kTiled:
    return fromLinear(layout.addrConfig, pitch, 0);
  case SurfaceTiling::kCompressed:
    return fromLinear(layout.addrConfig, pitch,
                      ((layout.pitch & kMetaPitchMask) >> kMetaPitchShift) + 1);
  }
  return linear_;
}

// optc1_lock: what is written until unlock() takes effect together, at the vertical update after
// it.
void Presenter::lock() {
  mmio_.write(otg(kOtg0GlobalControl0), instance_ << kOtgMasterUpdateLockSelectShift);
  mmio_.write(otg(kOtg0MasterUpdateLock), kOtgUpdateLock);
  auto deadline = std::chrono::steady_clock::now() + kUpdateLockTimeout;
  while (!(mmio_.read(otg(kOtg0MasterUpdateLock)) & kOtgUpdateLockStatus)) {
    if (std::chrono::steady_clock::now() >= deadline) {
      base::logWarning("Timing generator %u did not confirm its update lock.", instance_);
      break;
    }
  }
}

void Presenter::unlock() { mmio_.write(otg(kOtg0MasterUpdateLock), 0); }

void Presenter::setDeadlines(std::vector<Schedule::Setting> linear,
                             std::vector<Schedule::Setting> tiled,
                             std::vector<Schedule::Setting> compressed) {
  linearDeadlines_ = std::move(linear);
  tiledDeadlines_ = std::move(tiled);
  compressedDeadlines_ = std::move(compressed);
}

const std::vector<Schedule::Setting> *Presenter::deadlinesFor(SurfaceTiling tiling) const {
  if ((tiling == SurfaceTiling::kCompressed) && !compressedDeadlines_.empty()) {
    return &compressedDeadlines_;
  }
  if ((tiling != SurfaceTiling::kLinear) && !tiledDeadlines_.empty()) {
    return &tiledDeadlines_;
  }
  return linearDeadlines_.empty() ? nullptr : &linearDeadlines_;
}

void Presenter::writeDeadlines(const std::vector<Schedule::Setting> &settings) {
  for (const auto &setting : settings) {
    if (setting.mask == ~0u) {
      mmio_.write(hubp(setting.reg), setting.value);
    } else {
      mmio_.modify(hubp(setting.reg), setting.mask, setting.value & setting.mask);
    }
  }
}

// Under the update lock, the registers hubp1_program_surface_config and hubp1_program_size write,
// DCC's first as hubp1_dcc_control writes it, and the address, so the layout changes at the
// vertical update the flip happens at; and where the layout changes, its deadlines, as amdgpu's
// full update writes hubp1_setup's registers with the surface.
void Presenter::program(const Surface &surface) {
  const auto &layout = surface.layout;
  // hubp1_program_pixel_format and dpp1_cnv_setup: a 10-bit composed frame and an 8-bit buffer
  // shown as it is take turns on one pipe.
  if (layout.format != programmed_.format) {
    mmio_.modify(hubp(kHubp0SurfaceConfig), kSurfacePixelFormatMask, layout.format);
    mmio_.write(dpp(kCnvc0SurfacePixelFormat), layout.format);
  }
  mmio_.write(hubp(kHubp0SurfaceControl), layout.control);
  mmio_.write(hubp(kHubp0AddrConfig), layout.addrConfig);
  mmio_.write(hubp(kHubp0TilingConfig), layout.tilingConfig);
  mmio_.write(hubp(kHubp0SurfacePitch), layout.pitch);
  mmio_.write(hubp(kHubp0RequestSizeConfig), layout.requestSize);
  const auto *deadlines = deadlinesFor(layout.tiling());
  if (deadlines && (deadlines != deadlinesFor(programmed_.tiling()))) {
    writeDeadlines(*deadlines);
  }
  writeAddress(surface);
  programmed_ = layout;

  auto bit = 1u << static_cast<unsigned>(layout.tiling());
  if ((layout.tiling() != SurfaceTiling::kLinear) && !(announced_ & bit)) {
    announced_ |= bit;
    base::logInfo("Pipe %u scans out a %s surface: control %08x, tiling %08x, address "
                  "configuration %08x, pitch %08x, request size %08x, metadata at GPU %llx.",
                  instance_, nameOf(layout.tiling()), layout.control, layout.tilingConfig,
                  layout.addrConfig, layout.pitch, layout.requestSize,
                  static_cast<unsigned long long>(surface.metadata));
  }
}

// hubp1_program_surface_flip_and_addr: a compressed surface's metadata first, then the surface's
// address, the high word before the low one, since writing the low word latches the flip.
void Presenter::writeAddress(const Surface &surface) {
  if (surface.layout.tiling() == SurfaceTiling::kCompressed) {
    mmio_.write(hubp(kHubp0MetaAddressHigh), static_cast<uint32_t>(surface.metadata >> 32));
    mmio_.write(hubp(kHubp0MetaAddress), static_cast<uint32_t>(surface.metadata));
  }
  mmio_.write(hubp(kHubp0SurfaceAddressHigh), static_cast<uint32_t>(surface.address >> 32));
  mmio_.write(hubp(kHubp0SurfaceAddress), static_cast<uint32_t>(surface.address));
}

// hubp1_get_underflow_status and hubp1_clear_underflow: whether the pipe has underflowed since
// this was last asked, and the underflow is one to log. The status covers everything fetched
// since it was cleared, so it is checked as each flip completes and at each step of a blank.
bool Presenter::underflowed() {
  auto control = mmio_.read(hubp(kHubp0Cntl));
  if (!(control & kHubpUnderflowStatus)) {
    return false;
  }
  mmio_.write(hubp(kHubp0Cntl), control | kHubpUnderflowClear);
  ++underflows_;
  return (underflows_ <= kUnderflowsLogged) || !(underflows_ % kUnderflowLogInterval);
}

bool Presenter::holds(const void *owner, uint64_t begin, uint64_t end) const {
  auto within = [&](uint64_t address) { return (address >= begin) && (address < end); };
  return ((shownOwner_ == owner) && owner && within(shown_)) ||
         (pending_ && (pending_->owner == owner) && owner && within(pending_->surface.address));
}

// In the layout the pipe already has, the addresses alone. A compressed surface's two are taken
// together, so they are written under the update lock, as amdgpu writes every flip.
base::Async<bool> Presenter::show(const Surface &surface, const void *owner,
                                  std::function<void()> done) {
  while (pending_ || changing_) {
    co_await settled_;
  }
  if (!lit_) {
    if (done) {
      done();
    }
    co_return false;
  }
  if (blanked_) {
    deferred_ = surface;
    shown_ = surface.address;
    shownMetadata_ = surface.metadata;
    shownTiling_ = surface.layout.tiling();
    shownOwner_ = owner;
    if (done) {
      done();
    }
    co_return true;
  }
  pending_ = Flip{surface, owner, std::move(done)};
  if ((surface.layout == programmed_) && (surface.layout.tiling() != SurfaceTiling::kCompressed)) {
    writeAddress(surface);
  } else {
    lock();
    if (surface.layout == programmed_) {
      writeAddress(surface);
    } else {
      program(surface);
    }
    unlock();
  }
  executor_.spawn(watch(flips_));
  co_return true;
}

base::Async<bool> Presenter::showSurface() {
  if (!lit_ ||
      (pending_ ? (pending_->surface.address == mode_.address) : (shown_ == mode_.address))) {
    co_return true;
  }
  co_return co_await show({mode_.address, 0, linear_}, nullptr, {});
}

base::Async<bool> Presenter::release(const void *owner, uint64_t begin, uint64_t end) {
  if (!holds(owner, begin, end)) {
    co_return true;
  }
  co_await show({mode_.address, 0, linear_}, nullptr, {});
  while (pending_ || holds(owner, begin, end)) {
    co_await settled_;
  }
  co_return true;
}

void Presenter::flipped() {
  if (!pending_) {
    return;
  }
  auto flip = std::move(*pending_);
  pending_.reset();
  if (underflowed()) {
    base::logError("Pipe %u underflowed showing GPU %llx, a %s surface, or flipping from it to "
                   "GPU %llx, a %s one; %llu underflows so far.",
                   instance_, static_cast<unsigned long long>(shown_), nameOf(shownTiling_),
                   static_cast<unsigned long long>(flip.surface.address),
                   nameOf(flip.surface.layout.tiling()),
                   static_cast<unsigned long long>(underflows_));
  }
  ++flips_;
  shown_ = flip.surface.address;
  shownMetadata_ = flip.surface.metadata;
  shownTiling_ = flip.surface.layout.tiling();
  shownOwner_ = flip.owner;
  settled_.notify();
  if (onShown_) {
    onShown_(flip.owner);
  }
  if (flip.done) {
    flip.done();
  }
}

// Completes a flip whose interrupt has not come once the pipe says it is no longer pending, so a
// lost interrupt cannot stop the display.
base::Task Presenter::watch(uint64_t generation) {
  auto timer = base::Timer::create();
  for (;;) {
    timer.setAfter(std::chrono::microseconds(kFlipWatchMicroseconds));
    (void)co_await base::Awaitable(executor_, timer.handle());
    if (!pending_ || (flips_ != generation)) {
      co_return;
    }
    if (!(mmio_.read(hubp(kHubp0FlipControl)) & kFlipPending)) {
      base::logWarning("Pipe %u's flip to GPU %llx completed without its interrupt.", instance_,
                       static_cast<unsigned long long>(pending_->surface.address));
      flipped();
      co_return;
    }
  }
}

// mpc1_cursor_lock's CUR0_VUPDATE_LOCK_SET0, held around everything a change writes so it takes
// effect at one vertical update, as dcn10_cursor_lock does.
void Presenter::programCursor() {
  if (!cursorImage_ || !lit_) {
    return;
  }
  auto address = cursorMemory_.gpu + kCursorBytes * cursorSlot_;
  mmio_.write(cursorLock(), 1);
  mmio_.write(hubp(kCursor0SurfaceAddressHigh), static_cast<uint32_t>(address >> 32));
  mmio_.write(hubp(kCursor0SurfaceAddress), static_cast<uint32_t>(address));
  if (!cursorProgrammed_) {
    cursorProgrammed_ = true;
    mmio_.write(hubp(kCursor0Size), kCursorSize);
    mmio_.write(hubp(kCursor0Control), kCursorControl);
    mmio_.write(hubp(kHubp0CursorSettings), kCursorSettings);
    mmio_.modify(dpp(kCnvcCursor0Control), kCursorColorModeMask, kCursorColorMode);

    // Under the timing generator's lock, as amdgpu's mode set wrote them, since they are the
    // pipe's delivery deadlines. Firmware lit the panel without them; a pipe this driver lit has
    // its own from its Schedule.
    if (instance_ == 0) {
      lock();
      mmio_.write(kHubp0CursorTtuCntl0, kCursorTtuCntl0);
      mmio_.write(kHubp0CursorTtuCntl1, kCursorTtuCntl1);
      unlock();
    }
  }
  mmio_.write(cursorLock(), 0);

  placeCursorRegisters();
  if (!cursorAnnounced_) {
    cursorAnnounced_ = true;
    base::logInfo("Showing the cursor with pipe %u, from GPU %llx.", instance_,
                  static_cast<unsigned long long>(address));
  }
}

// What hubp1_cursor_set_position and dpp1_cursor_set_position write. A blanked pipe fetches
// nothing, so the cursor is off with it and on again as it unblanks.
void Presenter::placeCursorRegisters() {
  if (!cursorProgrammed_) {
    return;
  }
  auto placed = placeCursor(cursorX_ - static_cast<int32_t>(cursorHotspotX_),
                            cursorY_ - static_cast<int32_t>(cursorHotspotY_), cursorWidth_,
                            cursorHeight_, mode_.width, mode_.height, pixelClockKhz_);
  auto enable = (cursorVisible_ && placed.visible && !blanked_) ? kCursorEnable : 0u;
  mmio_.write(cursorLock(), 1);
  mmio_.modify(hubp(kCursor0Control), kCursorEnable, enable);
  mmio_.write(hubp(kCursor0Position), placed.position);
  mmio_.write(hubp(kCursor0HotSpot), placed.hotspot);
  mmio_.write(hubp(kCursor0DstOffset), placed.destination);
  mmio_.modify(dpp(kCnvcCursor0Control), kCursorEnable, enable);
  mmio_.write(cursorLock(), 0);
}

// The picture goes into the image the pipe is not reading and takes over at the next vertical
// update. Rows are the driver's fixed pitch, so it writes one row of the picture at a time.
base::Async<bool> Presenter::setCursor(const uint8_t *pixels, uint32_t width, uint32_t height,
                                       uint32_t hotspotX, uint32_t hotspotY) {
  while (suspended_) {
    co_await settled_;
  }

  cursorSlot_ = 1 - cursorSlot_;
  auto *to = reinterpret_cast<volatile uint32_t *>(cursorMemory_.cpu + kCursorBytes * cursorSlot_);
  const auto *from = reinterpret_cast<const uint32_t *>(pixels);
  for (uint32_t row = 0; row < kCursorSide; ++row) {
    for (uint32_t column = 0; column < kCursorSide; ++column) {
      to[size_t{row} * kCursorSide + column] =
          (row < height && column < width) ? from[size_t{row} * width + column] : 0;
    }
  }
  publish();

  cursorImage_ = true;
  cursorWidth_ = width;
  cursorHeight_ = height;
  cursorHotspotX_ = hotspotX;
  cursorHotspotY_ = hotspotY;
  programCursor();
  co_return true;
}

base::Async<bool> Presenter::moveCursor(int32_t x, int32_t y, bool visible) {
  while (suspended_) {
    co_await settled_;
  }
  cursorX_ = x;
  cursorY_ = y;
  cursorVisible_ = visible;
  placeCursorRegisters();
  co_return true;
}

void Presenter::forgetCursor() {
  cursorVisible_ = false;
  placeCursorRegisters();
  cursorImage_ = false;
}

void Presenter::setColor(const ColorBlocks &blocks) {
  if (blocks == color_) {
    return;
  }
  color_ = blocks;
  if (color_.bypassed()) {
    base::logDebug("Pipe %u converts nothing of what it shows.", instance_);
  } else {
    const auto &c = color_.coefficients;
    base::logDebug(
        "Pipe %u converts what it shows: degamma %u, gamut remap %08x %08x %08x %08x %08x "
        "%08x, regamma %u.",
        instance_, color_.degamma, c[0], c[1], c[2], c[3], c[4], c[5], color_.regamma);
  }
  if (lit_ && !suspended_) {
    programColor();
  }
}

// Where a stage's tables go: its control, whose LUT_MODE says which RAM is in use, the LUT's index,
// data and write mask, each RAM's first setting, and what in CM_MEM_PWR_CTRL keeps its memory off.
struct Presenter::CurveRam {
  Register control;
  Register index;
  Register data;
  Register writeEnable;
  Register settingsA;
  Register settingsB;
  uint32_t powerOff;
};

// Writes `table` into the RAM the stage does not use, at once rather than at an update, so the
// stage can switch to it under the update lock with the rest, and answers the LUT_MODE that does.
// One already there is not written again.
uint32_t Presenter::loadCurve(const CurveRam &ram, const std::shared_ptr<const CurveTable> &table,
                              LoadedCurve &loaded) {
  auto current = mmio_.read(dpp(ram.control)) & kCmCurveMask;
  if (loaded.table && (*loaded.table == *table) && (current == loaded.mode)) {
    return loaded.mode;
  }
  auto ramB = current == kCmCurveRamA;
  mmio_.modify(dpp(kCm0MemPwrCtrl), ram.powerOff, 0);
  mmio_.write(dpp(ram.writeEnable), kLutWriteChannels | (ramB ? kLutWriteRamB : 0));
  mmio_.write(dpp(ram.index), 0);
  for (auto word : table->data) {
    mmio_.write(dpp(ram.data), word);
  }
  auto settings = dpp(ramB ? ram.settingsB : ram.settingsA);
  for (unsigned index = 0; index < table->settings.size(); ++index) {
    mmio_.write(at(settings, index, 1), table->settings[index]);
  }
  loaded = {table, ramB ? kCmCurveRamB : kCmCurveRamA};
  return loaded.mode;
}

// dpp1_set_degamma, dpp1_set_degamma_pwl, dpp1_cm_set_gamut_remap and dpp1_cm_set_regamma_pwl,
// under the update lock so the three stages change at one vertical update. Pipe::showPlane leaves
// the color blocks on, each stage bypassed, as Linux does; firmware may have bypassed them all
// (CM_CONTROL), which a conversion turns on.
void Presenter::programColor() {
  static constexpr CurveRam kDegammaRam = {
      kCm0DgamControl,        kCm0DgamLutIndex,       kCm0DgamLutData, kCm0DgamLutWriteEnMask,
      kCm0DgamRamaStartCntlB, kCm0DgamRambStartCntlB, kSharedMemPower};
  static constexpr CurveRam kRegammaRam = {
      kCm0RgamControl,        kCm0RgamLutIndex,       kCm0RgamLutData,   kCm0RgamLutWriteEnMask,
      kCm0RgamRamaStartCntlB, kCm0RgamRambStartCntlB, kRgamMemPowerForce};
  auto degamma = color_.degamma;
  if (color_.degammaTable) {
    mmio_.modify(dpp(kCm0IgamLutRwControl), kIgamLutHostEnable, 0);
    degamma = loadCurve(kDegammaRam, color_.degammaTable, loadedDegamma_);
  }
  auto regamma = color_.regamma;
  if (color_.regammaTable) {
    regamma = loadCurve(kRegammaRam, color_.regammaTable, loadedRegamma_);
  }
  lock();
  if (!color_.bypassed()) {
    auto control = mmio_.read(dpp(kCm0Control));
    if (control & kCmBypassEnable) {
      base::logInfo("Pipe %u's color blocks were bypassed (CM_CONTROL %08x); turning them on.",
                    instance_, control);
      mmio_.modify(dpp(kCm0Control), kCmBypassEnable, 0);
    }
  }
  mmio_.modify(dpp(kCm0DgamControl), kCmCurveMask, degamma);
  for (unsigned index = 0; index < color_.coefficients.size(); ++index) {
    mmio_.write(at(dpp(kCm0GamutRemapC11C12), index, 1), color_.coefficients[index]);
  }
  mmio_.modify(dpp(kCm0GamutRemapControl), kGamutRemapMask, color_.remap);
  mmio_.modify(dpp(kCm0RgamControl), kCmCurveMask, regamma);
  unlock();
}

// Polls until `reached`, or gives up and answers false once a flip would have.
base::Async<bool> Presenter::until(std::function<bool()> reached) {
  auto timer = base::Timer::create();
  for (uint64_t waited = 0; !reached(); waited += kBlankPollMicroseconds) {
    if (waited >= kFlipWatchMicroseconds) {
      co_return false;
    }
    timer.setAfter(std::chrono::microseconds(kBlankPollMicroseconds));
    (void)co_await base::Awaitable(executor_, timer.handle());
  }
  co_return true;
}

// dcn10_blank_pixel_data and hubp1_set_blank, in the order amdgpu's modesets in the laptop trace
// use them: the timing generator's blank first, and the pipe's only behind it. Blanking the pipe
// alone, part way down a frame and with a flip in flight, lost that flip's interrupt and
// underflowed the pipe on the laptop. In the trace firmware left the timing generator's blank
// double buffered, so it takes effect from the start of a frame; the wait for it covers either.
// The flip in flight completes before anything changes.
base::Async<bool> Presenter::blank(bool blanked) {
  while (pending_ || changing_ || suspended_) {
    co_await settled_;
  }
  if ((blanked == blanked_) || !lit_) {
    co_return true;
  }
  changing_ = true;
  blanked_ = blanked;
  auto logUnderflow = [&](const char *when) {
    if (underflowed()) {
      base::logError("Pipe %u underflowed %s, showing GPU %llx, a %s surface; %llu underflows "
                     "so far.",
                     instance_, when, static_cast<unsigned long long>(shown_), nameOf(shownTiling_),
                     static_cast<unsigned long long>(underflows_));
    }
  };

  if (blanked) {
    logUnderflow("before blanking");
    mmio_.write(otg(kOtg0BlackColor), 0);
    mmio_.modify(otg(kOtg0BlankControl), kOtgBlankDataEnable | kOtgBlankDeMode,
                 kOtgBlankDataEnable);
    if (!co_await until(
            [this] { return mmio_.read(otg(kOtg0BlankControl)) & kOtgCurrentBlankState; })) {
      base::logWarning("Timing generator %u did not blank its output.", instance_);
    }
    placeCursorRegisters();
    mmio_.modify(hubp(kHubp0Cntl), kHubpBlankEnable | kHubpTtuDisable,
                 kHubpBlankEnable | kHubpTtuDisable);
    auto deadline = std::chrono::steady_clock::now() + kBlankDrain;
    while (!(mmio_.read(hubp(kHubp0Cntl)) & kHubpNoOutstandingRequest) &&
           (std::chrono::steady_clock::now() < deadline)) {
    }
  } else {
    // What was shown while blanked becomes the pipe's surface at the vertical update the fetch
    // restarts at, so it is the first thing fetched.
    lock();
    if (deferred_) {
      program(*deferred_);
      deferred_.reset();
    }
    mmio_.modify(hubp(kHubp0Cntl), kHubpBlankEnable | kHubpTtuDisable, 0);
    unlock();
    placeCursorRegisters();
    auto start = mmio_.read(otg(kOtg0FrameCount));
    if (!co_await until([this, start] {
          return ((mmio_.read(otg(kOtg0FrameCount)) - start) & kOtgFrameCountMask) >=
                 kUnblankFrames;
        })) {
      base::logWarning("Timing generator %u's frame count did not advance.", instance_);
    }
    logUnderflow("restarting behind the blanked output");
    mmio_.modify(otg(kOtg0BlankControl), kOtgBlankDataEnable | kOtgBlankDeMode, 0);
    if (!co_await until(
            [this] { return !(mmio_.read(otg(kOtg0BlankControl)) & kOtgCurrentBlankState); })) {
      base::logWarning("Timing generator %u did not unblank its output.", instance_);
    }
    logUnderflow("unblanking");
  }

  changing_ = false;
  settled_.notify();
  co_return true;
}

base::Async<bool> Presenter::suspend() {
  while (pending_ || changing_) {
    co_await settled_;
  }
  showingAtSuspend_ = !blanked_;
  if (!blanked_) {
    co_await blank(true);
  }
  suspended_ = true;
  co_return true;
}

// Waking reset the pipe, so what it shows, deferred or not, is programmed whole as it unblanks. The
// pipe was lit in a linear layout of its own, which a tiled or compressed buffer's registers
// follow as tiled() and compressed() make them.
base::Async<bool> Presenter::resume() {
  enableFlipInterrupt();
  auto shown = deferred_ ? *deferred_ : Surface{shown_, shownMetadata_, programmed_};
  linear_ = readLinear();
  programmed_ = linear_;
  shown.layout = relayout(shown.layout);
  deferred_ = shown;
  (void)underflowed();
  suspended_ = false;

  // The pipe's registers were lost with the rest of the display engine.
  cursorProgrammed_ = false;
  programCursor();
  loadedDegamma_ = {};
  loadedRegamma_ = {};
  if (!color_.bypassed()) {
    programColor();
  }
  settled_.notify();
  if (showingAtSuspend_) {
    co_await blank(false);
  }
  co_return true;
}

namespace {
// What a transform asks of the color blocks, or nothing for one they cannot hold: a degamma table
// of the caller's own, PQ as a degamma or the extended curve as a regamma, one of the two outside
// its range, or a regamma table of too few or too many points.
std::optional<ColorBlocks> blocksOf(::ColorTransform::Reader transform) {
  auto degamma = transform.getDegamma();
  auto regamma = transform.getRegamma();
  if (degamma.isTable() || degamma.isPq() || regamma.isExtendedSrgb()) {
    return std::nullopt;
  }
  auto matrix = transform.getMatrix();
  std::vector<float> numbers;
  numbers.reserve(matrix.size());
  for (auto number : matrix) {
    numbers.push_back(number);
  }
  auto blocks = colorBlocks(degamma.isSrgb(), numbers, regamma.isSrgb());
  if (!blocks) {
    return std::nullopt;
  }
  if (degamma.isExtendedSrgb()) {
    auto table = extendedSrgbTable(degamma.getExtendedSrgb());
    if (!table) {
      return std::nullopt;
    }
    blocks->setDegamma(std::move(*table));
  }
  std::optional<CurveTable> table;
  if (regamma.isTable()) {
    constexpr size_t kMostPoints = 4096;
    auto list = regamma.getTable();
    if (list.size() > 3 * kMostPoints) {
      return std::nullopt;
    }
    std::vector<uint16_t> curve;
    curve.reserve(list.size());
    for (auto value : list) {
      curve.push_back(value);
    }
    table = regammaTable(curve);
  } else if (regamma.isPq()) {
    table = pqTable(regamma.getPq());
  } else {
    return blocks;
  }
  if (!table) {
    return std::nullopt;
  }
  blocks->setRegamma(std::move(*table));
  return blocks;
}
} // namespace

PanelOutput::PanelOutput(Presenter &presenter, volatile uint8_t *scanout, Backlight *backlight)
    : presenter_(presenter), mode_(presenter.mode()), scanout_(scanout), backlight_(backlight) {
  auto pixels = std::max(size_t{mode_.width} * mode_.height,
                         size_t{ConnectorOutput::kMaxWidth} * ConnectorOutput::kMaxHeight);
  frameSize_ = (pixels * 4 + kPageSize - 1) & ~(kPageSize - 1);
  presenter_.onShown([this](const void *owner) {
    if (owner) {
      showing_.imageShown(owner);
    } else {
      showing_.framebufferShown();
    }
  });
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

template <typename Context> void PanelOutput::answer(Context &context) const {
  context.results().setWidth(mode_.width);
  context.results().setHeight(mode_.height);
  context.results().setStride(mode_.width * 4);
  context.results().setGeneration(generation_);
  context.reply();
}

void PanelOutput::showPanel(volatile uint8_t *scanout, Backlight *backlight) {
  const auto &mode = presenter_.mode();
  auto changed = (mode.width != mode_.width) || (mode.height != mode_.height);
  mode_ = mode;
  scanout_ = scanout;
  backlight_ = backlight;
  if (size_t{mode_.width} * mode_.height * 4 > frameSize_) {
    base::logError("The panel's %ux%u mode does not fit its output's framebuffer.", mode_.width,
                   mode_.height);
    mode_.width = 0;
    mode_.height = 0;
  }
  std::fill_n(pixels_, size_t{mode_.width} * mode_.height, 0u);
  copy(0, 0, mode_.width, mode_.height);
  completeWrites();
  showing_.framebufferShown();
  if (changed) {
    ++generation_;
    for (auto &context : std::exchange(watchers_, {})) {
      answer(context);
    }
  }
}

base::rpc::Handled PanelOutput::mode(ModeContext context) {
  answer(context);
  co_return;
}

base::rpc::Handled PanelOutput::frame(FrameContext context) {
  auto pages =
      frame_.duplicate(PagesetRights::kTransfer | PagesetRights::kRead | PagesetRights::kWrite |
                       PagesetRights::kDuplicate | PagesetRights::kObserve);
  context.handles.pages = std::move(pages);
  context.reply();
  co_return;
}

// Copies the clipped rectangle into the scanout. The top byte is written as zero, as FirmwareFb
// writes it, so the pipe's alpha never depends on what a caller left there. The caller completes
// the writes, once for however many rectangles it copies.
void PanelOutput::copy(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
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
}

// The copy is made even while blanked: the pipe is not reading the scanout then, and unblanking
// shows it as it is. A client's presented buffer gives way to the CPU surface at the next vertical
// sync; the reply does not wait for it.
base::rpc::Handled PanelOutput::flush(FlushContext context) {
  auto rectangles = context.params().getRectangles();
  if (rectangles.size() == 0) {
    context.reply();
    co_return;
  }
  for (auto rectangle : rectangles) {
    copy(rectangle.getX(), rectangle.getY(), rectangle.getWidth(), rectangle.getHeight());
  }
  completeWrites();
  co_await presenter_.showSurface();
  showing_.flushed(context.replyTarget().server);
  context.reply();
}

base::rpc::Handled PanelOutput::showing(ShowingContext context) {
  showing_.watch(std::move(context));
  co_return;
}

base::rpc::Handled PanelOutput::watch(WatchContext context) {
  if (context.params().getSince() != generation_) {
    answer(context);
  } else {
    watchers_.push_back(std::move(context));
  }
  co_return;
}

void PanelOutput::forget(const base::rpc::Server &caller) {
  std::erase_if(watchers_, [&caller](const WatchContext &context) {
    return context.replyTarget().server == &caller;
  });
  showing_.forget(&caller);
}

// The panel shows black, and its backlight goes off once the picture is black; then the driver
// switches the panel off (onSwitch). Unblanking lights it again first, and the backlight comes
// back on once the picture is back.
base::rpc::Handled PanelOutput::blank(BlankContext context) {
  auto blanked = context.params().getBlanked();

  // Unblanking shows the whole framebuffer as it is (see Output.blank), but the scanout holds only
  // what was flushed, and a caller need not flush while the screen is dark. Without this, whatever
  // changed meanwhile stayed stale on the laptop until drawn over.
  if (!blanked) {
    if (switchPanel_) {
      (void)co_await switchPanel_(true);
    }
    copy(0, 0, mode_.width, mode_.height);
    completeWrites();
  }
  co_await presenter_.blank(blanked);
  if (backlight_) {
    backlight_->light(!blanked);
  }
  if (blanked && switchPanel_) {
    (void)co_await switchPanel_(false);
  }
  context.reply();
}

base::rpc::Handled PanelOutput::brightness(BrightnessContext context) {
  if (!backlight_) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  context.results().setLevel(backlight_->level());
  context.reply();
}

base::rpc::Handled PanelOutput::setBrightness(SetBrightnessContext context) {
  if (!backlight_) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  backlight_->set(context.params().getLevel());
  context.reply();
}

base::rpc::Handled PanelOutput::setCursor(SetCursorContext context) {
  if (!presenter_.hasCursor()) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  auto parameters = context.params();
  if (!cursorFits(parameters)) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  co_await presenter_.setCursor(parameters.getPixels().begin(), parameters.getWidth(),
                                parameters.getHeight(), parameters.getHotspotX(),
                                parameters.getHotspotY());
  context.reply();
}

base::rpc::Handled PanelOutput::moveCursor(MoveCursorContext context) {
  if (!presenter_.hasCursor()) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  auto parameters = context.params();
  co_await presenter_.moveCursor(parameters.getX(), parameters.getY(), parameters.getVisible());
  context.reply();
}

base::rpc::Handled PanelOutput::setColor(SetColorContext context) {
  auto blocks = blocksOf(context.params().getTransform());
  // The presenter changes the color and the picture in frames of their own.
  if (!blocks || context.params().getWithPicture()) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  presenter_.setColor(*blocks);
  context.reply();
}
ConnectorOutput::ConnectorOutput() {
  constexpr size_t kFrameSize =
      (size_t{kMaxWidth} * kMaxHeight * 4 + kPageSize - 1) & ~(kPageSize - 1);
  frame_ = base::PagesetRef::create(kFrameSize);
  frame_.alloc(0, kFrameSize);
  frameMapping_ = base::Vmar::reserve(kCurrentAddressSpace, kFrameSize);
  pixels_ = reinterpret_cast<uint32_t *>(
      frameMapping_.map(frame_, kFrameSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                        0, frameMapping_.start()));
}

void ConnectorOutput::modeChanged() {
  ++generation_;
  for (auto &context : std::exchange(watchers_, {})) {
    answer(context);
  }
}

void ConnectorOutput::show(uint32_t width, uint32_t height,
                           const ConnectorLighting::Surface *surface, Presenter *presenter,
                           std::function<base::Async<bool>(bool on)> link) {
  auto changed = (width != width_) || (height != height_);
  width_ = width;
  height_ = height;
  surface_.reset();
  presenter_ = presenter;
  link_ = std::move(link);
  // Converting before there is a picture to convert.
  if (presenter_) {
    presenter_->setColor(color_);
  }
  if (surface) {
    surface_ = *surface;
    copy(0, 0, width_, height_);
    completeWrites();
  }
  // The pipe starts on the CPU surface, and a pipe lights unblanked.
  showing_.framebufferShown();
  blanked_ = false;
  if (presenter_) {
    presenter_->onShown([this](const void *owner) {
      if (owner) {
        showing_.imageShown(owner);
      } else {
        showing_.framebufferShown();
      }
    });
  }
  if (changed) {
    modeChanged();
  }
}

void ConnectorOutput::putOut() {
  surface_.reset();
  presenter_ = nullptr;
  link_ = {};
  blanked_ = false;
  if (width_ || height_) {
    width_ = 0;
    height_ = 0;
    modeChanged();
  }
}

template <typename Context> void ConnectorOutput::answer(Context &context) const {
  context.results().setWidth(width_);
  context.results().setHeight(height_);
  context.results().setStride(width_ * 4);
  context.results().setGeneration(generation_);
  context.reply();
}

base::rpc::Handled ConnectorOutput::mode(ModeContext context) {
  answer(context);
  co_return;
}

base::rpc::Handled ConnectorOutput::frame(FrameContext context) {
  context.handles.pages =
      frame_.duplicate(PagesetRights::kTransfer | PagesetRights::kRead | PagesetRights::kWrite |
                       PagesetRights::kDuplicate | PagesetRights::kObserve);
  context.reply();
  co_return;
}

// As the panel's output copies: clipped, with the top byte written as zero.
void ConnectorOutput::copy(uint32_t x, uint32_t y, uint32_t width, uint32_t height) {
  if (!surface_ || (x >= width_) || (y >= height_)) {
    return;
  }
  width = std::min(width, width_ - x);
  height = std::min(height, height_ - y);
  for (uint32_t row = y; row < y + height; ++row) {
    auto *to =
        reinterpret_cast<volatile uint32_t *>(surface_->cpu) + size_t{row} * surface_->pitch + x;
    const auto *from = pixels_ + size_t{row} * width_ + x;
    for (uint32_t column = 0; column < width; ++column) {
      to[column] = from[column] & 0xffffff;
    }
  }
}

// As the panel's output flushes: a client's buffer gives way to the CPU surface at the next
// vertical sync, and the reply does not wait for it.
base::rpc::Handled ConnectorOutput::flush(FlushContext context) {
  auto rectangles = context.params().getRectangles();
  if (rectangles.size() == 0) {
    context.reply();
    co_return;
  }
  for (auto rectangle : rectangles) {
    copy(rectangle.getX(), rectangle.getY(), rectangle.getWidth(), rectangle.getHeight());
  }
  completeWrites();
  if (auto *presenter = this->presenter()) {
    co_await presenter->showSurface();
  }
  showing_.flushed(context.replyTarget().server);
  context.reply();
}

base::rpc::Handled ConnectorOutput::watch(WatchContext context) {
  if (context.params().getSince() != generation_) {
    answer(context);
  } else {
    watchers_.push_back(std::move(context));
  }
  co_return;
}

// The whole framebuffer is copied before unblanking, since a caller need not flush while dark.
// Blanked, the link goes off behind the black so the display can sleep, as the panel's backlight
// goes off; unblanked, it comes on before the picture does.
base::rpc::Handled ConnectorOutput::blank(BlankContext context) {
  auto blanked = context.params().getBlanked();
  auto *presenter = this->presenter();
  if (presenter && (blanked != blanked_)) {
    blanked_ = blanked;
    if (!blanked) {
      copy(0, 0, width_, height_);
      completeWrites();
      if (link_) {
        co_await link_(true);
      }
    }
    co_await presenter->blank(blanked);
    if (blanked && link_) {
      co_await link_(false);
    }
  }
  context.reply();
}

base::rpc::Handled ConnectorOutput::showing(ShowingContext context) {
  showing_.watch(std::move(context));
  co_return;
}

base::rpc::Handled ConnectorOutput::brightness(BrightnessContext context) {
  context.fail(SystemCallError::kNoCall);
  co_return;
}

base::rpc::Handled ConnectorOutput::setBrightness(SetBrightnessContext context) {
  context.fail(SystemCallError::kNoCall);
  co_return;
}

// The pipe's cursor while it is lit, as the panel's; while dark, the compositor draws none.
base::rpc::Handled ConnectorOutput::setCursor(SetCursorContext context) {
  auto *presenter = this->presenter();
  if (!presenter || !presenter->hasCursor()) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  auto parameters = context.params();
  if (!cursorFits(parameters)) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  co_await presenter->setCursor(parameters.getPixels().begin(), parameters.getWidth(),
                                parameters.getHeight(), parameters.getHotspotX(),
                                parameters.getHotspotY());
  context.reply();
}

base::rpc::Handled ConnectorOutput::moveCursor(MoveCursorContext context) {
  auto *presenter = this->presenter();
  if (!presenter || !presenter->hasCursor()) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }
  auto parameters = context.params();
  co_await presenter->moveCursor(parameters.getX(), parameters.getY(), parameters.getVisible());
  context.reply();
}

// Kept while dark, and given to the pipe that lights it (show).
base::rpc::Handled ConnectorOutput::setColor(SetColorContext context) {
  auto blocks = blocksOf(context.params().getTransform());
  if (!blocks || context.params().getWithPicture()) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  convert(*blocks);
  context.reply();
}

void ConnectorOutput::convert(const ColorBlocks &blocks) {
  color_ = blocks;
  if (presenter_) {
    presenter_->setColor(color_);
  }
}

void ConnectorOutput::forget(const base::rpc::Server &caller) {
  std::erase_if(watchers_, [&caller](const WatchContext &context) {
    return context.replyTarget().server == &caller;
  });
  showing_.forget(&caller);
}

std::optional<Route> routeFor(const Connector &connector, const display::Edid &edid,
                              const display::Timing &timing, const std::optional<dp::Link> &link,
                              bool hdr) {
  Route route;
  if (hdr) {
    route.signal.hdr = display::color::hdrOf(edid.color);
    if (!route.signal.hdr) {
      return std::nullopt;
    }
  }
  route.signal.rangeSelectable = edid.color.rgbRangeSelectable;
  // The lower of two limits on the TMDS clock, each zero where there is none.
  auto lower = [](uint32_t one, uint32_t other) {
    return one && other ? std::min(one, other) : std::max(one, other);
  };

  if (connector.tmds()) {
    auto limit = lower(edid.maxTmdsKhz, connector.adaptor ? connector.adaptor->maxTmdsKhz : 0);
    auto deep =
        hdr && edid.deepColor30 && (connector.path.transmitter < std::size(kPhyPllPixclkResync));
    auto format = tmdsFormatFor(timing, limit, edid.scdc, deep);
    if (!format) {
      return std::nullopt;
    }
    route.signal.format = *format;
    return route;
  }

  if (!connector.sink) {
    return hdr ? std::nullopt : std::optional(route);
  }
  const auto &sink = *connector.sink;
  if ((sink.tmdsLimitKhz && (timing.pixelClockKhz > sink.tmdsLimitKhz)) ||
      (hdr && !sink.vscColorimetry)) {
    return std::nullopt;
  }
  // Behind a branch device's HDMI port the display takes HDMI's deep color, at its clock; otherwise
  // its EDID gives the depth it takes.
  constexpr uint8_t kHdmiPort = 2;
  auto deep = edid.color.bitsPerComponent >= 10;
  if (sink.capabilities.branch() && (sink.capabilities.downstreamType() == kHdmiPort)) {
    auto format =
        tmdsFormatFor(timing, lower(edid.maxTmdsKhz, sink.tmdsLimitKhz), true, edid.deepColor30);
    deep = format && (format->bits == 10);
  }
  auto within = link ? link : connector.maxLink();
  auto stream = within ? streamFor(*within, timing, edid.ycbcr422, hdr && deep) : std::nullopt;
  if (!stream) {
    return std::nullopt;
  }
  route.signal.format = stream->format;
  route.link = stream->link;
  return route;
}

std::vector<OfferedMode> offeredModes(const Connector &connector,
                                      const std::optional<dp::Link> &link) {
  std::vector<OfferedMode> offered;
  if (connector.edid.empty()) {
    return offered;
  }
  auto edid = display::parseEdid(connector.edid);
  if (!edid) {
    return offered;
  }
  for (const auto &timing : edid->timings) {
    auto fits = (timing.width <= ConnectorOutput::kMaxWidth) &&
                (timing.height <= ConnectorOutput::kMaxHeight);
    auto again = std::ranges::any_of(offered, [&timing](const OfferedMode &earlier) {
      return (earlier.timing.width == timing.width) && (earlier.timing.height == timing.height) &&
             (earlier.timing.refreshMillihertz() == timing.refreshMillihertz());
    });
    if (!fits || timing.interlaced || again) {
      continue;
    }
    if (auto route = routeFor(connector, *edid, timing, link, false)) {
      offered.push_back({timing, route->signal.format.encoding != Encoding::kRgb,
                         routeFor(connector, *edid, timing, link, true).has_value()});
    }
  }
  return offered;
}

AmdDisplay::AmdDisplay(base::Executor &executor, Presenter &presenter, PanelOutput &panel,
                       Accelerators &accelerators)
    : executor_(executor), presenter_(presenter), panel_(panel), makeAccelerator_(accelerators),
      panelChannels_([&panel](const base::rpc::Server &caller) { panel.forget(caller); }) {}

void AmdDisplay::attach(const Connectors &connectors) {
  connectors_ = &connectors;
  for (size_t index = 0; index < connectors.all().size(); ++index) {
    Lit lit;
    lit.output = std::make_unique<ConnectorOutput>();
    auto *output = lit.output.get();
    lit.channels = std::make_unique<display::OutputChannels>(
        [output](const base::rpc::Server &caller) { output->forget(caller); });
    connectorOutputs_.push_back(std::move(lit));
  }
  changed();
}

void AmdDisplay::attachLighting(ConnectorLighting &lighting) {
  lighting_ = &lighting;
  changed();
}

void AmdDisplay::changed() { executor_.spawn(reconcile()); }

void AmdDisplay::linkLost(uint32_t identifier) { executor_.spawn(restoreLink(identifier)); }

base::Task AmdDisplay::restoreLink(uint32_t identifier) {
  co_await acquire();
  if (lighting_ && !suspended_ && (identifier >= 1) && (identifier <= connectorOutputs_.size()) &&
      connectorOutputs_[identifier - 1].output->lit()) {
    const auto &connector = connectors_->all()[identifier - 1];
    if (!co_await lighting_->restoreLink(connector)) {
      base::logWarning("%s: its link did not come back.", connector.name.c_str());
    }
  }
  release();
}

Presenter *AmdDisplay::presenterFor(uint32_t identifier) {
  if (identifier == 0) {
    return &presenter_;
  }
  if (identifier > connectorOutputs_.size()) {
    return nullptr;
  }
  auto *presenter = connectorOutputs_[identifier - 1].output->presenter();
  return (presenter && presenter->lit()) ? presenter : nullptr;
}

std::vector<Presenter *> AmdDisplay::presenters() {
  std::vector<Presenter *> all{&presenter_};
  for (const auto &lit : connectorOutputs_) {
    if (auto *presenter = lit.output->presenter()) {
      all.push_back(presenter);
    }
  }
  return all;
}

base::Async<bool> AmdDisplay::acquire() {
  while (busy_) {
    co_await idle_;
  }
  busy_ = true;
  co_return true;
}

void AmdDisplay::release() {
  busy_ = false;
  idle_.notify();
}

// An output stays lit only for the display it was lit for. Then the change is reported, whatever
// it was.
base::Task AmdDisplay::reconcile() {
  co_await acquire();
  for (size_t index = 0; index < connectorOutputs_.size(); ++index) {
    const auto &connector = connectors_->all()[index];
    auto &lit = connectorOutputs_[index];
    if (lit.output->lit() && (!connector.connected || (connector.edid != lit.edid))) {
      base::logInfo("%s's display went or changed; putting its output out.",
                    connector.name.c_str());
      co_await putOut(index);
    }
  }
  for (size_t index = 0; index < connectorOutputs_.size(); ++index) {
    co_await verify(index);
  }
  ++generation_;
  for (auto &context : std::exchange(waiting_, {})) {
    describe(context);
  }
  release();
}

std::optional<dp::Link> AmdDisplay::verifiedLink(size_t index) const {
  const auto &lit = connectorOutputs_[index];
  if (lit.verifiedAt != connectors_->all()[index].changes) {
    return std::nullopt;
  }
  return lit.verified;
}

base::Async<bool> AmdDisplay::verify(size_t index) {
  const auto &connector = connectors_->all()[index];
  auto &lit = connectorOutputs_[index];
  if (!lighting_ || suspended_ || !connector.connected || !connector.sink ||
      connector.edid.empty() || lit.output->lit() || (firmwareShown_ == connector.identifier) ||
      (lit.verifiedAt == connector.changes)) {
    co_return false;
  }
  // As it was when training started, so a change meanwhile has it trained again.
  auto changes = connector.changes;
  auto link = co_await lighting_->verifyLink(connector);
  lit.verifiedAt = changes;
  lit.verified = link.value_or(dp::Link{});
  co_return true;
}

base::Async<SystemCallError> AmdDisplay::light(size_t index, const display::Timing &timing,
                                               bool hdr) {
  const auto &connector = connectors_->all()[index];
  auto &lit = connectorOutputs_[index];
  // A DisplayPort display whose link was not trained since it changed is first, and may then not
  // carry the mode.
  if (connector.sink && co_await verify(index)) {
    auto link = verifiedLink(index);
    auto edid = display::parseEdid(connector.edid);
    if (!link || !edid || !routeFor(connector, *edid, timing, link, hdr)) {
      base::logInfo("%s: its link, %s, does not carry %ux%u (%u kHz).", connector.name.c_str(),
                    link ? link->describe().c_str() : "untrained", timing.width, timing.height,
                    timing.pixelClockKhz);
      co_return SystemCallError::kNoCall;
    }
  }
  ConnectorLighting::Surface surface;
  auto result = co_await lighting_->light(connector, timing, verifiedLink(index), hdr, surface);
  if (result != SystemCallError::kSuccess) {
    co_return result;
  }
  lit.timing = timing;
  lit.hdr = hdr;
  lit.edid = connector.edid;
  lit.output->show(
      timing.width, timing.height, &surface, lighting_->presenter(connector),
      [this, index](bool on) { return lighting_->powerLink(connectors_->all()[index], on); });
  co_return SystemCallError::kSuccess;
}

base::Async<bool> AmdDisplay::putOut(size_t index) {
  auto &lit = connectorOutputs_[index];
  if (lit.output->lit()) {
    if (!suspended_) {
      co_await lighting_->putOut(connectors_->all()[index]);
    }
    lighting_->forgetCursor(connectors_->all()[index]);
    lit.output->putOut();
    lit.edid.clear();
  }
  co_return true;
}

base::Async<bool> AmdDisplay::suspend() {
  co_await acquire();
  sleeping_.clear();
  for (size_t index = 0; index < connectorOutputs_.size(); ++index) {
    auto &lit = connectorOutputs_[index];
    if (lit.output->lit()) {
      co_await lighting_->putOut(connectors_->all()[index]);
      lit.output->show(lit.output->width(), lit.output->height(), nullptr, nullptr);
      sleeping_.push_back(index);
    }
  }
  suspended_ = true;
  release();
  co_return true;
}

base::Async<bool> AmdDisplay::resume() {
  co_await acquire();
  suspended_ = false;
  auto changed = false;
  for (auto index : std::exchange(sleeping_, {})) {
    const auto &connector = connectors_->all()[index];
    auto &lit = connectorOutputs_[index];
    if (connector.connected && (connector.edid == lit.edid) &&
        (co_await light(index, lit.timing, lit.hdr) == SystemCallError::kSuccess)) {
      continue;
    }
    base::logInfo("%s's output stays out after waking.", connector.name.c_str());
    lighting_->forgetCursor(connector);
    lit.output->putOut();
    lit.edid.clear();
    changed = true;
  }
  if (changed) {
    ++generation_;
    for (auto &context : std::exchange(waiting_, {})) {
      describe(context);
    }
  }
  release();
  co_return true;
}

// The panel, then each connector: the modes of a connected display are offeredModes', and an
// output is lit while its connector has the display it was lit for.
void AmdDisplay::describe(OutputsContext &context) const {
  auto connectors = connectors_ ? connectors_->all() : std::span<const Connector>();
  context.results().setGeneration(generation_);
  auto outputs = context.results().initOutputs(static_cast<unsigned>(1 + connectors.size()));

  const auto &mode = presenter_.mode();
  auto panel = outputs[0];
  panel.setIdentifier(0);
  const Connector *shown = nullptr;
  if (firmwareShown_) {
    shown = &connectors[*firmwareShown_ - 1];
    panel.setConnector(shown->name.c_str());
    if (!shown->edid.empty()) {
      panel.setEdid(capnp::Data::Reader(shown->edid.data(), shown->edid.size()));
    }
  } else {
    panel.setConnector("eDP");
    panel.setBuiltIn(true);
    if (!panelEdid_.empty()) {
      panel.setEdid(capnp::Data::Reader(panelEdid_.data(), panelEdid_.size()));
    }
  }
  panel.setConnected(true);
  panel.setColorTransform(true);
  display::setMode(panel.initModes(1)[0], mode.width, mode.height, presenter_.refreshMillihertz());
  panel.setLit(true);
  display::setMode(panel.initMode(), mode.width, mode.height, presenter_.refreshMillihertz());

  for (size_t index = 0; index < connectors.size(); ++index) {
    const auto &connector = connectors[index];
    const auto &lit = connectorOutputs_[index];
    auto output = outputs[static_cast<unsigned>(1 + index)];
    output.setIdentifier(connector.identifier);
    output.setConnector(connector.name.c_str());
    output.setColorTransform(true);
    // Its display is output 0's.
    if (&connector == shown) {
      output.initMode();
      continue;
    }
    output.setConnected(connector.connected);
    auto offered = offeredModes(connector, verifiedLink(index));
    if (lit.output->lit() && connector.connected && (connector.edid == lit.edid)) {
      auto shown = std::ranges::find(offered, lit.timing, &OfferedMode::timing);
      output.setLit(true);
      display::setMode(output.initMode(), lit.timing.width, lit.timing.height,
                       lit.timing.refreshMillihertz(),
                       (shown != offered.end()) && shown->subsampled, 0, lit.hdr);
    } else {
      output.initMode();
    }
    if (connector.edid.empty()) {
      continue;
    }
    output.setEdid(capnp::Data::Reader(connector.edid.data(), connector.edid.size()));
    auto modes = output.initModes(static_cast<unsigned>(offered.size()));
    for (size_t at = 0; at < offered.size(); ++at) {
      const auto &timing = offered[at].timing;
      display::setMode(modes[static_cast<unsigned>(at)], timing.width, timing.height,
                       timing.refreshMillihertz(), offered[at].subsampled, 0, offered[at].hdr);
    }
  }
  context.reply();
}

void AmdDisplay::panelEdid(std::vector<uint8_t> edid) {
  panelEdid_ = std::move(edid);
  changed();
}

void AmdDisplay::firmwareShows(uint32_t identifier) {
  firmwareShown_ = identifier;
  panel_.dropBacklight();
  changed();
}

void AmdDisplay::panelShown() {
  firmwareShown_.reset();
  changed();
}

base::rpc::Handled AmdDisplay::outputs(OutputsContext context) {
  if (context.params().getSince() == generation_) {
    waiting_.push_back(std::move(context));
  } else {
    describe(context);
  }
  co_return;
}

base::rpc::Handled AmdDisplay::output(OutputContext context) {
  auto identifier = context.params().getIdentifier();
  auto pair = base::Channel::create();
  if (identifier == 0) {
    panelChannels_.serve(executor_, std::move(pair.first), panel_);
  } else if (identifier <= connectorOutputs_.size()) {
    auto &lit = connectorOutputs_[identifier - 1];
    lit.channels->serve(executor_, std::move(pair.first), *lit.output);
  } else {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  context.handles.output = std::move(pair.second);
  context.reply();
  co_return;
}

// Output 0 stays lit at the mode it was lit in; a connector's output is lit at one of its display's
// modes, or put out, through the driver's ConnectorLighting. Every setting is checked before
// anything changes; if lighting one fails, those this call lit are put out again.
base::rpc::Handled AmdDisplay::configure(ConfigureContext context) {
  struct Change {
    size_t index;
    std::optional<display::Timing> timing;
    bool hdr = false;
    std::optional<ColorBlocks> color;
  };
  auto settings = context.params().getOutputs();
  std::vector<bool> named(1 + connectorOutputs_.size());
  std::vector<Change> changes;
  std::optional<ColorBlocks> panelColor;
  const auto &panelMode = presenter_.mode();
  for (auto setting : settings) {
    auto identifier = setting.getIdentifier();
    if ((identifier >= named.size()) || named[identifier]) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    named[identifier] = true;
    auto mode = setting.getMode();
    auto refresh = mode.getRefreshMillihertz();
    // No mode this driver lights offers variable refresh.
    if (setting.getLit() && mode.getMinimumRefreshMillihertz()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    std::optional<ColorBlocks> color;
    if (setting.getLit() && setting.hasTransform()) {
      color = blocksOf(setting.getTransform());
      if (!color) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
    }
    if (identifier == 0) {
      if (!setting.getLit()) {
        context.fail(SystemCallError::kNoCall);
        co_return;
      }
      if ((mode.getWidth() != panelMode.width) || (mode.getHeight() != panelMode.height) ||
          (refresh && (refresh != presenter_.refreshMillihertz())) || mode.getHdr()) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
      panelColor = color;
      continue;
    }
    const auto &connector = connectors_->all()[identifier - 1];
    if (!setting.getLit()) {
      changes.push_back({identifier - 1, std::nullopt, false, std::nullopt});
      continue;
    }
    if (!connector.connected || (firmwareShown_ == identifier)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    std::optional<OfferedMode> chosen;
    for (const auto &offered : offeredModes(connector, verifiedLink(identifier - 1))) {
      const auto &timing = offered.timing;
      if ((timing.width == mode.getWidth()) && (timing.height == mode.getHeight()) &&
          (!refresh || (timing.refreshMillihertz() == refresh))) {
        chosen = offered;
        break;
      }
    }
    if (!chosen || (mode.getHdr() && !chosen->hdr)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    changes.push_back({identifier - 1, chosen->timing, mode.getHdr(), std::move(color)});
  }
  auto lighting =
      std::ranges::any_of(changes, [](const Change &change) { return change.timing.has_value(); });
  if (lighting && !lighting_) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  co_await acquire();
  while (suspended_) {
    release();
    co_await idle_;
    co_await acquire();
  }
  std::vector<size_t> litHere;
  auto result = SystemCallError::kSuccess;
  auto changed = false;
  for (const auto &change : changes) {
    auto &lit = connectorOutputs_[change.index];
    const auto &connector = connectors_->all()[change.index];
    if (!change.timing) {
      changed = lit.output->lit() || changed;
      co_await putOut(change.index);
      continue;
    }
    if (lit.output->lit() && (lit.timing == *change.timing) && (lit.hdr == change.hdr) &&
        (lit.edid == connector.edid)) {
      if (change.color) {
        lit.output->convert(*change.color);
      }
      continue;
    }
    // The transform goes with the mode, so it is given while nothing is shown.
    auto was = lit.output->lit();
    auto verified = lit.verifiedAt;
    co_await putOut(change.index);
    if (change.color) {
      lit.output->convert(*change.color);
    }
    result = co_await light(change.index, *change.timing, change.hdr);
    // An output that was out and would not light is as it was, and saying it changed would have the
    // compositor, which lights what it finds out, try again at once without end.
    changed =
        changed || was || (result == SystemCallError::kSuccess) || (lit.verifiedAt != verified);
    if (result != SystemCallError::kSuccess) {
      break;
    }
    litHere.push_back(change.index);
  }
  if (result != SystemCallError::kSuccess) {
    for (auto index : litHere) {
      co_await putOut(index);
    }
  }
  if (changed) {
    ++generation_;
    for (auto &waiting : std::exchange(waiting_, {})) {
      describe(waiting);
    }
  }
  release();
  if (result != SystemCallError::kSuccess) {
    context.fail(result);
    co_return;
  }
  if (panelColor) {
    presenter_.setColor(*panelColor);
  }
  context.reply();
}

base::rpc::Handled AmdDisplay::accelerator(AcceleratorContext context) {
  // The gate's calls wait for bring-up to decide, so a finished server can still have one.
  std::erase_if(accelerators_, [](const Accelerator &accelerator) {
    return accelerator.server->finished() && accelerator.server->idle();
  });
  auto pair = base::Channel::create();
  Accelerator accelerator;
  accelerator.service = makeAccelerator_.accelerate(*context.replyTarget().server);
  accelerator.server =
      std::make_unique<rpc::Gpu::Server>(executor_, std::move(pair.first), *accelerator.service);
  accelerator.server->start();
  accelerators_.push_back(std::move(accelerator));
  context.handles.gpu = std::move(pair.second);
  context.reply();
  co_return;
}

void AmdDisplay::forget(const base::rpc::Server &caller) {
  std::erase_if(waiting_, [&caller](const OutputsContext &context) {
    return context.replyTarget().server == &caller;
  });
}
} // namespace desktop::amdgpu
