/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel display pipes
 *   Desktop Drivers
 **********************************************************/
#include "pipe.h"

#include "wait.h"

#include <algorithm>
#include <base/log.h>
#include <bit>

// The order is xe's on the XPS 13 (engine.cpp), and the register fields are Linux's i915 and xe
// display headers' (MIT).
namespace desktop::intel_gpu {
namespace {
using namespace std::chrono_literals;
using namespace reg;

constexpr uint32_t kFunctionEnable = 1u << 31; // TRANS_DDI_FUNC_CTL's
// TRANS_MSA_MISC: synchronous clock, RGB, and the bits per color; and in HDR, that a VSC packet
// says how pixels are encoded (DP_MSA_MISC_COLOR_VSC_SDP).
constexpr uint32_t msaMisc(unsigned bitsPerPixel, bool hdr) {
  return 0x1 |
         ((bitsPerPixel == 30)   ? (2u << 5)
          : (bitsPerPixel == 18) ? 0u
                                 : (1u << 5)) |
         (hdr ? 1u << 14 : 0);
}
// PIPE_MISC: HDR mode's precision, rounding by truncation, and the bits per color; and in HDR at 8,
// spatial dithering, since PQ's codes are too far apart there not to show.
constexpr uint32_t pipeMisc(unsigned bitsPerPixel, bool hdr) {
  constexpr uint32_t kDither = 1u << 4;
  return (1u << 23) | (1u << 8) |
         ((bitsPerPixel == 30)   ? (1u << 5)
          : (bitsPerPixel == 18) ? (2u << 5)
                                 : 0) |
         ((hdr && (bitsPerPixel < 30)) ? kDither : 0);
}
// PIPE_CHICKEN: PIXEL_ROUNDING_TRUNC_FB_PASSTHRU and PER_PIXEL_ALPHA_BYPASS_EN.
constexpr uint32_t kPipeChickenBits = (1u << 15) | (1u << 7);

// PLANE_COLOR_CTL with the plane's gamma off, and the color key's maximum with every alpha.
constexpr uint32_t kPlaneGammaDisable = 1u << 13;
constexpr uint32_t kKeyMaxAlpha = 0xff000000;

// TRANS_VRR_CTL's guardband, from display 13.
constexpr uint32_t vrrControl(uint32_t guardband) {
  return kVrrFlipLineEnable | (guardband & 0xffff);
}

} // namespace

base::Async<bool> Pipe::poll(uint32_t offset, uint32_t mask, uint32_t value,
                             std::chrono::milliseconds limit) {
  return pollFor(executor_, mmio_, onPipe(offset, index_), mask, value, limit, 1ms);
}

base::Async<bool> Pipe::waitVblank(std::chrono::milliseconds limit) {
  auto frame = read(kFrameCount);
  co_return co_await poll(kFrameCount, ~0u, frame + 1, limit) || (read(kFrameCount) != frame);
}

void Pipe::push() {
  if (variable_) {
    write(kPush, kPushEnable | kPushPsr | kPushSend);
  }
}

bool Pipe::running() const { return read(kTranscoderConfiguration) & kTranscoderEnable; }

void Pipe::programMarks(const watermarks::Values &marks) {
  for (unsigned level = 0; level < kWatermarkLevels; ++level) {
    write(kPlaneWatermark + 4 * level, marks.plane[level]);
  }
  write(kPlaneWatermarkTransition, marks.transition);
  write(kPlaneWatermarkSagv, marks.sagv);
  write(kPlaneWatermarkSagvTransition, marks.sagvTransition);
  write(kPlaneBuffer, marks.buffer);
  write(kPlaneMinBuffer, marks.minimumBuffer);
}

void Pipe::programCursorMarks(const watermarks::Values &marks) {
  for (unsigned level = 0; level < kWatermarkLevels; ++level) {
    write(kCursorWatermark + 4 * level, marks.cursor[level]);
  }
  write(kCursorWatermarkTransition, marks.cursorTransition);
  write(kCursorWatermarkSagv, marks.cursorSagv);
  write(kCursorWatermarkSagvTransition, marks.cursorSagvTransition);
}

uint32_t Pipe::stride(const Surface &surface) {
  return surface.stride / (surface.tiled ? kPlaneTileStrideUnit : kPlaneStrideUnit);
}

uint32_t Pipe::control(const Surface &surface) {
  return kPlaneEnable | surface.format | (surface.tiled ? kPlaneTiled4 : 0) |
         (surface.compressed ? kPlaneRenderDecompression : 0);
}

// The first plane, scanning out `surface`; the other four and the cursor off with no buffer but
// the cursor's share. The surface's write arms the update for the next frame.
void Pipe::programPlane(const Plan &plan, const Surface &surface) {
  const auto &timing = plan.timing;
  write(kPlaneStride, stride(surface));
  write(kPlanePosition, 0);
  write(kPlaneSize, ((timing.height - 1) << 16) | (timing.width - 1));
  write(kPlaneKeyValue, 0);
  write(kPlaneKeyMask, 0);
  write(kPlaneKeyMax, kKeyMaxAlpha);
  write(kPlaneOffset, 0);
  write(kPlaneChromaUpsampling, 0);
  write(kPlaneColor, kPlaneGammaDisable);
  tiled_ = surface.tiled;
  programMarks(marks());
  write(kLut3dControl, 0);
  write(kPlaneControl, control(surface));
  armPlane(surface.address);

  for (unsigned plane = 1; plane < kPlanes; ++plane) {
    auto step = plane * kPlaneStep;
    for (unsigned level = 0; level < kWatermarkLevels; ++level) {
      write(kPlaneWatermark + step + 4 * level, 0);
    }
    write(kPlaneWatermarkTransition + step, 0);
    write(kPlaneWatermarkSagv + step, 0);
    write(kPlaneWatermarkSagvTransition + step, 0);
    write(kPlaneBuffer + step, 0);
    write(kPlaneMinBuffer + step, 0);
    write(kPlaneControl + step, 0);
    write(kPlaneSurface + step, 0);
  }
  programCursorMarks({});
  write(kCursorBuffer, marks_.linear.cursorBuffer);
  write(kCursorControl, 0);
  write(kCursorPosition, 0);
  armCursor(0);
  cursorOn_ = false;
  shown_ = true;
}

void Pipe::armPlane(uint32_t address) {
  planeAddress_ = address;
  write(kPlaneSurface, address);
}

void Pipe::armCursor(uint32_t address) {
  cursorAddress_ = address;
  write(kCursorBase, address);
}

// The shares of a lit pipe's plane and cursor change at the frame after both are armed again, as
// Linux writes a plane whose buffer alone changed (skl_ddb_add_affected_planes).
bool Pipe::setMarks(const Marks &marks) {
  if ((std::exchange(marks_, marks) == marks) || !shown_) {
    return false;
  }
  programMarks(this->marks());
  write(kCursorBuffer, marks_.linear.cursorBuffer);
  if (cursorOn_) {
    programCursorMarks(marks_.linear);
  }
  armCursor(cursorAddress_);
  armPlane(planeAddress_);
  push();
  return true;
}

// skl_write_cursor_wm where the cursor turns on or off, then i9xx_cursor_update_arm's order:
// CUR_CTL before CUR_POS, and CUR_BASE always, last, which arms them all, or CUR_CTL itself where
// it turns the cursor on.
void Pipe::placeCursor(const Plan &plan, const Cursor &cursor) {
  writeCursor(plan, cursor);
  push();
}

void Pipe::writeCursor(const Plan &plan, const Cursor &cursor) {
  auto [address, x, y, shown] = cursor;
  auto side = static_cast<int32_t>(kCursorSide);
  shown = shown && address && (x > -side) && (y > -side) &&
          (x < static_cast<int32_t>(plan.timing.width)) &&
          (y < static_cast<int32_t>(plan.timing.height));
  if (shown != cursorOn_) {
    programCursorMarks(shown ? marks_.linear : watermarks::Values{});
    write(kCursorControl, shown ? kCursorArgb256 : 0);
    cursorOn_ = shown;
  }
  uint32_t position = 0;
  if (shown) {
    if (x < 0) {
      position |= kCursorXNegative;
      x = -x;
    }
    if (y < 0) {
      position |= kCursorYNegative;
      y = -y;
    }
    position |= ((static_cast<uint32_t>(y) & kCursorMagnitude) << 16) |
                (static_cast<uint32_t>(x) & kCursorMagnitude);
  }
  write(kCursorPosition, position);
  armCursor(shown ? address : 0);
}

bool Pipe::cursorShows(uint32_t address) const {
  return (read(kCursorSurfaceLive) & kSurfaceMask) == address;
}

// The transcoder and pipe: the stream's MSA, size and M/N, the timings, the context latency, the
// pipe's color, the line time, then the DDI function on and the timing generator at fixed or
// variable refresh.
void Pipe::configure(const Plan &plan, uint32_t function, bool variable) {
  compressAfter_.reset();
  stoppedFrame_.reset();
  const auto &timings = plan.transcoder;
  const auto &refresh = (variable && plan.variable) ? *plan.variable : plan.fixed;
  variable_ = variable && plan.variable;
  write(kMsaMisc, msaMisc(plan.bitsPerPixel, plan.hdr.has_value()));
  write(kPipeSource, timings.source);
  write(kPipeMisc, pipeMisc(plan.bitsPerPixel, plan.hdr.has_value()));
  write(kDataM, ((mode::Ratios::kTransferUnit - 1) << 25) | plan.ratios.dataM);
  write(kDataN, plan.ratios.dataN);
  write(kLinkM, plan.ratios.linkM);
  write(kLinkN, plan.ratios.linkN);
  write(kContextLatency, mode::kContextLatency);
  write(kTranscoderVsyncShift, 0);
  write(kTranscoderHtotal, timings.htotal);
  write(kTranscoderHblank, timings.hblank);
  write(kTranscoderHsync, timings.hsync);
  write(kTranscoderVtotal, timings.vtotal);
  write(kTranscoderVblank, timings.vblank);
  write(kTranscoderVsync, timings.vsync);
  write(kMinHblank, 0);
  write(kTranscoderMultiplier, 0);
  write(kTranscoderConfiguration, 0);
  write(kBottomColor, 0);
  writeColor();
  armColor();
  colorFrame_.reset();
  write(kLinetime, marks_.linear.linetime);
  modify(kPipeChicken, 0, kPipeChickenBits);
  write(kDdiFunction2, 0);
  write(kDdiFunction, function | kFunctionEnable);
  write(kVrrVmin, refresh.vmin);
  write(kVrrVmax, refresh.vmax);
  write(kVrrFlipline, refresh.flipline);
  write(kVrrVsync, timings.vrrVsync);
  write(kEmpAsSdp, timings.vrrVsync & 0xffff);
  write(kPush, kPushEnable | kPushPsr);
  write(kVrrControl, kVrrEnable | vrrControl(refresh.guardband));
}

base::Async<bool> Pipe::start(const Plan &plan, const Surface &surface) {
  write(kTranscoderConfiguration, kTranscoderEnable);
  if (!co_await poll(kTranscoderConfiguration, kTranscoderState, kTranscoderState, 100ms)) {
    base::logError("Transcoder %c did not start (%08x).", letter(), read(kTranscoderConfiguration));
    co_return false;
  }
  if (plan.hdr) {
    sendPacket(dp::colorimetryPacket(plan.bitsPerPixel / 3), kDipVscData,
               kDipVscEnable | kDipVscSoftware);
    sendPacket(dp::hdrPacket(*plan.hdr), kDipGmpData, kDipGmpEnable);
  }

  // The plane, from the next frame, compressed once it shows the surface.
  co_await waitVblank(100ms);
  programPlane(plan, surface);
  push();
  co_await waitVblank(100ms);
  if (auto compression = compressible(plan, surface)) {
    compress(*compression);
  }
  co_return true;
}

// hsw_write_infoframe: the packet off, its payload, its header last, which moves the whole packet
// to the transcoder's clock, and the packet on.
void Pipe::sendPacket(const dp::Packet &packet, uint32_t data, uint32_t enable) {
  auto word = [](const uint8_t *bytes) {
    return bytes[0] | (bytes[1] << 8) | (bytes[2] << 16) | (uint32_t{bytes[3]} << 24);
  };
  modify(kVideoDipControl, enable, 0);
  for (uint32_t at = 0; at < packet.payload.size(); at += 4) {
    write(data + 4 + at, word(&packet.payload[at]));
  }
  write(data, word(packet.header.data()));
  modify(kVideoDipControl, 0, enable);
  (void)read(kVideoDipControl);
}

base::Async<bool> Pipe::hide(const Plan &plan) {
  // Compression off a frame before the plane goes off (Display WA #1198), and its setup undone. A
  // driver that stopped while the plane was compressed left it on, so that is taken as this one's.
  compressAfter_.reset();
  if (!index_) {
    if (mmio_.read(kFbcControl) & kFbcEnable) {
      compressing_ = true;
    }
    if (mmio_.read(kPipeClockGating2) & kFbcGatingDisable) {
      compressionSetUp_ = true;
    }
  }
  deactivate();
  co_await settle();
  disable();

  // The cursor and plane off with their watermarks and buffer.
  placeCursor(plan, {});
  programMarks(watermarks::Values{});
  write(kPlaneControl, 0);
  armPlane(0);
  shown_ = false;
  co_return true;
}

base::Async<bool> Pipe::stop(const Plan &plan) {
  if (running()) {
    modify(kTranscoderConfiguration, kTranscoderEnable, 0);
    if (!co_await poll(kTranscoderConfiguration, kTranscoderState, 0, 100ms)) {
      base::logError("Transcoder %c did not stop (%08x).", letter(),
                     read(kTranscoderConfiguration));
    }
  }
  write(kVrrControl, vrrControl(plan.fixed.guardband));
  (void)co_await poll(kVrrStatus, kVrrLive, 0, 100ms);
  write(kPush, 0);
  write(kDdiFunction2, 0);
  write(kDdiFunction, (uint32_t{plan.link.lanes} - 1) << 1);
  write(kScalerControl, 0);
  write(kScalerPosition, 0);
  write(kScalerSize, 0);
  write(kVideoDipControl, 0);
  co_return true;
}

// The plane's registers, its watermarks and buffer among them, are double-buffered and armed by
// the write to PLANE_SURF, so the stride, format, layout and watermarks change with the address at
// the same vertical blank, as Linux writes them before arming.
//
// A flip to a surface with the compressed one's format, stride and layout keeps compression on:
// as it lands the compressor makes again the lines FBC_DIRTY_RECT names (a flip nuke). The
// driver does not know which lines of a client's buffer changed, so it names the whole plane, as
// Linux does without damage. Any other flip turns compression off first, as intel_fbc_pre_update
// does, and landed turns it on again where the surface can be compressed.
//
// A change of color goes with the flip: its LUTs and CSC are written once an earlier change has
// latched, which writing them sooner would alter, and what arms them, the cursor and the plane is
// written together, away from the line the registers latch at.
base::Async<bool> Pipe::flip(const Plan &plan, const Surface &surface,
                             std::optional<Change> change) {
  if (change && (colorFrame_ == read(kFrameCount))) {
    co_await waitVblank(100ms);
  }
  auto compression = compressible(plan, surface);
  auto nuke = compressing_ && (compression == compression_);
  compressAfter_.reset();
  if (!nuke) {
    deactivate();
    co_await settle();
    if (!compression) {
      disable();
    }
  }
  if (std::exchange(tiled_, surface.tiled) != surface.tiled) {
    programMarks(marks());
  }
  write(kPlaneStride, stride(surface));
  write(kPlaneControl, control(surface));
  if (nuke) {
    // How much of the plane the compressor kept compressed, once, from the first flip a second
    // after compression went on.
    if (!loggedCompressing_ && (base::MonotonicClock::now() - compressedAt_ >= 1s)) {
      loggedCompressing_ = true;
      base::logInfo("Frame buffer compression held %u segments of the plane compressed.",
                    mmio_.read(kFbcStatus2) & kFbcCompressedSegments);
    }
    markDirty(plan.timing.height);
  }
  if (change) {
    color_ = std::move(change->color);
    logColor();
    writeColor();
    avoidLatch(plan);
    armColor();
    if (change->cursor) {
      writeCursor(plan, *change->cursor);
    }
  }
  armPlane(surface.address);
  push();
  if (compression && !nuke) {
    compressAfter_ = std::pair{surface.address, *compression};
  }
  co_return true;
}

// intel_fbc_check_plane on display 30: one of the formats FBC takes, here XRGB8888 and not
// XRGB2101010, and a CFB that fits at 4:1 or better. Tiling, flat CCS and the stride do not
// matter. Not once an underrun turned compression off.
std::optional<Pipe::Compression> Pipe::compressible(const Plan &plan,
                                                    const Surface &surface) const {
  if (compressionFailed_ || !plan.compressedCapacity || (surface.format != kPlaneFormatXrgb8888)) {
    return std::nullopt;
  }
  auto layout =
      fbc::layout(plan.timing.width, plan.timing.height, surface.stride, plan.compressedCapacity);
  if (!layout) {
    return std::nullopt;
  }
  return Compression{.format = surface.format,
                     .stride = surface.stride,
                     .tiled = surface.tiled,
                     .compressed = surface.compressed,
                     .height = plan.timing.height,
                     .base = plan.compressedBase,
                     .layout = *layout};
}

void Pipe::markDirty(uint32_t height) {
  mmio_.write(kFbcDirtyRect, (height - 1) << kFbcDirtyEndShift);
}

// __intel_fbc_enable's setup where it is not set up: the whole plane dirty, the compressor's clock
// ungated (wa_18038517565) and the CFB's base. Then intel_fbc_activate: ivb_fbc_activate's
// override of the CFB's stride, the control written first without the enable
// (wa_14019417088), the dirty rectangle on, compression on, and snb_fbc_nuke, which has the
// compressor make the CFB again.
void Pipe::compress(const Compression &compression) {
  markDirty(compression.height);
  if (!compressionSetUp_) {
    mmio_.modify(kPipeClockGating2, 0, kFbcGatingDisable);
    mmio_.write(kFbcBase, compression.base);
    compressionSetUp_ = true;
  }
  const auto &layout = compression.layout;
  mmio_.write(kFbcStride, layout.strideOverride ? (kFbcStrideOverride | layout.strideOverride) : 0);
  auto control = static_cast<uint32_t>(std::countr_zero(layout.limit)) << kFbcLimitShift;
  mmio_.write(kFbcControl, control);
  mmio_.write(kFbcDirtyControl, kFbcDirtyRectEnable);
  mmio_.write(kFbcControl, kFbcEnable | control);
  mmio_.write(kFbcRenderState, kFbcNuke);
  (void)mmio_.read(kFbcRenderState);
  compressing_ = true;
  compression_ = compression;
  compressedAt_ = base::MonotonicClock::now();
  if (!std::exchange(announcedCompression_, true)) {
    base::logInfo("Pipe A's plane is compressed: %u:1 at worst, into %u KB of stolen memory "
                  "at %u KB.",
                  layout.limit, layout.bytes >> 10, compression.base >> 10);
  }
}

// ilk_fbc_deactivate.
void Pipe::deactivate() {
  if (!std::exchange(compressing_, false)) {
    return;
  }
  mmio_.write(kFbcDirtyControl, 0);
  mmio_.modify(kFbcControl, kFbcEnable, 0);
  stoppedFrame_ = read(kFrameCount);
}

base::Async<bool> Pipe::settle() {
  auto frame = std::exchange(stoppedFrame_, std::nullopt);
  if (frame && (read(kFrameCount) == *frame)) {
    co_await waitVblank(100ms);
  }
  co_return true;
}

// __intel_fbc_disable's wa_18038517565: the compressor's clock gated again.
void Pipe::disable() {
  if (std::exchange(compressionSetUp_, false)) {
    mmio_.modify(kPipeClockGating2, kFbcGatingDisable, 0);
  }
}

// With interrupts, looked for once at the start and again at each flip done or vblank, the
// vblank's unmasked only while a flip waits. The timer wakes a wait at its limit, and one that
// finds the flip landed only then, with no interrupt since it began, turns interrupts off for
// flips.
base::Async<bool> Pipe::landed(uint32_t address, std::chrono::milliseconds limit) {
  auto shown = co_await awaitLive(kPlaneSurfaceLive, address, limit);
  auto after = std::exchange(compressAfter_, std::nullopt);
  if (shown && after && (after->first == address) && !compressionFailed_) {
    compress(after->second);
  }
  co_return shown;
}

base::Async<bool> Pipe::cursorLanded(uint32_t address, std::chrono::milliseconds limit) {
  co_return co_await awaitLive(kCursorSurfaceLive, address, limit);
}

base::Async<bool> Pipe::awaitLive(uint32_t live, uint32_t address,
                                  std::chrono::milliseconds limit) {
  if (!interrupting_) {
    co_return co_await poll(live, kSurfaceMask, address, limit);
  }
  auto deadline = base::MonotonicClock::now() + limit;
  if (!waiting_++) {
    raised_ = 0;
    unmask(kPipeVblank, true);
  }
  flipTimer_.setAfter(limit);
  flipTimerArmed_.notify();
  auto interrupts = interrupts_;
  auto shown = false;
  auto late = false;
  for (;;) {
    shown = (read(live) & kSurfaceMask) == address;
    late = base::MonotonicClock::now() >= deadline;
    if (shown || late) {
      break;
    }
    co_await raisedWaiters_;
  }
  auto raised = raised_;
  if (!--waiting_) {
    unmask(kPipeVblank, false);
    (void)flipTimer_.cancel();
  }

  auto plane = live == kPlaneSurfaceLive;
  if (shown && late && (interrupts_ == interrupts)) {
    base::logError("%s's %s landed with no interrupt from the pipe; polling for flips from now on.",
                   name_.c_str(), plane ? "flip" : "cursor");
    interrupting_ = false;
  } else if (plane && shown && (interrupts_ != interrupts) && !(raised & kPipePlaneFlipDone) &&
             !std::exchange(loggedVblankOnly_, true)) {
    base::logInfo("%s's flip landed with a vblank but no flip done interrupt.", name_.c_str());
  }
  co_return shown;
}

void Pipe::powered(bool on) {
  if (on == powered_) {
    return;
  }
  if (!on && interrupting_) {
    resetInterrupts();
  }
  powered_ = on;
  if (on && interrupting_) {
    enableInterrupts();
  }
}

void Pipe::takeInterrupts() {
  if (std::exchange(interrupting_, true)) {
    return;
  }
  flipTimer_ = base::Timer::create();
  executor_.spawn(watchFlips());
  if (powered_) {
    resetInterrupts();
    enableInterrupts();
  }
}

// gen8_irq_power_well_post_enable: flip done, vblank and underrun enabled, as xe enables them on
// the XPS 13, and flip done and underrun unmasked, with the vblank too while a flip waits.
void Pipe::enableInterrupts() {
  for (unsigned clear = 0; clear < 2; ++clear) {
    write(kPipeInterruptIdentity, ~0u);
    (void)read(kPipeInterruptIdentity);
  }
  unmasked_ = kPipePlaneFlipDone | kPipeUnderrun | (waiting_ ? kPipeVblank : 0);
  write(kPipeInterruptEnable, kPipeVblank | kPipePlaneFlipDone | kPipeUnderrun);
  write(kPipeInterruptMask, ~unmasked_);
  (void)read(kPipeInterruptMask);
}

// gen8_irq_power_well_pre_disable: masked, disabled and cleared before its well goes
// off.
void Pipe::resetInterrupts() {
  write(kPipeInterruptMask, ~0u);
  (void)read(kPipeInterruptMask);
  write(kPipeInterruptEnable, 0);
  for (unsigned clear = 0; clear < 2; ++clear) {
    write(kPipeInterruptIdentity, ~0u);
    (void)read(kPipeInterruptIdentity);
  }
  unmasked_ = 0;
}

void Pipe::unmask(uint32_t bits, bool unmasked) {
  auto wanted = unmasked ? (unmasked_ | bits) : (unmasked_ & ~bits);
  if (!powered_ || (wanted == unmasked_)) {
    return;
  }
  unmasked_ = wanted;
  write(kPipeInterruptMask, ~unmasked_);
}

// The pipe's part of gen11_display_irq_handler.
void Pipe::interrupt() {
  auto raised = powered_ ? read(kPipeInterruptIdentity) : 0;
  if (!raised) {
    return;
  }
  write(kPipeInterruptIdentity, raised);
  ++interrupts_;
  raised_ |= raised;
  if (raised & kPipeUnderrun) {
    // As Linux reports an underrun: once, until the pipe is lit again. Compression goes off and,
    // as intel_fbc_underrun_work_fn leaves it, stays off; the next flip or darkening undoes its
    // setup, a frame on.
    unmask(kPipeUnderrun, false);
    auto compressed = compressionSetUp_ && !compressionFailed_;
    if (compressed) {
      compressionFailed_ = true;
      compressAfter_.reset();
      deactivate();
    }
    base::logError("Pipe %c underran: its plane's buffer emptied while it scanned out %08x. Not "
                   "reported again until it is next lit.%s",
                   letter(), read(kPlaneSurfaceLive) & kSurfaceMask,
                   compressed ? " Frame buffer compression is off until the driver restarts." : "");
  }
  if (raised & (kPipeVblank | kPipePlaneFlipDone)) {
    raisedWaiters_.notify();
  }
}

base::Task Pipe::watchFlips() {
  for (;;) {
    auto status = co_await base::Awaitable(executor_, flipTimer_.handle());
    if (status != SystemCallError::kSuccess) {
      base::logError("%s's flip timer failed with %ld.", name_.c_str(), static_cast<long>(status));
      co_return;
    }
    // Signaled until armed again, which a wait does before it can need the timer.
    raisedWaiters_.notify();
    co_await flipTimerArmed_;
  }
}

// intel_vrr's fastset between fixed and variable refresh: the timing generator's maximum, and
// pushes from the next frame.
void Pipe::setVariable(const Plan &plan, bool variable) {
  if (!plan.variable || (std::exchange(variable_, variable) == variable)) {
    return;
  }
  const auto &refresh = variable ? *plan.variable : plan.fixed;
  write(kVrrVmin, refresh.vmin);
  write(kVrrVmax, refresh.vmax);
  write(kVrrFlipline, refresh.flipline);
  write(kPush, kPushEnable | kPushPsr | (variable ? kPushSend : 0));
}

// intel_vblank_evade: what is armed latches at the vertical blank less the guardband, which is that
// of the longest frame until a push is sent and then of the shortest. The scanline counter reads a
// line behind (intel_crtc_scanline_offset).
void Pipe::avoidLatch(const Plan &plan) const {
  constexpr uint64_t kEvasionMicroseconds = 100;
  auto variable = variable_ && plan.variable && !(read(kPush) & kPushSend);
  const auto &refresh = variable ? *plan.variable : plan.fixed;
  auto latch = refresh.vmax + 1 - refresh.guardband;
  auto close = static_cast<uint32_t>(kEvasionMicroseconds * plan.timing.pixelClockKhz /
                                     (uint64_t{plan.timing.horizontalTotal} * 1000)) +
               1;
  auto deadline = base::MonotonicClock::now() + 1ms;
  for (;;) {
    auto line = (read(kScanline) & kScanlineMask) + 1;
    if ((line >= latch) || (line + close < latch) || (base::MonotonicClock::now() >= deadline)) {
      return;
    }
  }
}

void Pipe::setColor(color::PipeColor color, bool lit) {
  if (color == color_) {
    return;
  }
  color_ = std::move(color);
  logColor();
  if (lit) {
    writeColor();
    armColor();
    push();
  }
}

void Pipe::logColor() const {
  if (!color_.converts()) {
    base::logDebug("The pipe converts nothing of what it shows.");
  } else {
    const auto &c = color_.coefficients;
    base::logDebug("The pipe converts what it shows: degamma %s, CSC %s %04x %04x %04x / %04x %04x "
                   "%04x / %04x %04x %04x, gamma %s.",
                   color_.degamma.empty() ? "off" : "on", color_.csc ? "on" : "off", c[0], c[1],
                   c[2], c[3], c[4], c[5], c[6], c[7], c[8],
                   color_.gamma.empty() ? "off"
                   : color_.logarithmic ? "logarithmic"
                                        : "10-bit");
  }
}

// intel_color_load_luts, then intel_color_commit_noarm's CSC and commit_arm's modes, as xe wrote
// them for Hyprland's matrix on the XPS 13. From display 30 the LUTs are double-buffered as the
// CSC is (HAS_DOUBLE_BUFFERED_LUT), so all of it may be written while the pipe scans out and
// changes together at the frame after the modes are written. A LUT bypassed is not written.
void Pipe::writeColor() {
  constexpr uint32_t kRegister = 4;
  if (!color_.degamma.empty()) {
    // The index is written alone first: with auto-increment set, the hardware seems to ignore it.
    write(kDegammaIndex, 0);
    write(kDegammaIndex, kDegammaAutoIncrement);
    for (auto word : color_.degamma) {
      write(kDegammaData, word);
    }
    write(kDegammaIndex, 0);
  }
  if (color_.csc) {
    // Each row's first two coefficients share a register, the third has the next to itself.
    const auto &c = color_.coefficients;
    for (uint32_t row = 0; row < 3; ++row) {
      write(kCscPreOffset + row * kRegister, 0);
    }
    for (uint32_t row = 0; row < 3; ++row) {
      write(kCscCoefficients + 2 * row * kRegister, (uint32_t{c[row * 3]} << 16) | c[row * 3 + 1]);
      write(kCscCoefficients + (2 * row + 1) * kRegister, uint32_t{c[row * 3 + 2]} << 16);
    }
    for (uint32_t row = 0; row < 3; ++row) {
      write(kCscPostOffset + row * kRegister, color_.offsets[row]);
    }
  }
  if (!color_.gamma.empty()) {
    write(kPaletteIndex, 0);
    write(kPaletteIndex, kPaletteAutoIncrement);
    for (auto word : color_.gamma) {
      write(kPaletteData, word);
    }
    // Reset, as Linux leaves it, so the index does not run on into a later write.
    write(kPaletteIndex, 0);
    for (uint32_t channel = 0; channel < 3; ++channel) {
      auto maximum = color_.gammaMaximum[channel];
      if (color_.logarithmic) {
        write(kPaletteMaximum + channel * kRegister, maximum);
      }
      write(kPaletteExtendedMaximum + channel * kRegister, maximum);
      write(kPaletteExtended2Maximum + channel * kRegister, maximum);
    }
  }
}

void Pipe::armColor() {
  write(kGammaMode, color_.gammaMode());
  write(kCscMode, color_.cscMode());
  colorFrame_ = read(kFrameCount);
}
} // namespace desktop::intel_gpu
