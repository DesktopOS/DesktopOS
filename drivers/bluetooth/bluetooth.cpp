/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth driver
 *   Desktop Drivers
 **********************************************************/
#include "dispatcher.h"
#include "h4.h"
#include "pw_assert/check.h"
#include "pw_bluetooth_sapphire/internal/host/common/random.h"
#include "pw_bluetooth_sapphire/internal/host/gap/adapter.h"
#include "pw_bluetooth_sapphire/internal/host/gap/low_energy_discovery_manager.h"
#include "pw_bluetooth_sapphire/internal/host/gatt/gatt.h"
#include "pw_bluetooth_sapphire/internal/host/transport/transport.h"
#include "pw_bluetooth_sapphire/null_lease_provider.h"
#include "pw_random/random.h"

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <bluetooth.capnp.h>
#include <bluetooth.rpc.h>
#include <chrono>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

// The Bluetooth driver: Sapphire, Pigweed's host stack, over each controller it binds. A controller
// on a serial port speaks H4 (h4.cpp); the laptop's USB controller comes later. See
// drivers/bluetooth.md.
namespace desktop::bluetooth {
namespace {
// Scans are bounded, so a caller cannot leave the radio scanning.
constexpr uint32_t kLongestScan = 60 * 1000;

// Sapphire's random numbers, for addresses, keys and nonces: the kernel's generator.
class SystemRandom final : public pw::random::RandomGenerator {
public:
  void Get(pw::ByteSpan destination) override {
    size_t at = 0;
    while (at < destination.size()) {
      auto count = std::min<size_t>(destination.size() - at, 256);
      if (getentropy(destination.data() + at, count) != 0) {
        PW_CRASH("getentropy failed");
      }
      at += count;
    }
  }
  void InjectEntropyBits(uint32_t, uint_fast8_t) override {}
};

struct Controller {
  explicit Controller(base::Executor &executor) : ready(executor) {}

  std::string name;
  std::unique_ptr<bt::hci::Transport> hci;
  std::unique_ptr<bt::gatt::GATT> gatt;
  std::unique_ptr<bt::gap::Adapter> adapter;
  bool initialized = false;
  bool failed = false;
  base::Waiters ready;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Bluetooth::Server>> callers;
};

void fillAddress(::BluetoothAddress::Builder into, const bt::DeviceAddressBytes &address,
                 bool random) {
  // Sapphire keeps addresses as they travel, least significant byte first.
  auto bytes = address.bytes();
  auto data = into.initBytes(static_cast<unsigned>(bytes.size()));
  std::reverse_copy(bytes.begin(), bytes.end(), data.begin());
  into.setType(random ? ::BluetoothAddressType::RANDOM : ::BluetoothAddressType::PUBLIC);
}
} // namespace

// The controller, as the class `bluetooth` reaches it.
class BluetoothService : public rpc::Bluetooth::Service {
public:
  BluetoothService(base::Executor &executor, Controller &controller)
      : executor_(executor), controller_(controller) {}

  base::rpc::Handled describe(DescribeContext context) override {
    if (!controller_.initialized) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    const auto &state = controller_.adapter->state();
    fillAddress(context.results().initAddress(), state.controller_address, false);
    context.results().setVersion(static_cast<uint8_t>(state.hci_version));
    context.results().setLowEnergy(state.IsLowEnergySupported());
    context.results().setClassic(state.IsBREDRSupported());
    context.reply();
    co_return;
  }

  base::rpc::Handled scan(ScanContext context) override {
    if (!controller_.initialized) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    // The session lives as long as this request; dropping it stops discovery. Peers heard are
    // kept by identifier, so a peer advertising many times is one result.
    struct Scan {
      bt::gap::LowEnergyDiscoverySessionPtr session;
      bool answered = false;
      std::set<uint64_t> heard;
    };
    auto scan = std::make_shared<Scan>();
    base::Waiters started(executor_);
    controller_.adapter->le()->StartDiscovery(
        /*active=*/true, {}, [scan, &started](bt::gap::LowEnergyDiscoverySessionPtr session) {
          scan->session = std::move(session);
          scan->answered = true;
          started.notify();
        });
    while (!scan->answered) {
      co_await started;
    }
    if (!scan->session) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    scan->session->SetResultCallback(
        [scan](const bt::gap::Peer &peer) { scan->heard.insert(peer.identifier().value()); });

    auto timer = base::Timer::create();
    timer.setAfter(
        std::chrono::milliseconds(std::min(context.params().getMilliseconds(), kLongestScan)));
    (void)co_await base::Awaitable(executor_, timer.handle());
    scan->session.reset();

    // The peer cache owns the peers; one forgotten meanwhile is left out.
    auto *cache = controller_.adapter->peer_cache();
    std::vector<const bt::gap::Peer *> peers;
    for (auto identifier : scan->heard) {
      if (auto *peer = cache->FindById(bt::PeerId(identifier))) {
        peers.push_back(peer);
      }
    }
    auto list = context.results().initPeers(static_cast<unsigned>(peers.size()));
    for (unsigned i = 0; i < peers.size(); ++i) {
      const auto &peer = *peers[i];
      fillAddress(list[i].initAddress(), peer.address().value(),
                  peer.address().type() == bt::DeviceAddress::Type::kLERandom);
      if (auto name = peer.name()) {
        list[i].setName(name->c_str());
      }
      list[i].setRssi(peer.rssi());
      // From the GAP service once connected, else from its advertisement.
      auto appearance = peer.appearance();
      if (!appearance && peer.le() && peer.le()->parsed_advertising_data()) {
        appearance = peer.le()->parsed_advertising_data()->get().appearance();
      }
      list[i].setAppearance(appearance.value_or(0));
      list[i].setConnectable(peer.connectable());
    }
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Controller &controller_;
};

class ControllerProvider : public rpc::DeviceProvider::Service {
public:
  ControllerProvider(base::Executor &executor, Controller &controller)
      : executor_(executor), controller_(controller), service_(executor, controller) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::Bluetooth::Server>(
        executor_, context.paramHandles.client.take(), service_);
    server->start();
    controller_.callers.push_back(std::move(server));
    context.reply();
    co_return;
  }

