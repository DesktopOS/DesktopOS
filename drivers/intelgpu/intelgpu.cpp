/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel GPU driver: finding the panel, and serving the device
 *   Desktop Drivers
 **********************************************************/
#include "../firmwarefb/pixels.h"
#include "../gpuservice/connections.h"
#include "../sensors/sensors.h"
#include "display.h"
#include "dmc.h"
#include "engine.h"
#include "fbc.h"
#include "gpu.h"
#include "memory.h"
#include "mode.h"
#include "phy.h"
#include "plan.h"
#include "registers.h"
#include "vbt.h"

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

// A driver for Intel's Xe3 graphics (the XPS 13's Wildcat Lake, 8086:fd80): its display (Engine,
// IntelDisplay), the built-in eDP panel lit by the driver's own modeset at the mode its EDID
// prefers and the monitors on its USB-C ports as they are asked for; and once the panel is lit, the
// GTs beside it (Gpu). This file finds the panel and what lighting it takes at bind, and serves the
// device. Where the driver cannot light the panel itself, or `intelgpu.modeset=0` asks it not to,
// it keeps the plane firmware lit, with no monitors. See drivers/intelgpu/README.md.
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

// The panel as firmware lit it, the driver's fallback: the copy callers draw into, firmware's
// surface it is copied to, the backlight and blanking by plane and backlight.
class FirmwarePanel final : public rpc::Output::Service {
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

