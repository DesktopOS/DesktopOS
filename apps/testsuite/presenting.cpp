/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <cstdint>
#include <device.capnp.h>
#include <device.rpc.h>
#include <display.capnp.h>
#include <display.rpc.h>
#include <exception>
#include <gpu.capnp.h>
#include <gpu.rpc.h>
#include <gpu/native.h>
#include <memory>
#include <string>
#include <string_view>
#include <testservice.capnp.h>
#include <testservice.rpc.h>

// Showing a buffer of a GPU whose driver is not the display's, as on a Mac. This stands in for the
// GPU's driver, with memory the test service was allocated for a device there is not. See
// drivers/gpu.md#gpu-devices.
namespace desktop {
namespace {
class Check {
public:
  void operator()(bool passed, const char *what) {
    if (!passed) {
      base::logError("Showing a GPU's buffer: %s.", what);
      ++failures;
    }
  }
  int failures = 0;
};

// A buffer as its GPU's driver has it, for a display that asks only for its memory.
class Drawn final : public rpc::GpuResource::Service {
public:
  explicit Drawn(const base::Pageset *pages) : pages_(pages) {}

  base::rpc::Handled map(MapContext context) override {
    if (pages_) {
      context.handles.pages = pages_->duplicate(PagesetRights::kTransfer | PagesetRights::kRead |
                                                PagesetRights::kWrite);
      context.reply();
    } else {
      context.fail(SystemCallError::kAccessDenied);
    }
    co_return;
  }
  base::rpc::Handled info(InfoContext context) override { return refuse(context); }
  base::rpc::Handled unmap(UnmapContext context) override { return refuse(context); }
  base::rpc::Handled present(PresentContext context) override { return refuse(context); }
  base::rpc::Handled destroy(DestroyContext context) override { return refuse(context); }
  base::rpc::Handled share(ShareContext context) override { return refuse(context); }

private:
  template <typename Context> static base::rpc::Handled refuse(Context &context) {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

  const base::Pageset *pages_;
};

struct Mode {
  uint32_t output = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t stride = 0;
};

// Bands of color, in rows of 32 bits a pixel.
void draw(const base::Pageset &pages, size_t size, const Mode &mode) {
  auto mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
  auto bytes = mapping.map(pages, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
                           mapping.start());
  for (uint32_t y = 0; y < mode.height; ++y) {
    auto row = reinterpret_cast<uint32_t *>(bytes + size_t{y} * mode.stride);
    for (uint32_t x = 0; x < mode.width; ++x) {
      row[x] = 0x00203040u + ((x / 64) % 8) * 0x00100800u + ((y / 64) % 8) * 0x00000810u;
    }
  }
}

base::Async<bool> show(base::Executor &executor, rpc::Gpu::Client &gpu, const base::Pageset &pages,
                       const Mode &mode, Check &check) {
  Drawn drawn(&pages);
  auto ends = base::Channel::create();
  rpc::GpuResource::Server server(executor, std::move(ends.first), drawn);
  server.start();
  auto adopting = gpu.adoptRequest();
  adopting.handles.resource = std::move(ends.second);
  auto adopted = co_await adopting.send();
  check(adopted.ok(), "the display did not take it");
  if (!adopted.ok()) {
    server.close();
    co_return false;
  }

  base::rpc::Client transport(executor, adopted.handles.resource.take(),
                              rpc::GpuResource::kInterfaceId);
  rpc::GpuResource::Client buffer(transport);
  transport.start();
  auto present = [&](uint32_t height, uint64_t modifier) -> base::Async<SystemCallError> {
    auto request = buffer.presentRequest();
    request.setOutput(mode.output);
    request.setWidth(mode.width);
    request.setHeight(height);
    request.setFormat(DESKTOP_GPU_FORMAT_B8G8R8X8);
    request.setStride(mode.stride);
    request.setModifier(modifier);
    request.setWait(true);
    auto answer = co_await request.send();
    co_return answer.status();
  };
  check(co_await present(mode.height, 0) == SystemCallError::kSuccess, "it was not shown");
  check(co_await present(mode.height, 0) == SystemCallError::kSuccess, "it was not shown again");
  check(co_await present(mode.height - 1, 0) == SystemCallError::kInvalid,
        "one of another size than the mode was not refused");
  check(co_await present(mode.height, 1) == SystemCallError::kInvalid,
        "one in a layout the display does not know was not refused");
  auto mapped = co_await buffer.mapRequest().send();
  check(mapped.status() == SystemCallError::kAccessDenied, "the display let it be mapped");
  check((co_await buffer.destroyRequest().send()).ok(), "it could not be destroyed");
  check(co_await present(mode.height, 0) == SystemCallError::kCanceled,
        "a destroyed one was shown");
  transport.close();
  server.close();
  co_return true;
}

base::Async<bool> refuse(base::Executor &executor, rpc::Gpu::Client &gpu, Check &check) {
  Drawn drawn(nullptr);
  auto ends = base::Channel::create();
  rpc::GpuResource::Server server(executor, std::move(ends.first), drawn);
  server.start();
  auto adopting = gpu.adoptRequest();
  adopting.handles.resource = std::move(ends.second);
  auto adopted = co_await adopting.send();
  check(adopted.status() == SystemCallError::kNotFound,
        "the display took one whose memory it was not given");
  server.close();
  co_return true;
}

base::Async<bool> exercise(base::Executor &executor, rpc::Display::Client &display,
                           rpc::TestService::Client &service, Check &check) {
  Mode mode;
  {
    auto request = display.outputsRequest();
    request.setSince(0);
    auto outputs = co_await request.send();
    if (outputs.ok()) {
      for (auto output : outputs.results().getOutputs()) {
        if (output.getLit() && !mode.width) {
          mode = {output.getIdentifier(), output.getMode().getWidth(),
                  output.getMode().getHeight()};
        }
      }
    }
  }
  auto accelerated = co_await display.acceleratorRequest().send();
  check(mode.width && accelerated.ok(), "the display has no lit output or no accelerator");
  if (!mode.width || !accelerated.ok()) {
    co_return false;
  }
  base::rpc::Client transport(executor, accelerated.handles.gpu.take(), rpc::Gpu::kInterfaceId);
  rpc::Gpu::Client gpu(transport);
  transport.start();

  constexpr uint32_t kRow = 64;
  constexpr size_t kPage = 0x4000;
  mode.stride = (mode.width * 4 + kRow - 1) & ~(kRow - 1);
  auto size = (size_t{mode.stride} * mode.height + kPage - 1) & ~(kPage - 1);
  auto request = service.allocateForDeviceRequest();
  request.setSize(size);
  auto allocated = co_await request.send();
  check(allocated.ok(), "no memory could be allocated for a device");
  if (allocated.ok()) {
    auto pages = allocated.handles.pages.take();
    draw(pages, size, mode);
    (void)co_await show(executor, gpu, pages, mode, check);
    (void)co_await refuse(executor, gpu, check);
  }
  transport.close();
  co_return true;
}

base::Task run(base::Executor &executor, Check &check) {
  auto devices = co_await base::openService(executor, "devices");
  auto tests = co_await base::openService(executor, "testservice");
  check(devices.ok() && tests.ok(), "a service could not be opened");
  if (devices.ok() && tests.ok()) {
    base::rpc::Client registryTransport(executor, devices.handles.service.take(),
                                        rpc::DeviceRegistry::kInterfaceId);
    base::rpc::Client testTransport(executor, tests.handles.service.take(),
                                    rpc::TestService::kInterfaceId);
    rpc::DeviceRegistry::Client registry(registryTransport);
    rpc::TestService::Client service(testTransport);
    registryTransport.start();
    testTransport.start();

    auto describe = registry.describeRequest();
    describe.setClass("display");
    auto described = co_await describe.send();
    auto apart = false;
    if (described.ok()) {
      for (auto device : described.results().getDevices()) {
        apart = apart || (std::string_view(device.getDriver().cStr()) == "driver.apple-dcp");
      }
    }
    if (apart) {
      auto opening = registry.openRequest();
      opening.setName("display/0");
      auto opened = co_await opening.send();
      check(opened.ok(), "the display could not be opened");
      if (opened.ok()) {
        base::rpc::Client displayTransport(executor, opened.handles.device.take(),
                                           rpc::Display::kInterfaceId);
        rpc::Display::Client display(displayTransport);
        displayTransport.start();
        (void)co_await exercise(executor, display, service, check);
        displayTransport.close();
      }
    } else {
      base::logInfo("No display has a GPU with a driver of its own.");
    }
    registryTransport.stop();
    testTransport.stop();
  }
  executor.stop();
}
} // namespace

int testDisplayOfAnotherGpu() {
  base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  Check check;
  executor.spawn(run(executor, check));
  executor.run();
  return check.failures;
}
} // namespace desktop
