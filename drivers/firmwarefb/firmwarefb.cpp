#include "pixels.h"
#include <base/channel.h>
#include <base/executor.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <cstring>
#include <device.rpc.h>
#include <display.rpc.h>
#include <display/outputs.h>
#include <display/showing.h>
#include <memory>
#include <service_registry.rpc.h>
#include <string_view>
#include <vector>

namespace desktop::firmwarefb {
namespace {
constexpr size_t kPageSize = 4096;

// The one output: the screen firmware lit, in its mode.
class Framebuffer final : public rpc::Output::Service {
public:
  Framebuffer(FramebufferLayout layout, base::Pageset aperture, size_t offset, size_t extent)
      : layout_(layout), aperture_(std::move(aperture)) {
    apertureMapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
    scanout_ = reinterpret_cast<volatile uint8_t *>(apertureMapping_.map(
                   aperture_, extent, MemoryPermissions::kReadWrite, MemoryCache::kWriteCombining,
                   0, apertureMapping_.start())) +
               offset;
    frameSize_ = (size_t{layout.width} * layout.height * 4 + kPageSize - 1) & ~(kPageSize - 1);
    frame_ = base::PagesetRef::create(frameSize_);
    frame_.alloc(0, frameSize_);
    frameMapping_ = base::Vmar::reserve(kCurrentAddressSpace, frameSize_);
    pixels_ = reinterpret_cast<uint32_t *>(
        frameMapping_.map(frame_, frameSize_, MemoryPermissions::kReadWrite,
                          MemoryCache::kWriteBack, 0, frameMapping_.start()));
    // Only the copy starts black. The scanout keeps the boot splash until the first flush replaces
    // it, rather than going black while the compositor starts.
    memset(pixels_, 0, frameSize_);
  }

  base::rpc::Handled mode(ModeContext context) override {
    answer(context);
    co_return;
  }

  base::rpc::Handled frame(FrameContext context) override {
    auto pages =
        frame_.duplicate(PagesetRights::kTransfer | PagesetRights::kRead | PagesetRights::kWrite |
                         PagesetRights::kDuplicate | PagesetRights::kObserve);
    context.handles.pages = std::move(pages);
    context.reply();
    co_return;
  }

  base::rpc::Handled flush(FlushContext context) override {
    auto rectangles = context.params().getRectangles();
    if (rectangles.size() == 0) {
      context.reply();
      co_return;
    }

    // Blanked, the scanout keeps its black; unblanking copies everything.
    if (!blanked_) {
      for (auto rectangle : rectangles) {
        copy(layout_, scanout_, pixels_, rectangle.getX(), rectangle.getY(), rectangle.getWidth(),
             rectangle.getHeight());
      }
      // One fence for every rectangle. Completion releases the source to callers; it does not
      // promise a vertical blank.
      completeWrites();
    }
    showing_.flushed(context.replyTarget().server);
    context.reply();
    co_return;
  }

  // Only ever the framebuffer, so only a flush through another connection changes it.
  base::rpc::Handled showing(ShowingContext context) override {
    showing_.watch(std::move(context));
    co_return;
  }

