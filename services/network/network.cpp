/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Network service
 *   Desktop Network Service
 **********************************************************/
#include "addresses.h"
#include "clock.h"
#include "interface.h"
#include "multicast.h"
#include "providers.h"
#include "resolver.h"
#include "socket.h"
#include "stack.h"
#include "timeouts.h"
#include "tunnel.h"

#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pathwatch.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <lwip/def.h>
#include <lwip/dhcp.h>
#include <lwip/ip4_addr.h>
#include <lwip/netif.h>
#include <lwip/priv/nd6_priv.h>
#include <lwip/stats.h>
#include <map>
#include <memory>
#include <network.capnp.h>
#include <network.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <set>
#include <settings/registry.h>
#include <settings/watcher.h>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace desktop::network {
namespace {
// Where the user volume is once there is one, which a boot that asks for a password has none of
// until it is given.
constexpr const char *kUserVolume = "/User";

// The longest echo the service waits for.
constexpr uint32_t kMaxEchoMilliseconds = 60'000;

// What a scope that gives one host of the internet starts with (services/network.md#hosts).
constexpr std::string_view kHostScope = "internet/";

// The most services one connection may announce.
constexpr size_t kMostAnnounced = 8;

// How long what a program's lookups found is kept once none of its connections is open.
constexpr auto kHostsKept = std::chrono::hours(1);

// Whether `type` is a service type (RFC 6763, 7): "_" and a name of up to 15 letters, digits and
// hyphens, then "._tcp" or "._udp".
bool isServiceType(std::string_view type) {
  if (!type.ends_with("._tcp") && !type.ends_with("._udp")) {
    return false;
  }
  type.remove_suffix(5);
  return type.starts_with('_') && (type.size() > 1) && (type.size() <= 16) &&
         std::all_of(type.begin() + 1, type.end(), [](unsigned char character) {
           return std::isalnum(character) || (character == '-');
         });
}

unsigned prefixLength(const ip4_addr_t &mask) { return __builtin_popcount(mask.addr); }

void setAddress(::Network::Address::Builder builder, const ip4_addr_t &address) {
  auto bytes = builder.initIpv4(4);
  memcpy(bytes.begin(), &address.addr, 4);
}

void setAddress(::Network::Address::Builder builder, const ip_addr_t &address) {
  if (IP_IS_V6_VAL(address)) {
    auto bytes = builder.initIpv6(16);
    memcpy(bytes.begin(), ip_2_ip6(&address)->addr, 16);
  } else {
    setAddress(builder, *ip_2_ip4(&address));
  }
}

void setServer(::Network::DnsServer::Builder builder, const DnsServer &server) {
  setAddress(builder.initAddress(), server.address);
  builder.setPort(server.port);
}

// The `dnsServers` of an interface or of the whole configuration.
template <typename Builder>
void setServers(Builder builder, const std::vector<DnsServer> &servers) {
  auto list = builder.initDnsServers(static_cast<unsigned>(servers.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    setServer(list[index], servers[index]);
  }
}

void setTexts(capnp::List<capnp::Text>::Builder list, const std::vector<std::string> &texts) {
  for (unsigned index = 0; index < list.size(); ++index) {
    list.set(index, texts[index]);
  }
}

// An Address as lwIP's, false if it is neither four nor sixteen bytes.
bool getAddress(::Network::Address::Reader reader, ip_addr_t &address) {
  address = {};
  if (reader.isIpv4() && reader.getIpv4().size() == 4) {
    IP_SET_TYPE_VAL(address, IPADDR_TYPE_V4);
    memcpy(&ip_2_ip4(&address)->addr, reader.getIpv4().begin(), 4);
    return true;
  }
  if (reader.isIpv6() && reader.getIpv6().size() == 16) {
    IP_SET_TYPE_VAL(address, IPADDR_TYPE_V6);
    memcpy(ip_2_ip6(&address)->addr, reader.getIpv6().begin(), 16);
    return true;
  }
  return false;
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
// system.network settings decide which the service uses, how each is addressed, and the host name
// DHCP tells servers.
class Interfaces {
public:
  explicit Interfaces(Stack &stack) : stack_(stack) {
    settings::Diagnostic error;
    settings_ = settings::domain::open({}, "system.network", error);
    if (!settings_ || !error.message.empty()) {
      base::logWarning("The network settings could not be read: %s.", error.format().c_str());
    }

    if (settings_) {
      for (const char *key : {"interfaces", "hostname", "announce"}) {
        settings_->subscribe(key, [this](std::string_view, const settings::Value *,
                                         const settings::Value *) { reconfigure(); });
      }
      watcher_ = std::make_unique<settings::Watcher>(
          stack_.executor(), *settings_, settings::Roots{}, "system.network",
          [](const settings::Diagnostic &error) {
            base::logWarning("The network settings were not applied: %s.", error.format().c_str());
          });
    }
    userVolume_ = std::make_unique<vfs::PathWatch>(stack_.executor(), kUserVolume,
                                                   [this] { findUserVolume(); });
  }

  base::Task follow() {
    auto opened = co_await base::openService(stack_.executor(), "devices");
    if (!opened.ok()) {
      base::logError("The device registry could not be reached (%ld); no interface will be added.",
                     static_cast<long>(opened.status()));
      co_return;
    }

    auto registryChannel = opened.handles.service.take();
    transport_ = std::make_unique<base::rpc::Client>(stack_.executor(), std::move(registryChannel),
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

  const std::vector<std::unique_ptr<Interface>> &all() const { return interfaces_; }

  // The system's host name, or empty if the settings could not be read. See
  // network.md#the-host-name.
  std::string hostName() const {
    const auto *name = settings_ ? settings_->get("hostname") : nullptr;
    return name && name->isString() ? name->asString() : std::string();
  }

  // The name other machines on the local network are answered for, or empty to answer for none, as
  // before the settings on the user volume can say what it is and whether to. See
  // network.md#local-names.
  std::string announcedName() const {
    if (!userVolumeFound_) {
      return {};
    }
    const auto *announce = settings_ ? settings_->get("announce") : nullptr;
    return !announce || !announce->isBoolean() || announce->asBoolean() ? hostName()
                                                                        : std::string();
  }

  // The DNS servers of every interface whose link is up, once each, the default interface's first,
  // since that is where traffic for the rest of the world leaves. An interface keeps its lease
  // while its link is down, as when a cable is pulled or a radio leaves its network, but servers
  // behind it cannot be reached until it comes back.
  std::vector<DnsServer> dnsServers() const {
    std::vector<DnsServer> servers;
    auto add = [&](const Interface *interface) {
      if (!interface || !netif_is_link_up(&interface->lwip())) {
        return;
      }
      for (const auto &server : interface->dnsServers()) {
        if (std::find(servers.begin(), servers.end(), server) == servers.end()) {
          servers.push_back(server);
        }
      }
    };
    add(of(netif_default));
    netif *each = nullptr;
    NETIF_FOREACH(each) { add(of(each)); }
    return servers;
  }

  // The interface an lwIP netif belongs to, or null for loopback and tunnels.
  const Interface *of(const netif *netif) const {
    for (const auto &interface : interfaces_) {
      if (interface->added() && &interface->lwip() == netif) {
        return interface.get();
      }
    }
    return nullptr;
  }

private:
  // Settings for the interface with this hardware address, from its entry under `interfaces`, and
  // the system's host name. See network.md#the-host-name.
  Configuration lookup(const uint8_t *hardware) const {
    Configuration configuration;
    if (!settings_) {
      return configuration;
    }

    // The schema's `hostname` format keeps it to a name DHCP can carry.
    configuration.hostName = hostName();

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
        DnsServer parsed;
        if (server.isString() && parseDnsServer(server.asString(), parsed)) {
          configuration.dns.push_back(parsed);
        } else {
          base::logWarning("%s names a DNS server that is not an address, with or without a port.",
                           key);
        }
      }
    }

    return configuration;
  }

  // Lets this machine be found by name once the user volume is there.
  void findUserVolume() {
    if (userVolumeFound_ || access(kUserVolume, F_OK)) {
      return;
    }

    // Read here rather than when the watcher comes to it, so that the first name announced is the
    // one they give. What is wrong with them the watcher says.
    if (settings_) {
      settings::Diagnostic error;
      (void)settings_->load(settings::domain::filesFor({}, "system.network"), error);
    }
    userVolumeFound_ = true;
    stack_.changed();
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

    // What follows the configuration reads the names again.
    stack_.changed();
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
          stack_, name, opened.handles.device.take(),
          [this](const uint8_t *hardware) { return lookup(hardware); }));
      stack_.executor().spawn(interfaces_.back()->run());
    }

    co_return true;
  }

