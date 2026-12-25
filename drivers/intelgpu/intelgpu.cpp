/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel GPU driver: the built-in panel
 *   Desktop Drivers
 **********************************************************/
#include "../firmwarefb/pixels.h"
#include "../gpuservice/connections.h"
#include "../sensors/sensors.h"
#include "aux.h"
#include "color.h"
#include "dmc.h"
#include "engine.h"
#include "fbc.h"
#include "gpu.h"
#include "mode.h"
#include "phy.h"
#include "present.h"
#include "registers.h"
#include "vbt.h"
#include "watermarks.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <display.rpc.h>
#include <display/edid.h>
#include <display/outputs.h>
#include <display/showing.h>
#include <exception>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// A driver for Intel's Xe3 graphics (the XPS 13's Wildcat Lake, 8086:fd80): its display, the
// built-in eDP panel, lit by the driver's own modeset (Engine) at the mode its EDID prefers, with
// pixels the processor copies into one of two surfaces in stolen memory and flips to at a vertical
// blank, the backlight, and blanking by panel power; and once the panel is lit, the GTs beside it
// (Gpu), as far as their GuCs. Where the driver cannot light the panel itself, or
// `intelgpu.modeset=0` asks it not to, it keeps the plane firmware lit, as its first step did. See
// drivers/intelgpu/README.md.
//
// Register offsets and the order of operations follow Linux's i915 and xe display code (MIT),
// checked against traces of xe on the laptop.
namespace desktop::intel_gpu {
namespace {
constexpr size_t kPageSize = 0x1000;

// Configuration space: BAR 2's two halves, and ASLS, the ACPI OpRegion's physical address. PciBus
// publishes BAR 2 empty, since the firmware framebuffer is in it, so its address is read here.
constexpr size_t kBar2 = 0x18;
constexpr size_t kAsls = 0xfc;
constexpr uint64_t kBarAddressMask = ~uint64_t{0xf};

// BAR 0: the registers, and the GGTT eight megabytes in.
constexpr size_t kRegistersSize = 0x1000000;

using namespace reg;

// The dimmest the backlight is driven where the VBT gives no minimum: the XPS 13's VBT's 6 of 255.
constexpr uint32_t kDefaultFloor = 6;
constexpr uint32_t kFloorScale = 255;
// intel_backlight's clamp on the VBT's minimum.
constexpr uint32_t kFloorLimit = 64;

// The command-line option that keeps firmware's lighting rather than the driver's own.
constexpr const char *kModesetOption = "intelgpu.modeset";
// The command-line option that leaves the GTs as firmware left them.
constexpr const char *kGtOption = "intelgpu.gt";
// The command-line option that, as 0, leaves the panel's plane uncompressed.
constexpr const char *kFbcOption = "intelgpu.fbc";

// Configuration space: the device ID and the revision, which the GuC is told.
constexpr size_t kDeviceId = 0x02;
constexpr size_t kRevision = 0x08;

// The DMC firmware for display 30.02, under the name linux-firmware gives it.
constexpr const char *kDmcPath = "/Desktop/Firmware/i915/xe3lpd_3002_dmc.bin";

// GGC, in BAR 0's copy of the graphics device's configuration: the stolen memory's size in units
// of 32 MB, less the WOPCM's 8 MB at its top.
constexpr uint32_t kGgc = 0x108040;
constexpr uint64_t kStolenUnit = 32ull << 20;
constexpr uint64_t kWopcm = 8ull << 20;
// GFX_FLSH_CNTL, which empties the write buffer GGTT updates pass through.
constexpr uint32_t kGfxFlush = 0x101008;
constexpr uint32_t kGfxFlushEnable = 1u << 0;

// Stolen memory starts this far into BAR 2, after the GGTT.
constexpr uint64_t kStolenOffset = 8ull << 20;

// The driver's surfaces in stolen memory, and their GGTT addresses: each at a 16 MB boundary,
// away from GGTT address zero, which PLANE_SURF uses for "none".
constexpr uint64_t kSurfaceAlignment = 64ull << 10;
constexpr uint32_t kGgttSlot = 16u << 20;
// The cursor's two pictures after the surfaces in stolen memory, and at this GGTT address, below
// the first surface's.
constexpr uint32_t kCursorGgtt = 8u << 20;
// Frame buffer compression's CFB takes the rest of stolen memory from the page after them, as far
// as FBC reaches: ILK_DPFC_CB_BASE holds offsets below 256 MB (intel_fbc_cfb_base_max).
constexpr uint64_t kCfbReach = 256ull << 20;

// The south display's PWM counts a 38.4 MHz clock (cnp_setup_backlight's rawclk), and the VBT gives
// its frequency.
constexpr uint32_t kPwmClockHz = 38'400'000;

// How long unblanking waits between showing the plane and lighting the backlight: more than a
// frame at 60 Hz, so the panel is lit on the picture rather than on the black the pipe showed.
constexpr uint64_t kPlaneSettle = 20 * 1000;

// Physical memory mapped into the driver: the OpRegion, the VBT, the scanout surface.
struct PhysicalMapping {
  PhysicalMapping(uint64_t address, size_t size, MemoryCache cache) {
    auto start = address & ~uint64_t{kPageSize - 1};
    auto offset = static_cast<size_t>(address - start);
    auto extent = (offset + size + kPageSize - 1) & ~(kPageSize - 1);
    pages = base::Pageset::createPhysical(base::systemHandle(), start, extent);
    mapping = base::Vmar::reserve(kCurrentAddressSpace, extent);
    bytes = reinterpret_cast<volatile uint8_t *>(mapping.map(
                pages, extent, MemoryPermissions::kReadWrite, cache, 0, mapping.start())) +
            offset;
    this->size = size;
  }

  std::vector<uint8_t> copy() const {
    std::vector<uint8_t> result(size);
    for (size_t at = 0; at < size; ++at) {
      result[at] = bytes[at];
    }
    return result;
  }

  base::Pageset pages;
  base::Vmar mapping;
  volatile uint8_t *bytes = nullptr;
  size_t size = 0;
};

// One of a transform's curves, or nothing for one the pipe does not hold: HDR's, which no output of
// this driver offers.
std::optional<color::Curve> curveOf(::ColorCurve::Reader curve) {
  color::Curve made;
  if (curve.isSrgb()) {
    made.kind = color::Curve::Kind::kSrgb;
  } else if (curve.isTable()) {
    made.kind = color::Curve::Kind::kTable;
    for (auto value : curve.getTable()) {
      made.table.push_back(value);
    }
  } else if (!curve.isIdentity()) {
    return std::nullopt;
  }
  return made;
}

// What the pipe's color registers hold for Output.setColor's transform, or nothing for one they
// cannot hold.
std::optional<color::PipeColor> pipeColorOf(::ColorTransform::Reader transform) {
  std::vector<float> numbers;
  for (auto number : transform.getMatrix()) {
    numbers.push_back(number);
  }
  auto degamma = curveOf(transform.getDegamma());
  auto regamma = curveOf(transform.getRegamma());
  if (!degamma || !regamma) {
    return std::nullopt;
  }
  return color::pipeColor(*degamma, numbers, *regamma);
}
} // namespace

// The panel's backlight through the PWM firmware left running. Brightness is Output.setBrightness's
// level: 0 is the floor, 65535 the whole period.
class Backlight {
public:
  static constexpr uint16_t kBrightest = 0xffff;

  // The backlight firmware lit, which the driver takes over, or none if the PWM is off or has no
  // period. Its floor is `floor` of 255 of the period, rounded as cnp_setup_backlight rounds it.
  static std::optional<Backlight> take(const Mmio &mmio, uint32_t floor) {
    auto control = mmio.read(kPwmControl);
    auto period = mmio.read(kPwmPeriod);
    if (!(control & kPwmEnable) || !period) {
      return std::nullopt;
    }
    Backlight backlight(control & ~kPwmEnable, period, floor);
    auto duty = std::min(mmio.read(kPwmDuty), period);
    auto span = period - backlight.floor_;
    backlight.level_ =
        duty <= backlight.floor_
            ? 0
            : static_cast<uint16_t>((uint64_t{duty - backlight.floor_} * kBrightest + span / 2) /
                                    span);
    return backlight;
  }

  uint16_t level() const { return level_; }
  uint32_t period() const { return period_; }
  uint32_t floor() const { return floor_; }
  uint32_t duty() const { return duty(level_); }

  void set(const Mmio &mmio, uint16_t level) {
    level_ = level;
    if (lit_) {
      mmio.write(kPwmDuty, duty(level_));
    }
  }

