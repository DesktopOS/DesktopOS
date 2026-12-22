/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Test bus
 *   Desktop Test Bus Driver
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/device.h>
#include <base/waiters.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <testbus.rpc.h>
#include <utility>
#include <vector>

// A bus with no hardware behind it, whose driver the suite ends while the Device Manager waits for
// it to publish everything. Installed only in the test media. See testbus.capnp.
namespace desktop::testbus {
namespace {
constexpr std::string_view kDevice = "software:testbus";

class Bus final : public rpc::DriverProvider::Service, public rpc::TestBus::Service {
public:
  explicit Bus(base::Executor &executor) : executor_(executor), taken_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    auto told = context.paramHandles.manager.take();
    if (!told.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto manager = std::make_unique<base::rpc::Client>(executor_, std::move(told),
                                                       rpc::DeviceManager::kInterfaceId);
    manager->start();
    auto pair = base::Channel::create();
    providers_.push_back(std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), deviceProvider_));
    providers_.back()->start();
    context.handles.provider = std::move(pair.second);
    context.results().setReset(true);
    context.reply();

    if (name == kDevice) {
      node_ = description.getNode();
      manager_ = std::move(manager);
      (void)co_await rpc::DeviceManager::Client(*manager_).enumeratedRequest().send();
      co_return;
    }

    // The published bus: the manager is left waiting to hear that it is enumerated.
    if (endOnBind_) {
      base::processExit(0);
    }
    child_ = std::move(manager);
    taken_.notify();
    co_return;
  }

  base::rpc::Handled bound(BoundContext context) override {
    context.results().setBound(manager_ != nullptr);
    context.reply();
    co_return;
  }

  base::rpc::Handled publish(PublishContext context) override {
    if (!manager_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    endOnBind_ = context.params().getEnd();
    auto request = rpc::DeviceManager::Client(*manager_).publishRequest();
    request.setParent(node_);
    request.setName("testbus/child");
    request.initIdentifiers(1).set(0, "testbus:child");
    request.initRegisters(0);
    request.setMessageRequester(kNoRequester);
    auto published = co_await request.send();
    if (!published.ok()) {
      context.fail(published.status());
      co_return;
    }

    while (!child_) {
      co_await taken_;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled end(EndContext) override {
    base::processExit(0);
    co_return;
  }

private:
  // Lifecycle calls the manager makes of every bound device; there is nothing here to suspend.
  class Provider final : public rpc::DeviceProvider::Service {
  public:
    base::rpc::Handled connect(ConnectContext context) override {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    base::rpc::Handled suspend(SuspendContext context) override {
      context.reply();
      co_return;
    }

    base::rpc::Handled resume(ResumeContext context) override {
      context.reply();
      co_return;
    }
  };

  base::Executor &executor_;
  Provider deviceProvider_;
  std::vector<std::unique_ptr<rpc::DeviceProvider::Server>> providers_;

  // The connections about the test device and about the bus published on it, once each is taken.
  std::unique_ptr<base::rpc::Client> manager_;
  std::unique_ptr<base::rpc::Client> child_;
  base::Waiters taken_;
  uint32_t node_ = 0;
  bool endOnBind_ = false;
};

// Answers the Loader for both names: the Device Manager's, and the suite's.
class ProviderImplementation final : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Bus &bus) : executor_(executor), bus_(bus) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto client = context.paramHandles.client.take();
    if (std::string_view(context.params().getService().cStr()) == "testbus") {
      controls_.push_back(
          std::make_unique<rpc::TestBus::Server>(executor_, std::move(client), bus_));
      controls_.back()->start();
    } else {
      drivers_.push_back(
          std::make_unique<rpc::DriverProvider::Server>(executor_, std::move(client), bus_));
      drivers_.back()->start();
    }

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Bus &bus_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> drivers_;
  std::vector<std::unique_ptr<rpc::TestBus::Server>> controls_;
};
} // namespace
} // namespace desktop::testbus

int main(int, char *[], char *[]) {
  using namespace desktop;

  auto provider = base::providerChannel();
  if (!provider.isValid()) {
    base::logWarning("Not started as a service.");
    return 1;
  }

  base::Executor executor;
  if (!executor.valid()) {
    base::logWarning("Could not create an executor.");
    return 1;
  }

  testbus::Bus bus(executor);
  testbus::ProviderImplementation answering(executor, bus);
  rpc::Provider::Server server(executor, base::Channel(provider), answering);
  server.start();
  executor.run();

  base::logError("Executor returned unexpectedly.");
  return 1;
}
