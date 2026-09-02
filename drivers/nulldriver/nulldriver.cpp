/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Null driver
 *   Desktop Drivers
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

namespace {

// A driver that drives nothing, so that everything around a driver can be exercised before there is
// one that does. It takes what it is offered, says what it was given, and holds it.
//
// What it does not do is the point: it never maps its registers and never waits on its interrupt,
// which is what the phase that adds a virtio transport is for. Everything up to that -- the
// matching, the minting, the handing over, and a caller reaching a bound device by name -- is real
// here and does not change when a real driver replaces this one.
struct BoundDevice {
  std::string name;
  desktop::base::Pageset registers;
  desktop::base::Interrupt interrupt;
  desktop::base::Pageset dma;

  // The channel the manager reaches this device's callers through, and the callers themselves.
  desktop::base::Channel provider;
  std::unique_ptr<desktop::rpc::DeviceProvider::Server> server;
  std::vector<desktop::base::Channel> callers;
};

// What a device has to look like for this to take it.
//
// A driver with nothing to map has nothing to drive, so a device with no register window is
// declined. That is not a made-up rule to exercise the path: it is why declining exists. The PC's
// COM1 is exactly such a device -- it is real, it has an interrupt, and everything about it is
// reached through I/O ports that a program cannot touch at all.
bool drivable(::Device::Reader device) { return device.getRegisterSize() != 0; }

class DeviceServer : public desktop::rpc::DeviceProvider::Service {
public:
  explicit DeviceServer(BoundDevice &device) : device_(device) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    // Held rather than served: there is no class interface to speak yet, so what a caller gets is a
    // channel to a device that will answer when there is something for it to answer.
    device_.callers.emplace_back(desktop::base::ChannelRef(context.paramHandles.client));
    desktop::base::logDebug("Given a caller for %s.", device_.name.c_str());

    context.reply();
    co_return;
  }

private:
  BoundDevice &device_;
};

class NullDriver : public desktop::rpc::DriverProvider::Service {
public:
  explicit NullDriver(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    desktop::base::Channel transport{desktop::base::ChannelRef(context.paramHandles.transport)};

    // Claimed before anything can go wrong, so that a decline below closes them rather than leaving
    // them in this process with nothing naming them. The manager will not: they moved into this
    // table when the message arrived, and the interrupt's line stays held until this closes it.
    desktop::base::Pageset registers(desktop::base::PagesetRef(
        context.paramHandles.registers,
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize())));
    desktop::base::Interrupt interrupt{desktop::base::InterruptRef(context.paramHandles.interrupt)};
    desktop::base::Pageset dma(desktop::base::PagesetRef(
        context.paramHandles.dma, static_cast<size_t>(description.getDmaSize())));

    if (!drivable(description)) {
      desktop::base::logDebug("Declining %s: it has no registers to map.", name.c_str());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    auto device = std::make_unique<BoundDevice>();
    device->name = name;
    device->registers = std::move(registers);
    device->interrupt = std::move(interrupt);
    device->dma = std::move(dma);

    auto pair = desktop::base::Channel::create();
    device->provider = std::move(pair.first);
    device->server = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, device->provider.handle(), *serverFor(*device));
    device->server->start();

    desktop::base::logInfo(
        "Took %s: registers at %llx+%llx (%llu bytes), interrupt %u, %llu bytes of "
        "memory at %llx.",
        name.c_str(), static_cast<unsigned long long>(description.getRegisterAddress()),
        static_cast<unsigned long long>(description.getRegisterOffset()),
        static_cast<unsigned long long>(description.getRegisterSize()),
        description.getInterruptNumber(), static_cast<unsigned long long>(description.getDmaSize()),
        static_cast<unsigned long long>(description.getDmaAddress()));

    context.handles.provider = pair.second.release();
    devices_.push_back(std::move(device));
    context.reply();
    co_return;
  }

private:
  DeviceServer *serverFor(BoundDevice &device) {
    servers_.push_back(std::make_unique<DeviceServer>(device));
    return servers_.back().get();
  }

  desktop::base::Executor &executor_;
  std::vector<std::unique_ptr<BoundDevice>> devices_;
  std::vector<std::unique_ptr<DeviceServer>> servers_;
};

// What the Loader says to this process when the Device Manager opened the name it declared.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, NullDriver &driver)
      : executor_(executor), driver_(driver) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<desktop::rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client, driver_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  NullDriver &driver_;
  std::vector<std::unique_ptr<desktop::rpc::DriverProvider::Server>> callers_;
};
} // namespace

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  NullDriver driver(executor);
  ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.run();

  desktop::base::logError("The loop ended, which it should not have.");
  return 1;
}
