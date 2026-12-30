/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <arpa/inet.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <network.capnp.h>
#include <network.rpc.h>
#include <settings/registry.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

// Host name lookups through the C library and the network service's resolver: localhost and bad
// names, which need nothing outside the guest, and, when the run has a network, the fixture zone
// tools/run.py serves from the host (see dns_reply there), selected by naming that server in the
// interface's settings. See services/network.md#name-resolution.
namespace desktop::names_test {
namespace {
// QEMU's user-mode network delivers what the guest sends to this address to the host's loopback.
constexpr const char *kHost = "10.0.2.2";

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Name check failed: %s.", message);
      ++failures;
    }
    return okay;
  }
};

// getaddrinfo's addresses as text, in its order, and its result.
int lookup(const char *name, int family, std::vector<std::string> &found, int flags = 0,
           std::string *canonical = nullptr) {
  addrinfo hints{};
  hints.ai_family = family;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = flags;
  addrinfo *results = nullptr;
  found.clear();
  auto status = getaddrinfo(name, "80", &hints, &results);
  if (status) {
    return status;
  }

  for (auto *each = results; each; each = each->ai_next) {
    char text[INET6_ADDRSTRLEN] = "";
    if (each->ai_family == AF_INET) {
      inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(each->ai_addr)->sin_addr, text,
                sizeof(text));
    } else if (each->ai_family == AF_INET6) {
      inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6 *>(each->ai_addr)->sin6_addr, text,
                sizeof(text));
    }
    found.emplace_back(text);
  }
  if (canonical && results->ai_canonname) {
    *canonical = results->ai_canonname;
  }
  freeaddrinfo(results);
  return 0;
}

bool is(const std::vector<std::string> &found, std::initializer_list<const char *> wanted) {
  return std::equal(found.begin(), found.end(), wanted.begin(), wanted.end(),
                    [](const std::string &left, const char *right) { return left == right; });
}

// getnameinfo's name for an address, or empty when it failed.
std::string nameOf(int family, const char *address, int flags) {
  sockaddr_storage storage{};
  socklen_t length = 0;
  if (family == AF_INET) {
    auto *in = reinterpret_cast<sockaddr_in *>(&storage);
    in->sin_family = AF_INET;
    inet_pton(AF_INET, address, &in->sin_addr);
    length = sizeof(sockaddr_in);
  } else {
    auto *in = reinterpret_cast<sockaddr_in6 *>(&storage);
    in->sin6_family = AF_INET6;
    inet_pton(AF_INET6, address, &in->sin6_addr);
    length = sizeof(sockaddr_in6);
  }

  char host[NI_MAXHOST] = "";
  if (getnameinfo(reinterpret_cast<sockaddr *>(&storage), length, host, sizeof(host), nullptr, 0,
                  flags)) {
    return {};
  }
  return host;
}

