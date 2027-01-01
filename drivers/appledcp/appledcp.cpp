/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Driver of a Mac's built-in display
 *   Desktop Drivers
 **********************************************************/
#include "engine.h"
#include "light.h"

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
#include <display.rpc.h>
#include <display/outputs.h>
#include <display/showing.h>
#include <exception>
#include <memory>
#include <optional>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// The built-in display of a MacBook Pro with an M1 Pro, which a coprocessor drives: it lights the
// panel, sets its brightness and shows each frame at a vertical update. See
// drivers/README.md#a-macs-built-in-display.
namespace desktop::apple_dcp {
namespace {
constexpr size_t kPageSize = 4096;
constexpr uint32_t kPixelSize = 4;

// What a row of a picture is a multiple of.
constexpr uint32_t kRowAlignment = 64;

// The firmware whose calls messages.h has, as the boot loader gives its version.
constexpr uint32_t kFirmware[] = {13, 5, 0};
} // namespace

// The display: a frame programs draw in, and two pictures of it that take turns on the screen.
class Panel final : public rpc::Output::Service {
public:
  Panel(base::Executor &executor, Engine &engine, const base::Device &device, Mode mode,
        uint32_t hidden)
      : engine_(engine), mode_(mode), hidden_(hidden), width_(mode.width),
        height_(mode.height - hidden),
        stride_((width_ * kPixelSize + kRowAlignment - 1) & ~(kRowAlignment - 1)), turn_(executor) {
    auto size = (size_t{stride_} * height_ + kPageSize - 1) & ~(kPageSize - 1);
    frame_ = base::PagesetRef::create(size);
    frame_.alloc(0, size);
    frameMapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
    pixels_ = reinterpret_cast<const uint8_t *>(
        frameMapping_.map(frame_, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
                          frameMapping_.start()));
    for (auto &scanout : scanouts_) {
      scanout.memory = allocate(device, size);
    }
    level_ = engine.nits() ? levelOf(*engine.nits()) : UINT16_MAX;
  }

  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }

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

