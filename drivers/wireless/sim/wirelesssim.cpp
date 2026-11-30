/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The simulated radio
 *   Desktop Drivers
 **********************************************************/
#include "../bsd/bsd.h"
#include "../bsd/host.h"
#include "../radio.h"
#include "sim.h"

#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <algorithm>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <ethernet.capnp.h>
#include <ethernet.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>
#include <wirelesssim.capnp.h>
#include <wirelesssim.rpc.h>

// A driver for radios that share a software medium (sim.c): the station, which it serves on the
// ethernet and wireless classes like any radio, and access points a test adds through the
// wirelesssim service, each bridged to an ethernet device of its own. Bound to the software device
// software:wirelesssim, which test runs name on the boot command line. See drivers/wireless.md,
// Testing under QEMU.
namespace desktop::wireless_sim {
namespace {
constexpr const char *kIdentifier = "software:wirelesssim";
constexpr const char *kControlService = "wirelesssim";

// An ethernet device access points bridge to: frames from their stations go out through it, and
// what arrives on it goes to every one of them, each passing on what is for its own stations. A
// client of the frame path like the network service, holding it for as long as an access point
// uses it.
class Uplink {
public:
  Uplink(base::Executor &executor, base::Channel channel, capnp::Data::Reader address)
      : executor_(executor), transport_(executor, std::move(channel), rpc::Ethernet::kInterfaceId),
        device_(transport_) {
    std::memcpy(address_, address.begin(), sizeof(address_));
    transport_.start();
  }

  bool is(capnp::Data::Reader address) const {
    return address.size() == sizeof(address_) &&
           std::memcmp(address.begin(), address_, sizeof(address_)) == 0;
  }

  bool running() const { return !accessPoints_.empty(); }

  // Another access point bridging to a running uplink.
  void attach(ifnet *accessPoint) { accessPoints_.push_back(accessPoint); }

  // An access point stopped bridging. The last one gives the frame path back; waits already sent
  // end with kCanceled.
  void detach(ifnet *accessPoint) {
    std::erase(accessPoints_, accessPoint);
    if (accessPoints_.empty()) {
      outgoing_.clear();
      // Closing the channel is what tells the driver the frame path is free; see
      // drivers/ethernet.md.
      transport_.close();
    }
  }

  // Claims the frame path and starts passing frames to `accessPoint`.
  base::Async<SystemCallError> start(ifnet *accessPoint) {
    auto described = co_await device_.infoRequest().send();
    if (!described.ok()) {
      co_return described.status();
    }
    headroom_ = described.results().getHeadroom();
    maxFrame_ = described.results().getMaxFrame();

    auto opened = co_await device_.openRequest().send();
    if (!opened.ok()) {
      co_return opened.status();
    }
    auto results = opened.results();
    stride_ = results.getStride();
    auto size = size_t{stride_} * (results.getReceiveBuffers() + results.getTransmitBuffers());
    try {
      pages_ = base::Pageset(opened.handles.pages.release());
      mapping_ = base::Vmar::reserve(kCurrentAddressSpace, size);
      pool_ =
          reinterpret_cast<uint8_t *>(mapping_.map(pages_, size, MemoryPermissions::kReadWrite,
                                                   MemoryCache::kWriteBack, 0, mapping_.start()));
    } catch (const std::exception &thrown) {
      co_return base::errorOf(thrown);
    }

    accessPoints_.push_back(accessPoint);
    executor_.spawn(receiving());
    co_return SystemCallError::kSuccess;
  }

  // On the executor: queues a frame from an access point.
  void send(std::vector<uint8_t> frame) {
    if (accessPoints_.empty() || frame.size() > maxFrame_) {
      return;
    }
    outgoing_.push_back(std::move(frame));
    if (!sending_) {
      sending_ = true;
      executor_.spawn(sendAll());
    }
  }

private:
  base::Task receiving() {
    std::vector<uint32_t> returned;
    while (!accessPoints_.empty()) {
      auto request = device_.receiveRequest();
      auto list = request.initReturned(static_cast<unsigned>(returned.size()));
      for (unsigned i = 0; i < returned.size(); ++i) {
        list.set(i, returned[i]);
      }
      returned.clear();
      auto received = co_await request.send();
      if (!received.ok() || accessPoints_.empty()) {
        co_return;
      }

      bsd_host_lock();
      for (auto frame : received.results().getFrames()) {
        for (auto *accessPoint : accessPoints_) {
          bsd_if_transmit(accessPoint,
                          pool_ + size_t{frame.getBuffer()} * stride_ + frame.getOffset(),
                          frame.getLength());
        }
        returned.push_back(frame.getBuffer());
      }
      bsd_host_unlock();
    }
  }

