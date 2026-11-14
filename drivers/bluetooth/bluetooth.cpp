/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Bluetooth driver
 *   Desktop Drivers
 **********************************************************/
#include "../hid/report.h"
#include "answer.h"
#include "dispatcher.h"
#include "h4.h"
#include "hogp.h"
#include "pw_assert/check.h"
#include "pw_bluetooth_sapphire/internal/host/common/random.h"
#include "pw_bluetooth_sapphire/internal/host/gap/adapter.h"
#include "pw_bluetooth_sapphire/internal/host/gap/low_energy_discovery_manager.h"
#include "pw_bluetooth_sapphire/internal/host/gatt/gatt.h"
#include "pw_bluetooth_sapphire/internal/host/transport/transport.h"
#include "pw_bluetooth_sapphire/null_lease_provider.h"
#include "pw_random/random.h"

#include <algorithm>
#include <array>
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
#include <cstdio>
#include <device.capnp.h>
#include <device.rpc.h>
#include <hid.capnp.h>
#include <hid.rpc.h>
#include <map>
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

struct Controller;

// Accepts a pairing only while `pair` asked for one with that peer, and only as Just Works, since
// the driver has nowhere to show or enter a passkey. See drivers/bluetooth.md#pairing.
class PairingAgent final : public bt::gap::PairingDelegate {
public:
  explicit PairingAgent(Controller &controller) : controller_(controller) {}

  bt::sm::IOCapability io_capability() const override {
    return bt::sm::IOCapability::kNoInputNoOutput;
  }
  void CompletePairing(bt::PeerId, bt::sm::Result<>) override {}
  void ConfirmPairing(bt::PeerId peer, ConfirmCallback confirm) override;
  void DisplayPasskey(bt::PeerId, uint32_t, DisplayMethod, ConfirmCallback confirm) override {
    confirm(false);
  }
  void RequestPasskey(bt::PeerId, PasskeyResponseCallback respond) override { respond(-1); }

private:
  Controller &controller_;
};

struct Controller {
  explicit Controller(base::Executor &executor) : ready(executor), agent(*this) {}

  std::string name;
  std::unique_ptr<bt::hci::Transport> hci;
  std::unique_ptr<bt::gatt::GATT> gatt;
  std::unique_ptr<bt::gap::Adapter> adapter;
  bool initialized = false;
  bool failed = false;
  base::Waiters ready;

  // Where the controller's peers are published: under it, through its bus channel.
  uint32_t node = 0;
  std::unique_ptr<base::rpc::Client> managerTransport;
  std::unique_ptr<rpc::DeviceManager::Client> manager;

  // The HID peers paired with, by Sapphire's peer identifier, and the pairings asked for.
  std::map<uint64_t, std::unique_ptr<HidPeer>> peers;
  std::vector<std::unique_ptr<HidPeerService>> services;
  std::set<uint64_t> pairing;
  PairingAgent agent;

  // A passive scan, kept while there is a bonded peer: how Sapphire hears one advertising, to
  // connect to it again.
  bt::gap::LowEnergyDiscoverySessionPtr background;
  bool backgroundStarting = false;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer;
  std::vector<std::unique_ptr<rpc::Bluetooth::Server>> callers;
};

void PairingAgent::ConfirmPairing(bt::PeerId peer, ConfirmCallback confirm) {
  auto asked = controller_.pairing.count(peer.value()) != 0;
  if (!asked) {
    base::logWarning("%s refused a pairing nothing asked for, from peer %s.",
                     controller_.name.c_str(), bt_str(peer));
  }
  confirm(asked);
}

void fillAddress(::BluetoothAddress::Builder into, const bt::DeviceAddressBytes &address,
                 bool random) {
  // Sapphire keeps addresses as they travel, least significant byte first.
  auto bytes = address.bytes();
  auto data = into.initBytes(static_cast<unsigned>(bytes.size()));
  std::reverse_copy(bytes.begin(), bytes.end(), data.begin());
  into.setType(random ? ::BluetoothAddressType::RANDOM : ::BluetoothAddressType::PUBLIC);
}

// The address as written, most significant byte first and without separators, for device names.
std::string addressName(const bt::DeviceAddress &address) {
  auto bytes = address.value().bytes();
  std::string text;
  char digits[3];
  for (size_t i = bytes.size(); i-- > 0;) {
    snprintf(digits, sizeof(digits), "%02x", bytes[i]);
    text += digits;
  }
  return text;
}