  // Off: the panel's backlight enable, then the PWM, as Linux's eDP backlight off orders them. On:
  // the PWM started as cnp_enable_backlight starts it, then the enable.
  void light(const Mmio &mmio, bool lit) {
    if (lit == lit_) {
      return;
    }
    lit_ = lit;
    if (!lit) {
      mmio.write(kPanelControl, mmio.read(kPanelControl) & ~kBacklightEnable);
      mmio.write(kPwmDuty, 0);
      mmio.write(kPwmControl, control_);
      return;
    }

    mmio.write(kPwmControl, control_);
    mmio.write(kPwmPeriod, period_);
    mmio.write(kPwmDuty, duty(level_));
    (void)mmio.read(kPwmControl);
    mmio.write(kPwmControl, control_ | kPwmEnable);
    mmio.write(kPanelControl, mmio.read(kPanelControl) | kBacklightEnable);
  }

private:
  Backlight(uint32_t control, uint32_t period, uint32_t floor)
      : control_(control), period_(period),
        floor_(static_cast<uint32_t>(
            (uint64_t{period} * std::min(floor, kFloorLimit) + kFloorScale / 2) / kFloorScale)) {}

  uint32_t duty(uint16_t level) const {
    return floor_ + static_cast<uint32_t>((uint64_t{period_ - floor_} * level) / kBrightest);
  }

  // The PWM's control as firmware left it, less its enable, which keeps its polarity.
  uint32_t control_;
  uint32_t period_;
  uint32_t floor_;
  uint16_t level_ = kBrightest;
  bool lit_ = true;
};

// The plane firmware lit: where it scans out, and how to put it out and back.
struct Plane {
  uint32_t control = 0;
  uint32_t surface = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
  // Where the processor reaches the surface.
  uint64_t physical = 0;
};

// The panel's Output, either way it is lit, what it lets go of when a caller's channel ends, what
// it does as the machine suspends to idle and wakes, and the GPU's presenting, which only the
// driver's own lighting takes.
class PanelOutput : public rpc::Output::Service, public Presenting {
public:
  virtual void forget(const base::rpc::Server &caller) = 0;
  virtual base::Async<bool> suspend() { co_return true; }
  virtual base::Async<bool> resume() { co_return true; }

  base::Async<SystemCallError> present(Image, std::function<void()>) override {
    co_return SystemCallError::kNoCall;
  }
  base::Async<bool> release(const void *) override { co_return true; }
};

// The panel as firmware lit it, the driver's first step and its fallback: the copy callers draw
// into, firmware's surface it is copied to, the backlight and blanking by plane and backlight.
class FirmwarePanel final : public PanelOutput {
public:
  FirmwarePanel(base::Executor &executor, const Mmio &mmio, const Plane &plane,
                std::optional<Backlight> backlight)
      : executor_(executor), mmio_(mmio), plane_(plane), backlight_(std::move(backlight)) {
    layout_ = {.width = plane.width,
               .height = plane.height,
               .stride = plane.stride,
               .bytesPerPixel = 4,
               .redMask = 0x00ff0000,
               .greenMask = 0x0000ff00,
               .blueMask = 0x000000ff,
               .reservedMask = 0xff000000};

    auto start = plane.physical & ~uint64_t{kPageSize - 1};
    auto offset = static_cast<size_t>(plane.physical - start);
    auto extent = (offset + size_t{plane.stride} * plane.height + kPageSize - 1) & ~(kPageSize - 1);
    scanoutPages_ = base::Pageset::createPhysical(base::systemHandle(), start, extent);
    scanoutMapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
    scanout_ = reinterpret_cast<volatile uint8_t *>(
                   scanoutMapping_.map(scanoutPages_, extent, MemoryPermissions::kReadWrite,
                                       MemoryCache::kWriteCombining, 0, scanoutMapping_.start())) +
               offset;

    frameSize_ = (size_t{plane.width} * plane.height * 4 + kPageSize - 1) & ~(kPageSize - 1);
    frame_ = base::PagesetRef::create(frameSize_);
    frame_.alloc(0, frameSize_);
    frameMapping_ = base::Vmar::reserve(kCurrentAddressSpace, frameSize_);
    pixels_ = reinterpret_cast<uint32_t *>(
        frameMapping_.map(frame_, frameSize_, MemoryPermissions::kReadWrite,
                          MemoryCache::kWriteBack, 0, frameMapping_.start()));
    // The scanout keeps the boot splash until the first flush, as with FirmwareFb.
    memset(pixels_, 0, frameSize_);
  }

  uint32_t width() const override { return plane_.width; }
  uint32_t height() const override { return plane_.height; }

  base::rpc::Handled mode(ModeContext context) override {
    answer(context);
    co_return;
  }

  base::rpc::Handled frame(FrameContext context) override {
    context.handles.pages =
        frame_.duplicate(PagesetRights::kTransfer | PagesetRights::kRead | PagesetRights::kWrite |
                         PagesetRights::kDuplicate | PagesetRights::kObserve);
    context.reply();
    co_return;
  }

  base::rpc::Handled flush(FlushContext context) override {
    auto rectangles = context.params().getRectangles();
    if (!blanked_ && rectangles.size()) {
      for (auto rectangle : rectangles) {
        firmwarefb::copy(layout_, scanout_, pixels_, rectangle.getX(), rectangle.getY(),
                         rectangle.getWidth(), rectangle.getHeight());
      }
      firmwarefb::completeWrites();
    }
    showing_.flushed(context.replyTarget().server);
    context.reply();
    co_return;
  }

  base::rpc::Handled showing(ShowingContext context) override {
    showing_.watch(std::move(context));
    co_return;
  }

