/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a Mac's GPU drew, on its displays
 *   Desktop Drivers
 **********************************************************/
#include "accelerator.h"

#include "screen.h"

#include <base/log.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <chrono>
#include <exception>
#include <gpu/native.h>
#include <utility>

namespace desktop::apple_dcp {
namespace {
constexpr size_t kPageSize = 4096;

// How long the GPU's driver is given to say what memory a resource has. What was given may not lead
// to that driver, and whoever it leads to may not answer.
constexpr auto kPatience = std::chrono::seconds(1);

// DRM_FORMAT_MOD_LINEAR.
constexpr uint64_t kLinear = 0;
} // namespace

GpuBuffer::GpuBuffer(base::Pageset pages) : pages_(std::move(pages)), size_(pages_.size()) {}

GpuBuffer::~GpuBuffer() {
  for (const auto &mapping : mappings_) {
    try {
      mapping.device->unmap(pages_.handle());
    } catch (const std::exception &error) {
      base::logError("A display could not let go of a buffer: %s", error.what());
    }
  }
}

std::optional<uint64_t> GpuBuffer::reach(const base::Device &device) {
  for (const auto &mapping : mappings_) {
    if (mapping.device == &device) {
      return mapping.address;
    }
  }
  std::vector<uint64_t> addresses(size_ / kPageSize);
  mappings_.reserve(mappings_.size() + 1);
  try {
    device.map(pages_.handle(), 0, addresses.data());
  } catch (const std::exception &error) {
    base::logWarning("A display cannot reach a buffer of %zu bytes: %s", size_, error.what());
    return std::nullopt;
  }

  // An IOMMU gives it as one run, and without one the pages are where they are.
  for (size_t i = 0; i < addresses.size(); ++i) {
    if (addresses[i] != addresses[0] + i * kPageSize) {
      device.unmap(pages_.handle());
      return std::nullopt;
    }
  }
  mappings_.push_back({&device, addresses[0]});
  return addresses[0];
}

// A resource as the displays have it, for whoever adopted it.
class Accelerator::Adopted final : public rpc::GpuResource::Service {
public:
  Adopted(base::Executor &executor, base::Channel channel, Displays &displays, const void *owner,
          std::shared_ptr<GpuBuffer> buffer)
      : displays_(displays), owner_(owner), buffer_(std::move(buffer)),
        server_(executor, std::move(channel), *this) {
    server_.onEnded([](void *self) { static_cast<Adopted *>(self)->buffer_.reset(); }, this);
    server_.start();
  }

  bool reclaimable() const { return server_.finished() && server_.idle(); }

  base::rpc::Handled info(InfoContext context) override {
    context.results().setSize(buffer_ ? buffer_->size() : 0);
    context.reply();
    co_return;
  }

  base::rpc::Handled map(MapContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled unmap(UnmapContext context) override {
    context.reply();
    co_return;
  }

  base::rpc::Handled present(PresentContext context) override {
    auto asked = context.params();
    auto buffer = buffer_;
    if (!buffer) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }
    auto *screen = displays_.find(asked.getOutput());
    auto format = asked.getFormat();
    auto tenBits = format == DESKTOP_GPU_FORMAT_A2R10G10B10;
    if (!screen || (asked.getModifier() != kLinear) ||
        (!tenBits && (format != DESKTOP_GPU_FORMAT_B8G8R8A8) &&
         (format != DESKTOP_GPU_FORMAT_B8G8R8X8))) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto status = co_await screen->showBuffer(std::move(buffer),
                                              {.width = asked.getWidth(),
                                               .height = asked.getHeight(),
                                               .stride = asked.getStride(),
                                               .offset = asked.getOffset(),
                                               .tenBits = tenBits},
                                              owner_);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    // Timeline zero: it is on the screen already.
    context.reply();
    co_return;
  }

  base::rpc::Handled destroy(DestroyContext context) override {
    buffer_.reset();
    context.reply();
    co_return;
  }

  base::rpc::Handled share(ShareContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

private:
  Displays &displays_;
  const void *owner_;
  std::shared_ptr<GpuBuffer> buffer_;
  rpc::GpuResource::Server server_;
};

Accelerator::Accelerator(base::Executor &executor, Displays &displays)
    : executor_(executor), displays_(displays) {}

Accelerator::~Accelerator() = default;

void Accelerator::serve(base::Channel channel) {
  std::erase_if(callers_, [](const auto &caller) { return caller->finished() && caller->idle(); });
  auto caller = std::make_unique<rpc::Gpu::Server>(executor_, std::move(channel), *this);
  caller->start();
  callers_.push_back(std::move(caller));
}

base::rpc::Handled Accelerator::capabilities(CapabilitiesContext context) {
  context.results().setDevice("Apple display");
  context.results().setProtocol(::GpuProtocol::ASAHI_NATIVE);
  context.reply();
  co_return;
}

base::rpc::Handled Accelerator::createContext(CreateContextContext context) {
  context.fail(SystemCallError::kNoCall);
  co_return;
}

// The GPU's driver is asked for the memory on the channel itself, which whoever gives one leaves to
// this until it is answered.
base::rpc::Handled Accelerator::adopt(AdoptContext context) {
  auto pages = co_await memoryOf(context.paramHandles.resource.take());
  if (!pages.valid()) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }
  try {
    std::erase_if(adopted_, [](const auto &each) { return each->reclaimable(); });
    auto buffer = std::make_shared<GpuBuffer>(std::move(pages));
    auto pair = base::Channel::create();
    adopted_.push_back(std::make_unique<Adopted>(executor_, std::move(pair.first), displays_,
                                                 context.replyTarget().server, std::move(buffer)));
    context.handles.resource = std::move(pair.second);
    context.reply();
  } catch (const std::exception &) {
    context.fail(SystemCallError::kNoMemory);
  }
  co_return;
}

base::rpc::Handled Accelerator::powerReport(PowerReportContext context) {
  context.fail(SystemCallError::kNoCall);
  co_return;
}

base::rpc::Handled Accelerator::powerSample(PowerSampleContext context) {
  context.fail(SystemCallError::kNoCall);
  co_return;
}

base::Async<base::Pageset> Accelerator::memoryOf(base::Channel channel) {
  struct Asked {
    Asked(base::Executor &executor, base::Channel channel)
        : transport(executor, std::move(channel), rpc::GpuResource::kInterfaceId) {}

    base::rpc::Client transport;
    base::Timer timer = base::Timer::create();
  };
  if (!channel.valid()) {
    co_return base::Pageset();
  }
  auto asked = std::make_shared<Asked>(executor_, std::move(channel));
  asked->transport.start();
  asked->timer.setAfter(kPatience);
  executor_.spawn([](base::Executor &executor, std::shared_ptr<Asked> asked) -> base::Task {
    (void)co_await base::Awaitable(executor, asked->timer.handle());
    asked->transport.stop();
  }(executor_, asked));

  rpc::GpuResource::Client resource(asked->transport);
  auto mapped = co_await resource.mapRequest().send();
  auto pages = mapped.ok() ? mapped.handles.pages.take() : base::Pageset();
  asked->transport.close();
  asked->timer.setAfter(std::chrono::nanoseconds(0));
  co_return pages;
}
} // namespace desktop::apple_dcp
