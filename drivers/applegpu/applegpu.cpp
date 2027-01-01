/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Driver of a Mac's GPU
 *   Desktop Drivers
 **********************************************************/
#include "../gpuservice/connections.h"
#include "../gpuservice/server.h"
#include "gpu.h"
#include "native.h"

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
#include <exception>
#include <iterator>
#include <memory>
#include <optional>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// The GPU of a MacBook Pro with an M1 Pro. See drivers/applegpu/README.md.
namespace desktop::apple_gpu {
namespace {
// The firmware whose structures firmware.h has, as the boot loader gives its version.
constexpr uint32_t kFirmware[] = {13, 5, 0};
} // namespace

// A GPU and what it uses. It is kept though the GPU did not start, since the firmware may still use
// it.
class Attached final : public rpc::DeviceProvider::Service {
public:
  explicit Attached(base::Executor &executor) : callers_(executor), service_{executor} {}

  base::Device device;
  std::unique_ptr<base::rpc::Client> nodeTransport;
  std::unique_ptr<base::rpc::Client> managerTransport;
  std::unique_ptr<rpc::DevicetreeNode::Client> node;
  std::unique_ptr<rpc::DeviceManager::Client> manager;
  std::unique_ptr<Gpu> gpu;

  // Offers the GPU, which has started, on `channel`.
  void serve(base::Channel channel, const std::string &name) {
    backend_ = std::make_unique<AgxBackend>(*gpu, service_);
    contexts_ = std::make_unique<gpuservice::Server>(service_, *backend_, name);
    backend_->serve(*contexts_);
    gpu->onFailure([this] {
      service_.failed = true;
      contexts_->fail();
    });
    callers_.gate().open(contexts_.get());
    server_ =
        std::make_unique<rpc::DeviceProvider::Server>(service_.executor, std::move(channel), *this);
    server_->start();
  }

  base::rpc::Handled connect(ConnectContext context) override {
    callers_.connect(context);
    co_return;
  }