void local(Checks &checks) {
  std::vector<std::string> found;
  checks.check(!lookup("localhost", AF_UNSPEC, found) && is(found, {"127.0.0.1", "::1"}),
               "localhost is not 127.0.0.1 then ::1");
  checks.check(!lookup("LocalHost.", AF_INET6, found) && is(found, {"::1"}),
               "localhost's IPv6 address alone was not found");
  checks.check(!lookup("printer.localhost", AF_INET, found) && is(found, {"127.0.0.1"}),
               "a name under localhost is not loopback");
  checks.check(lookup("bad..name", AF_UNSPEC, found) == EAI_NONAME,
               "a name with an empty label was not refused");
  checks.check(nameOf(AF_INET, "127.0.0.1", NI_NAMEREQD) == "localhost",
               "127.0.0.1 is not named localhost");
  checks.check(nameOf(AF_INET6, "::1", NI_NAMEREQD) == "localhost", "::1 is not named localhost");

  auto *host = gethostbyname("localhost");
  checks.check(host && host->h_addrtype == AF_INET && host->h_length == 4 && host->h_addr_list[0] &&
                   !memcmp(host->h_addr_list[0], "\x7f\0\0\1", 4),
               "gethostbyname did not find localhost's IPv4 address");

  // getifaddrs reports the network service's interfaces; loopback is always there.
  ifaddrs *interfaces = nullptr;
  if (checks.check(getifaddrs(&interfaces) == 0, "getifaddrs failed")) {
    bool loopback = false;
    for (auto *each = interfaces; each; each = each->ifa_next) {
      if (each->ifa_addr && each->ifa_addr->sa_family == AF_INET && each->ifa_netmask &&
          (each->ifa_flags & (IFF_UP | IFF_LOOPBACK)) == (IFF_UP | IFF_LOOPBACK)) {
        auto address = reinterpret_cast<sockaddr_in *>(each->ifa_addr)->sin_addr.s_addr;
        auto mask = reinterpret_cast<sockaddr_in *>(each->ifa_netmask)->sin_addr.s_addr;
        loopback = loopback || ((address == htonl(INADDR_LOOPBACK)) && (mask == htonl(0xff000000)));
      }
    }
    freeifaddrs(interfaces);
    checks.check(loopback, "getifaddrs did not report loopback's 127.0.0.1/8");
  }

  // Interface names and indexes, which agree each way.
  auto index = if_nametoindex("loopback");
  char name[IF_NAMESIZE] = {};
  checks.check(index && if_indextoname(index, name) && !strcmp(name, "loopback"),
               "if_nametoindex and if_indextoname did not agree on loopback");
  checks.check(!if_nametoindex("no such interface") && errno == ENODEV,
               "if_nametoindex found an interface that does not exist");
  if (auto *listed = if_nameindex(); checks.check(listed, "if_nameindex failed")) {
    bool found = false;
    for (auto *each = listed; each->if_name; ++each) {
      found = found || ((each->if_index == index) && !strcmp(each->if_name, "loopback"));
    }
    if_freenameindex(listed);
    checks.check(found, "if_nameindex did not list loopback with its index");
  }
}

// Runs `body` against a connection to the network service, giving up after 15 seconds.
bool withNetwork(std::function<base::Async<bool>(rpc::Network::Client &)> body) {
  base::Executor executor;
  if (!executor.valid()) {
    return false;
  }

  auto result = false;
  auto run = [&]() -> base::Task {
    auto opened = co_await base::openService(executor, "network");
    if (opened.ok()) {
      base::Channel channel = opened.handles.service.take();
      base::rpc::Client transport(executor, std::move(channel), rpc::Network::kInterfaceId);
      rpc::Network::Client network(transport);
      transport.start();
      result = co_await body(network);
      transport.stop();
    }
    executor.stop();
  };
  auto watchdog = [&]() -> base::Task {
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::microseconds(15'000'000));
    (void)co_await base::Awaitable(executor, timer.handle());
    executor.stop();
  };

  executor.spawn(watchdog());
  executor.spawn(run());
  executor.run();
  executor.drain();
  return result;
}

// Waits for the configuration's DNS servers to satisfy `wanted`, and reports the first interface's
// settings key.
bool waitForServers(std::function<bool(capnp::List<::Network::DnsServer>::Reader)> wanted,
                    std::string *key = nullptr) {
  return withNetwork([&](rpc::Network::Client &network) -> base::Async<bool> {
    uint64_t since = 0;
    for (;;) {
      auto request = network.configurationRequest();
      request.setSince(since);
      auto response = co_await request.send();
      if (!response.ok()) {
        co_return false;
      }
      for (auto interface : response.results().getInterfaces()) {
        auto hardware = interface.getHardwareAddress();
        if (key && key->empty() && hardware.size() == 6) {
          char text[32];
          snprintf(text, sizeof(text), "interfaces.%02x:%02x:%02x:%02x:%02x:%02x", hardware[0],
                   hardware[1], hardware[2], hardware[3], hardware[4], hardware[5]);
          *key = text;
        }
      }
      if (wanted(response.results().getDnsServers())) {
        co_return true;
      }
      since = response.results().getGeneration();
    }
  });
}