// Starts the passive scan a bonded peer reconnects through, unless one runs.
base::Task keepBackgroundScan(base::Executor &executor, Controller &controller) {
  if (controller.background || controller.backgroundStarting) {
    co_return;
  }
  controller.backgroundStarting = true;
  auto started = std::make_shared<Answer<bt::gap::LowEnergyDiscoverySessionPtr>>(executor);
  controller.adapter->le()->StartDiscovery(
      /*active=*/false, {}, [started](bt::gap::LowEnergyDiscoverySessionPtr session) {
        started->set(std::move(session));
      });
  controller.background = co_await started->wait();
  controller.backgroundStarting = false;
  if (!controller.background) {
    base::logWarning("%s could not scan for its bonded peers; they will not reconnect.",
                     controller.name.c_str());
  }
}

enum class Served { kServed, kInsecure, kNoHid };

// Takes a link to a peer: encrypts it, pairing if asked to or else with the bond's key, then reads
// and subscribes to its HID service. A link it cannot serve is dropped, which disconnects it.
base::Async<Served> serve(base::Executor &executor, Controller &controller, HidPeer &hid,
                          std::unique_ptr<bt::gap::LowEnergyConnectionHandle> link, bool pairing) {
  auto id = hid.peer();
  hid.connection = std::move(link);
  hid.connection->set_closed_callback([&controller, &hid] {
    hid.detach();
    base::logInfo("%s: %s disconnected.", controller.name.c_str(), hid.name().c_str());
  });

  if (pairing) {
    controller.pairing.insert(id.value());
  }
  auto secured = std::make_shared<Answer<bool>>(executor);
  controller.adapter->le()->Pair(
      id, bt::sm::SecurityLevel::kEncrypted, bt::sm::BondableMode::Bondable,
      [secured](bt::sm::Result<> status) { secured->set(status.is_ok()); });
  auto encrypted = co_await secured->wait();
  controller.pairing.erase(id.value());
  auto served = !encrypted                ? Served::kInsecure
                : (co_await hid.attach()) ? Served::kServed
                                          : Served::kNoHid;
  if (served != Served::kServed) {
    hid.detach();
    hid.connection.reset();
  }
  co_return served;
}

// Publishes a peer's HID device under the controller, once; it stays through disconnections.
base::Async<bool> publish(base::Executor &executor, Controller &controller, HidPeer &hid) {
  if (!hid.device.empty()) {
    co_return true;
  }
  ::desktop::hid::ReportMap parsed;
  if (!parsed.parse(hid.reportMap().data(), hid.reportMap().size())) {
    co_return false;
  }
  auto identifiers = ::desktop::hid::deviceIdentifiers(hid.vendor(), hid.product(), parsed);

  controller.services.push_back(std::make_unique<HidPeerService>(hid));
  auto pair = base::Channel::create();
  hid.server = std::make_unique<rpc::HidDevice::Server>(executor, std::move(pair.first),
                                                        *controller.services.back());
  hid.server->start();

  auto name = controller.name + "/" + hid.name();
  auto request = controller.manager->publishRequest();
  request.setParent(controller.node);
  request.setName(name.c_str());
  auto names = request.initIdentifiers(static_cast<unsigned>(identifiers.size()));
  for (unsigned i = 0; i < identifiers.size(); ++i) {
    names.set(i, identifiers[i].c_str());
  }
  request.initRegisters(0);
  request.setInterruptNumber(0);
  request.setInterruptFlags(0);
  request.setMessageRequester(0xffffffffu);
  request.handles.transport = std::move(pair.second);
  auto response = co_await request.send();
  if (!response.ok()) {
    base::logError("Publishing %s failed with %ld.", name.c_str(),
                   static_cast<long>(response.status()));
    co_return false;
  }
  hid.device = name;
  co_return true;
}