  // The firmware turns the GPU off when it has nothing to do.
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

private:
  gpuservice::Connections callers_;
  gpuservice::Device service_;
  std::unique_ptr<AgxBackend> backend_;
  std::unique_ptr<gpuservice::Server> contexts_;
  std::unique_ptr<rpc::DeviceProvider::Server> server_;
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
    std::string name = context.params().getDevice().getName().cStr();
    std::string reason = "it arrived without what it needs";
    auto started = false;
    auto &attached = *attached_.emplace_back(std::make_unique<Attached>(executor_));
    try {
      started = co_await attach(context, attached, reason);
    } catch (const std::exception &thrown) {
      reason = thrown.what();
    }
    if (!started) {
      base::logError("Could not start %s: %s.", name.c_str(), reason.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto pair = base::Channel::create();
    attached.serve(std::move(pair.first), name);
    context.handles.provider = std::move(pair.second);
    context.reply();
    co_return;
  }

private:
  static base::Async<std::vector<uint32_t>> cells(rpc::DevicetreeNode::Client &node,
                                                  const char *name) {
    auto request = node.propertyRequest();
    request.setName(name);
    auto answer = co_await request.send();
    std::vector<uint32_t> found;
    if (answer.ok() && answer.results().getPresent()) {
      auto bytes = answer.results().getValue();
      for (size_t at = 0; at + sizeof(uint32_t) <= bytes.size(); at += sizeof(uint32_t)) {
        uint32_t cell = 0;
        std::memcpy(&cell, bytes.begin() + at, sizeof(cell));
        found.push_back(__builtin_bswap32(cell));
      }
    }
    co_return found;
  }

  // Memory the boot loader set aside for the GPU, by what the node calls it.
  static base::Async<Mmu::Region> region(const BindContext &context, Attached &kept,
                                         const char *name) {
    auto request = kept.node->memoryRequest();
    request.setName(name);
    auto at = co_await request.send();
    auto registers = context.params().getDevice().getRegisters();
    if (!at.ok() || (at.results().getRegion() >= registers.size())) {
      co_return {};
    }
    auto index = at.results().getRegion();
    co_return {co_await drivers::memory(*kept.manager, index), registers[index].getAddress()};
  }

  // A table the boot loader prepared, whose size is a property of its own.
  static base::Async<std::vector<uint8_t>> table(const BindContext &context, Attached &kept,
                                                 const char *name, const char *sizeName) {
    auto found = co_await region(context, kept, name);
    auto size = co_await cells(*kept.node, sizeName);
    std::vector<uint8_t> bytes;
    if (found.memory.base() && (size.size() == 1) && (size[0] <= found.memory.size())) {
      auto *from = const_cast<const uint8_t *>(found.memory.base());
      bytes.assign(from, from + size[0]);
    }
    co_return bytes;
  }

  base::Async<bool> attach(BindContext &context, Attached &kept, std::string &reason) {
    kept.device = context.paramHandles.access.take();
    base::Channel nodeEnd = context.paramHandles.transport.take();
    base::Channel managerEnd = context.paramHandles.manager.take();
    if (!kept.device.valid() || !nodeEnd.valid() || !managerEnd.valid()) {
      co_return false;
    }
    kept.nodeTransport = std::make_unique<base::rpc::Client>(executor_, std::move(nodeEnd),
                                                             rpc::DevicetreeNode::kInterfaceId);
    kept.managerTransport = std::make_unique<base::rpc::Client>(executor_, std::move(managerEnd),
                                                                rpc::DeviceManager::kInterfaceId);
    kept.node = std::make_unique<rpc::DevicetreeNode::Client>(*kept.nodeTransport);
    kept.manager = std::make_unique<rpc::DeviceManager::Client>(*kept.managerTransport);
    kept.nodeTransport->start();
    kept.managerTransport->start();

    auto firmware = co_await cells(*kept.node, "apple,firmware-compat");
    if (!std::equal(firmware.begin(), firmware.end(), std::begin(kFirmware), std::end(kFirmware))) {
      reason = "its firmware is not one this knows";
      co_return false;
    }

    Gpu::Parts parts;
    parts.name = context.params().getDevice().getName().cStr();
    parts.powerTable = co_await table(context, kept, "hw-cal-a", "debug,hw-cal-a-size");
    parts.machineTable = co_await table(context, kept, "hw-cal-b", "debug,hw-cal-b-size");
    parts.globals = co_await table(context, kept, "globals", "debug,globals-size");
    parts.regions.handoff = co_await region(context, kept, "handoff");
    parts.regions.spaces = co_await region(context, kept, "ttbs");
    parts.regions.shared = co_await region(context, kept, "pagetables");
    if (!(co_await kept.node->powerOnRequest().send()).ok()) {
      reason = "it has no power";
      co_return false;
    }
    parts.processor = co_await drivers::window(*kept.manager, 0);
    parts.registers = co_await drivers::window(*kept.manager, 1);
    auto mailbox = co_await rtkit::companion(*kept.node, *kept.manager, "mboxes");
    if (!parts.processor.base() || !parts.registers.base() || !mailbox) {
      co_return false;
    }

    auto name = parts.name;
    kept.gpu = std::make_unique<Gpu>(executor_, kept.device, std::move(parts), std::move(*mailbox));
    if (!co_await kept.gpu->start()) {
      reason = kept.gpu->failure();
      co_return false;
    }
    const auto &identity = kept.gpu->identity();
    base::logInfo("Started %s: generation %u, revision %02x, with %u of %u cores.", name.c_str(),
                  identity.generation, identity.revision, identity.cores,
                  identity.clusters * identity.coresPerCluster);
    co_return true;
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<Attached>> attached_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::apple_gpu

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

  desktop::apple_gpu::Driver driver(executor);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), driver);
  server.start();
  executor.run();
  return 1;
}