void fixture(Checks &checks, uint16_t port) {
  std::string key;
  auto listed = waitForServers([](auto) { return true; }, &key);
  if (!checks.check(listed && !key.empty(), "no interface to name the fixture server on")) {
    return;
  }

  auto server = std::string(kHost) + ":" + std::to_string(port);
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.network", error);
  settings::Value::Array dns;
  dns.emplace_back(server);
  auto configured = store && store->set(key + ".dns", settings::Value(std::move(dns)), error) &&
                    store->save(error);
  if (!checks.check(configured, "the fixture server could not be set")) {
    return;
  }

  auto applied = waitForServers(
      [&](auto servers) { return servers.size() == 1 && servers[0].getPort() == port; });
  if (checks.check(applied, "the fixture server was not applied")) {
    std::vector<std::string> found;
    std::string canonical;
    checks.check(!lookup("host.test", AF_INET, found) && is(found, {"192.0.2.10"}),
                 "host.test's IPv4 address");
    checks.check(!lookup("HOST.Test.", AF_INET6, found) && is(found, {"2001:db8::10"}),
                 "host.test's IPv6 address, asked in capitals with a trailing dot");
    checks.check(!lookup("host.test", AF_UNSPEC, found) &&
                     is(found, {"192.0.2.10", "2001:db8::10"}),
                 "host.test's addresses, IPv4 first, with no global IPv6 address to prefer");
    checks.check(!lookup("alias.test", AF_INET, found, AI_CANONNAME, &canonical) &&
                     is(found, {"192.0.2.10"}) && canonical == "host.test",
                 "alias.test's target and canonical name");
    checks.check(!lookup("partial.test", AF_INET6, found) && is(found, {"2001:db8::10"}),
                 "an alias whose target was not in the answer");
    checks.check(!lookup("v4only.test", AF_UNSPEC, found) && is(found, {"192.0.2.11"}),
                 "a name with only an IPv4 address");
    checks.check(lookup("v4only.test", AF_INET6, found) == EAI_NONAME,
                 "a name with no IPv6 address was found in IPv6");
    checks.check(lookup("missing.test", AF_UNSPEC, found) == EAI_NONAME,
                 "a name that does not exist was found");
    checks.check(lookup("broken.test", AF_INET, found) == EAI_AGAIN,
                 "a failing server was not a temporary failure");
    checks.check(!lookup("many.test", AF_INET, found) && found.size() == 40,
                 "an answer larger than 512 bytes");

    // A long TTL is kept and a zero one is not.
    std::vector<std::string> again;
    checks.check(!lookup("counted.test", AF_INET, found) &&
                     !lookup("counted.test", AF_INET, again) && found == again,
                 "a cached answer was asked for again");
    checks.check(!lookup("uncached.test", AF_INET, found) &&
                     !lookup("uncached.test", AF_INET, again) && found != again,
                 "an answer with a TTL of zero was kept");

    checks.check(nameOf(AF_INET, "192.0.2.10", NI_NAMEREQD) == "host.test",
                 "192.0.2.10 is not named host.test");
    checks.check(nameOf(AF_INET6, "2001:db8::10", NI_NAMEREQD) == "host.test",
                 "2001:db8::10 is not named host.test");
    checks.check(nameOf(AF_INET, "192.0.2.99", 0) == "192.0.2.99",
                 "an address with no name was not written as an address");
    checks.check(nameOf(AF_INET, "192.0.2.99", NI_NAMEREQD).empty(),
                 "an address with no name was named");
  }

  checks.check(store->reset(key, error) && store->save(error),
               "the fixture server could not be reset");
  checks.check(
      waitForServers([&](auto servers) { return servers.size() && servers[0].getPort() == 53; }),
      "DHCP's DNS server did not return");
}

// What tools/run.py's HTTP fixture answers a GET with, or nothing if it could not be asked.
std::string fetch(const std::string &path) {
  auto port = base::commandLineOption("nethttp");
  auto descriptor = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in to{};
  to.sin_family = AF_INET;
  to.sin_port = htons(static_cast<uint16_t>(strtoul(port ? port->c_str() : "0", nullptr, 10)));
  inet_pton(AF_INET, kHost, &to.sin_addr);
  std::string answer;
  if ((descriptor >= 0) && !connect(descriptor, reinterpret_cast<sockaddr *>(&to), sizeof(to))) {
    auto request = "GET " + path + " HTTP/1.1\r\nHost: fixture\r\nConnection: close\r\n\r\n";
    if (send(descriptor, request.data(), request.size(), 0) ==
        static_cast<ssize_t>(request.size())) {
      char buffer[1024];
      for (ssize_t got = 0; (got = recv(descriptor, buffer, sizeof(buffer), 0)) > 0;) {
        answer.append(buffer, static_cast<size_t>(got));
      }
    }
  }
  if (descriptor >= 0) {
    close(descriptor);
  }
  auto body = answer.find("\r\n\r\n");
  return (answer.starts_with("HTTP/1.1 200") && (body != std::string::npos))
             ? answer.substr(body + 4)
             : std::string();
}