  Stack &stack_;
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> watcher_;
  std::unique_ptr<vfs::PathWatch> userVolume_;
  bool userVolumeFound_ = false;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::DeviceRegistry::Client> registry_;
  std::vector<std::string> present_;
  std::set<std::string> adding_;
  std::vector<std::unique_ptr<Interface>> interfaces_;
};

// One caller's connection, which reaches what the Loader said its program may. See
// services/network.md#reach.
class NetworkService : public rpc::Network::Service {
public:
  NetworkService(Stack &stack, Interfaces &interfaces, Tunnels &tunnels, Providers &providers,
                 Sockets &sockets, Multicast &multicast, Resolver &resolver, Clock &clock,
                 std::shared_ptr<const Reach> reach, Socket::Payer payer)
      : stack_(stack), interfaces_(interfaces), tunnels_(tunnels), providers_(providers),
        sockets_(sockets), multicast_(multicast), resolver_(resolver), clock_(clock),
        reach_(std::move(reach)), payer_(std::move(payer)) {}

  base::rpc::Handled configuration(ConfigurationContext context) override {
    auto status = co_await another(context.params().getSince());
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    describe(context.results());
    context.reply();
  }

  base::rpc::Handled providers(ProvidersContext context) override {
    if (!reach_->providers) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto status = co_await another(context.params().getSince());
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    auto named = providers_.all();
    context.results().setGeneration(stack_.generation());
    auto list = context.results().initProviders(static_cast<unsigned>(named.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list[index].setPath(named[index].path);
      list[index].setState(named[index].state);
      for (const auto &tunnel : tunnels_.all()) {
        if (tunnel->provider().application != named[index].path) {
          continue;
        }
        if (tunnel->added()) {
          list[index].setConnected(true);
        }
        if (!tunnel->signInPage().empty()) {
          list[index].setSignIn(tunnel->signInPage());
        }
      }
    }
    context.reply();
  }

  base::rpc::Handled echo(EchoContext context) override {
    auto destination = context.params().getDestination();
    auto milliseconds = context.params().getTimeoutMilliseconds();
    ip_addr_t address{};
    auto valid =
        milliseconds && milliseconds <= kMaxEchoMilliseconds && getAddress(destination, address);
    // A link-local address names a link only together with an interface, which Address has no way
    // to say.
    if (valid && IP_IS_V6_VAL(address)) {
      valid = !ip6_addr_has_scope(ip_2_ip6(&address), IP6_UNKNOWN);
    }

    if (!valid) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    if (auto destination = destinationOf(address, *reach_, *IP4_ADDR_ANY);
        !reaches(*reach_, destination, addressOf(address))) {
      char text[IPADDR_STRLEN_MAX];
      base::logWarning("%s may not reach %s: it was not given %s.", reach_->application.c_str(),
                       ipaddr_ntoa_r(&address, text, sizeof(text)), scopeFor(destination));
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    uint64_t roundTrip = 0;
    auto status = co_await stack_.echo(address, uint64_t{milliseconds} * 1000,
                                       providesTunnel(*reach_), roundTrip);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    context.results().setRoundTripMicroseconds(roundTrip);
    context.reply();
  }

  base::rpc::Handled counters(CountersContext context) override {
    std::vector<std::pair<std::string, const Interface::Counters *>> live;
    for (const auto &interface : interfaces_.all()) {
      if (interface->added()) {
        live.emplace_back(interface->name(), &interface->counters());
      }
    }
    for (const auto &tunnel : tunnels_.all()) {
      if (tunnel->added()) {
        live.emplace_back(tunnel->name(), &tunnel->counters());
      }
    }

    auto interfaces = context.results().initInterfaces(static_cast<unsigned>(live.size()));
    for (unsigned index = 0; index < interfaces.size(); ++index) {
      const auto &counted = *live[index].second;
      interfaces[index].setName(live[index].first);
      interfaces[index].setReceivedFrames(counted.receivedFrames);
      interfaces[index].setReceivedBytes(counted.receivedBytes);
      interfaces[index].setReceiveDrops(counted.receiveDrops);
      interfaces[index].setSentFrames(counted.sentFrames);
      interfaces[index].setSentBytes(counted.sentBytes);
      interfaces[index].setSendDrops(counted.sendDrops);
      interfaces[index].setOverruns(counted.overruns);
      interfaces[index].setMergedAcknowledgments(counted.mergedAcknowledgments);
    }

    const std::pair<const char *, const stats_proto *> kProtocols[] = {
        {"arp", &lwip_stats.etharp},   {"ipv4", &lwip_stats.ip}, {"icmp", &lwip_stats.icmp},
        {"udp", &lwip_stats.udp},      {"tcp", &lwip_stats.tcp}, {"ipv6", &lwip_stats.ip6},
        {"icmpv6", &lwip_stats.icmp6}, {"nd", &lwip_stats.nd6},
    };
    auto protocols = context.results().initProtocols(std::size(kProtocols));
    for (unsigned index = 0; index < protocols.size(); ++index) {
      const auto &counted = *kProtocols[index].second;
      protocols[index].setName(kProtocols[index].first);
      protocols[index].setSent(counted.xmit);
      protocols[index].setReceived(counted.recv);
      protocols[index].setForwarded(counted.fw);
      protocols[index].setDropped(counted.drop);
      protocols[index].setErrors(uint64_t{counted.chkerr} + counted.lenerr + counted.memerr +
                                 counted.rterr + counted.proterr + counted.opterr + counted.err);
    }

    const auto &order = tcpOrder();
    auto tcp = context.results().initTcpOrder();
    tcp.setGaps(order.gaps);
    tcp.setOutOfOrder(order.outOfOrder);
    tcp.setDuplicates(order.duplicates);

    auto retransmissions = context.results().initTcpRetransmissions();
    retransmissions.setFast(lwip_stats.mib2.tcpretranssegs);
    retransmissions.setTimeouts(tcpTimeouts());

    context.reply();
    co_return;
  }

  base::rpc::Handled resolve(ResolveContext context) override {
    std::string name = context.params().getName();
    Resolver::Found found;
    auto status = co_await resolver_.resolve(name, context.params().getIpv4(),
                                             context.params().getIpv6(), found, asker());
    if (status == SystemCallError::kAccessDenied) {
      refuseLookup(name.c_str());
    }
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    context.results().setCanonicalName(found.canonicalName);
    auto addresses = context.results().initAddresses(static_cast<unsigned>(found.addresses.size()));
    for (unsigned index = 0; index < addresses.size(); ++index) {
      setAddress(addresses[index], found.addresses[index]);
    }
    context.reply();
  }

  base::rpc::Handled resolveAddress(ResolveAddressContext context) override {
    ip_addr_t address;
    if (!getAddress(context.params().getAddress(), address)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    std::string name;
    auto status = co_await resolver_.resolveAddress(address, name, asker());
    if (status == SystemCallError::kAccessDenied) {
      char text[IPADDR_STRLEN_MAX];
      refuseLookup(ipaddr_ntoa_r(&address, text, sizeof(text)));
    }
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    context.results().setName(name);
    context.reply();
  }

  base::rpc::Handled time(TimeContext context) override {
    context.results().setEnabled(clock_.enabled());
    auto servers = context.results().initServers(static_cast<unsigned>(clock_.servers().size()));
    for (unsigned index = 0; index < servers.size(); ++index) {
      servers.set(index, clock_.servers()[index].text);
    }
    context.results().setSynchronized(clock_.synchronized());
    if (clock_.synchronized()) {
      setSample(context.results().initLast(), clock_.last());
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled synchronize(SynchronizeContext context) override {
    auto status = co_await clock_.synchronize();
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    setSample(context.results().initLast(), clock_.last());
    context.reply();
  }

  base::rpc::Handled socket(SocketContext context) override {
    Handed handed;
    auto status =
        sockets_.open(reach_, payer_, context.params().getFamily() == ::Network::Family::IPV6,
                      context.params().getType() == ::Network::SocketType::DATAGRAM, handed);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    // A reply that cannot be delivered leaves the handles in the context, which closes them, and
    // closing the channel's far end ends the socket.
    context.handles.socket = std::move(handed.channel);
    context.handles.pages = std::move(handed.pages);
    context.handles.event = std::move(handed.event);
    context.reply();
  }

  base::rpc::Handled tunnel(TunnelContext context) override {
    Handed handed;
    if (auto error = tunnels_.open(reach_, payer_, handed)) {
      context.fail(static_cast<SystemCallError>(error));
      co_return;
    }

    // As for a socket, handles that are not delivered close, which ends the tunnel.
    context.handles.tunnel = std::move(handed.channel);
    context.handles.pages = std::move(handed.pages);
    context.handles.event = std::move(handed.event);
    context.reply();
  }

  base::rpc::Handled services(ServicesContext context) override {
    std::string type = context.params().getType();
    if (!reach_->local) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    if (!isServiceType(type)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    if (type != watched_) {
      if (!watched_.empty()) {
        multicast_.unwatch(watched_);
      }
      watched_ = type;
      multicast_.watch(type);
    }
    auto since = context.params().getSince();
    if ((since == multicast_.generation()) && waitingForServices_) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }
    while (!ended && (since == multicast_.generation())) {
      waitingForServices_ = true;
      co_await multicast_.changes();
      waitingForServices_ = false;
    }
    if (ended) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    auto found = multicast_.services(type);
    context.results().setGeneration(multicast_.generation());
    auto list = context.results().initServices(static_cast<unsigned>(found.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list[index].setName(found[index].name);
      list[index].setHost(found[index].host);
      list[index].setPort(found[index].port);
    }
    context.reply();
  }

  base::rpc::Handled announce(AnnounceContext context) override {
    std::string type = context.params().getType();
    auto port = context.params().getPort();
    if (!reach_->local) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    if (!isServiceType(type) || !port || (announced_.size() >= kMostAnnounced)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    announced_.push_back(multicast_.announce(type, port));
    context.reply();
  }

  static void disconnected(void *state) {
    auto &service = *static_cast<NetworkService *>(state);
    service.ended = true;
    service.stack_.changes().notify();
    service.multicast_.changes().notify();
    for (auto announced : service.announced_) {
      service.multicast_.withdraw(announced);
    }
    service.announced_.clear();
    if (!service.watched_.empty()) {
      service.multicast_.unwatch(service.watched_);
      service.watched_.clear();
    }
  }

  bool ended = false;

private:
  // Waits while the configuration is the one `since` numbers.
  base::Async<SystemCallError> another(uint64_t since) {
    if (since == stack_.generation() && !ended) {
      if (waiting_) {
        co_return SystemCallError::kNotReady;
      }

      waiting_ = true;
      while (!ended && since == stack_.generation()) {
        co_await stack_.changes();
      }
      waiting_ = false;
    }
    co_return ended ? SystemCallError::kCanceled : SystemCallError::kSuccess;
  }

  Asker asker() const {
    return {reach_->internet, reach_->local, providesTunnel(*reach_), reach_->hosts};
  }

  void refuseLookup(const char *what) {
    if (!warnedLookup_) {
      warnedLookup_ = true;
      base::logWarning(reach_->hosts ? "%s may not look up %s: it was given other hosts."
                                     : "%s may not look up %s: it was not given network:internet.",
                       reach_->application.c_str(), what);
    }
  }

  static void setSample(::Network::TimeSample::Builder builder, const Clock::Sample &sample) {
    builder.setServer(sample.server.text);
    setAddress(builder.initAddress(), sample.address);
    builder.setPort(sample.server.port);
    builder.setStratum(sample.stratum);
    builder.setOffsetMicroseconds(sample.offset);
    builder.setDelayMicroseconds(sample.delay);
    builder.setWhenMicroseconds(sample.when);
  }

  void describe(::Network::ConfigurationResults::Builder results) {
    results.setGeneration(stack_.generation());

    std::vector<netif *> netifs;
    netif *each = nullptr;
    NETIF_FOREACH(each) { netifs.push_back(each); }

    // What a name in no tunnel's domain is asked of, and the search domains asked about there.
    NameServers names{interfaces_.dnsServers(), tunnels_.names()};
    const auto &dns = names.serversFor({}, false);
    std::vector<std::string> search;
    for (auto &domain : names.search()) {
      auto joined = false;
      (void)names.serversFor(domain, false, &joined);
      if (!joined) {
        search.push_back(std::move(domain));
      }
    }

    struct Assigned {
      ip_addr_t address;
      unsigned prefixLength;
      ::Network::Origin origin;
    };
    struct Routed {
      ip_addr_t destination;
      unsigned prefixLength;
      bool direct;
      ip_addr_t gateway;
      std::string interface;
    };
    std::vector<Routed> routes;
    auto *ipv6Routed = ipv6Default();

    auto interfaces = results.initInterfaces(static_cast<unsigned>(netifs.size()));
    for (size_t index = 0; index < netifs.size(); ++index) {
      auto *netif = netifs[index];
      auto *interface = interfaces_.of(netif);
      auto *tunnel = tunnelOf(netif);
      auto name = interface ? interface->name() : tunnel ? tunnel->name() : std::string("loopback");
      auto entry = interfaces[static_cast<unsigned>(index)];
      entry.setName(name);
      entry.setIndex(netif_get_index(netif));
      entry.setMtu(netif->mtu);
      entry.setLink(netif_is_link_up(netif) ? ::Network::Link::UP : ::Network::Link::DOWN);
      if (interface) {
        auto hardware = entry.initHardwareAddress(netif->hwaddr_len);
        memcpy(hardware.begin(), netif->hwaddr, netif->hwaddr_len);
      }

      std::vector<Assigned> assigned;

      // A tunnel's addresses are on no subnet, so its routes are the ones its provider gave it.
      if (tunnel) {
        for (const auto &route : tunnels_.routes().all()) {
          if (route.tunnel == tunnel) {
            Routed routed{};
            routed.destination = lwipAddress(route.prefix.address);
            routed.prefixLength = route.prefix.length;
            routed.direct = true;
            routed.interface = name;
            routes.push_back(routed);
          }
        }
      }

      // IPv4: the address, and for a device its subnet, and the gateway when it is the default
      // interface.
      auto address = *netif_ip4_addr(netif);
      if (tunnel && !ip4_addr_isany_val(address)) {
        ip_addr_t full;
        ip_addr_copy_from_ip4(full, address);
        assigned.push_back({full, 32, ::Network::Origin::TUNNEL});
      } else if (!ip4_addr_isany_val(address)) {
        auto length = prefixLength(*netif_ip4_netmask(netif));
        ip_addr_t full;
        ip_addr_copy_from_ip4(full, address);
        assigned.push_back({full, length,
                            !interface                     ? ::Network::Origin::LOOPBACK
                            : dhcp_supplied_address(netif) ? ::Network::Origin::DHCP
                                                           : ::Network::Origin::STATIC});

        ip4_addr_t network;
        ip4_addr_get_network(&network, &address, netif_ip4_netmask(netif));
        Routed route{};
        ip_addr_copy_from_ip4(route.destination, network);
        route.prefixLength = length;
        route.direct = true;
        route.interface = name;
        routes.push_back(route);

        if (netif == netif_default && !ip4_addr_isany_val(*netif_ip4_gw(netif))) {
          Routed gateway{};
          ip_addr_copy_from_ip4(gateway.destination, *IP4_ADDR_ANY4);
          ip_addr_copy_from_ip4(gateway.gateway, *netif_ip4_gw(netif));
          gateway.interface = name;
          routes.push_back(gateway);
        }
      }

      // IPv6: every valid address, which lwIP keeps in /64 prefixes, the prefixes routers
      // advertised as on this link, and the routers themselves when off-link traffic leaves here.
      for (int slot = 0; slot < LWIP_IPV6_NUM_ADDRESSES; ++slot) {
        if (!ip6_addr_isvalid(netif_ip6_addr_state(netif, slot))) {
          continue;
        }

        ip_addr_t full;
        ip_addr_copy_from_ip6_packed(full, *netif_ip6_addr(netif, slot));
        auto linkLocal = ip6_addr_islinklocal(netif_ip6_addr(netif, slot));
        auto loopback = ip6_addr_isloopback(netif_ip6_addr(netif, slot));
        assigned.push_back({full, (loopback || tunnel) ? 128u : 64u,
                            loopback    ? ::Network::Origin::LOOPBACK
                            : tunnel    ? ::Network::Origin::TUNNEL
                            : linkLocal ? ::Network::Origin::LINK_LOCAL
                                        : ::Network::Origin::AUTOCONFIGURED});
      }

      for (int slot = 0; slot < LWIP_ND6_NUM_PREFIXES; ++slot) {
        if (prefix_list[slot].netif == netif && prefix_list[slot].invalidation_timer) {
          Routed route{};
          ip_addr_copy_from_ip6(route.destination, prefix_list[slot].prefix);
          route.prefixLength = 64;
          route.direct = true;
          route.interface = name;
          routes.push_back(route);
        }
      }

      for (int slot = 0; slot < LWIP_ND6_NUM_ROUTERS; ++slot) {
        auto *router = default_router_list[slot].neighbor_entry;
        if (router && router->netif == netif && netif == ipv6Routed &&
            default_router_list[slot].invalidation_timer) {
          Routed route{};
          ip_addr_copy_from_ip6(route.destination, *IP6_ADDR_ANY6);
          ip_addr_copy_from_ip6(route.gateway, router->next_hop_address);
          route.interface = name;
          routes.push_back(route);
        }
      }

      auto addresses = entry.initAddresses(static_cast<unsigned>(assigned.size()));
      for (unsigned slot = 0; slot < addresses.size(); ++slot) {
        setAddress(addresses[slot].initAddress(), assigned[slot].address);
        addresses[slot].setPrefixLength(static_cast<uint8_t>(assigned[slot].prefixLength));
        addresses[slot].setOrigin(assigned[slot].origin);
      }

      if (interface) {
        setServers(entry, interface->dnsServers());
      } else if (tunnel && tunnel->names()) {
        setServers(entry, tunnel->names()->servers);
        setTexts(entry.initDnsDomains(static_cast<unsigned>(tunnel->names()->domains.size())),
                 tunnel->names()->domains);
        setTexts(entry.initSearchDomains(static_cast<unsigned>(tunnel->names()->search.size())),
                 tunnel->names()->search);
      }
    }

    auto routeList = results.initRoutes(static_cast<unsigned>(routes.size()));
    for (unsigned index = 0; index < routeList.size(); ++index) {
      const auto &route = routes[index];
      setAddress(routeList[index].initDestination(), route.destination);
      routeList[index].setPrefixLength(static_cast<uint8_t>(route.prefixLength));
      if (route.direct) {
        routeList[index].setDirect();
      } else {
        setAddress(routeList[index].initGateway(), route.gateway);
      }
      routeList[index].setInterface(route.interface);
    }

    setServers(results, dns);
    if (!multicast_.hostName().empty()) {
      results.setLocalName(multicast_.hostName() + ".local");
    }
    setTexts(results.initSearchDomains(static_cast<unsigned>(search.size())), search);
  }

  Stack &stack_;
  Interfaces &interfaces_;
  Tunnels &tunnels_;
  Providers &providers_;
  Sockets &sockets_;
  Multicast &multicast_;
  Resolver &resolver_;
  Clock &clock_;
  std::shared_ptr<const Reach> reach_;
  Socket::Payer payer_;
  bool waiting_ = false;

  // The type of service being looked for, or empty, and what announce() returned.
  std::string watched_;
  bool waitingForServices_ = false;
  std::vector<uint64_t> announced_;
  bool warnedLookup_ = false;
};

// The system.time settings the clock follows: whether to synchronize, and the servers, applied
// now and whenever they change. The zone in the same domain is the Time service's.
class TimeSettings {
public:
  TimeSettings(base::Executor &executor, Clock &clock) : clock_(clock) {
    settings::Diagnostic error;
    settings_ = settings::domain::open({}, "system.time", error);
    if (!settings_ || !error.message.empty()) {
      base::logWarning("The time settings could not be read: %s.", error.format().c_str());
    }

    apply();
    if (settings_) {
      for (const char *key : {"synchronize", "servers"}) {
        settings_->subscribe(key, [this](std::string_view, const settings::Value *,
                                         const settings::Value *) { apply(); });
      }
      watcher_ = std::make_unique<settings::Watcher>(
          executor, *settings_, settings::Roots{}, "system.time",
          [](const settings::Diagnostic &error) {
            base::logWarning("The time settings were not applied: %s.", error.format().c_str());
          });
    }
  }

private:
  void apply() {
    auto enabled = true;
    std::vector<TimeServer> servers;
    if (const auto *value = settings_ ? settings_->get("synchronize") : nullptr;
        value && value->isBoolean()) {
      enabled = value->asBoolean();
    }
    if (const auto *value = settings_ ? settings_->get("servers") : nullptr;
        value && value->isArray()) {
      for (const auto &server : value->asArray()) {
        TimeServer parsed;
        if (server.isString() && parseTimeServer(server.asString(), parsed)) {
          servers.push_back(std::move(parsed));
        } else {
          base::logWarning("system.time.servers names a server that is not a host name or "
                           "address, with or without a port.");
        }
      }
    }
    clock_.configure(enabled, std::move(servers));
  }

  Clock &clock_;
  std::unique_ptr<settings::Store> settings_;
  std::unique_ptr<settings::Watcher> watcher_;
};

// Tells the clock about every change to the network's configuration.
base::Task followNetwork(Stack &stack, Clock &clock) {
  for (;;) {
    co_await stack.changes();
    clock.networkChanged();
  }
}

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(Stack &stack, Interfaces &interfaces, Tunnels &tunnels,
                         Providers &providers, Sockets &sockets, Multicast &multicast,
                         Resolver &resolver, Clock &clock)
      : stack_(stack), interfaces_(interfaces), tunnels_(tunnels), providers_(providers),
        sockets_(sockets), multicast_(multicast), resolver_(resolver), clock_(clock) {}

  base::rpc::Handled connect(ConnectContext context) override {
    // Callers that have gone, with no call still being answered.
    std::erase_if(callers_, [](const auto &caller) {
      return caller->server->finished() && caller->server->idle();
    });

    // The scopes the program was given, and its sandbox, which loopback stays within.
    auto parameters = context.params();
    auto reach = std::make_shared<Reach>();
    std::vector<std::string> hosts;
    reach->application = parameters.getApplication().cStr();
    reach->sandbox = parameters.getSandbox().cStr();
    reach->session = parameters.getSession();
    for (auto scope : parameters.getScopes()) {
      reach->internet = reach->internet || (scope == "internet");
      reach->local = reach->local || (scope == "local");
      reach->tunnel = reach->tunnel || (scope == "tunnel");
      reach->providers = reach->providers || (scope == "providers");
      reach->guests = reach->guests || (scope == "guests");
      if (std::string_view given = scope.cStr(); given.starts_with(kHostScope)) {
        hosts.emplace_back(given.substr(kHostScope.size()));
      }
    }
    if (!hosts.empty() && !reach->internet) {
      reach->hosts = hostsOf(reach->session, hosts);
    }

    base::Process payer = context.paramHandles.payer.take();
    auto caller = std::make_unique<Caller>(
        stack_, interfaces_, tunnels_, providers_, sockets_, multicast_, resolver_, clock_,
        std::move(reach),
        payer.valid() ? std::make_shared<const base::Process>(std::move(payer)) : nullptr);
    caller->server = std::make_unique<rpc::Network::Server>(
        stack_.executor(), context.paramHandles.client.take(), caller->service);
    caller->server->onEnded(NetworkService::disconnected, &caller->service);
    caller->server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

private:
  // The hosts given to the program whose session is `session`. Each of its lookups opens a
  // connection of its own, so what they found is kept between its connections.
  std::shared_ptr<Hosts> hostsOf(uint64_t session, const std::vector<std::string> &given) {
    auto now = std::chrono::steady_clock::now();
    std::erase_if(hosts_, [&](const auto &entry) {
      return (entry.second.hosts.use_count() == 1) && (now - entry.second.opened > kHostsKept);
    });
    auto &known = hosts_[session];
    if (!known.hosts || !session) {
      known.hosts = std::make_shared<Hosts>(given);
    }
    known.opened = now;
    return known.hosts;
  }

  struct Caller {
    Caller(Stack &stack, Interfaces &interfaces, Tunnels &tunnels, Providers &providers,
           Sockets &sockets, Multicast &multicast, Resolver &resolver, Clock &clock,
           std::shared_ptr<const Reach> reach, Socket::Payer payer)
        : service(stack, interfaces, tunnels, providers, sockets, multicast, resolver, clock,
                  std::move(reach), std::move(payer)) {}
    NetworkService service;
    std::unique_ptr<rpc::Network::Server> server;
  };

  Stack &stack_;
  Interfaces &interfaces_;
  Tunnels &tunnels_;
  Providers &providers_;
  Sockets &sockets_;
  Multicast &multicast_;
  Resolver &resolver_;
  Clock &clock_;
  std::vector<std::unique_ptr<Caller>> callers_;

  // Each program given hosts, by its session, and when it last opened a connection.
  struct Known {
    std::shared_ptr<Hosts> hosts;
    std::chrono::steady_clock::time_point opened;
  };
  std::map<uint64_t, Known> hosts_;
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
    network::Tunnels tunnels(stack);
    network::Sockets sockets(stack);
    network::Multicast multicast(stack, [&] { return interfaces.announcedName(); });
    network::Resolver resolver(
        stack, multicast,
        [&] { return network::NameServers{interfaces.dnsServers(), tunnels.names()}; },
        [&] { return interfaces.hostName(); });
    network::Clock clock(stack, resolver);
    network::TimeSettings timeSettings(executor, clock);
    network::Providers providers(stack);
    network::ProviderImplementation provided(stack, interfaces, tunnels, providers, sockets,
                                             multicast, resolver, clock);
    rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();
    executor.spawn(interfaces.follow());
    executor.spawn(clock.run());
    executor.spawn(network::followNetwork(stack, clock));
    executor.spawn(multicast.follow());
    executor.spawn(multicast.run());

    executor.run();
  } catch (const std::exception &thrown) {
    base::logError("The network service stopped: %s.", thrown.what());
    return 1;
  }

  base::logError("Executor returned unexpectedly.");
  return 1;
}