  // Sapphire's work waits on its transport, which holds across a suspend: a serial port's bus
  // keeps its bytes. A USB controller, which waking resets, will need bringing up again here.
  base::rpc::Handled suspend(SuspendContext context) override {
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Controller &controller_;
  BluetoothService service_;
};

class Driver : public rpc::DriverProvider::Service {
public:
  explicit Driver(base::Executor &executor) : executor_(executor), dispatcher_(executor) {
    bt::set_random_generator(&random_);
  }

  base::rpc::Handled bind(BindContext context) override {
    std::string name = context.params().getDevice().getName().cStr();
    auto port = context.paramHandles.transport.take();
    auto told = context.paramHandles.manager.take();
    if (!port.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto controller = std::make_unique<Controller>(executor_);
    controller->name = name;
    controller->hci = std::make_unique<bt::hci::Transport>(
        std::make_unique<H4Controller>(executor_, name, std::move(port)), dispatcher_, leases_);
    controller->gatt = bt::gatt::GATT::Create();
    controller->adapter = bt::gap::Adapter::Create(
        dispatcher_, controller->hci->GetWeakPtr(), controller->gatt->GetWeakPtr(),
        bt::gap::Adapter::Config(), leases_, std::nullopt);
    if (!controller->adapter) {
      base::logError("Sapphire would not make an adapter for %s.", name.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    providers_.push_back(std::make_unique<ControllerProvider>(executor_, *controller));
    auto pair = base::Channel::create();
    controller->providerServer = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), *providers_.back());
    controller->providerServer->start();
    context.handles.provider = std::move(pair.second);
    context.reply();

    // A bus owes `enumerated`, and has nothing to publish until a peer connects.
    auto &bound = *controller;
    controllers_.push_back(std::move(controller));
    managers_.push_back(std::make_unique<base::rpc::Client>(executor_, std::move(told),
                                                            rpc::DeviceManager::kInterfaceId));
    rpc::DeviceManager::Client manager(*managers_.back());
    managers_.back()->start();
    co_await manager.enumeratedRequest().send();

    // Sapphire resets the controller and reads what it supports, then brings up L2CAP, GATT and
    // the LE and BR/EDR managers.
    auto started = bound.adapter->Initialize(
        [&bound](bool success) {
          if (!success) {
            bound.failed = true;
            base::logError("%s did not come up.", bound.name.c_str());
            bound.ready.notify();
            return;
          }
          bound.initialized = true;
          const auto &state = bound.adapter->state();
          base::logInfo("Took %s: Bluetooth controller %s, HCI version %u%s%s.", bound.name.c_str(),
                        bt::DeviceAddress(bt::DeviceAddress::Type::kBREDR, state.controller_address)
                            .ToString()
                            .c_str(),
                        static_cast<unsigned>(state.hci_version),
                        state.IsLowEnergySupported() ? ", LE" : "",
                        state.IsBREDRSupported() ? ", BR/EDR" : "");
          bound.ready.notify();
        },
        [&bound] { base::logWarning("%s's transport closed.", bound.name.c_str()); });
    if (!started) {
      base::logError("Sapphire would not start %s.", name.c_str());
    }
    co_return;
  }

private:
  base::Executor &executor_;
  Dispatcher dispatcher_;
  SystemRandom random_;
  pw::bluetooth_sapphire::NullLeaseProvider leases_;
  std::vector<std::unique_ptr<Controller>> controllers_;
  std::vector<std::unique_ptr<ControllerProvider>> providers_;
  std::vector<std::unique_ptr<base::rpc::Client>> managers_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, Driver &driver) : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Driver &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::bluetooth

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

  desktop::bluetooth::Driver driver(executor);
  desktop::bluetooth::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
