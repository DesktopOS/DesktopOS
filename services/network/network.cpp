/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Network service
 *   Desktop Network Service
 **********************************************************/
#include "interface.h"
#include "stack.h"

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <lwip/def.h>
#include <lwip/dhcp.h>
#include <lwip/ip4_addr.h>
#include <lwip/netif.h>
#include <memory>
#include <network.capnp.h>
#include <network.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <set>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <vector>

namespace desktop::network {
namespace {
// The longest echo the service waits for.
constexpr uint32_t kMaxEchoMilliseconds = 60'000;

unsigned prefixLength(const ip4_addr_t &mask) { return __builtin_popcount(mask.addr); }

void setAddress(::Network::Address::Builder builder, const ip4_addr_t &address) {
  auto bytes = builder.initIpv4(4);
  memcpy(bytes.begin(), &address.addr, 4);
}

// Parses "a.b.c.d/length". False if it is not one.
bool parseAddress(const std::string &text, ip4_addr_t &address, ip4_addr_t &netmask) {
  auto slash = text.find('/');
  if (slash == std::string::npos) {
    return false;
  }

  auto host = text.substr(0, slash);
  char *end = nullptr;
  auto length = strtoul(text.c_str() + slash + 1, &end, 10);
  if (!ip4addr_aton(host.c_str(), &address) || slash + 1 == text.size() || *end || length > 32) {
    return false;
  }

  netmask.addr = lwip_htonl(length ? ~uint32_t{0} << (32 - length) : 0);
  return true;
}

// Every ethernet device, as an interface. Devices are followed through the Device Registry's watch,
// so one that arrives after the service started gets an interface, and one withdrawn loses it. The
// system.network settings decide which the service uses and how each is addressed.
class Interfaces {
public:
  explicit Interfaces(Stack &stack) : stack_(stack) {
    settings::Diagnostic error;
    settings_ = settings::domain::open({}, "system.network", error);
    if (!settings_ || !error.message.empty()) {
      base::logWarning("The network settings could not be read: %s.", error.format().c_str());
    }

    if (settings_) {
      settings_->subscribe("interfaces", [this](std::string_view, const settings::Value *,
                                                const settings::Value *) { reconfigure(); });
      watcher_ = std::make_unique<settings::Watcher>(
          stack_.executor(), *settings_, settings::Roots{}, "system.network",
          [](const settings::Diagnostic &error) {
            base::logWarning("The network settings were not applied: %s.", error.format().c_str());
          });
    }
  }

  base::Task follow() {
    auto opened = co_await base::openService(stack_.executor(), "devices");
    if (!opened.ok()) {
      base::logError("The device registry could not be reached (%ld); no interface will be added.",
                     static_cast<long>(opened.status()));
      co_return;
    }

    registryChannel_ = base::Channel{base::ChannelRef(opened.handles.service)};
    transport_ = std::make_unique<base::rpc::Client>(stack_.executor(), registryChannel_.handle(),
                                                     rpc::DeviceRegistry::kInterfaceId);
    registry_ = std::make_unique<rpc::DeviceRegistry::Client>(*transport_);
    transport_->start();

    uint64_t generation = 0;
    for (;;) {
      auto request = registry_->watchRequest();
      request.setClass("ethernet");
      request.setGeneration(generation);
      auto watched = co_await request.send();
      if (!watched.ok()) {
        base::logError("Watching ethernet devices failed (%ld).",
                       static_cast<long>(watched.status()));
        co_return;
      }

      generation = watched.results().getGeneration();
      present_.clear();
      for (auto name : watched.results().getDevices()) {
        present_.emplace_back(name.cStr());
      }

      for (auto &interface : interfaces_) {
        if (std::find(present_.begin(), present_.end(), interface->name()) == present_.end()) {
          interface->retire();
          interface->forget();
        }
      }

      (void)co_await addMissing();
    }
  }