// This machine's name on the local network, once it has claimed one.
std::string localName() {
  std::string name;
  (void)withNetwork([&](rpc::Network::Client &network) -> base::Async<bool> {
    for (uint64_t since = 0; name.empty();) {
      auto request = network.configurationRequest();
      request.setSince(since);
      auto response = co_await request.send();
      if (!response.ok()) {
        co_return false;
      }
      name = response.results().getLocalName().cStr();
      since = response.results().getGeneration();
    }
    co_return true;
  });
  return name;
}

// Against the machine tools/neighbor.py puts on the guest's link.
void neighbor(Checks &checks) {
  auto name = localName();
  if (!checks.check(name.ends_with(".local"), "this machine has no name on the local network")) {
    return;
  }

  // Asked until it answers, since it first makes sure that no other machine has the name.
  std::string said;
  for (int tries = 0; said.empty() && (tries < 5); ++tries) {
    said = fetch("/neighbor/ask/a/" + name);
  }
  std::vector<std::string> own;
  checks.check(!lookup(name.c_str(), AF_INET, own) && (own.size() == 1) &&
                   (said == name + " a " + own[0] + "\n"),
               "another machine did not find this one by its name");
  checks.check(fetch("/neighbor/ask/a/nobody.local").empty(),
               "this machine answered for a name that is not its own");

  // A service of a program's is this machine's for as long as the program is connected.
  auto announced = withNetwork([&](rpc::Network::Client &network) -> base::Async<bool> {
    auto request = network.announceRequest();
    request.setType("_suite._tcp");
    request.setPort(7777);
    if (!(co_await request.send()).ok()) {
      co_return false;
    }
    std::string listed;
    for (int tries = 0; listed.empty() && (tries < 5); ++tries) {
      listed = fetch("/neighbor/ask/ptr/_suite._tcp.local");
    }
    auto bad = network.announceRequest();
    bad.setType("suite");
    bad.setPort(7777);
    co_return listed.find(" srv " + name + ":7777\n") != std::string::npos &&
        ((co_await bad.send()).status() == SystemCallError::kInvalid);
  });
  checks.check(announced, "a service was not announced");
  checks.check(fetch("/neighbor/ask/ptr/_suite._tcp.local").empty(),
               "a service outlived the program that announced it");

  // The other way: its name and its server.
  std::vector<std::string> found;
  checks.check(!lookup("Neighbor.local", AF_UNSPEC, found) && is(found, {kHost}),
               "another machine was not found by its name");
  auto listed = withNetwork([&](rpc::Network::Client &network) -> base::Async<bool> {
    for (uint64_t since = 0;;) {
      auto request = network.servicesRequest();
      request.setType("_smb._tcp");
      request.setSince(since);
      auto response = co_await request.send();
      if (!response.ok()) {
        co_return false;
      }
      since = response.results().getGeneration();
      for (auto service : response.results().getServices()) {
        if ((service.getName() == "The Neighbor") && (service.getHost() == "neighbor.local")) {
          co_return true;
        }
      }
    }
  });
  checks.check(listed, "another machine's service was not found");
}
} // namespace
} // namespace desktop::names_test

// Names on the local network, which need the machine tools/run.py puts beside this one. See
// services/network.md#local-names.
int useLocalNames() {
  using namespace desktop::names_test;
  Checks checks;
  if (desktop::base::commandLineOption("netneighbor")) {
    neighbor(checks);
  }
  return checks.failures;
}

int useNameResolution() {
  using namespace desktop::names_test;
  Checks checks;
  local(checks);

  // Only runs with a network attached, which is when tools/run.py starts the server and names its
  // port.
  auto port = desktop::base::commandLineOption("netdns");
  if (port && !port->empty()) {
    fixture(checks, static_cast<uint16_t>(strtoul(port->c_str(), nullptr, 10)));
  } else if (desktop::base::commandLineOption("nettest") == "required") {
    checks.check(false, "the run attached a network but named no DNS server");
  }
  return checks.failures;
}