  void forget(const base::rpc::Server &caller) {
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

// Display for the panel firmware lit, as SingleOutput serves it. It lasts through a suspend to idle
// as it is, and shows nothing of the GPU's.
class FirmwareDisplay final : public Screens {
public:
  FirmwareDisplay(base::Executor &executor, const Mmio &mmio, const Plane &plane,
                  std::optional<Backlight> backlight,
                  display::SingleOutput::Description description, Accelerators::Make accelerate)
      : size_{plane.width, plane.height}, panel_(executor, mmio, plane, std::move(backlight)),
        display_(executor, panel_, std::move(description),
                 [this](const base::rpc::Server &caller) { panel_.forget(caller); }),
        accelerators_(executor, std::move(accelerate)) {}

  void forget(const base::rpc::Server &caller) override { display_.forget(caller); }

  std::optional<Size> size(uint32_t output) const override {
    return output ? std::nullopt : std::optional(size_);
  }
  base::Async<SystemCallError> present(uint32_t, Image, std::function<void()>) override {
    co_return SystemCallError::kNoCall;
  }
  base::Async<bool> release(const void *) override { co_return true; }

  base::rpc::Handled outputs(OutputsContext context) override {
    return display_.outputs(std::move(context));
  }
  base::rpc::Handled output(OutputContext context) override {
    return display_.output(std::move(context));
  }
  base::rpc::Handled configure(ConfigureContext context) override {
    return display_.configure(std::move(context));
  }
  base::rpc::Handled accelerator(AcceleratorContext context) override {
    accelerators_.serve(context);
    co_return;
  }

private:
  Size size_;
  FirmwarePanel panel_;
  display::SingleOutput display_;
  Accelerators accelerators_;
};

// The mapped registers, what drives them, and the memory the driver and the GPU take, in the order
// each needs the one before.
struct Hardware {
  Hardware(base::Executor &executor, base::Device given, base::Pageset pages, base::Vmar reserved,
           volatile uint8_t *bytes)
      : access(std::move(given)), registers(std::move(pages)), mapping(std::move(reserved)),
        ggtt(mmio), memory(access, ggtt), engine(executor, mmio) {
    mmio.base_ = bytes;
  }

  base::Device access;
  base::Pageset registers;
  base::Vmar mapping;
  Mmio mmio;
  Ggtt ggtt;
  Memory memory;
  Engine engine;
  // The panel's surfaces and cursor's pictures in stolen memory, where the driver lights it.
  std::vector<PhysicalMapping> stolen;
};

// The device: Display, however the panel is lit, and the gpu device it presents, served the xe
// native context once the GTs are up (gpuservice::Connections; callers before then wait, and are
// turned away if the GTs do not come up).
class Device final : public rpc::DeviceProvider::Service {
public:
  // The display that `makeScreens` makes serves its accelerators through this.
  using MakeScreens =
      std::function<std::unique_ptr<Screens>(Hardware &hardware, Accelerators::Make accelerate)>;

  Device(base::Executor &executor, std::unique_ptr<Hardware> hardware,
         const MakeScreens &makeScreens)
      : executor_(executor), hardware_(std::move(hardware)),
        display_(makeScreens(
            *hardware_, [this](const base::rpc::Server &caller) { return accelerate(caller); })),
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
    if (std::string_view(context.params().getClass().cStr()) == "display-audio") {
      display_->serveSound(context.paramHandles.client.take());
      context.reply();
      co_return;
    }
    std::erase_if(callers_, [this](const DisplayCaller &known) {
      if (!known.server->finished()) {
        return false;
      }
      display_->forget(known.server->transport());
      return known.server->idle();
    });
    DisplayCaller caller;
    caller.payer = gpuservice::Connections::payerOf(context);
    caller.server = std::make_unique<rpc::Display::Server>(
        executor_, context.paramHandles.client.take(), *display_);
    caller.server->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  // To idle, which keeps the display engine powered and as it was: the outputs darkened, as Linux
  // turns the display off for s2idle, and lit again on waking. To RAM is refused: waking from it
  // needs the engine's global state set up again (the DMC reloaded, the CD clock and DBUF checked),
  // which the driver does not do, and the XPS 13 never suspends that way. Firmware's lighting, kept
  // by the fallback, stays as it is through a suspend to idle.
  base::rpc::Handled suspend(SuspendContext context) override {
    if (!context.params().getIdle()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    (void)co_await display_->suspend();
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
    (void)co_await display_->resume();
    context.reply();
    co_return;
  }

  // Whether it presents "display-audio".
  bool carriesSound() const { return display_->carriesSound(); }

  void start(base::Channel provider) {
    server_ = std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(provider), *this);
    server_->start();
  }

  // Starts bringing up the GTs, once the panel is lit, unless `intelgpu.gt=0` asks not to. The
  // configuration space, mapped writable, is for the GPU's message interrupt.
  void startGpu(base::Pageset configPages, base::Vmar configMapping,
                volatile uint8_t *configuration, uint16_t deviceId, uint8_t revision) {
    if (base::commandLineOption(kGtOption) == "0") {
      base::logInfo("GPU: intelgpu.gt=0 leaves the GTs as firmware left them.");
      gpuCallers_.gate().open(nullptr);
      return;
    }
    gpu_ = std::make_unique<Gpu>(executor_, hardware_->mmio, hardware_->memory, *display_,
                                 hardware_->access, std::move(configPages),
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
  std::unique_ptr<Hardware> hardware_;
  std::unique_ptr<Screens> display_;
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
    auto presents = context.results().initPresents(device_->carriesSound() ? 3 : 2);
    presents.set(0, "gpu");
    presents.set(1, "sensors");
    if (device_->carriesSound()) {
      presents.set(2, "display-audio");
    }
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
  static std::optional<PanelPlan> plan(const std::string &name, Engine &engine,
                                       const std::vector<uint8_t> &edid,
                                       const std::optional<vbt::Panel> &panel, uint64_t stolenSize,
                                       std::string &why) {
    auto parsed = display::parseEdid(edid);
    if (!parsed || parsed->timings.empty()) {
      why = "the panel gave no EDID with a preferred timing";
      return std::nullopt;
    }
    PanelPlan plan;
    const auto &timing = plan.timing;
    plan.setTiming(parsed->timings.front());
    if (timing.interlaced || !timing.width || !timing.height) {
      why = "the panel's preferred timing is not one the driver shows";
      return std::nullopt;
    }

    // The DPCD's receiver capabilities and eDP 1.4's link rate table.
    auto &aux = engine.aux();
    auto sink = dp::readSink(aux);
    if (!sink) {
      why = "the panel's DPCD did not read";
      return std::nullopt;
    }
    plan.sink = sink->capabilities;
    uint8_t edpRevision = 0;
    (void)aux.read(dp::dpcd::kEdpRevision, std::span(&edpRevision, 1));
    std::array<uint8_t, 16> table{};
    bool rateTable = (edpRevision >= 3) && aux.read(dp::dpcd::kSupportedLinkRates, table);
    auto rates =
        mode::sinkRates(rateTable ? std::span<const uint8_t>(table) : std::span<const uint8_t>(),
                        plan.sink.max().rate);
    rateTable = rateTable && table[0];
    auto maxLanes = plan.sink.max().lanes;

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
    plan.setLink(*link);
    if (!c10Pll(plan.link.rateKhz, plan.pll)) {
      why = "the C10 PHY has no PLL settings for the link's rate";
      return std::nullopt;
    }

    // Variable refresh, as intel_vrr_is_capable allows it on eDP: the sink ignores the MSA's
    // timing, its EDID gives a range more than 10 Hz wide with continuous frequencies, and the mode
    // is within it.
    auto refresh = timing.refreshMillihertz();
    if (plan.sink.ignoresMsaTiming() && parsed->continuousFrequencies &&
        parsed->minimumVerticalHz && (parsed->maximumVerticalHz > parsed->minimumVerticalHz + 10) &&
        (refresh >= parsed->minimumVerticalHz * 1000) &&
        (refresh <= (parsed->maximumVerticalHz + 1) * 1000)) {
      plan.variable = mode::refresh(timing, parsed->minimumVerticalHz);
    }

    if (timing.pixelClockKhz > engine.fastestPixelClockKhz()) {
      why = "the mode's pixel clock is past the fastest the display's core clock allows, " +
            std::to_string(engine.fastestPixelClockKhz()) + " kHz";
      return std::nullopt;
    }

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

    plan.delays = engine.panelPower().setup(panel ? &panel->power : nullptr);
    auto minimum = plan.variable ? plan.variable->minimumMillihertz : 0;
    base::logInfo("%s: lighting %ux%u at %u.%03u Hz (variable down to %u.%03u Hz), %u bits a "
                  "pixel, over %u lanes at %u kHz (%s index %d); core clock %u kHz; panel delays "
                  "%u, %u, %u, %u, %u ms.",
                  name.c_str(), timing.width, timing.height, refresh / 1000, refresh % 1000,
                  minimum / 1000, minimum % 1000, plan.bitsPerPixel, plan.link.lanes,
                  plan.link.rateKhz, rateTable ? "rate table" : "link bandwidth",
                  plan.link.rateIndex ? int{*plan.link.rateIndex} : -1, engine.cdclkKhz(),
                  plan.delays.powerUp, plan.delays.backlightOn, plan.delays.backlightOff,
                  plan.delays.powerDown, plan.delays.powerCycle);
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
    auto *bytes = reinterpret_cast<volatile uint8_t *>(
                      mapping.map(registers, span, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, mapping.start())) +
                  offset;
    auto hardware = std::make_unique<Hardware>(executor_, std::move(access), std::move(registers),
                                               std::move(mapping), bytes);
    const auto &mmio = hardware->mmio;
    auto &engine = hardware->engine;

    Plane plane;
    uint64_t entry = 0;
    auto firmwareProblem = firmwarePlane(name, mmio, size, bar2, plane, entry);

    // The panel's EDID over its AUX channel, and the VBT, which needs the EDID to choose this
    // panel's entry.
    co_await engine.powerAux();
    auto edid = engine.aux().readEdid();
    std::optional<display::Edid> parsed;
    if (edid.empty()) {
      base::logError("%s: the panel's EDID did not read (AUX status %08x).", name.c_str(),
                     engine.aux().lastStatus());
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
    std::optional<PanelPlan> chosen;
    auto gms = (mmio.read(kGgc) >> 8) & 0xff;
    auto stolenSize = (gms && (gms < 0xf0)) ? gms * kStolenUnit - kWopcm : 0;
    if (base::commandLineOption(kModesetOption) == "0") {
      why = "intelgpu.modeset=0 asks to keep firmware's";
    } else {
      chosen = plan(name, engine, edid, panel, stolenSize, why);
    }
    if (!chosen) {
      auto *reason =
          adopt(name, why, firmwareProblem, std::move(hardware), plane, entry, panel, edid, parsed);
      if (!reason) {
        device_->startGpu(std::move(configurationPages), std::move(configurationMapping),
                          configuration, deviceId, revision);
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
    auto &mappings = hardware->stolen;
    PipeOutput::Canvas canvas;
    for (unsigned index = 0; index < 2; ++index) {
      auto at = index * surfaceBytes;
      for (uint64_t page = 0; page < surfaceBytes / kPageSize; ++page) {
        auto address =
            ((flags & kPteDeviceMemory) ? kStolenOffset : stolen) + at + page * kPageSize;
        mmio.write64(kGgtt +
                         static_cast<uint32_t>((chosen->surfaces[index] / kPageSize + page) * 8),
                     address | flags);
      }
      mappings.emplace_back(stolen + at, surfaceBytes, MemoryCache::kWriteCombining);
      canvas.surfaces[index] = mappings.back().bytes;
    }
    if (chosen->cursors[0]) {
      auto at = 2 * surfaceBytes;
      for (uint64_t page = 0; page < 2 * kCursorBytes / kPageSize; ++page) {
        auto address =
            ((flags & kPteDeviceMemory) ? kStolenOffset : stolen) + at + page * kPageSize;
        mmio.write64(kGgtt + static_cast<uint32_t>((kCursorGgtt / kPageSize + page) * 8),
                     address | flags);
      }
      mappings.emplace_back(stolen + at, 2 * kCursorBytes, MemoryCache::kWriteCombining);
      canvas.cursors = {mappings.back().bytes, mappings.back().bytes + kCursorBytes};
    }
    // ggtt_flush: the GGTT's writes out of the write buffer before the display reads them.
    mmio.write(kGfxFlush, kGfxFlushEnable);
    (void)mmio.read(kGfxFlush);
    bool splash = !firmwareProblem && (plane.physical == stolen) &&
                  (plane.stride == chosen->stride) && (plane.width == chosen->timing.width) &&
                  (plane.height == chosen->timing.height);
    if (!splash) {
      FramebufferLayout layout{.width = chosen->timing.width,
                               .height = chosen->timing.height,
                               .stride = chosen->stride,
                               .bytesPerPixel = 4};
      firmwarefb::clear(layout, canvas.surfaces[0]);
    }

    // The brightness firmware left, as a level.
    uint16_t level = 0xffff;
    if (mmio.read(kPwmControl) & kPwmEnable) {
      auto duty = std::min(mmio.read(kPwmDuty), chosen->pwmPeriod);
      auto range = chosen->pwmPeriod - chosen->pwmFloor;
      level = (duty <= chosen->pwmFloor) || !range
                  ? 0
                  : static_cast<uint16_t>(std::min<uint64_t>(
                        (uint64_t{duty - chosen->pwmFloor} * 0xffff + range / 2) / range, 0xffff));
    }

    // What firmware lit put out, a monitor with it, and the engine as the driver lights it.
    auto firmware = readDmc(name);
    co_await engine.takeOver();
    if (engine.lit()) {
      co_await engine.darken(*chosen);
    }
    if (!engine.initialize(firmware ? &*firmware : nullptr)) {
      co_return "the display engine could not be set up";
    }
    IntelDisplay *lighting = nullptr;
    device_ = std::make_unique<Device>(
        executor_, std::move(hardware), [&](Hardware &hardware, Accelerators::Make accelerate) {
          auto made = std::make_unique<IntelDisplay>(executor_, hardware.engine, hardware.memory,
                                                     std::move(*chosen), level, std::move(edid),
                                                     std::move(accelerate));
          lighting = made.get();
          return made;
        });
    if (co_await lighting->start(canvas, splash)) {
      base::logInfo("Took %s: Intel Xe3 display, the eDP panel lit by the driver%s.", name.c_str(),
                    splash ? ", keeping firmware's picture" : "");
    } else {
      base::logError("Took %s, but the panel did not light; see above.", name.c_str());
    }
    device_->startGpu(std::move(configurationPages), std::move(configurationMapping), configuration,
                      deviceId, revision);
    co_return nullptr;
  }

  // The fallback: the plane firmware lit, kept as it is, with its backlight. Null on success,
  // otherwise why the device is declined.
  const char *adopt(const std::string &name, const std::string &why, const char *firmwareProblem,
                    std::unique_ptr<Hardware> hardware, const Plane &plane, uint64_t entry,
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
    auto backlight = Backlight::take(hardware->mmio, floor);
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
    device_ = std::make_unique<Device>(
        executor_, std::move(hardware), [&](Hardware &hardware, Accelerators::Make accelerate) {
          display::SingleOutput::Description description{.connector = "eDP",
                                                         .builtIn = true,
                                                         .width = plane.width,
                                                         .height = plane.height,
                                                         .refreshMillihertz = refresh,
                                                         .edid = std::move(edid)};
          return std::make_unique<FirmwareDisplay>(executor_, hardware.mmio, plane,
                                                   std::move(backlight), std::move(description),
                                                   std::move(accelerate));
        });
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