  // The interface an lwIP netif belongs to, or null for loopback.
  const Interface *of(const netif *netif) const {
    for (const auto &interface : interfaces_) {
      if (interface->added() && &interface->lwip() == netif) {
        return interface.get();
      }
    }
    return nullptr;
  }

private:
  // Settings for the interface with this hardware address, from its entry under `interfaces`.
  Configuration lookup(const uint8_t *hardware) const {
    Configuration configuration;
    if (!settings_) {
      return configuration;
    }

    char key[32];
    snprintf(key, sizeof(key), "interfaces.%02x:%02x:%02x:%02x:%02x:%02x", hardware[0], hardware[1],
             hardware[2], hardware[3], hardware[4], hardware[5]);
    const auto *entry = settings_->get(key);
    if (!entry || !entry->isObject()) {
      return configuration;
    }

    if (const auto *enabled = entry->find("enabled"); enabled && enabled->isBoolean()) {
      configuration.enabled = enabled->asBoolean();
    }

    if (const auto *method = entry->find("method"); method && method->isString()) {
      configuration.dhcp = method->asString() != "static";
    }

    if (!configuration.dhcp) {
      const auto *address = entry->find("address");
      if (!address || !address->isString() ||
          !parseAddress(address->asString(), configuration.address, configuration.netmask)) {
        base::logWarning("%s's static address is missing or not an address and prefix length.",
                         key);
        configuration.address = {};
        configuration.netmask = {};
      }

      const auto *gateway = entry->find("gateway");
      if (gateway && gateway->isString() &&
          !ip4addr_aton(gateway->asString().c_str(), &configuration.gateway)) {
        base::logWarning("%s's gateway is not an address.", key);
        configuration.gateway = {};
      }
    }

    if (const auto *dns = entry->find("dns"); dns && dns->isArray()) {
      for (const auto &server : dns->asArray()) {
        ip4_addr_t parsed;
        if (server.isString() && ip4addr_aton(server.asString().c_str(), &parsed)) {
          configuration.dns.push_back(parsed);
        } else {
          base::logWarning("%s names a DNS server that is not an address.", key);
        }
      }
    }

    return configuration;
  }

  // The settings changed: apply them to every interface whose device has described itself. An
  // interface the settings now disable lets its device go; one they enable again is claimed anew.
  void reconfigure() {
    for (auto &interface : interfaces_) {
      if (!interface->described()) {
        continue;
      }

      auto configuration = lookup(interface->hardwareAddress());
      if (interface->disabled()) {
        if (configuration.enabled) {
          interface->forget();
        }
      } else if (!configuration.enabled) {
        base::logInfo("%s was disabled in the network settings.", interface->name().c_str());
        interface->disable();
      } else {
        interface->apply(configuration);
      }
    }

    if (registry_) {
      stack_.executor().spawn(rescan());
    }
  }

  base::Task rescan() { (void)co_await addMissing(); }

  // Adds an interface for each present device that has none, after dropping interfaces that are
  // finished with: forgotten, or ended on their own.
  base::Async<bool> addMissing() {
    std::erase_if(interfaces_, [](const auto &interface) {
      return interface->idle() && (interface->forgotten() || !interface->disabled());
    });

    // A copy, since the watch can replace the list while this waits for an open.
    auto present = present_;
    for (const auto &name : present) {
      auto known = std::any_of(interfaces_.begin(), interfaces_.end(),
                               [&](const auto &held) { return held->name() == name; });
      if (known || adding_.contains(name)) {
        continue;
      }

      adding_.insert(name);
      auto request = registry_->openRequest();
      request.setName(name);
      auto opened = co_await request.send();
      adding_.erase(name);
      if (!opened.ok()) {
        base::logWarning("%s could not be opened (%ld).", name.c_str(),
                         static_cast<long>(opened.status()));
        continue;
      }

      interfaces_.push_back(std::make_unique<Interface>(
          stack_, name, base::Channel{base::ChannelRef(opened.handles.device)},
          [this](const uint8_t *hardware) { return lookup(hardware); }));
      stack_.executor().spawn(interfaces_.back()->run());
    }

    co_return true;
  }