  // The plane goes out, so the pipe shows black, and the backlight goes off; the panel and its link
  // stay powered. Unblanking copies the whole frame, shows the plane, waits for it to be scanned
  // out, and lights the backlight at its level.
  base::rpc::Handled blank(BlankContext context) override {
    auto blanked = context.params().getBlanked();
    if (blanked != blanked_) {
      blanked_ = blanked;
      if (blanked) {
        mmio_.write(kPlaneControl, plane_.control & ~kPlaneEnable);
        mmio_.write(kPlaneSurface, plane_.surface);
        if (backlight_) {
          backlight_->light(mmio_, false);
        }
      } else {
        firmwarefb::copy(layout_, scanout_, pixels_, 0, 0, layout_.width, layout_.height);
        firmwarefb::completeWrites();
        mmio_.write(kPlaneControl, plane_.control);
        mmio_.write(kPlaneSurface, plane_.surface);
        if (backlight_) {
          auto timer = base::Timer::create();
          timer.setAfter(std::chrono::microseconds(kPlaneSettle));
          (void)co_await base::Awaitable(executor_, timer.handle());
          // Blanked again meanwhile: the backlight stays off.
          if (!blanked_) {
            backlight_->light(mmio_, true);
          }
        }
      }
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled watch(WatchContext context) override {
    if (context.params().getSince() != 1) {
      answer(context);
    } else {
      watchers_.push_back(std::move(context));
    }
    co_return;
  }

  base::rpc::Handled brightness(BrightnessContext context) override {
    if (!backlight_) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    context.results().setLevel(backlight_->level());
    context.reply();
    co_return;
  }

  // Shown at once unless blanked; Backlight keeps the level for unblanking.
  base::rpc::Handled setBrightness(SetBrightnessContext context) override {
    if (!backlight_) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    backlight_->set(mmio_, context.params().getLevel());
    context.reply();
    co_return;
  }

  // Firmware's lighting is kept as it is, with no watermarks for the cursor, so the compositor
  // draws the cursor.
  base::rpc::Handled setCursor(SetCursorContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  base::rpc::Handled moveCursor(MoveCursorContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  base::rpc::Handled setColor(SetColorContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  void forget(const base::rpc::Server &caller) override {
    std::erase_if(watchers_, [&caller](const WatchContext &context) {
      return context.replyTarget().server == &caller;
    });
    showing_.forget(&caller);
  }

private:
  template <typename Context> void answer(Context &context) {
    context.results().setWidth(layout_.width);
    context.results().setHeight(layout_.height);
    context.results().setStride(layout_.width * 4);
    context.results().setGeneration(1);
    context.reply();
  }

  base::Executor &executor_;
  const Mmio &mmio_;
  Plane plane_;
  std::optional<Backlight> backlight_;
  FramebufferLayout layout_{};
  base::Pageset scanoutPages_;
  base::Vmar scanoutMapping_;
  volatile uint8_t *scanout_ = nullptr;
  base::Pageset frame_;
  base::Vmar frameMapping_;
  uint32_t *pixels_ = nullptr;
  size_t frameSize_ = 0;
  bool blanked_ = false;
  std::vector<WatchContext> watchers_;
  display::Showing showing_;
};

// The panel lit by the driver: the copy callers draw into, two surfaces in stolen memory it is
// copied to in turn, each shown from a vertical blank, clients' buffers the GPU service presents,
// the backlight, and blanking by turning the panel off. Every change to the engine is made under
// one lock, so a flush cannot flip while the panel is being lit or darkened, and each flip waits
// for the one before it to land.
class OwnPanel final : public PanelOutput {
public:
  // `cursors` maps the cursor's two pictures where the plan has them.
  OwnPanel(base::Executor &executor, Engine &engine, Plan plan,
           std::array<volatile uint8_t *, 2> surfaces, std::array<volatile uint8_t *, 2> cursors,
           uint16_t level)
      : executor_(executor), engine_(engine), plan_(std::move(plan)), surfaces_(surfaces),
        cursors_(cursors), lock_(executor), cursorLock_(executor), landed_(executor),
        level_(level) {
    layout_ = {.width = plan_.timing.width,
               .height = plan_.timing.height,
               .stride = plan_.stride,
               .bytesPerPixel = 4,
               .redMask = 0x00ff0000,
               .greenMask = 0x0000ff00,
               .blueMask = 0x000000ff,
               .reservedMask = 0xff000000};
    frameSize_ = (size_t{layout_.width} * layout_.height * 4 + kPageSize - 1) & ~(kPageSize - 1);
    frame_ = base::PagesetRef::create(frameSize_);
    frame_.alloc(0, frameSize_);
    frameMapping_ = base::Vmar::reserve(kCurrentAddressSpace, frameSize_);
    pixels_ = reinterpret_cast<uint32_t *>(
        frameMapping_.map(frame_, frameSize_, MemoryPermissions::kReadWrite,
                          MemoryCache::kWriteBack, 0, frameMapping_.start()));
    memset(pixels_, 0, frameSize_);
    // The second surface holds whatever stolen memory did, so the first flip to it copies the
    // whole frame.
    pending_[1].push_back(Damage{0, 0, layout_.width, layout_.height});
  }

  // The panel lit for the first time, showing the first surface as it is: firmware's splash where
  // firmware's plane was there.
  base::Async<bool> start() {
    auto held = co_await lock_.lock();
    lit_ = co_await engine_.light(plan_, own(front_), duty(), false);
    placeCursor();
    co_return lit_;
  }

  uint32_t width() const override { return layout_.width; }
  uint32_t height() const override { return layout_.height; }

  // Variable refresh on or off, from the next frame while lit, and kept for the next lighting.
  // With it each flip starts its frame at once, so the panel refreshes as often as the picture
  // changes, between the EDID's range limits.
  base::Async<bool> setVariable(bool variable) {
    if (variable && !plan_.variable) {
      co_return false;
    }
    auto held = co_await lock_.lock();
    variable_ = variable;
    if (lit_ && !blanked_) {
      engine_.setVariable(plan_, variable);
    }
    base::logInfo("The panel's refresh is %s.", variable ? "variable" : "fixed");
    co_return true;
  }

  // Suspending to idle darkens the panel as blanking does, as Linux turns the display off for
  // s2idle, so the engine reads no memory until the machine wakes; flushes meanwhile only gather
  // their rectangles, and a client's buffer presented meanwhile waits, as present says. Waking
  // lights it again with the whole frame, or that buffer, unless it was blanked.
  base::Async<bool> suspend() override {
    auto held = co_await lock_.lock();
    co_await settle();
    suspended_ = true;
    if (std::exchange(lit_, false)) {
      co_await engine_.darken(plan_);
    }
    co_return true;
  }

  base::Async<bool> resume() override {
    auto held = co_await lock_.lock();
    suspended_ = false;
    base::logInfo("The display engine entered DC5 %u time(s) between going dark and waking.",
                  engine_.dc5Entries());
    // A buffer presented while asleep is what the panel shows from now on: it lands once the panel
    // lights with it, or at once where the panel stays dark.
    std::function<void()> landed;
    if (waiting_) {
      shown_ = std::move(waiting_->image);
      landed = std::move(waiting_->done);
      waiting_.reset();
      showing_.imageShown(shown_->owner);
    }
    if (!blanked_ && !lit_) {
      lit_ = co_await engine_.light(plan_, shownSurface(), duty(), variable_);
      if (!lit_) {
        base::logError("The panel did not light again after the machine woke.");
      }
      placeCursor();
    }
    if (landed) {
      landed();
    }
    co_return true;
  }

  base::rpc::Handled mode(ModeContext context) override {
    answer(context);
    co_return;
  }

  base::rpc::Handled frame(FrameContext context) override {
    context.handles.pages =
        frame_.duplicate(PagesetRights::kTransfer | PagesetRights::kRead | PagesetRights::kWrite |
                         PagesetRights::kDuplicate | PagesetRights::kObserve);
    context.reply();
    co_return;
  }

  // The rectangles copied into the surface not on the screen, with those the last flush copied
  // into the other, then that surface shown from the next vertical blank. Answered once it is
  // scanned out, so a caller drawing a frame per flush draws one per refresh. A client's buffer
  // shown until then is let go of.
  base::rpc::Handled flush(FlushContext context) override {
    auto rectangles = context.params().getRectangles();
    auto *server = context.replyTarget().server;
    if (rectangles.size()) {
      auto held = co_await lock_.lock();
      co_await settle();
      for (auto rectangle : rectangles) {
        damage(Damage{rectangle.getX(), rectangle.getY(), rectangle.getWidth(),
                      rectangle.getHeight()});
      }
      if (lit_ && !blanked_ && !suspended_) {
        auto back = 1 - front_;
        copyPending(back);
        co_await flipTo(own(back));
        front_ = back;
      }
      shown_.reset();
      letWaitingGo();
    }
    showing_.flushed(server);
    context.reply();
    co_return;
  }

  base::rpc::Handled showing(ShowingContext context) override {
    showing_.watch(std::move(context));
    co_return;
  }

  // Blanking darkens the panel: backlight, pipe, link and panel power off, as Linux's DPMS off
  // does, with DC6 allowed. Unblanking lights it again with the whole frame, which takes the
  // panel's power cycle and power-up delays, about 0.7 seconds on the XPS 13.
  base::rpc::Handled blank(BlankContext context) override {
    auto blanked = context.params().getBlanked();
    auto held = co_await lock_.lock();
    co_await settle();
    if ((blanked != blanked_) && suspended_) {
      // Waking decides: the panel lights then only if it is not blanked.
      blanked_ = blanked;
    } else if (blanked != blanked_) {
      blanked_ = blanked;
      if (blanked) {
        if (std::exchange(lit_, false)) {
          co_await engine_.darken(plan_);
        }
      } else {
        lit_ = co_await engine_.light(plan_, shownSurface(), duty(), variable_);
        if (!lit_) {
          base::logError("The panel did not light again after blanking.");
        }
        placeCursor();
      }
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled watch(WatchContext context) override {
    if (context.params().getSince() != 1) {
      answer(context);
    } else {
      watchers_.push_back(std::move(context));
    }
    co_return;
  }

  base::rpc::Handled brightness(BrightnessContext context) override {
    context.results().setLevel(level_);
    context.reply();
    co_return;
  }

  // Shown at once while lit; otherwise kept for the next lighting.
  base::rpc::Handled setBrightness(SetBrightnessContext context) override {
    level_ = context.params().getLevel();
    if (lit_ && !blanked_) {
      engine_.setDuty(duty());
    }
    context.reply();
    co_return;
  }

  // The cursor is on pipe A's cursor plane where stolen memory had room for its pictures, and
  // otherwise the compositor's to draw.
  base::rpc::Handled setCursor(SetCursorContext context) override {
    if (!plan_.cursors[0]) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    auto parameters = context.params();
    auto width = parameters.getWidth();
    auto height = parameters.getHeight();
    auto hotspotX = parameters.getHotspotX();
    auto hotspotY = parameters.getHotspotY();
    auto pixels = parameters.getPixels();
    if (!width || !height || (width > kCursorSide) || (height > kCursorSide) ||
        (pixels.size() != size_t{width} * height * 4) || (hotspotX >= width) ||
        (hotspotY >= height)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    // Into the picture the cursor is not scanning out: the other one, once the last change has
    // landed, so the change does not tear.
    auto held = co_await cursorLock_.lock();
    auto next = 1 - cursorSlot_;
    if (engine_.cursorOn() &&
        ((engine_.read(kCursorSurfaceLive) & kSurfaceMask) == plan_.cursors[next])) {
      (void)co_await engine_.cursorLanded(plan_.cursors[cursorSlot_], kFlipLimit);
    }
    auto *to = const_cast<uint8_t *>(cursors_[next]);
    for (uint32_t row = 0; row < kCursorSide; ++row) {
      auto *line = to + size_t{row} * kCursorSide * 4;
      auto copied = row < height ? size_t{width} * 4 : 0;
      if (copied) {
        std::memcpy(line, pixels.begin() + size_t{row} * width * 4, copied);
      }
      std::memset(line + copied, 0, size_t{kCursorSide} * 4 - copied);
    }
    firmwarefb::completeWrites();
    cursorSlot_ = next;
    cursorImage_ = true;
    hotspotX_ = hotspotX;
    hotspotY_ = hotspotY;
    placeCursor();
    context.reply();
  }

  base::rpc::Handled moveCursor(MoveCursorContext context) override {
    if (!plan_.cursors[0]) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    auto parameters = context.params();
    cursorX_ = parameters.getX();
    cursorY_ = parameters.getY();
    cursorVisible_ = parameters.getVisible();
    placeCursor();
    context.reply();
  }

  // The pipe's color blocks convert the picture and the cursor: from the next frame while lit, and
  // at every lighting after. kInvalid for a transform they cannot hold (color::pipeColor).
  base::rpc::Handled setColor(SetColorContext context) override {
    auto color = pipeColorOf(context.params().getTransform());
    if (!color) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto held = co_await lock_.lock();
    engine_.setColor(std::move(*color), lit_ && !blanked_ && !suspended_);
    context.reply();
  }

  void forget(const base::rpc::Server &caller) override {
    std::erase_if(watchers_, [&caller](const WatchContext &context) {
      return context.replyTarget().server == &caller;
    });
    showing_.forget(&caller);
  }

  // Written now, and landed once the watcher sees the plane scan it out, which is when the image
  // it replaces is let go of. Kept through blanking and suspending, and shown again by the next
  // lighting.
  //
  // While the machine suspends to idle, a present waits for waking, which lights the panel with
  // it, as a suspended driver holds requests rather than failing them: its caller, a compositor
  // finishing a pass it began as the machine went to sleep, does not know the panel is dark, and
  // would take a refusal as a present that failed. A later one takes its place, and it lands
  // unshown. While blanked the caller knows, and is refused.
  base::Async<SystemCallError> present(Image image, std::function<void()> done) override {
    auto held = co_await lock_.lock();
    co_await settle();
    if (suspended_ && !blanked_) {
      letWaitingGo();
      waiting_.emplace(InFlight{std::move(image), std::move(done)});
      co_return SystemCallError::kSuccess;
    }
    if (!lit_ || blanked_ || suspended_) {
      co_return SystemCallError::kNotReady;
    }
    auto address = image.surface.address;
    co_await engine_.flip(plan_, image.surface);
    inFlight_.emplace(InFlight{std::move(image), std::move(done)});
    executor_.spawn(watchFlip(address));
    co_return SystemCallError::kSuccess;
  }

  bool takeInterrupts() override {
    engine_.takeInterrupts();
    return true;
  }

  void displayInterrupt() override { engine_.interrupt(); }

  base::Async<bool> release(const void *owner) override {
    auto held = co_await lock_.lock();
    co_await settle();
    if (waiting_ && (waiting_->image.owner == owner)) {
      letWaitingGo();
    }
    if (!shown_ || (shown_->owner != owner)) {
      co_return true;
    }
    if (lit_ && !blanked_ && !suspended_) {
      copyPending(front_);
      co_await flipTo(own(front_));
    }
    shown_.reset();
    showing_.framebufferShown();
    co_return true;
  }

private:
  // How long a flip waits for its surface to be scanned out: past a frame at the slowest refresh.
  static constexpr std::chrono::milliseconds kFlipLimit{100};
  // More rectangles than this waiting for a surface are taken as the whole frame.
  static constexpr size_t kMostPending = 64;

  struct Damage {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
  };

  // A client's buffer flipped to and not yet scanned out, and what runs once it is.
  struct InFlight {
    Image image;
    std::function<void()> done;
  };

  // One of the panel's own surfaces in stolen memory.
  Surface own(unsigned index) const {
    return {
        .address = plan_.surfaces[index], .stride = plan_.stride, .format = kPlaneFormatXrgb8888};
  }

  // What lighting the panel shows: the client's buffer last presented, or the panel's own surface
  // brought up to the frame callers drew.
  Surface shownSurface() {
    if (shown_) {
      return shown_->surface;
    }
    damage(Damage{0, 0, layout_.width, layout_.height});
    copyPending(front_);
    return own(front_);
  }

  // A client's buffer waiting for waking lands unshown, as when a later present or a flush replaced
  // it, or its context closes.
  void letWaitingGo() {
    if (waiting_) {
      auto replaced = std::move(*waiting_);
      waiting_.reset();
      replaced.done();
    }
  }

  // Waits for a client's buffer in flight to land, under the lock, so nothing flips over it.
  base::Async<bool> settle() {
    while (inFlight_) {
      co_await landed_;
    }
    co_return true;
  }

  // Flips to one of the panel's own surfaces and waits for it to be scanned out.
  base::Async<bool> flipTo(const Surface &surface) {
    co_await engine_.flip(plan_, surface);
    if (!co_await engine_.landed(surface.address, kFlipLimit)) {
      late();
    }
    co_return true;
  }

  // The cursor as last set and moved, on the screen while the panel is lit: lighting leaves it
  // off. Its picture's hot spot is at the position moveCursor gave. Not called while the panel
  // darkens, which lit_ already says it is.
  void placeCursor() {
    if (!plan_.cursors[0] || !lit_ || blanked_ || suspended_) {
      return;
    }
    auto shown = cursorImage_ && cursorVisible_;
    engine_.placeCursor(plan_, plan_.cursors[cursorSlot_],
                        cursorX_ - static_cast<int32_t>(hotspotX_),
                        cursorY_ - static_cast<int32_t>(hotspotY_), shown);
    if (shown && !std::exchange(cursorAnnounced_, true)) {
      base::logInfo("The panel's cursor plane shows the cursor.");
    }
  }

  void late() {
    ++lateFlips_;
    if ((lateFlips_ == 1) || !(lateFlips_ % 1000)) {
      base::logError("A flip of the panel was not scanned out within %lld ms (%u so far).",
                     static_cast<long long>(kFlipLimit.count()), lateFlips_);
    }
  }

  // A client's buffer has been scanned out, or the wait for it gave up: it is what the panel shows,
  // and the one before it may go.
  base::Task watchFlip(uint32_t address) {
    if (!co_await engine_.landed(address, kFlipLimit)) {
      late();
    }
    auto flip = std::move(*inFlight_);
    inFlight_.reset();
    shown_ = std::move(flip.image);
    showing_.imageShown(shown_->owner);
    flip.done();
    landed_.notify();
  }

  template <typename Context> void answer(Context &context) {
    context.results().setWidth(layout_.width);
    context.results().setHeight(layout_.height);
    context.results().setStride(layout_.width * 4);
    context.results().setGeneration(1);
    context.reply();
  }

  // The backlight's duty for the level: the floor at 0, the whole period at 65535.
  uint32_t duty() const {
    return plan_.pwmFloor +
           static_cast<uint32_t>((uint64_t{plan_.pwmPeriod - plan_.pwmFloor} * level_) / 0xffff);
  }

  // A rectangle both surfaces lack.
  void damage(const Damage &rectangle) {
    for (auto &pending : pending_) {
      if (pending.size() >= kMostPending) {
        pending.assign(1, Damage{0, 0, layout_.width, layout_.height});
      } else {
        pending.push_back(rectangle);
      }
    }
  }

  void copyPending(unsigned surface) {
    for (const auto &rectangle : pending_[surface]) {
      firmwarefb::copy(layout_, surfaces_[surface], pixels_, rectangle.x, rectangle.y,
                       rectangle.width, rectangle.height);
    }
    pending_[surface].clear();
    firmwarefb::completeWrites();
  }

  base::Executor &executor_;
  Engine &engine_;
  Plan plan_;
  std::array<volatile uint8_t *, 2> surfaces_;
  std::array<volatile uint8_t *, 2> cursors_;
  base::AsyncMutex lock_;
  // One cursor picture at a time, apart from lock_, so moving the cursor never waits for a flip.
  base::AsyncMutex cursorLock_;
  // The client's buffer the plane shows, if it shows one, the one flipped to and not yet seen, and
  // one presented while the machine suspends to idle, which waking shows.
  std::optional<Image> shown_;
  std::optional<InFlight> inFlight_;
  std::optional<InFlight> waiting_;
  base::Waiters landed_;
  FramebufferLayout layout_{};
  base::Pageset frame_;
  base::Vmar frameMapping_;
  uint32_t *pixels_ = nullptr;
  size_t frameSize_ = 0;
  std::array<std::vector<Damage>, 2> pending_;
  unsigned front_ = 0;
  uint16_t level_;
  bool lit_ = false;
  bool blanked_ = false;
  bool suspended_ = false;
  bool variable_ = false;
  unsigned lateFlips_ = 0;
  // The cursor: the picture last set, in cursors_[cursorSlot_], its hot spot, and where moveCursor
  // last put it.
  unsigned cursorSlot_ = 0;
  bool cursorImage_ = false;
  uint32_t hotspotX_ = 0;
  uint32_t hotspotY_ = 0;
  int32_t cursorX_ = 0;
  int32_t cursorY_ = 0;
  bool cursorVisible_ = false;
  bool cursorAnnounced_ = false;
  std::vector<WatchContext> watchers_;
  display::Showing showing_;
};

// Display for the panel as SingleOutput serves it, with the GPU reached through accelerator: each
// caller is served a Gpu service `accelerate` makes for its connection, whose resources present.
class PanelDisplay final : public display::SingleOutput {
public:
  using Accelerate =
      std::function<std::unique_ptr<rpc::Gpu::Service>(const base::rpc::Server &caller)>;

  PanelDisplay(base::Executor &executor, rpc::Output::Service &output, Description description,
               display::OutputChannels::Forget forget, Accelerate accelerate)
      : SingleOutput(executor, output, std::move(description), std::move(forget)),
        executor_(executor), accelerate_(std::move(accelerate)) {}

  base::rpc::Handled accelerator(AcceleratorContext context) override {
    // The gate's calls wait for bring-up to decide, so a finished server can still have one.
    std::erase_if(accelerators_, [](const Accelerator &accelerator) {
      return accelerator.server->finished() && accelerator.server->idle();
    });
    auto pair = base::Channel::create();
    Accelerator accelerator;
    accelerator.service = accelerate_(*context.replyTarget().server);
    accelerator.server =
        std::make_unique<rpc::Gpu::Server>(executor_, std::move(pair.first), *accelerator.service);
    accelerator.server->start();
    accelerators_.push_back(std::move(accelerator));
    context.handles.gpu = std::move(pair.second);
    context.reply();
    co_return;
  }

private:
  // An accelerator's service and its server, destroyed server first since it refers to the
  // service.
  struct Accelerator {
    std::unique_ptr<rpc::Gpu::Service> service;
    std::unique_ptr<rpc::Gpu::Server> server;
  };

  base::Executor &executor_;
  Accelerate accelerate_;
  std::vector<Accelerator> accelerators_;
};

// The device: Display for the built-in panel, however it is lit, and the gpu device it presents,
// served the xe native context once the GTs are up (gpuservice::Connections; callers before then
// wait, and are turned away if the GTs do not come up).
class Device final : public rpc::DeviceProvider::Service {
public:
  Device(base::Executor &executor, base::Pageset registers, base::Vmar mapping,
         std::unique_ptr<Mmio> mmio, std::unique_ptr<Engine> engine,
         std::vector<PhysicalMapping> mappings, std::unique_ptr<PanelOutput> panel,
         display::SingleOutput::Description description)
      : executor_(executor), registers_(std::move(registers)), mapping_(std::move(mapping)),
        mmio_(std::move(mmio)), engine_(std::move(engine)), mappings_(std::move(mappings)),
        panel_(std::move(panel)),
        display_(
            executor, *panel_, std::move(description),
            [this](const base::rpc::Server &caller) { panel_->forget(caller); },
            [this](const base::rpc::Server &caller) { return accelerate(caller); }),
        gpuCallers_(executor), sensors_(executor, [this] { return readSensors(); }) {}

  base::rpc::Handled connect(ConnectContext context) override {
    if (std::string_view(context.params().getClass().cStr()) == "gpu") {
      gpuCallers_.connect(context);
      co_return;
    }
    if (std::string_view(context.params().getClass().cStr()) == "sensors") {
      sensors_.serve(context.paramHandles.client.take());
      context.reply();
      co_return;
    }
    DisplayCaller caller;
    caller.payer = gpuservice::Connections::payerOf(context);
    caller.server = std::make_unique<rpc::Display::Server>(
        executor_, context.paramHandles.client.take(), display_);
    caller.server->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  // To idle, which keeps the display engine powered and as it was: the panel darkened, as Linux
  // turns the display off for s2idle, and lit again on waking. To RAM is refused: waking from it
  // needs the engine's global state set up again (the DMC reloaded, the CD clock and DBUF checked),
  // which the driver does not do, and the XPS 13 never suspends that way. Firmware's lighting, kept
  // by the fallback, stays as it is through a suspend to idle.
  base::rpc::Handled suspend(SuspendContext context) override {
    if (!context.params().getIdle()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    (void)co_await panel_->suspend();
    if (gpu_) {
      gpu_->suspending();
    }
    context.results().setKeepsPower(true);
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    if (gpu_) {
      gpu_->resumed();
    }
    (void)co_await panel_->resume();
    context.reply();
    co_return;
  }

  void start(base::Channel provider) {
    server_ = std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(provider), *this);
    server_->start();
  }

  // Starts bringing up the GTs, once the panel is lit, unless `intelgpu.gt=0` asks not to. The
  // configuration space, mapped writable, is for the GPU's message interrupt.
  void startGpu(base::Device access, base::Pageset configPages, base::Vmar configMapping,
                volatile uint8_t *configuration, uint16_t deviceId, uint8_t revision) {
    if (base::commandLineOption(kGtOption) == "0") {
      base::logInfo("GPU: intelgpu.gt=0 leaves the GTs as firmware left them.");
      gpuCallers_.gate().open(nullptr);
      return;
    }
    gpu_ =
        std::make_unique<Gpu>(executor_, *mmio_, *panel_, std::move(access), std::move(configPages),
                              std::move(configMapping), configuration, deviceId, revision);
    executor_.spawn(runGpu());
  }

private:
  // A display connection's server and the process that opened it.
  struct DisplayCaller {
    std::unique_ptr<rpc::Display::Server> server;
    gpuservice::Payer payer;
  };

  // The GPU for an accelerator `caller`'s connection asked for, charged to the program that opened
  // it.
  std::unique_ptr<rpc::Gpu::Service> accelerate(const base::rpc::Server &caller) {
    auto found = std::find_if(callers_.begin(), callers_.end(), [&caller](const auto &known) {
      return &known.server->transport() == &caller;
    });
    return gpuCallers_.accelerate((found == callers_.end()) ? nullptr : found->payer);
  }

  // What limits the GTs' speed, once they run. Their temperature is the processor package's, which
  // the kernel reads.
  base::Async<sensors::Report> readSensors() {
    co_return sensors::Report{"Graphics", (gpu_ && gpu_->server())
                                              ? gpu_->sensorReadings()
                                              : std::vector<sensors::Reading>()};
  }

  base::Task runGpu() {
    bool started = co_await gpu_->start();
    gpuCallers_.gate().open(started ? gpu_->server() : nullptr);
  }

  base::Executor &executor_;
  base::Pageset registers_;
  base::Vmar mapping_;
  std::unique_ptr<Mmio> mmio_;
  std::unique_ptr<Engine> engine_;
  std::vector<PhysicalMapping> mappings_;
  std::unique_ptr<PanelOutput> panel_;
  PanelDisplay display_;
  std::unique_ptr<rpc::DeviceProvider::Server> server_;
  std::vector<DisplayCaller> callers_;
  gpuservice::Connections gpuCallers_;
  sensors::Provider sensors_;
  std::unique_ptr<Gpu> gpu_;
};

class Driver final : public rpc::DriverProvider::Service, public rpc::Provider::Service {
public:
  explicit Driver(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto caller = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), *this);
    caller->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    if (device_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    const char *reason = nullptr;
    try {
      reason = co_await take(context);
    } catch (const std::exception &thrown) {
      base::logError("Could not attach %s: %s.", name.c_str(), thrown.what());
      reason = "it could not be mapped";
    }
    if (reason) {
      base::logError("Declining %s: %s; the firmware framebuffer will show the screen.",
                     name.c_str(), reason);
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // The GPU is presented now, before the GTs come up, so that it appears with the display; until
    // then its callers wait at the gate.
    auto pair = base::Channel::create();
    device_->start(std::move(pair.first));
    context.handles.provider = std::move(pair.second);
    auto presents = context.results().initPresents(2);
    presents.set(0, "gpu");
    presents.set(1, "sensors");
    context.reply();
    co_return;
  }

private:
  // The VBT through the OpRegion ASLS names, and the panel's part of it, logged. Nothing where
  // there is no OpRegion or it holds no valid VBT.
  std::optional<vbt::Panel> readVbt(const std::string &name, volatile uint8_t *configuration,
                                    std::span<const uint8_t> edid) {
    auto asls = *reinterpret_cast<volatile uint32_t *>(configuration + kAsls);
    if (!asls) {
      base::logInfo("%s: firmware gives no OpRegion, so no VBT.", name.c_str());
      return std::nullopt;
    }
    std::vector<uint8_t> bytes;
    try {
      PhysicalMapping region(asls, vbt::kOpRegionSize, MemoryCache::kWriteBack);
      auto opRegion = region.copy();
      auto location = vbt::locate(opRegion);
      if (!location) {
        base::logError("%s: no OpRegion at %08x.", name.c_str(), asls);
        return std::nullopt;
      }
      if (location->kind == vbt::Location::Kind::kMailbox) {
        bytes.assign(opRegion.begin() + static_cast<ptrdiff_t>(location->offset),
                     opRegion.begin() + static_cast<ptrdiff_t>(location->offset + location->size));
      } else {
        auto address = (location->kind == vbt::Location::Kind::kRelative) ? asls + location->offset
                                                                          : location->offset;
        bytes = PhysicalMapping(address, location->size, MemoryCache::kWriteBack).copy();
      }
    } catch (const std::exception &thrown) {
      base::logError("%s: the OpRegion at %08x could not be mapped: %s.", name.c_str(), asls,
                     thrown.what());
      return std::nullopt;
    }
    auto panel = vbt::read(bytes, edid);
    if (!panel) {
      base::logError("%s: the OpRegion holds no valid VBT.", name.c_str());
      return std::nullopt;
    }
    const auto &power = panel->power;
    base::logInfo(
        "%s: VBT %u, panel entry %u chosen by %s: power up %u, backlight on %u, backlight "
        "off %u, power down %u, power cycle %u (100 us); %s; eDP on port %c, AUX %c, "
        "link rate limit %u kHz.",
        name.c_str(), panel->version, panel->index, panel->chosenBy, power.powerUp,
        power.backlightOn, power.backlightOff, power.powerDown, power.powerCycle,
        panel->backlight ? ("PWM backlight at " + std::to_string(panel->backlight->pwmHz) +
                            " Hz on controller " + std::to_string(panel->backlight->controller) +
                            ", minimum " + std::to_string(panel->backlight->minimum) + "/255")
                               .c_str()
                         : "no PWM backlight",
        'A' + panel->port, 'A' + panel->aux, panel->maxLinkRateKhz);
    return panel;
  }

  // Pipe A's first plane, as firmware left it, if it is one the processor can draw into: enabled,
  // linear, uncompressed XRGB8888 at the start of one run of GGTT pages. Null if it is, with
  // `plane` and `entry` filled in; otherwise why not.
  static const char *firmwarePlane(const std::string &name, const Mmio &mmio, size_t barSize,
                                   uint64_t bar2, Plane &plane, uint64_t &entry) {
    plane.control = mmio.read(kPlaneControl);
    plane.surface = mmio.read(kPlaneSurface) & kSurfaceMask;
    auto size = mmio.read(kPlaneSize);
    plane.width = (size & 0xffff) + 1;
    plane.height = (size >> 16) + 1;
    plane.stride = (mmio.read(kPlaneStride) & kPlaneStrideMask) * kPlaneStrideUnit;
    auto transcoder = mmio.read(kTranscoderConfiguration);
    base::logInfo("%s: pipe A transcoder %08x, plane control %08x, surface %08x, %ux%u, stride %u, "
                  "offset %08x, BAR 2 at %llx.",
                  name.c_str(), transcoder, plane.control, plane.surface, plane.width, plane.height,
                  plane.stride, mmio.read(kPlaneOffset), static_cast<unsigned long long>(bar2));
    if (!(transcoder & kTranscoderEnable) || !(plane.control & kPlaneEnable)) {
      return "firmware left pipe A's plane off";
    }
    if (((plane.control & kPlaneFormatMask) != kPlaneFormatXrgb8888) ||
        (plane.control & (kPlaneTilingMask | kPlaneDecompression)) || mmio.read(kPlaneOffset)) {
      return "firmware's plane is not linear XRGB8888 at its surface's start";
    }
    if ((plane.stride < plane.width * 4) || !plane.width || !plane.height) {
      return "firmware's plane has a stride shorter than its width";
    }
    auto pages = (size_t{plane.stride} * plane.height + kPageSize - 1) / kPageSize;
    auto first = size_t{plane.surface} / kPageSize;
    if (kGgtt + (first + pages) * 8 > barSize) {
      return "the plane's surface is past the GGTT";
    }
    entry = mmio.read64(kGgtt + static_cast<uint32_t>(first * 8));
    for (size_t page = 0; page < pages; ++page) {
      auto at = mmio.read64(kGgtt + static_cast<uint32_t>((first + page) * 8));
      if (!(at & kPtePresent) || ((at & kPteAddress) != (entry & kPteAddress) + page * kPageSize) ||
          ((at & kPteDeviceMemory) != (entry & kPteDeviceMemory))) {
        return "the plane's surface is not one run of pages";
      }
    }
    plane.physical = (entry & kPteAddress) + ((entry & kPteDeviceMemory) ? bar2 : 0);
    return nullptr;
  }

  // The DMC firmware, parsed, or nothing after logging why; the driver lights the panel without it,
  // with no DC states.
  static std::optional<dmc::Firmware> readDmc(const std::string &name) {
    std::ifstream file(kDmcPath, std::ios::binary);
    if (!file) {
      base::logError("%s: no DMC firmware at %s; the display will not use DC states.", name.c_str(),
                     kDmcPath);
      return std::nullopt;
    }
    std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file), {}};
    std::string failure;
    auto firmware = dmc::parse(bytes, failure);
    if (!firmware) {
      base::logError("%s: %s is not DMC firmware this driver loads: %s.", name.c_str(), kDmcPath,
                     failure.c_str());
      return std::nullopt;
    }
    unsigned images = 0;
    for (const auto &image : firmware->images) {
      images += image.present;
    }
    base::logInfo("%s: DMC firmware %u.%u, %u images.", name.c_str(), firmware->version >> 16,
                  firmware->version & 0xffff, images);
    return firmware;
  }

  // Everything the driver's own lighting of the panel takes, from the panel's EDID, DPCD and VBT,
  // or nothing with `why` saying what stops it. Reads the DPCD over the AUX channel, which must be
  // powered, and programs the panel power sequencer's delays.
  static std::optional<Plan> plan(const std::string &name, Engine &engine,
                                  const std::vector<uint8_t> &edid,
                                  const std::optional<vbt::Panel> &panel, uint64_t stolenSize,
                                  std::string &why) {
    auto parsed = display::parseEdid(edid);
    if (!parsed || parsed->timings.empty()) {
      why = "the panel gave no EDID with a preferred timing";
      return std::nullopt;
    }
    Plan plan;
    plan.timing = parsed->timings.front();
    const auto &timing = plan.timing;
    if (timing.interlaced || !timing.width || !timing.height) {
      why = "the panel's preferred timing is not one the driver shows";
      return std::nullopt;
    }

    // The DPCD's receiver capabilities, with DisplayPort 1.3's extended field where it has one, and
    // eDP 1.4's link rate table.
    auto &aux = engine.aux();
    auto &capabilities = plan.capabilities;
    if (!aux.read(dpcd::kRevision, capabilities)) {
      why = "the panel's DPCD did not read";
      return std::nullopt;
    }
    if (capabilities[dpcd::kTrainingInterval] & 0x80) {
      std::array<uint8_t, 16> extended{};
      if (aux.read(dpcd::kExtendedCapabilities, extended) && extended[0] &&
          (extended[0] >= capabilities[0])) {
        capabilities = extended;
      }
    }
    uint8_t edpRevision = 0;
    (void)aux.read(dpcd::kEdpRevision, std::span(&edpRevision, 1));
    std::array<uint8_t, 16> table{};
    bool rateTable = (edpRevision >= 3) && aux.read(dpcd::kSupportedLinkRates, table);
    auto rates =
        mode::sinkRates(rateTable ? std::span<const uint8_t>(table) : std::span<const uint8_t>(),
                        capabilities[dpcd::kMaxLinkRate]);
    rateTable = rateTable && table[0];
    auto maxLanes = static_cast<uint8_t>(capabilities[dpcd::kMaxLaneCount] & 0x1f);
    plan.enhancedFraming = capabilities[dpcd::kMaxLaneCount] & 0x80;
    plan.tps3 = capabilities[dpcd::kMaxLaneCount] & 0x40;
    plan.tps4 = capabilities[dpcd::kMaxDownspread] & 0x80;

    // The bits per pixel the EDID's color depth gives, up to 30, and the slowest link that carries
    // the mode at them, or at 24 where none does.
    auto depth = (edid.size() > 20) && (edid[18] == 1) && (edid[19] >= 4) && (edid[20] & 0x80)
                     ? (edid[20] >> 4) & 0x7
                     : 0;
    plan.bitsPerPixel = (depth >= 3) ? 30 : 24;
    auto limit = panel ? panel->maxLinkRateKhz : 0;
    auto rejected = panel ? panel->rejectedRates : uint16_t{0};
    auto link =
        mode::slowest(rates, rateTable, maxLanes, limit, rejected, timing, plan.bitsPerPixel);
    if (!link && (plan.bitsPerPixel > 24)) {
      plan.bitsPerPixel = 24;
      link = mode::slowest(rates, rateTable, maxLanes, limit, rejected, timing, plan.bitsPerPixel);
    }
    if (!link) {
      why = "no link the panel and the C10 PHY share carries its mode";
      return std::nullopt;
    }
    plan.link = *link;
    if (!c10Pll(plan.link.rateKhz, plan.pll)) {
      why = "the C10 PHY has no PLL settings for the link's rate";
      return std::nullopt;
    }
    plan.ratios = mode::ratios(timing, plan.link, plan.bitsPerPixel);
    plan.transcoder = mode::transcoder(timing);
    plan.fixed = mode::refresh(timing);

    // Variable refresh, as intel_vrr_is_capable allows it on eDP: the sink ignores the MSA's
    // timing, its EDID gives a range more than 10 Hz wide with continuous frequencies, and the mode
    // is within it.
    auto refresh = timing.refreshMillihertz();
    if ((capabilities[dpcd::kDownstreamPort] & dpcd::kMsaTimingIgnorable) &&
        parsed->continuousFrequencies && parsed->minimumVerticalHz &&
        (parsed->maximumVerticalHz > parsed->minimumVerticalHz + 10) &&
        (refresh >= parsed->minimumVerticalHz * 1000) &&
        (refresh <= (parsed->maximumVerticalHz + 1) * 1000)) {
      plan.variable = mode::refresh(timing, parsed->minimumVerticalHz);
    }

    // The CD clock must keep up with two pixels a clock; the driver keeps the one firmware chose.
    auto cdclk = engine.cdclkKhz();
    if (!cdclk || (uint64_t{cdclk} * 2 < timing.pixelClockKhz)) {
      why = "the CD clock firmware chose (" + std::to_string(cdclk) +
            " kHz) is too slow for the mode, and the driver does not change it";
      return std::nullopt;
    }
    watermarks::Memory memory{.latency01 = engine.read(kLatencyLp01),
                              .latency23 = engine.read(kLatencyLp23),
                              .latency45 = engine.read(kLatencyLp45),
                              .sagv = engine.read(kLatencySagv),
                              .info = engine.read(kMemoryInfo)};
    watermarks::Picture picture{.pixelClockKhz = timing.pixelClockKhz,
                                .horizontalTotal = timing.horizontalTotal,
                                .width = timing.width,
                                .cdclkKhz = cdclk,
                                .vcoKhz = engine.vcoKhz()};
    plan.marks = watermarks::compute(memory, picture);
    picture.tiled = true;
    plan.tiledMarks = watermarks::compute(memory, picture);
    picture.tiled = false;
    picture.variable = true;
    plan.variableMarks = watermarks::compute(memory, picture);

    // Two surfaces in stolen memory, each at a GGTT address of its own.
    plan.stride = (timing.width * 4 + kPlaneStrideUnit - 1) & ~(kPlaneStrideUnit - 1);
    auto surfaceBytes =
        (uint64_t{plan.stride} * timing.height + kSurfaceAlignment - 1) & ~(kSurfaceAlignment - 1);
    if ((surfaceBytes > kGgttSlot) || (2 * surfaceBytes > stolenSize)) {
      why = "stolen memory (" + std::to_string(stolenSize >> 20) +
            " MB) does not hold two surfaces of the mode";
      return std::nullopt;
    }
    plan.surfaces = {kGgttSlot, 2 * kGgttSlot};
    auto used = 2 * surfaceBytes;
    if (used + 2 * kCursorBytes <= stolenSize) {
      plan.cursors = {kCursorGgtt, kCursorGgtt + kCursorBytes};
      used += 2 * kCursorBytes;
    } else {
      base::logWarning("%s: stolen memory has no room for the cursor's pictures after the "
                       "surfaces, so the compositor draws the cursor.",
                       name.c_str());
    }
    auto cfb = (used + kPageSize - 1) & ~uint64_t{kPageSize - 1};
    auto cfbEnd = std::min(stolenSize, kCfbReach);
    if (base::commandLineOption(kFbcOption) == "0") {
      base::logInfo("%s: intelgpu.fbc=0 leaves the panel's plane uncompressed.", name.c_str());
    } else if ((cfb >= cfbEnd) ||
               !fbc::layout(timing.width, timing.height, plan.stride, cfbEnd - cfb)) {
      base::logWarning("%s: stolen memory has no room for frame buffer compression after the "
                       "surfaces, so the panel's plane is not compressed.",
                       name.c_str());
    } else {
      plan.compressedBase = static_cast<uint32_t>(cfb);
      plan.compressedCapacity = static_cast<uint32_t>(cfbEnd - cfb);
    }

    // The backlight's PWM: firmware's period where it left one, else the VBT's frequency's.
    auto pwmHz = (panel && panel->backlight) ? panel->backlight->pwmHz : 200;
    auto period = engine.read(kPwmPeriod);
    plan.pwmPeriod = period ? period : kPwmClockHz / pwmHz;
    auto floor = (panel && panel->backlight) ? panel->backlight->minimum : kDefaultFloor;
    plan.pwmFloor = static_cast<uint32_t>(
        (uint64_t{plan.pwmPeriod} * std::min(floor, kFloorLimit) + kFloorScale / 2) / kFloorScale);

    plan.delays = engine.setupPanelPower(panel ? &panel->power : nullptr);
    auto minimum = plan.variable ? plan.variable->minimumMillihertz : 0;
    base::logInfo("%s: lighting %ux%u at %u.%03u Hz (variable down to %u.%03u Hz), %u bits a "
                  "pixel, over %u lanes at %u kHz (%s index %d); CD clock %u kHz; panel delays "
                  "%u, %u, %u, %u, %u ms; watermarks %08x, %08x, buffer %08x.",
                  name.c_str(), timing.width, timing.height, refresh / 1000, refresh % 1000,
                  minimum / 1000, minimum % 1000, plan.bitsPerPixel, plan.link.lanes,
                  plan.link.rateKhz, rateTable ? "rate table" : "link bandwidth",
                  plan.link.rateIndex ? int{*plan.link.rateIndex} : -1, cdclk, plan.delays.powerUp,
                  plan.delays.backlightOn, plan.delays.backlightOff, plan.delays.powerDown,
                  plan.delays.powerCycle, plan.marks.plane[0], plan.marks.plane[1],
                  plan.marks.buffer);
    return plan;
  }

  // Maps the registers, reads the panel's EDID and the VBT, and lights the panel itself, or keeps
  // the plane firmware lit where it cannot. Null on success, otherwise why the device is declined.
  base::Async<const char *> take(BindContext &context) {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();

    base::Pageset configurationPages(context.paramHandles.registers.release());
    auto configurationExtent =
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
    auto configurationSpan = (configurationExtent + kPageSize - 1) & ~(kPageSize - 1);
    auto configurationMapping = base::Vmar::reserve(kCurrentAddressSpace, configurationSpan);
    auto *configuration = reinterpret_cast<volatile uint8_t *>(configurationMapping.map(
                              configurationPages, configurationSpan, MemoryPermissions::kReadWrite,
                              MemoryCache::kStrongUncacheable, 0, configurationMapping.start())) +
                          description.getRegisterOffset();
    auto bar2 = (uint64_t{*reinterpret_cast<volatile uint32_t *>(configuration + kBar2 + 4)} << 32 |
                 *reinterpret_cast<volatile uint32_t *>(configuration + kBar2)) &
                kBarAddressMask;
    auto deviceId = *reinterpret_cast<volatile uint16_t *>(configuration + kDeviceId);
    auto revision = *reinterpret_cast<volatile uint8_t *>(configuration + kRevision);
    base::Device access = context.paramHandles.access.take();

    base::Channel told = context.paramHandles.manager.take();
    base::rpc::Client transport(executor_, std::move(told), rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(transport);
    transport.start();
    auto request = manager.regionRequest();
    request.setIndex(1);
    auto region = co_await request.send();
    transport.stop();
    if (!region.ok()) {
      co_return "BAR 0 was not assigned";
    }
    auto offset = static_cast<size_t>(region.results().getOffset());
    auto size = static_cast<size_t>(region.results().getSize());
    if (size < kRegistersSize) {
      co_return "BAR 0 is smaller than the registers and GGTT";
    }
    auto span = (offset + size + kPageSize - 1) & ~(kPageSize - 1);
    base::Pageset registers(region.handles.pages.release());
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, span);
    auto mmio = std::make_unique<Mmio>();
    mmio->base_ = reinterpret_cast<volatile uint8_t *>(
                      mapping.map(registers, span, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, mapping.start())) +
                  offset;
    auto engine = std::make_unique<Engine>(executor_, *mmio);

    Plane plane;
    uint64_t entry = 0;
    auto firmwareProblem = firmwarePlane(name, *mmio, size, bar2, plane, entry);

    // The panel's EDID over its AUX channel, and the VBT, which needs the EDID to choose this
    // panel's entry.
    co_await engine->powerAux();
    auto edid = engine->aux().readEdid();
    std::optional<display::Edid> parsed;
    if (edid.empty()) {
      base::logError("%s: the panel's EDID did not read (AUX status %08x).", name.c_str(),
                     engine->aux().lastStatus());
    } else if ((parsed = display::parseEdid(edid))) {
      auto refresh = parsed->timings.empty() ? 0 : parsed->timings.front().refreshMillihertz();
      base::logInfo("%s: the panel is %s %s (%s), %zu EDID bytes, preferring %u.%03u Hz.",
                    name.c_str(), parsed->manufacturer.c_str(), parsed->name.c_str(),
                    parsed->identity().c_str(), edid.size(), refresh / 1000, refresh % 1000);
    } else {
      base::logError("%s: the panel's EDID did not parse.", name.c_str());
      edid.clear();
    }
    auto panel = readVbt(name, configuration, edid);

    std::string why;
    std::optional<Plan> chosen;
    auto gms = (mmio->read(kGgc) >> 8) & 0xff;
    auto stolenSize = (gms && (gms < 0xf0)) ? gms * kStolenUnit - kWopcm : 0;
    if (base::commandLineOption(kModesetOption) == "0") {
      why = "intelgpu.modeset=0 asks to keep firmware's";
    } else {
      chosen = plan(name, *engine, edid, panel, stolenSize, why);
    }
    if (!chosen) {
      auto *reason = adopt(name, why, firmwareProblem, std::move(registers), std::move(mapping),
                           std::move(mmio), std::move(engine), plane, entry, panel, edid, parsed);
      if (!reason) {
        device_->startGpu(std::move(access), std::move(configurationPages),
                          std::move(configurationMapping), configuration, deviceId, revision);
      }
      co_return reason;
    }

    // The surfaces: the first where firmware's plane was if it was at stolen memory's start with
    // the same layout, so its splash stays; each mapped through its own GGTT entries with the
    // flags firmware's had.
    auto stolen = bar2 + kStolenOffset;
    auto surfaceBytes = (uint64_t{chosen->stride} * chosen->timing.height + kSurfaceAlignment - 1) &
                        ~(kSurfaceAlignment - 1);
    auto flags = firmwareProblem ? (kPtePresent | kPteDeviceMemory) : (entry & ~kPteAddress);
    std::vector<PhysicalMapping> mappings;
    std::array<volatile uint8_t *, 2> surfaces{};
    for (unsigned index = 0; index < 2; ++index) {
      auto at = index * surfaceBytes;
      for (uint64_t page = 0; page < surfaceBytes / kPageSize; ++page) {
        auto address =
            ((flags & kPteDeviceMemory) ? kStolenOffset : stolen) + at + page * kPageSize;
        mmio->write64(kGgtt +
                          static_cast<uint32_t>((chosen->surfaces[index] / kPageSize + page) * 8),
                      address | flags);
      }
      mappings.emplace_back(stolen + at, surfaceBytes, MemoryCache::kWriteCombining);
      surfaces[index] = mappings.back().bytes;
    }
    std::array<volatile uint8_t *, 2> cursors{};
    if (chosen->cursors[0]) {
      auto at = 2 * surfaceBytes;
      for (uint64_t page = 0; page < 2 * kCursorBytes / kPageSize; ++page) {
        auto address =
            ((flags & kPteDeviceMemory) ? kStolenOffset : stolen) + at + page * kPageSize;
        mmio->write64(kGgtt + static_cast<uint32_t>((kCursorGgtt / kPageSize + page) * 8),
                      address | flags);
      }
      mappings.emplace_back(stolen + at, 2 * kCursorBytes, MemoryCache::kWriteCombining);
      cursors = {mappings.back().bytes, mappings.back().bytes + kCursorBytes};
    }
    // ggtt_flush: the GGTT's writes out of the write buffer before the display reads them.
    mmio->write(kGfxFlush, kGfxFlushEnable);
    (void)mmio->read(kGfxFlush);
    bool splash = !firmwareProblem && (plane.physical == stolen) &&
                  (plane.stride == chosen->stride) && (plane.width == chosen->timing.width) &&
                  (plane.height == chosen->timing.height);
    if (!splash) {
      FramebufferLayout layout{.width = chosen->timing.width,
                               .height = chosen->timing.height,
                               .stride = chosen->stride,
                               .bytesPerPixel = 4};
      firmwarefb::clear(layout, surfaces[0]);
    }

    // The brightness firmware left, as a level.
    uint16_t level = 0xffff;
    if (mmio->read(kPwmControl) & kPwmEnable) {
      auto duty = std::min(mmio->read(kPwmDuty), chosen->pwmPeriod);
      auto range = chosen->pwmPeriod - chosen->pwmFloor;
      level = (duty <= chosen->pwmFloor) || !range
                  ? 0
                  : static_cast<uint16_t>(std::min<uint64_t>(
                        (uint64_t{duty - chosen->pwmFloor} * 0xffff + range / 2) / range, 0xffff));
    }

    auto firmware = readDmc(name);
    if (engine->lit()) {
      co_await engine->darken(*chosen);
    }
    if (!engine->initialize(firmware ? &*firmware : nullptr, chosen->marks)) {
      co_return "the display engine could not be set up";
    }
    auto refresh = chosen->timing.refreshMillihertz();
    auto minimum = chosen->variable ? chosen->variable->minimumMillihertz : 0;
    auto own = std::make_unique<OwnPanel>(executor_, *engine, std::move(*chosen), surfaces, cursors,
                                          level);
    auto *lighting = own.get();
    display::SingleOutput::Description output{
        .connector = "eDP",
        .builtIn = true,
        .width = lighting->width(),
        .height = lighting->height(),
        .refreshMillihertz = refresh,
        .edid = edid,
        .minimumRefreshMillihertz = minimum,
        .variable = [lighting](bool variable) { return lighting->setVariable(variable); },
        .colorTransform = true};
    device_ = std::make_unique<Device>(executor_, std::move(registers), std::move(mapping),
                                       std::move(mmio), std::move(engine), std::move(mappings),
                                       std::move(own), std::move(output));
    if (co_await lighting->start()) {
      base::logInfo("Took %s: Intel Xe3 display, the eDP panel lit by the driver%s.", name.c_str(),
                    splash ? ", keeping firmware's picture" : "");
    } else {
      base::logError("Took %s, but the panel did not light; see above.", name.c_str());
    }
    device_->startGpu(std::move(access), std::move(configurationPages),
                      std::move(configurationMapping), configuration, deviceId, revision);
    co_return nullptr;
  }

  // G1's way: the plane firmware lit, kept as it is, with its backlight. Null on success, otherwise
  // why the device is declined.
  const char *adopt(const std::string &name, const std::string &why, const char *firmwareProblem,
                    base::Pageset registers, base::Vmar mapping, std::unique_ptr<Mmio> mmio,
                    std::unique_ptr<Engine> engine, const Plane &plane, uint64_t entry,
                    const std::optional<vbt::Panel> &panel, std::vector<uint8_t> &edid,
                    const std::optional<display::Edid> &parsed) {
    base::logError("%s: keeping firmware's lighting of the panel: %s.", name.c_str(), why.c_str());
    if (firmwareProblem) {
      return firmwareProblem;
    }
    uint32_t refresh = 0;
    if (parsed && !parsed->timings.empty() && (parsed->timings.front().width == plane.width) &&
        (parsed->timings.front().height == plane.height)) {
      refresh = parsed->timings.front().refreshMillihertz();
    }
    auto floor = (panel && panel->backlight) ? panel->backlight->minimum : kDefaultFloor;
    auto backlight = Backlight::take(*mmio, floor);
    base::logInfo("Took %s: Intel Xe3 display, eDP panel %ux%u as firmware lit it at %llx (GGTT "
                  "entry %llx), backlight %s.",
                  name.c_str(), plane.width, plane.height,
                  static_cast<unsigned long long>(plane.physical),
                  static_cast<unsigned long long>(entry),
                  backlight ? ("PWM period " + std::to_string(backlight->period()) + ", duty " +
                               std::to_string(backlight->duty()) + ", floor " +
                               std::to_string(backlight->floor()))
                                  .c_str()
                            : "not lit by firmware, so not controlled");
    auto output = std::make_unique<FirmwarePanel>(executor_, *mmio, plane, std::move(backlight));
    display::SingleOutput::Description description{.connector = "eDP",
                                                   .builtIn = true,
                                                   .width = plane.width,
                                                   .height = plane.height,
                                                   .refreshMillihertz = refresh,
                                                   .edid = std::move(edid)};
    device_ = std::make_unique<Device>(
        executor_, std::move(registers), std::move(mapping), std::move(mmio), std::move(engine),
        std::vector<PhysicalMapping>{}, std::move(output), std::move(description));
    return nullptr;
  }

  base::Executor &executor_;
  std::unique_ptr<Device> device_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::intel_gpu

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  desktop::base::Executor executor;
  if (!provider.isValid() || !executor.valid()) {
    return 1;
  }
  desktop::intel_gpu::Driver driver(executor);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), driver);
  server.start();
  executor.run();
  return 1;
}