  // Answered once the frame is on the screen, so a caller that draws the next one then draws one
  // for each vertical update.
  base::rpc::Handled flush(FlushContext context) override {
    std::vector<Rectangle> changed;
    for (auto each : context.params().getRectangles()) {
      auto rectangle = clip({each.getX(), each.getY(), each.getWidth(), each.getHeight()});
      if (rectangle.width && rectangle.height) {
        changed.push_back(rectangle);
      }
    }
    if (!changed.empty()) {
      auto turn = co_await turn_.lock();
      for (auto &scanout : scanouts_) {
        scanout.stale.insert(scanout.stale.end(), changed.begin(), changed.end());
      }
      if (!blanked_ && !co_await present()) {
        context.fail(SystemCallError::kUnexpected);
        co_return;
      }
      showing_.flushed(context.replyTarget().server);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled showing(ShowingContext context) override {
    showing_.watch(std::move(context));
    co_return;
  }

  // The panel is turned off while it is blanked, rather than shown black.
  base::rpc::Handled blank(BlankContext context) override {
    auto blanked = context.params().getBlanked();
    auto turn = co_await turn_.lock();
    if (blanked != blanked_) {
      auto done = false;
      if (blanked) {
        done = co_await engine_.turnOff();
      } else if (co_await engine_.turnOn(mode_)) {
        lightDue_ = true;
        done = co_await present();
      }
      if (!done) {
        context.fail(SystemCallError::kUnexpected);
        co_return;
      }
      blanked_ = blanked;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled watch(WatchContext context) override {
    if (context.params().getSince() != kGeneration) {
      answer(context);
    } else {
      watchers_.push_back(std::move(context));
    }
    co_return;
  }

  base::rpc::Handled brightness(BrightnessContext context) override {
    context.results().setLevel(level_);
    context.results().setDimmest(static_cast<float>(kDimmest) / kBrightest);
    context.reply();
    co_return;
  }

  // With the next frame, if one is being shown, and otherwise without one.
  base::rpc::Handled setBrightness(SetBrightnessContext context) override {
    level_ = context.params().getLevel();
    lightDue_ = true;
    auto turn = co_await turn_.lock();
    if (lightDue_ && !blanked_ && !co_await show(std::nullopt)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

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

  // `caller`'s channel has ended: drops the calls it left waiting.
  void forget(const base::rpc::Server &caller) {
    std::erase_if(watchers_, [&caller](const WatchContext &context) {
      return context.replyTarget().server == &caller;
    });
    showing_.forget(&caller);
  }

private:
  static constexpr uint32_t kGeneration = 1;

  // One of the two pictures, and where it is behind the frame.
  struct Scanout {
    Memory memory;
    std::vector<Rectangle> stale;
  };

  template <typename Context> void answer(Context &context) {
    context.results().setWidth(width_);
    context.results().setHeight(height_);
    context.results().setStride(stride_);
    context.results().setGeneration(kGeneration);
    context.reply();
  }

  Rectangle clip(Rectangle rectangle) const {
    rectangle.x = std::min(rectangle.x, width_);
    rectangle.y = std::min(rectangle.y, height_);
    rectangle.width = std::min(rectangle.width, width_ - rectangle.x);
    rectangle.height = std::min(rectangle.height, height_ - rectangle.y);
    return rectangle;
  }

  // Brings the picture that is not on the screen up to the frame, and puts it there.
  base::Async<bool> present() {
    auto &next = scanouts_[front_ ? 0 : 1];
    for (const auto &rectangle : next.stale) {
      auto length = size_t{rectangle.width} * kPixelSize;
      for (uint32_t row = 0; row < rectangle.height; ++row) {
        auto at = size_t{rectangle.y + row} * stride_ + size_t{rectangle.x} * kPixelSize;
        std::memcpy(next.memory.bytes + at, pixels_ + at, length);
      }
    }
    next.stale.clear();
    base::deviceFence();
    auto shown = co_await show(Engine::Picture{.address = next.memory.address,
                                               .width = width_,
                                               .height = height_,
                                               .stride = stride_,
                                               .top = hidden_});
    if (shown) {
      front_ = !front_;
    }
    co_return shown;
  }

  base::Async<bool> show(const std::optional<Engine::Picture> &picture) {
    std::optional<uint32_t> light;
    if (lightDue_ || engine_.wantsLight()) {
      lightDue_ = false;
      light = lightFor(level_);
    }
    co_return co_await engine_.show(picture, light);
  }

  Engine &engine_;
  const Mode mode_;

  // How many of the display's first rows are beside its camera, and left black.
  const uint32_t hidden_;
  const uint32_t width_;
  const uint32_t height_;
  const uint32_t stride_;

  base::Pageset frame_;
  base::Vmar frameMapping_;
  const uint8_t *pixels_ = nullptr;
  Scanout scanouts_[2];
  bool front_ = false;

  uint16_t level_ = UINT16_MAX;
  bool lightDue_ = true;
  bool blanked_ = false;
  std::vector<WatchContext> watchers_;
  display::Showing showing_;

  // Held by whatever the coprocessor is doing for a caller.
  base::AsyncMutex turn_;
};

// The display as a device.
class Screen final : public rpc::DeviceProvider::Service {
public:
  Screen(base::Executor &executor, std::unique_ptr<Engine> engine, const base::Device &device,
         const Mode &mode, uint32_t hidden)
      : executor_(executor), engine_(std::move(engine)),
        panel_(executor, *engine_, device, mode, hidden),
        display_(executor, panel_,
                 {.connector = "eDP",
                  .builtIn = true,
                  .width = panel_.width(),
                  .height = panel_.height(),
                  .refreshMillihertz = mode.refreshMillihertz},
                 [this](const base::rpc::Server &caller) { panel_.forget(caller); }) {
    // The screen would stay as it is for good, and the machine restarts for a display that is lost.
    engine_->onFailure([this] { executor_.stop(); });
  }

  base::rpc::Handled connect(ConnectContext context) override {
    auto caller = std::make_unique<rpc::Display::Server>(
        executor_, context.paramHandles.client.take(), display_);
    caller->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  // The coprocessor would have to be started again after the machine slept with its power off.
  base::rpc::Handled suspend(SuspendContext context) override {
    if (!context.params().getIdle()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.results().setKeepsPower(true);
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    context.reply();
    co_return;
  }

  void start(base::Channel provider) {
    server_ = std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(provider), *this);
    server_->start();
  }

private:
  base::Executor &executor_;
  std::unique_ptr<Engine> engine_;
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

  // Declines a display it cannot drive, whose picture the boot loader's screen still is.
  base::rpc::Handled bind(BindContext context) override {
    std::string name = context.params().getDevice().getName().cStr();
    std::unique_ptr<Screen> screen;
    std::string reason = "it arrived without what it needs";
    try {
      screen = co_await attach(context, reason);
    } catch (const std::exception &thrown) {
      reason = thrown.what();
    }
    if (!screen) {
      base::logError("Could not take %s: %s.", name.c_str(), reason.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto pair = base::Channel::create();
    screen->start(std::move(pair.first));
    screens_.push_back(std::move(screen));
    context.handles.provider = std::move(pair.second);
    context.reply();
    co_return;
  }

private:
  // What has to outlast a display that does not start, since the coprocessor may still use it.
  struct Attached {
    base::Device device;
    std::unique_ptr<base::rpc::Client> nodeTransport;
    std::unique_ptr<base::rpc::Client> managerTransport;
  };

  static base::Async<std::optional<std::vector<uint32_t>>> cells(rpc::DevicetreeNode::Client &node,
                                                                 const char *name) {
    auto request = node.propertyRequest();
    request.setName(name);
    auto answer = co_await request.send();
    if (!answer.ok() || !answer.results().getPresent()) {
      co_return std::nullopt;
    }
    std::vector<uint32_t> found;
    auto bytes = answer.results().getValue();
    for (size_t at = 0; at + sizeof(uint32_t) <= bytes.size(); at += sizeof(uint32_t)) {
      uint32_t cell = 0;
      std::memcpy(&cell, bytes.begin() + at, sizeof(cell));
      found.push_back(__builtin_bswap32(cell));
    }
    co_return found;
  }

  base::Async<std::unique_ptr<Screen>> attach(BindContext &context, std::string &reason) {
    auto device = context.params().getDevice();
    auto &kept = *attached_.emplace_back(std::make_unique<Attached>());
    kept.device = context.paramHandles.access.take();
    base::Channel nodeEnd = context.paramHandles.transport.take();
    base::Channel managerEnd = context.paramHandles.manager.take();
    if (!kept.device.valid() || !nodeEnd.valid() || !managerEnd.valid()) {
      co_return nullptr;
    }
    kept.nodeTransport = std::make_unique<base::rpc::Client>(executor_, std::move(nodeEnd),
                                                             rpc::DevicetreeNode::kInterfaceId);
    kept.managerTransport = std::make_unique<base::rpc::Client>(executor_, std::move(managerEnd),
                                                                rpc::DeviceManager::kInterfaceId);
    rpc::DevicetreeNode::Client node(*kept.nodeTransport);
    rpc::DeviceManager::Client manager(*kept.managerTransport);
    kept.nodeTransport->start();
    kept.managerTransport->start();

    auto firmware = co_await cells(node, "apple,firmware-compat");
    if (!firmware || !std::equal(firmware->begin(), firmware->end(), std::begin(kFirmware),
                                 std::end(kFirmware))) {
      reason = "its firmware is not one this knows";
      co_return nullptr;
    }

    Description description;
    description.name = device.getName().cStr();

    // The window after the coprocessor's own on are the display's, up to its mailbox's. The last is
    // where it writes what it needs of memory, of which it is told the place.
    auto mailboxRequest = node.companionRequest();
    mailboxRequest.setProperty("mboxes");
    auto mailboxAt = co_await mailboxRequest.send();
    auto scratchRequest = node.companionRequest();
    scratchRequest.setProperty("apple,bw-scratch");
    auto scratchAt = co_await scratchRequest.send();
    auto scratch = co_await cells(node, "apple,bw-scratch");
    auto registers = device.getRegisters();
    if (!mailboxAt.ok() || !scratchAt.ok() || !scratch || (scratch->size() != 4) ||
        (mailboxAt.results().getRegion() > registers.size()) ||
        (scratchAt.results().getRegion() + (*scratch)[1] >= registers.size())) {
      co_return nullptr;
    }
    for (uint32_t i = 1; i < mailboxAt.results().getRegion(); ++i) {
      description.windows.push_back({registers[i].getAddress(), registers[i].getSize()});
    }
    auto place = registers[scratchAt.results().getRegion() + (*scratch)[1]];
    description.windows.push_back({place.getAddress(), place.getSize()});
    description.scratch = place.getAddress() + (*scratch)[3];

    auto clock = node.clockRequest();
    clock.setIndex(0);
    auto rate = co_await clock.send();
    auto hidden = co_await cells(node, "apple,notch-height");
    auto powered = co_await node.powerOnRequest().send();
    auto mailbox = co_await rtkit::companion(node, manager, "mboxes");
    if (!rate.ok() || !powered.ok() || !mailbox) {
      co_return nullptr;
    }
    description.clock = rate.results().getHertz();

    auto name = description.name;
    auto engine = std::make_unique<Engine>(executor_, std::move(description),
                                           kept.device.duplicate(), std::move(*mailbox));
    auto &running = *engine;
    auto started = co_await running.start();
    const auto &modes = running.modes();
    if (started && !modes.empty()) {
      started = co_await running.turnOn(modes.front());
    }
    if (!started || modes.empty()) {
      reason = started ? "it has no mode" : running.failure();
      failed_.push_back(std::move(engine));
      co_return nullptr;
    }
    auto mode = modes.front();
    auto rows =
        (hidden && !hidden->empty() && (hidden->front() < mode.height)) ? hidden->front() : 0;
    base::logInfo("Took %s: %ux%u at %u mHz, of %zu modes, with %u rows hidden, at %u cd/m2.",
                  name.c_str(), mode.width, mode.height, mode.refreshMillihertz, modes.size(), rows,
                  running.nits().value_or(0));
    co_return std::make_unique<Screen>(executor_, std::move(engine), kept.device, mode, rows);
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<Attached>> attached_;
  std::vector<std::unique_ptr<Engine>> failed_;
  std::vector<std::unique_ptr<Screen>> screens_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_dcp

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::apple_dcp::Driver driver(executor);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), driver);
  server.start();
  executor.run();
  desktop::base::logError("The display is lost, which ends its driver.");
  return 1;
}