  Stack &stack_;
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> watcher_;
  base::Channel registryChannel_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::DeviceRegistry::Client> registry_;
  std::vector<std::string> present_;
  std::set<std::string> adding_;
  std::vector<std::unique_ptr<Interface>> interfaces_;
};

// One caller's connection.
class NetworkService : public rpc::Network::Service {
public:
  NetworkService(Stack &stack, Interfaces &interfaces) : stack_(stack), interfaces_(interfaces) {}

  base::rpc::Handled configuration(ConfigurationContext context) override {
    Active call(*this);
    auto since = context.params().getSince();
    if (since == stack_.generation() && !ended) {
      if (waiting_) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }

      waiting_ = true;
      while (!ended && since == stack_.generation()) {
        co_await stack_.changes();
      }
      waiting_ = false;
    }

    if (ended) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    describe(context.results());
    context.reply();
  }

  base::rpc::Handled echo(EchoContext context) override {
    Active call(*this);
    auto destination = context.params().getDestination();
    auto milliseconds = context.params().getTimeoutMilliseconds();
    if (!destination.isIpv4() || destination.getIpv4().size() != 4 || !milliseconds ||
        milliseconds > kMaxEchoMilliseconds) {
      context.fail(destination.isIpv6() ? SystemCallError::kNoCall : SystemCallError::kInvalid);
      co_return;
    }

    ip4_addr_t address;
    memcpy(&address.addr, destination.getIpv4().begin(), 4);
    uint64_t roundTrip = 0;
    auto status = co_await stack_.echo(address, uint64_t{milliseconds} * 1000, roundTrip);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    context.results().setRoundTripMicroseconds(roundTrip);
    context.reply();
  }

  static void disconnected(void *state) {
    auto &service = *static_cast<NetworkService *>(state);
    service.ended = true;
    service.stack_.changes().notify();
  }

  bool ended = false;
  unsigned active = 0;

private:
  struct Active {
    explicit Active(NetworkService &service) : service(service) { ++service.active; }
    ~Active() { --service.active; }
    NetworkService &service;
  };