// A bonded peer Sapphire connected to again because it advertised.
base::Task reconnect(base::Executor &executor, Controller &controller,
                     std::unique_ptr<bt::gap::LowEnergyConnectionHandle> link) {
  auto found = controller.peers.find(link->peer_identifier().value());
  if (found == controller.peers.end()) {
    // Not one this serves; dropping the link disconnects it.
    co_return;
  }
  auto &hid = *found->second;
  auto served = co_await serve(executor, controller, hid, std::move(link), false);
  if (served == Served::kServed) {
    base::logInfo("%s: %s connected again.", controller.name.c_str(), hid.name().c_str());
  } else {
    base::logWarning("%s: %s reconnected, but %s.", controller.name.c_str(), hid.name().c_str(),
                     served == Served::kInsecure ? "would not encrypt with its bond"
                                                 : "its HID service could not be read");
  }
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

  base::rpc::Handled pair(PairContext context) override {
    if (!controller_.initialized) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    auto requested = context.params().getAddress();
    auto bytes = requested.getBytes();
    if (bytes.size() != bt::kDeviceAddressSize) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    std::array<uint8_t, bt::kDeviceAddressSize> leastFirst;
    std::reverse_copy(bytes.begin(), bytes.end(), leastFirst.begin());
    bt::DeviceAddress address(requested.getType() == ::BluetoothAddressType::RANDOM
                                  ? bt::DeviceAddress::Type::kLERandom
                                  : bt::DeviceAddress::Type::kLEPublic,
                              bt::DeviceAddressBytes(leastFirst));
    auto *peer = controller_.adapter->peer_cache()->FindByAddress(address);
    if (!peer) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto id = peer->identifier();

    auto connected =
        std::make_shared<Answer<std::unique_ptr<bt::gap::LowEnergyConnectionHandle>>>(executor_);
    controller_.adapter->le()->Connect(
        id,
        [connected](bt::gap::Adapter::LowEnergy::ConnectionResult result) {
          connected->set(result.is_ok() ? std::move(result.value()) : nullptr);
        },
        bt::gap::LowEnergyConnectionOptions());
    auto link = co_await connected->wait();
    if (!link) {
      context.fail(SystemCallError::kTimedOut);
      co_return;
    }

    auto &slot = controller_.peers[id.value()];
    if (!slot) {
      slot = std::make_unique<HidPeer>(executor_, *controller_.gatt, id, addressName(address));
    }
    auto &hid = *slot;
    auto served = co_await serve(executor_, controller_, hid, std::move(link), true);
    if (served != Served::kServed) {
      // A peer never published is not one this serves, so it is not taken back if it reconnects.
      if (hid.device.empty()) {
        controller_.peers.erase(id.value());
      }
      context.fail(served == Served::kInsecure ? SystemCallError::kAccessDenied
                                               : SystemCallError::kBadFormat);
      co_return;
    }
    if (!(co_await publish(executor_, controller_, hid))) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    base::logInfo("%s: paired with %s, published as %s.", controller_.name.c_str(),
                  hid.name().c_str(), hid.device.c_str());
    executor_.spawn(keepBackgroundScan(executor_, controller_));
    context.reply();
    co_return;
  }

  base::rpc::Handled devices(DevicesContext context) override {
    auto *cache = controller_.initialized ? controller_.adapter->peer_cache() : nullptr;
    auto list = context.results().initDevices(static_cast<unsigned>(controller_.peers.size()));
    unsigned i = 0;
    for (const auto &[identifier, hid] : controller_.peers) {
      auto entry = list[i++];
      if (auto *peer = cache ? cache->FindById(bt::PeerId(identifier)) : nullptr) {
        fillAddress(entry.initAddress(), peer->address().value(),
                    peer->address().type() == bt::DeviceAddress::Type::kLERandom);
        if (auto name = peer->name()) {
          entry.setName(name->c_str());
        }
        entry.setBonded(peer->bonded());
      }
      entry.setConnected(hid->connected());
      entry.setDevice(hid->device.c_str());
      entry.setReports(hid->received());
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

    // A bus owes `enumerated`, and has nothing to publish until a peer is paired.
    auto &bound = *controller;
    bound.node = context.params().getDevice().getNode();
    controllers_.push_back(std::move(controller));
    bound.managerTransport = std::make_unique<base::rpc::Client>(executor_, std::move(told),
                                                                 rpc::DeviceManager::kInterfaceId);
    bound.manager = std::make_unique<rpc::DeviceManager::Client>(*bound.managerTransport);
    bound.managerTransport->start();
    co_await bound.manager->enumeratedRequest().send();

    // Sapphire resets the controller and reads what it supports, then brings up L2CAP, GATT and
    // the LE and BR/EDR managers.
    auto started = bound.adapter->Initialize(
        [this, &bound](bool success) {
          if (!success) {
            bound.failed = true;
            base::logError("%s did not come up.", bound.name.c_str());
            bound.ready.notify();
            return;
          }
          bound.initialized = true;
          bound.adapter->SetPairingDelegate(bound.agent.GetWeakPtr());
          bound.adapter->set_auto_connect_callback(
              [this, &bound](std::unique_ptr<bt::gap::LowEnergyConnectionHandle> link) {
                executor_.spawn(reconnect(executor_, bound, std::move(link)));
              });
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