  // The firmware's display engine keeps scanning out; without a native driver, black is the only
  // way to blank, and the backlight stays on.
  base::rpc::Handled blank(BlankContext context) override {
    auto blanked = context.params().getBlanked();
    if (blanked != blanked_) {
      blanked_ = blanked;
      if (blanked)
        clear(layout_, scanout_);
      else
        copy(layout_, scanout_, pixels_, 0, 0, layout_.width, layout_.height);
      completeWrites();
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled watch(WatchContext context) override {
    if (context.params().getSince() != 1)
      answer(context);
    else
      watchers_.push_back(std::move(context));
    co_return;
  }

  // Firmware's handoff says nothing about a backlight, so there is none to set.
  base::rpc::Handled brightness(BrightnessContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  base::rpc::Handled setBrightness(SetBrightnessContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  // The firmware's framebuffer is memory; drawing the cursor is the compositor's.
  base::rpc::Handled setCursor(SetCursorContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  base::rpc::Handled moveCursor(MoveCursorContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  // Nothing converts what the framebuffer shows.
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
  template <typename Context> void answer(Context &context) {
    context.results().setWidth(layout_.width);
    context.results().setHeight(layout_.height);
    context.results().setStride(layout_.width * 4);
    context.results().setGeneration(1);
    context.reply();
  }

  FramebufferLayout layout_;
  base::Pageset aperture_;
  base::Vmar apertureMapping_;
  volatile uint8_t *scanout_ = nullptr;
  base::Pageset frame_;
  base::Vmar frameMapping_;
  uint32_t *pixels_ = nullptr;
  size_t frameSize_ = 0;
  bool blanked_ = false;
  std::vector<WatchContext> watchers_;
  display::Showing showing_;
};

// The device: Display for the framebuffer's one output, which nothing tells is built in, so it is
// not said to be.
class Device final : public rpc::DeviceProvider::Service {
public:
  Device(base::Executor &executor, FramebufferLayout layout, base::Pageset aperture, size_t offset,
         size_t extent)
      : executor_(executor), framebuffer_(layout, std::move(aperture), offset, extent),
        display_(executor, framebuffer_,
                 {.connector = "Firmware", .width = layout.width, .height = layout.height},
                 [this](const base::rpc::Server &caller) { framebuffer_.forget(caller); }) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto caller = std::make_unique<rpc::Display::Server>(
        executor_, context.paramHandles.client.take(), display_);
    caller->start();
    callers_.push_back(std::move(caller));
    context.reply();
    co_return;
  }

  // Refused to RAM. Waking from that leaves the display engine as power-on left it, and firmware
  // does not run its graphics driver again on that path: QEMU's VGA, for one, comes back in text
  // mode. This driver only knows the framebuffer's memory, not how to program the device behind it,
  // so it could not bring the picture back, and a machine that woke to a dark screen would look
  // dead. Suspending to idle keeps the display engine powered and as it was, so nothing need be
  // done.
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
  Framebuffer framebuffer_;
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
    base::Pageset aperture = context.paramHandles.registers.take();
    base::Pageset dma = context.paramHandles.dma.take();
    base::Interrupt interrupt = context.paramHandles.interrupt.take();
    base::Channel manager = context.paramHandles.manager.take();
    base::Channel transport = context.paramHandles.transport.take();
    auto wire = description.getFramebuffer();
    FramebufferLayout layout{wire.getWidth(),         wire.getHeight(),      wire.getStride(),
                             wire.getBytesPerPixel(), wire.getRedMask(),     wire.getGreenMask(),
                             wire.getBlueMask(),      wire.getReservedMask()};
    auto offset = description.getRegisterOffset();
    auto size = description.getRegisterSize();
    bool identified = false;
    for (auto id : description.getIdentifiers()) {
      if (std::string_view(id.cStr()) == "firmware:framebuffer")
        identified = true;
    }
    if (!identified || !devices_.empty() || !aperture.valid() || !layout.valid(size) ||
        offset >= kPageSize || size > SIZE_MAX - offset - (kPageSize - 1) ||
        uint64_t{layout.width} * layout.height * 4 > SIZE_MAX - (kPageSize - 1)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    try {
      auto extent = (offset + size + kPageSize - 1) & ~(kPageSize - 1);
      auto device =
          std::make_unique<Device>(executor_, layout, std::move(aperture), offset, extent);
      auto pair = base::Channel::create();
      device->start(std::move(pair.first));
      devices_.push_back(std::move(device));
      base::logInfo("Firmware framebuffer: %ux%u, scanout stride %u, %u bytes per pixel.",
                    layout.width, layout.height, layout.stride, layout.bytesPerPixel);
      context.handles.provider = std::move(pair.second);
      context.reply();
    } catch (const std::exception &error) {
      base::logError("Could not map firmware framebuffer: %s.", error.what());
      context.fail(SystemCallError::kUnexpected);
    }
    co_return;
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<Device>> devices_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::firmwarefb

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  desktop::base::Executor executor;
  if (!provider.isValid() || !executor.valid())
    return 1;
  desktop::firmwarefb::Driver driver(executor);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), driver);
  server.start();
  executor.run();
  return 1;
}