  void describe(::Network::ConfigurationResults::Builder results) {
    results.setGeneration(stack_.generation());

    std::vector<netif *> netifs;
    netif *each = nullptr;
    NETIF_FOREACH(each) { netifs.push_back(each); }

    // The default interface's servers first, since that is where traffic for the rest of the
    // world leaves.
    std::vector<ip4_addr_t> dns;
    auto addDns = [&](const Interface *interface) {
      for (const auto &server : interface ? interface->dnsServers() : std::vector<ip4_addr_t>{}) {
        if (std::none_of(dns.begin(), dns.end(),
                         [&](const auto &known) { return ip4_addr_cmp(&known, &server); })) {
          dns.push_back(server);
        }
      }
    };
    addDns(interfaces_.of(netif_default));
    for (auto *netif : netifs) {
      addDns(interfaces_.of(netif));
    }

    auto interfaces = results.initInterfaces(static_cast<unsigned>(netifs.size()));
    size_t routeCount = 0;
    for (size_t index = 0; index < netifs.size(); ++index) {
      auto *netif = netifs[index];
      auto *interface = interfaces_.of(netif);
      auto entry = interfaces[static_cast<unsigned>(index)];
      entry.setName(interface ? interface->name() : "loopback");
      entry.setMtu(netif->mtu);
      entry.setLink(netif_is_link_up(netif) ? ::Network::Link::UP : ::Network::Link::DOWN);
      if (interface) {
        auto hardware = entry.initHardwareAddress(netif->hwaddr_len);
        memcpy(hardware.begin(), netif->hwaddr, netif->hwaddr_len);
      }

      auto address = *netif_ip4_addr(netif);
      auto assigned = !ip4_addr_isany_val(address);
      auto addresses = entry.initAddresses(assigned ? 1 : 0);
      if (assigned) {
        setAddress(addresses[0].initAddress(), address);
        addresses[0].setPrefixLength(static_cast<uint8_t>(prefixLength(*netif_ip4_netmask(netif))));
        addresses[0].setOrigin(!interface                     ? ::Network::Origin::LOOPBACK
                               : dhcp_supplied_address(netif) ? ::Network::Origin::DHCP
                                                              : ::Network::Origin::STATIC);
        ++routeCount;
        if (netif == netif_default && !ip4_addr_isany_val(*netif_ip4_gw(netif))) {
          ++routeCount;
        }
      }

      auto servers = entry.initDnsServers(
          interface ? static_cast<unsigned>(interface->dnsServers().size()) : 0);
      for (unsigned server = 0; interface && server < servers.size(); ++server) {
        setAddress(servers[server], interface->dnsServers()[server]);
      }
    }

    // What lwIP routes by: each interface's own subnet, then the default interface's gateway.
    auto routes = results.initRoutes(static_cast<unsigned>(routeCount));
    unsigned route = 0;
    for (auto *netif : netifs) {
      auto address = *netif_ip4_addr(netif);
      if (ip4_addr_isany_val(address)) {
        continue;
      }

      auto *interface = interfaces_.of(netif);
      auto name = interface ? interface->name() : std::string("loopback");
      ip4_addr_t network;
      ip4_addr_get_network(&network, &address, netif_ip4_netmask(netif));
      setAddress(routes[route].initDestination(), network);
      routes[route].setPrefixLength(static_cast<uint8_t>(prefixLength(*netif_ip4_netmask(netif))));
      routes[route].setDirect();
      routes[route].setInterface(name);
      ++route;

      if (netif == netif_default && !ip4_addr_isany_val(*netif_ip4_gw(netif))) {
        setAddress(routes[route].initDestination(), *IP4_ADDR_ANY4);
        routes[route].setPrefixLength(0);
        setAddress(routes[route].initGateway(), *netif_ip4_gw(netif));
        routes[route].setInterface(name);
        ++route;
      }
    }

    auto servers = results.initDnsServers(static_cast<unsigned>(dns.size()));
    for (unsigned server = 0; server < servers.size(); ++server) {
      setAddress(servers[server], dns[server]);
    }
  }

  Stack &stack_;
  Interfaces &interfaces_;
  bool waiting_ = false;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(Stack &stack, Interfaces &interfaces)
      : stack_(stack), interfaces_(interfaces) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && !caller->service.active;
    });

    auto caller = std::make_unique<Caller>(stack_, interfaces_);
    caller->channel = base::Channel{base::ChannelRef(context.paramHandles.client)};
    caller->server = std::make_unique<rpc::Network::Server>(
        stack_.executor(), caller->channel.handle(), caller->service);
    caller->server->onEnded(NetworkService::disconnected, &caller->service);
    caller->server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

private:
  struct Caller {
    Caller(Stack &stack, Interfaces &interfaces) : service(stack, interfaces) {}
    NetworkService service;
    base::Channel channel;
    std::unique_ptr<rpc::Network::Server> server;
  };

  Stack &stack_;
  Interfaces &interfaces_;
  std::vector<std::unique_ptr<Caller>> callers_;
};
} // namespace
} // namespace desktop::network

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

  try {
    network::Stack stack(executor);
    network::Interfaces interfaces(stack);
    network::ProviderImplementation provided(stack, interfaces);
    rpc::Provider::Server server(executor, provider, provided);
    server.start();
    executor.spawn(interfaces.follow());

    executor.run();
  } catch (const std::exception &thrown) {
    base::logError("The network service stopped: %s.", thrown.what());
    return 1;
  }

  base::logError("Executor returned unexpectedly.");
  return 1;
}
