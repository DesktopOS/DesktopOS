/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel GPU driver: the panel firmware lit
 *   Desktop Drivers
 **********************************************************/
#include "../firmwarefb/pixels.h"
#include "aux.h"
#include "registers.h"
#include "vbt.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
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
#include <memory>
#include <optional>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// The first step of a driver for Intel's Xe3 graphics (the XPS 13's Wildcat Lake, 8086:fd80): it
// keeps the eDP panel as firmware lit it and adds what the firmware framebuffer cannot, the panel's
// backlight and blanking by it. Pixels reach the screen as FirmwareFb sends them, copied by the
// processor into the surface firmware scans out. Programming the display engine itself (modes,
// link training, panel power, compressed surfaces) is later work; see drivers/intelgpu/README.md.
//
// Register offsets and the order of operations follow Linux's i915 and xe display code (MIT),
// checked against a trace of xe on the laptop.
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

// The panel: the copy callers draw into, the surface it is copied to, the backlight and blanking.
class Panel final : public rpc::Output::Service {
public:
  Panel(base::Executor &executor, const Mmio &mmio, const Plane &plane,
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

  // The cursor plane is later work; the compositor draws the cursor.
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

// The device: Display for the built-in panel.
class Device final : public rpc::DeviceProvider::Service {
public:
  Device(base::Executor &executor, base::Pageset registers, base::Vmar mapping, Mmio mmio,
         const Plane &plane, std::optional<Backlight> backlight, uint32_t refreshMillihertz,
         std::vector<uint8_t> edid)
      : executor_(executor), registers_(std::move(registers)), mapping_(std::move(mapping)),
        mmio_(mmio), panel_(executor, mmio_, plane, std::move(backlight)),
        display_(executor, panel_,
                 {.connector = "eDP",
                  .builtIn = true,
                  .width = plane.width,
                  .height = plane.height,
                  .refreshMillihertz = refreshMillihertz,
                  .edid = std::move(edid)},
                 [this](const base::rpc::Server &caller) { panel_.forget(caller); }) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto caller = std::make_unique<rpc::Display::Server>(
        executor_, context.paramHandles.client.take(), display_);
    caller->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  // Refused, as FirmwareFb refuses it: waking needs the display engine programmed again, which this
  // driver does not do yet, and a machine that woke to a dark screen would look dead. The XPS 13
  // cannot suspend to RAM, so nothing asks yet.
  base::rpc::Handled suspend(SuspendContext context) override {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  void start(base::Channel provider) {
    server_ = std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(provider), *this);
    server_->start();
  }

private:
  base::Executor &executor_;
  base::Pageset registers_;
  base::Vmar mapping_;
  Mmio mmio_;
  Panel panel_;
  display::SingleOutput display_;
  std::unique_ptr<rpc::DeviceProvider::Server> server_;
  std::vector<std::unique_ptr<rpc::Display::Server>> callers_;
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

    auto pair = base::Channel::create();
    device_->start(std::move(pair.first));
    context.handles.provider = std::move(pair.second);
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

  // Maps the registers, finds the plane firmware lit and its surface, and takes the backlight.
  // Null on success, otherwise why not.
  base::Async<const char *> take(BindContext &context) {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();

    base::Pageset configurationPages(context.paramHandles.registers.release());
    auto configurationExtent =
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
    auto configurationSpan = (configurationExtent + kPageSize - 1) & ~(kPageSize - 1);
    auto configurationMapping = base::Vmar::reserve(kCurrentAddressSpace, configurationSpan);
    auto *configuration = reinterpret_cast<volatile uint8_t *>(configurationMapping.map(
                              configurationPages, configurationSpan, MemoryPermissions::kRead,
                              MemoryCache::kStrongUncacheable, 0, configurationMapping.start())) +
                          description.getRegisterOffset();
    auto bar2 = (uint64_t{*reinterpret_cast<volatile uint32_t *>(configuration + kBar2 + 4)} << 32 |
                 *reinterpret_cast<volatile uint32_t *>(configuration + kBar2)) &
                kBarAddressMask;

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
    Mmio mmio;
    mmio.base_ = reinterpret_cast<volatile uint8_t *>(
                     mapping.map(registers, span, MemoryPermissions::kReadWrite,
                                 MemoryCache::kStrongUncacheable, 0, mapping.start())) +
                 offset;

    // Pipe A's first plane, as firmware left it: enabled, linear, uncompressed XRGB8888, which the
    // processor can write into. Anything else is left to FirmwareFb.
    Plane plane;
    plane.control = mmio.read(kPlaneControl);
    plane.surface = mmio.read(kPlaneSurface) & kSurfaceMask;
    auto size2 = mmio.read(kPlaneSize);
    plane.width = (size2 & 0xffff) + 1;
    plane.height = (size2 >> 16) + 1;
    plane.stride = (mmio.read(kPlaneStride) & kPlaneStrideMask) * kPlaneStrideUnit;
    auto transcoder = mmio.read(kTranscoderConfiguration);
    base::logInfo("%s: pipe A transcoder %08x, plane control %08x, surface %08x, %ux%u, stride %u, "
                  "offset %08x, BAR 2 at %llx.",
                  name.c_str(), transcoder, plane.control, plane.surface, plane.width, plane.height,
                  plane.stride, mmio.read(kPlaneOffset), static_cast<unsigned long long>(bar2));
    if (!(transcoder & kTranscoderEnable) || !(plane.control & kPlaneEnable)) {
      co_return "firmware left pipe A's plane off";
    }
    if (((plane.control & kPlaneFormatMask) != kPlaneFormatXrgb8888) ||
        (plane.control & (kPlaneTilingMask | kPlaneDecompression)) || mmio.read(kPlaneOffset)) {
      co_return "firmware's plane is not linear XRGB8888 at its surface's start";
    }
    if ((plane.stride < plane.width * 4) || !plane.width || !plane.height) {
      co_return "firmware's plane has a stride shorter than its width";
    }

    // The surface's pages through the GGTT, which must be present and one run, as firmware
    // allocates them.
    auto pages = (size_t{plane.stride} * plane.height + kPageSize - 1) / kPageSize;
    auto first = size_t{plane.surface} / kPageSize;
    if (kGgtt + (first + pages) * 8 > size) {
      co_return "the plane's surface is past the GGTT";
    }
    auto entry = mmio.read64(kGgtt + first * 8);
    for (size_t page = 0; page < pages; ++page) {
      auto at = mmio.read64(kGgtt + (first + page) * 8);
      if (!(at & kPtePresent) || ((at & kPteAddress) != (entry & kPteAddress) + page * kPageSize) ||
          ((at & kPteDeviceMemory) != (entry & kPteDeviceMemory))) {
        co_return "the plane's surface is not one run of pages";
      }
    }
    plane.physical = (entry & kPteAddress) + ((entry & kPteDeviceMemory) ? bar2 : 0);

    // The panel's EDID over its AUX channel, which answers while firmware keeps it lit, and the
    // VBT, which needs the EDID to choose this panel's entry.
    AuxChannel aux(mmio);
    auto edid = aux.readEdid();
    uint32_t refresh = 0;
    if (edid.empty()) {
      base::logError("%s: the panel's EDID did not read (AUX status %08x).", name.c_str(),
                     aux.lastStatus());
    } else if (auto parsed = display::parseEdid(edid)) {
      if (!parsed->timings.empty()) {
        const auto &preferred = parsed->timings.front();
        if ((preferred.width == plane.width) && (preferred.height == plane.height)) {
          refresh = preferred.refreshMillihertz();
        }
      }
      base::logInfo("%s: the panel is %s %s (%s), %zu EDID bytes, %u.%03u Hz.", name.c_str(),
                    parsed->manufacturer.c_str(), parsed->name.c_str(), parsed->identity().c_str(),
                    edid.size(), refresh / 1000, refresh % 1000);
    } else {
      base::logError("%s: the panel's EDID did not parse.", name.c_str());
      edid.clear();
    }

    auto panel = readVbt(name, configuration, edid);
    auto floor = (panel && panel->backlight) ? panel->backlight->minimum : kDefaultFloor;
    auto backlight = Backlight::take(mmio, floor);
    base::logInfo("Took %s: Intel Xe3 display, eDP panel %ux%u at %llx (GGTT entry %llx), "
                  "backlight %s.",
                  name.c_str(), plane.width, plane.height,
                  static_cast<unsigned long long>(plane.physical),
                  static_cast<unsigned long long>(entry),
                  backlight ? ("PWM period " + std::to_string(backlight->period()) + ", duty " +
                               std::to_string(backlight->duty()) + ", floor " +
                               std::to_string(backlight->floor()))
                                  .c_str()
                            : "not lit by firmware, so not controlled");

    device_ = std::make_unique<Device>(executor_, std::move(registers), std::move(mapping), mmio,
                                       plane, std::move(backlight), refresh, std::move(edid));
    co_return nullptr;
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