  base::Task sendAll() {
    while (!outgoing_.empty() && !accessPoints_.empty()) {
      auto acquireRequest = device_.acquireRequest();
      acquireRequest.setCount(1);
      auto acquired = co_await acquireRequest.send();
      if (!acquired.ok() || acquired.results().getBuffers().size() == 0) {
        break;
      }
      auto buffer = acquired.results().getBuffers()[0];
      if (outgoing_.empty() || accessPoints_.empty()) {
        auto release = device_.releaseRequest();
        release.initBuffers(1).set(0, buffer);
        (void)co_await release.send();
        break;
      }

      auto frame = std::move(outgoing_.front());
      outgoing_.pop_front();
      std::memcpy(pool_ + size_t{buffer} * stride_ + headroom_, frame.data(), frame.size());
      auto transmit = device_.transmitRequest();
      auto described = transmit.initFrames(1)[0];
      described.setBuffer(buffer);
      described.setOffset(headroom_);
      described.setLength(static_cast<uint32_t>(frame.size()));
      if (!(co_await transmit.send()).ok()) {
        break;
      }
    }
    sending_ = false;
  }

  base::Executor &executor_;
  base::rpc::Client transport_;
  rpc::Ethernet::Client device_;
  base::Pageset pages_;
  base::Vmar mapping_;
  uint8_t *pool_ = nullptr;
  uint32_t stride_ = 0;
  uint32_t headroom_ = 0;
  uint32_t maxFrame_ = 0;
  uint8_t address_[6] = {};
  std::vector<ifnet *> accessPoints_;
  std::deque<std::vector<uint8_t>> outgoing_;
  bool sending_ = false;
};

// One access point, and the frames it hands to its uplink.
class AccessPoint : public wireless::Wakeable {
public:
  explicit AccessPoint(base::Executor &executor) : Wakeable(executor) {}

  static void deliver(void *self, mbuf *m) {
    auto &accessPoint = *static_cast<AccessPoint *>(self);
    if (accessPoint.inbox_.push(m)) {
      accessPoint.wake();
    }
  }

  ifnet *interface = nullptr;
  uint8_t bssid[6] = {};
  std::shared_ptr<Uplink> uplink;

protected:
  void service() override {
    serviced();
    auto frames = inbox_.take();
    if (uplink) {
      for (auto &frame : frames) {
        uplink->send(std::move(frame));
      }
    }
  }

private:
  wireless::FrameInbox inbox_;
};

class Simulator;

class Control : public rpc::WirelessSim::Service {
public:
  explicit Control(Simulator &simulator) : simulator_(simulator) {}

  base::rpc::Handled addAccessPoint(AddAccessPointContext context) override;
  base::rpc::Handled removeAccessPoint(RemoveAccessPointContext context) override;
  base::rpc::Handled setSignal(SetSignalContext context) override;
  base::rpc::Handled rekey(RekeyContext context) override;
  base::rpc::Handled setKillSwitch(SetKillSwitchContext context) override;

  base::rpc::Handled fail(FailContext context) override {
    base::logInfo("Ending with code %lld, as asked.",
                  static_cast<long long>(context.params().getCode()));
    base::processExit(context.params().getCode());
  }

private:
  Simulator &simulator_;
};

// The driver: the station it serves, and the access points tests add.
class Simulator : public rpc::DriverProvider::Service {
public:
  explicit Simulator(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    // Taken first, so every exit closes them; a software device brings no registers, interrupt
    // or pool.
    base::Channel manager = context.paramHandles.manager.take();
    base::Channel transport = context.paramHandles.transport.take();

    auto claimed = false;
    for (auto identifier : context.params().getDevice().getIdentifiers()) {
      claimed |= std::string_view(identifier.cStr()) == kIdentifier;
    }
    if (!claimed || station_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    bsd_host_lock();
    auto *interface = sim_station();
    bsd_host_unlock();
    if (interface == nullptr) {
      base::logError("The simulated station could not be attached.");
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto name = std::string(context.params().getDevice().getName().cStr());
    station_ = std::make_unique<wireless::Radio>(executor_, name, interface);
    if (!station_->attach()) {
      station_.reset();
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    bsd_host_lock();
    bsd_wlan_set_end_scan(interface, sim_end_scan);
    bsd_wlan_set_limited_scans(interface);
    bsd_host_unlock();

    auto provider = station_->serve();
    auto &mac = station_->address;
    base::logInfo("Took %s: a simulated station, address %02x:%02x:%02x:%02x:%02x:%02x.",
                  name.c_str(), mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    context.handles.provider = std::move(provider);
    // A simulated radio does nothing its driver did not ask of it this time.
    context.results().setReset(true);
    context.reply();
  }

  base::Async<SystemCallError> add(capnp::Data::Reader ssid, uint16_t channel,
                                   capnp::Data::Reader pmk, capnp::Data::Reader uplink,
                                   int16_t signal, bool hidden, uint8_t (&bssid)[6]) {
    if (!station_) {
      co_return SystemCallError::kNotReady;
    }
    if (ssid.size() == 0 || ssid.size() > 32 || (pmk.size() != 0 && pmk.size() != 32) ||
        (uplink.size() != 0 && uplink.size() != 6)) {
      co_return SystemCallError::kInvalid;
    }

    auto accessPoint = std::make_unique<AccessPoint>(executor_);
    auto shared = false;
    if (uplink.size() != 0) {
      for (const auto &running : uplinks_) {
        if (running->is(uplink) && running->running()) {
          accessPoint->uplink = running;
          shared = true;
        }
      }
      if (!shared) {
        auto channel = co_await findDevice(uplink);
        if (!channel.valid()) {
          co_return SystemCallError::kNotFound;
        }
        accessPoint->uplink = std::make_shared<Uplink>(executor_, std::move(channel), uplink);
      }
    }

    std::vector<uint8_t> name(ssid.begin(), ssid.end());
    std::vector<uint8_t> key(pmk.begin(), pmk.end());
    auto *station = station_->interface();
    auto *pending = accessPoint.get();
    ifnet *started = nullptr;
    co_await wireless::LayerCall(executor_, [&] {
      started = sim_access_point_start(name.data(), name.size(), channel,
                                       key.empty() ? nullptr : key.data(), hidden ? 1 : 0,
                                       AccessPoint::deliver, pending);
      if (started != nullptr) {
        sim_set_signal(station, started, signal);
        sim_address(started, pending->bssid);
      }
    });
    std::fill(key.begin(), key.end(), 0);
    if (started == nullptr) {
      co_return SystemCallError::kInvalid;
    }
    accessPoint->interface = started;

    if (shared) {
      accessPoint->uplink->attach(started);
    } else if (accessPoint->uplink) {
      auto status = co_await accessPoint->uplink->start(started);
      if (status != SystemCallError::kSuccess) {
        accessPoint->uplink.reset();
        (void)co_await stop(*accessPoint);
        retired_.push_back(std::move(accessPoint));
        co_return status;
      }
      // Kept once started, since its receiving loop runs until the transport stops.
      uplinks_.push_back(accessPoint->uplink);
    }

    std::memcpy(bssid, accessPoint->bssid, sizeof(bssid));
    accessPoints_.push_back(std::move(accessPoint));
    co_return SystemCallError::kSuccess;
  }

  base::Async<SystemCallError> remove(capnp::Data::Reader bssid) {
    auto found = find(bssid);
    if (found == accessPoints_.end()) {
      co_return SystemCallError::kNotFound;
    }
    auto accessPoint = std::move(*found);
    accessPoints_.erase(found);
    (void)co_await stop(*accessPoint);
    // Kept, since a frame the layer queued for it before it stopped may still name it.
    retired_.push_back(std::move(accessPoint));
    co_return SystemCallError::kSuccess;
  }

  SystemCallError setSignal(capnp::Data::Reader bssid, int16_t signal) {
    auto found = find(bssid);
    if (found == accessPoints_.end()) {
      return SystemCallError::kNotFound;
    }
    bsd_host_lock();
    sim_set_signal(station_->interface(), (*found)->interface, signal);
    bsd_host_unlock();
    return SystemCallError::kSuccess;
  }

  SystemCallError rekey(capnp::Data::Reader bssid) {
    auto found = find(bssid);
    if (found == accessPoints_.end()) {
      return SystemCallError::kNotFound;
    }
    bsd_host_lock();
    sim_rekey((*found)->interface);
    bsd_host_unlock();
    return SystemCallError::kSuccess;
  }

  // Stopping and starting the station can sleep, so it runs on the layer's control thread.
  base::Async<SystemCallError> setKillSwitch(bool on) {
    if (!station_) {
      co_return SystemCallError::kNotReady;
    }
    auto *interface = station_->interface();
    co_await wireless::LayerCall(executor_, [interface, on] { sim_set_killed(interface, on); });
    co_return SystemCallError::kSuccess;
  }

  base::Executor &executor() { return executor_; }

private:
  using AccessPoints = std::vector<std::unique_ptr<AccessPoint>>;

  AccessPoints::iterator find(capnp::Data::Reader bssid) {
    return std::find_if(accessPoints_.begin(), accessPoints_.end(), [&](const auto &accessPoint) {
      return bssid.size() == 6 && std::memcmp(accessPoint->bssid, bssid.begin(), 6) == 0;
    });
  }

  // Async<bool> only because Async has no void form; always true.
  base::Async<bool> stop(AccessPoint &accessPoint) {
    auto *interface = accessPoint.interface;
    if (accessPoint.uplink && interface != nullptr) {
      accessPoint.uplink->detach(interface);
    }
    accessPoint.interface = nullptr;
    if (interface != nullptr) {
      co_await wireless::LayerCall(executor_, [&] { sim_access_point_stop(interface); });
    }
    co_return true;
  }

  // The ethernet device with hardware address `address`, opened.
  base::Async<base::Channel> findDevice(capnp::Data::Reader address) {
    auto opened = co_await base::openService(executor_, "devices");
    if (!opened.ok()) {
      co_return base::Channel{};
    }
    base::Channel registryChannel = opened.handles.service.take();
    base::rpc::Client registryTransport(executor_, std::move(registryChannel),
                                        rpc::DeviceRegistry::kInterfaceId);
    rpc::DeviceRegistry::Client registry(registryTransport);
    registryTransport.start();

    auto list = registry.listRequest();
    list.setClass("ethernet");
    auto listed = co_await list.send();
    base::Channel found;
    if (listed.ok()) {
      for (auto name : listed.results().getDevices()) {
        auto open = registry.openRequest();
        open.setName(name);
        auto device = co_await open.send();
        if (!device.ok()) {
          continue;
        }
        base::rpc::Client transport(executor_, device.handles.device.take(),
                                    rpc::Ethernet::kInterfaceId);
        rpc::Ethernet::Client ethernet(transport);
        transport.start();
        auto described = co_await ethernet.infoRequest().send();
        if (described.ok() && described.results().getAddress().size() == 6 &&
            std::memcmp(described.results().getAddress().begin(), address.begin(), 6) == 0) {
          found = transport.take();
          break;
        }
      }
    }
    registryTransport.stop();
    co_return found;
  }

  base::Executor &executor_;
  std::unique_ptr<wireless::Radio> station_;
  AccessPoints accessPoints_;
  AccessPoints retired_;
  std::vector<std::shared_ptr<Uplink>> uplinks_;
};

base::rpc::Handled Control::addAccessPoint(AddAccessPointContext context) {
  auto parameters = context.params();
  uint8_t bssid[6];
  auto status = co_await simulator_.add(parameters.getSsid(), parameters.getChannel(),
                                        parameters.getPmk(), parameters.getUplink(),
                                        parameters.getSignal(), parameters.getHidden(), bssid);
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  auto written = context.results().initBssid(sizeof(bssid));
  std::memcpy(written.begin(), bssid, sizeof(bssid));
  context.reply();
}

base::rpc::Handled Control::removeAccessPoint(RemoveAccessPointContext context) {
  auto status = co_await simulator_.remove(context.params().getBssid());
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  context.reply();
}

base::rpc::Handled Control::setSignal(SetSignalContext context) {
  auto status = simulator_.setSignal(context.params().getBssid(), context.params().getSignal());
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  context.reply();
}

base::rpc::Handled Control::rekey(RekeyContext context) {
  auto status = simulator_.rekey(context.params().getBssid());
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  context.reply();
}

base::rpc::Handled Control::setKillSwitch(SetKillSwitchContext context) {
  auto status = co_await simulator_.setKillSwitch(context.params().getOn());
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  context.reply();
}

// Called by the Loader for both names: the Device Manager's opens of the driver's name, and tests'
// opens of the control service's.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Simulator &simulator)
      : executor_(executor), simulator_(simulator), control_(simulator) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto client = context.paramHandles.client.take();
    if (std::string_view(context.params().getService().cStr()) == kControlService) {
      auto server =
          std::make_unique<rpc::WirelessSim::Server>(executor_, std::move(client), control_);
      server->start();
      controls_.push_back(std::move(server));
    } else {
      auto server =
          std::make_unique<rpc::DriverProvider::Server>(executor_, std::move(client), simulator_);
      server->start();
      drivers_.push_back(std::move(server));
    }
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Simulator &simulator_;
  Control control_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> drivers_;
  std::vector<std::unique_ptr<rpc::WirelessSim::Server>> controls_;
};
} // namespace
} // namespace desktop::wireless_sim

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

  bsd_host_set_log(wireless::logFromLayer);
  if (bsd_init() != 0) {
    base::logError("The OpenBSD layer did not start.");
    return 1;
  }

  wireless_sim::Simulator simulator(executor);
  wireless_sim::ProviderImplementation answering(executor, simulator);
  rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run(wireless::dispatch);

  base::logError("Executor returned unexpectedly.");
  return 1;
}
