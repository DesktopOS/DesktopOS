/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <arpa/inet.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <errno.h>
#include <fstream>
#include <functional>
#include <ifaddrs.h>
#include <iterator>
#include <netdb.h>
#include <netinet/in.h>
#include <network.capnp.h>
#include <network.rpc.h>
#include <network/tunnel.h>
#include <open.rpc.h>
#include <poll.h>
#include <settings/registry.h>
#include <signal.h>
#include <spawn.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

// Tunnels: what is sent to a tunnel's routes goes to its provider and what the provider returns
// arrives, the machine's own subnets and a provider's own sockets stay out, the names in its
// domains are asked of its DNS server, and a tunnel ends with its provider. Checked through a copy
// of AccessProbe that provides one and reflects what it is given (probeTunnel), and through a
// tunnel the suite provides itself, for what a provider may not do. An installed provider is a copy
// of AccessProbe in /User/Apps, which the service has started and keeps running. See
// services/network.md#tunnels.
namespace desktop::tunnel_test {
namespace {
using namespace desktop::network;

// AccessProbe's exit codes; see apps/accessprobe/accessprobe.cpp.
constexpr int kAllowed = 0;
constexpr int kRefused = 13;
constexpr const char *kProbe = "/Desktop/Apps/AccessProbe";

// This machine's addresses in the tunnel, and networks behind it set aside for documentation, which
// are the internet's but for the tunnel's route.
constexpr const char *kOwn = "100.64.77.1";
constexpr const char *kOwn6 = "fd00:77::1";
constexpr const char *kPeer = "198.51.100.7";
constexpr const char *kPeer6 = "2001:db8:77::7";
constexpr const char *kRoutes = "198.51.100.0/24,2001:db8:77::/48";

// On the internet, with nothing there, and through no route of a tunnel that does not carry
// everything.
constexpr const char *kInternet = "192.0.2.1";

int failures = 0;

bool check(bool okay, const std::string &what) {
  if (!okay) {
    desktop::base::logError("Tunnels: %s (errno %d).", what.c_str(), errno);
    ++failures;
  }
  return okay;
}

struct Endpoint {
  sockaddr_storage storage{};
  socklen_t length = 0;
  sockaddr *address() { return reinterpret_cast<sockaddr *>(&storage); }
};

Endpoint endpoint(const std::string &address, uint16_t port) {
  Endpoint made;
  if (address.find(':') != std::string::npos) {
    auto &ipv6 = reinterpret_cast<sockaddr_in6 &>(made.storage);
    ipv6.sin6_family = AF_INET6;
    ipv6.sin6_port = htons(port);
    (void)inet_pton(AF_INET6, address.c_str(), &ipv6.sin6_addr);
    made.length = sizeof(ipv6);
  } else {
    auto &ipv4 = reinterpret_cast<sockaddr_in &>(made.storage);
    ipv4.sin_family = AF_INET;
    ipv4.sin_port = htons(port);
    (void)inet_pton(AF_INET, address.c_str(), &ipv4.sin_addr);
    made.length = sizeof(ipv4);
  }
  return made;
}

std::string hostOf(const Endpoint &from) {
  char text[INET6_ADDRSTRLEN] = "";
  if (from.storage.ss_family == AF_INET6) {
    inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6 &>(from.storage).sin6_addr, text,
              sizeof(text));
  } else {
    inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in &>(from.storage).sin_addr, text,
              sizeof(text));
  }
  return text;
}

uint16_t portOf(const Endpoint &from) {
  return ntohs(from.storage.ss_family == AF_INET6
                   ? reinterpret_cast<const sockaddr_in6 &>(from.storage).sin6_port
                   : reinterpret_cast<const sockaddr_in &>(from.storage).sin_port);
}

// A socket bound to `address`, at a port the service chose, which `port` is given.
int bound(const char *address, int type, uint16_t &port) {
  auto local = endpoint(address, 0);
  int descriptor = socket(local.storage.ss_family, type, 0);
  if ((descriptor < 0) || bind(descriptor, local.address(), local.length) ||
      getsockname(descriptor, local.address(), &local.length)) {
    if (descriptor >= 0) {
      close(descriptor);
    }
    return -1;
  }
  port = portOf(local);
  return descriptor;
}

// The address this program's datagrams to `address` leave from, or empty if nothing reaches it.
std::string sourceFor(const char *address) {
  auto remote = endpoint(address, 9);
  int descriptor = socket(remote.storage.ss_family, SOCK_DGRAM, 0);
  std::string source;
  if ((descriptor >= 0) && !connect(descriptor, remote.address(), remote.length) &&
      !getsockname(descriptor, remote.address(), &remote.length)) {
    source = hostOf(remote);
  }
  close(descriptor);
  return source;
}

bool readable(int descriptor, int milliseconds) {
  pollfd waiting{descriptor, POLLIN, 0};
  return poll(&waiting, 1, milliseconds) == 1;
}

// The names and addresses getifaddrs() gives for one interface.
std::vector<std::string> addressesOf(const std::string &interface) {
  std::vector<std::string> found;
  ifaddrs *list = nullptr;
  if (getifaddrs(&list)) {
    return found;
  }
  for (auto *each = list; each; each = each->ifa_next) {
    if (interface == each->ifa_name) {
      Endpoint held;
      memcpy(&held.storage, each->ifa_addr,
             each->ifa_addr->sa_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in));
      found.push_back(hostOf(held));
    }
  }
  freeifaddrs(list);
  return found;
}

// An IPv4 address of a device interface, or empty with none attached.
std::string deviceAddress() {
  ifaddrs *list = nullptr;
  std::string found;
  if (getifaddrs(&list)) {
    return found;
  }
  for (auto *each = list; each && found.empty(); each = each->ifa_next) {
    if (!strncmp(each->ifa_name, "ethernet/", 9) && (each->ifa_addr->sa_family == AF_INET)) {
      Endpoint held;
      memcpy(&held.storage, each->ifa_addr, sizeof(sockaddr_in));
      found = hostOf(held);
    }
  }
  freeifaddrs(list);
  return found;
}

// AccessProbe providing a tunnel, until this is destroyed or it is killed.
class Reflector {
public:
  Reflector(const std::string &addresses, const std::string &routes) {
    int to[2] = {-1, -1};
    int from[2] = {-1, -1};
    if (pipe(to) || pipe(from)) {
      return;
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, to[0], 0);
    posix_spawn_file_actions_adddup2(&actions, from[1], 1);
    for (int each : {to[0], to[1], from[0], from[1]}) {
      posix_spawn_file_actions_addclose(&actions, each);
    }
    std::string arguments[] = {kProbe, "tunnel", addresses, routes};
    char *argv[] = {arguments[0].data(), arguments[1].data(), arguments[2].data(),
                    arguments[3].data(), nullptr};
    char *environment[] = {nullptr};
    if (posix_spawn(&child_, kProbe, &actions, nullptr, argv, environment)) {
      child_ = -1;
    }
    posix_spawn_file_actions_destroy(&actions);
    close(to[0]);
    close(from[1]);
    input_ = to[1];
    output_ = from[0];
    name_ = line();
  }

  ~Reflector() { (void)end(); }

  const std::string &name() const { return name_; }

  // The answer to a command; see probeTunnel.
  std::string ask(const std::string &command) {
    auto text = command + "\n";
    if (write(input_, text.data(), text.size()) != static_cast<ssize_t>(text.size())) {
      return "gone";
    }
    return line();
  }

  void kill() { (void)::kill(child_, SIGKILL); }

  // Its exit code, or -1 if it was killed.
  int end() {
    if (child_ < 0) {
      return -1;
    }
    close(input_);
    close(output_);
    int status = 0;
    auto waited = waitpid(std::exchange(child_, -1), &status, 0);
    return (waited > 0) && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
  }

private:
  std::string line() {
    std::string text;
    char next = 0;
    while (readable(output_, 10'000) && (read(output_, &next, 1) == 1) && (next != '\n')) {
      text += next;
    }
    return text;
  }

  pid_t child_ = -1;
  int input_ = -1;
  int output_ = -1;
  std::string name_;
};

// Runs the program `arguments` starts with, returning its exit code.
int run(std::vector<std::string> arguments) {
  std::vector<char *> argv;
  for (auto &argument : arguments) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);
  char *environment[] = {nullptr};
  pid_t child = -1;
  int status = 0;
  if (posix_spawn(&child, argv[0], nullptr, nullptr, argv.data(), environment) ||
      (waitpid(child, &status, 0) != child) || !WIFEXITED(status)) {
    return -1;
  }
  return WEXITSTATUS(status);
}

// Runs AccessProbe with `uses` alone, returning its exit code.
int probe(const char *uses, std::vector<std::string> arguments) {
  arguments.insert(arguments.begin(), {kProbe, "launch", "--uses", uses});
  return run(std::move(arguments));
}

// Sends more than the rings and windows hold each way over one connection through the tunnel, at
// the same time, and checks every byte.
void stream(const char *own, const char *peer) {
  constexpr size_t kTotal = 4 * 1024 * 1024;
  auto byteAt = [](size_t index, uint8_t salt) {
    return static_cast<uint8_t>((index * 31) ^ (index >> 11) ^ salt);
  };

  uint16_t port = 0;
  int listener = bound(own, SOCK_STREAM, port);
  if (!check((listener >= 0) && !listen(listener, 1),
             std::string("listening at ") + own + " failed")) {
    return;
  }
  auto remote = endpoint(peer, port);
  int client = socket(remote.storage.ss_family, SOCK_STREAM, 0);
  Endpoint from;
  from.length = sizeof(from.storage);
  int server = -1;
  if (check((client >= 0) && !connect(client, remote.address(), remote.length),
            std::string("connecting to ") + peer + " failed") &&
      check(readable(listener, 10'000), "a connection through the tunnel did not arrive")) {
    server = accept(listener, from.address(), &from.length);
  }
  if (check(server >= 0, "accepting a connection through the tunnel failed")) {
    check(hostOf(from) == peer, "a connection arrived from " + hostOf(from));

    auto sends = [&](int descriptor, uint8_t salt) {
      std::vector<uint8_t> piece(48 * 1024);
      for (size_t sent = 0; sent < kTotal;) {
        auto count = std::min(piece.size(), kTotal - sent);
        for (size_t index = 0; index < count; ++index) {
          piece[index] = byteAt(sent + index, salt);
        }
        for (size_t offset = 0; offset < count;) {
          auto wrote = write(descriptor, piece.data() + offset, count - offset);
          if (wrote <= 0) {
            return;
          }
          offset += static_cast<size_t>(wrote);
        }
        sent += count;
      }
      (void)shutdown(descriptor, SHUT_WR);
    };
    auto receives = [&](int descriptor, uint8_t salt, bool &good) {
      std::vector<uint8_t> piece(48 * 1024);
      size_t received = 0;
      good = true;
      while (readable(descriptor, 20'000)) {
        auto count = read(descriptor, piece.data(), piece.size());
        if (count <= 0) {
          break;
        }
        for (ssize_t index = 0; index < count; ++index) {
          good = good && (piece[static_cast<size_t>(index)] ==
                          byteAt(received + static_cast<size_t>(index), salt));
        }
        received += static_cast<size_t>(count);
      }
      good = good && (received == kTotal);
    };
    auto there = false;
    auto back = false;
    std::thread threads[] = {
        std::thread([&] { sends(client, 1); }),
        std::thread([&] { sends(server, 2); }),
        std::thread([&] { receives(server, 1, there); }),
        std::thread([&] { receives(client, 2, back); }),
    };
    for (auto &thread : threads) {
      thread.join();
    }
    check(there && back, std::string("a stream through the tunnel to ") + peer + " was damaged");
  }
  for (int each : {listener, client, server}) {
    if (each >= 0) {
      close(each);
    }
  }
}

void datagram(const char *own, const char *peer) {
  uint16_t port = 0;
  int receiver = bound(own, SOCK_DGRAM, port);
  auto remote = endpoint(peer, port);
  int sender = socket(remote.storage.ss_family, SOCK_DGRAM, 0);
  // More than one packet of the tunnel's, so it is fragmented and put together again.
  std::vector<uint8_t> message(3000);
  for (size_t index = 0; index < message.size(); ++index) {
    message[index] = static_cast<uint8_t>(index * 7);
  }
  std::vector<uint8_t> received(4000);
  Endpoint from;
  from.length = sizeof(from.storage);
  check((receiver >= 0) && (sender >= 0) &&
            (sendto(sender, message.data(), message.size(), 0, remote.address(), remote.length) ==
             static_cast<ssize_t>(message.size())),
        std::string("sending a datagram to ") + peer + " failed");
  if (check(readable(receiver, 5'000), "a datagram through the tunnel did not arrive")) {
    auto count =
        recvfrom(receiver, received.data(), received.size(), 0, from.address(), &from.length);
    received.resize(static_cast<size_t>(std::max<ssize_t>(count, 0)));
    check((received == message) && (hostOf(from) == peer), "a datagram arrived changed");
  }
  close(receiver);
  close(sender);
}

// A blocking connection to the network service.
struct Service {
  base::rpc::Client transport;
  rpc::Network::Client client;

  Service()
      : transport(base::openService("network").handles.service.take(), rpc::Network::kInterfaceId),
        client(transport) {}
};

void echo(const char *peer) {
  Service service;
  auto request = service.client.echoRequest();
  auto destination = request.initDestination();
  auto ipv6 = strchr(peer, ':') != nullptr;
  auto bytes = ipv6 ? destination.initIpv6(16) : destination.initIpv4(4);
  (void)inet_pton(ipv6 ? AF_INET6 : AF_INET, peer, bytes.begin());
  request.setTimeoutMilliseconds(5'000);
  auto answer = request.send().wait();
  check(answer.ok(), std::string("an echo through the tunnel to ") + peer + " was not answered");
}

// Everything through one tunnel another program provides.
void carried() {
  auto addresses = std::string(kOwn) + "," + kOwn6;
  Reflector tunnel(addresses, kRoutes);
  if (!check(tunnel.name().starts_with("tunnel/"),
             "the provider did not start: " + tunnel.name())) {
    return;
  }
  auto listed = addressesOf(tunnel.name());
  check((listed.size() == 2) && std::count(listed.begin(), listed.end(), kOwn) &&
            std::count(listed.begin(), listed.end(), kOwn6),
        "the tunnel's addresses are not the ones it was given");

  check(sourceFor(kPeer) == kOwn, "traffic to the tunnel's IPv4 route leaves elsewhere");
  check(sourceFor(kPeer6) == kOwn6, "traffic to the tunnel's IPv6 route leaves elsewhere");
  check(sourceFor(kInternet) != kOwn, "traffic to the internet leaves through the tunnel");
  check(sourceFor(kOwn) == kOwn, "this machine does not reach itself at the tunnel's address");

  for (auto [own, peer] : {std::pair(kOwn, kPeer), std::pair(kOwn6, kPeer6)}) {
    echo(peer);
    datagram(own, peer);
    stream(own, peer);
  }

  // What its specific routes hold is the local network, and nothing else changes.
  check(probe("network:local", {"reach", kPeer, "9"}) == kAllowed,
        "network:local does not reach the tunnel's network");
  check(probe("network:internet", {"reach", kPeer, "9"}) == kRefused,
        "network:internet reaches the tunnel's network");
  check(probe("network:local", {"reach", kInternet, "9"}) == kRefused,
        "network:local reaches the internet beside a tunnel");

  // The provider's own sockets stay out of it, and what they reach is judged as if it were not
  // there.
  check(tunnel.ask(std::string("source ") + kPeer) != kOwn,
        "the provider's datagrams to its own route go into the tunnel");
  check(tunnel.ask(std::string("source ") + kOwn) == kOwn,
        "the provider does not reach this machine at the tunnel's address");

  // Carrying everything, the subnet the machine is on still comes first, and the internet is still
  // the internet.
  auto device = deviceAddress();
  check(tunnel.ask("routes 0.0.0.0/0,10.0.0.0/8,10.0.2.2,::/0") == "0", "new routes were refused");
  check(sourceFor(kInternet) == kOwn, "a tunnel for everything does not carry the internet");
  check(probe("network:local", {"reach", kInternet, "9"}) == kRefused,
        "network:local reaches the internet through a tunnel for everything");
  check(probe("network:internet", {"reach", kInternet, "9"}) == kAllowed,
        "network:internet does not reach the internet through a tunnel for everything");
  if (!device.empty()) {
    check(sourceFor("10.0.2.2") == device, "a tunnel's route took over the machine's own subnet");
    check(sourceFor("10.9.9.9") == kOwn, "a route beyond the machine's own subnet is not used");
    check(tunnel.ask(std::string("source ") + kInternet) == device,
          "the provider's datagrams to the internet go into the tunnel");
  }
  check(tunnel.ask(std::string("routes ") + kRoutes) == "0", "the first routes were refused");
  check(sourceFor(kInternet) != kOwn, "a withdrawn route is still used");

  // A connection open when the provider dies ends, and the interface goes with it.
  uint16_t port = 0;
  int listener = bound(kOwn, SOCK_STREAM, port);
  int client = socket(AF_INET, SOCK_STREAM, 0);
  auto remote = endpoint(kPeer, port);
  if (check((listener >= 0) && !listen(listener, 1) && (client >= 0) &&
                !connect(client, remote.address(), remote.length),
            "connecting before the provider ended failed")) {
    auto name = tunnel.name();
    tunnel.kill();
    char byte = 0;
    check(readable(client, 10'000) && (read(client, &byte, 1) < 0),
          "a connection outlived the tunnel it was through");
    (void)tunnel.end();
    check(addressesOf(name).empty(), "a tunnel outlived its provider");
    check(sourceFor(kPeer) != kOwn, "a route outlived its tunnel");
  }
  close(listener);
  close(client);
}

bool waitUntil(int seconds, const std::function<bool()> &happened) {
  for (int tries = 0; tries < seconds * 20; ++tries) {
    if (happened()) {
      return true;
    }
    usleep(50'000);
  }
  return happened();
}

// The first address getaddrinfo finds for `name`, or its error as a number.
std::string lookUp(const char *name, std::string *canonical = nullptr, int family = AF_INET) {
  addrinfo hints{};
  hints.ai_family = family;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_CANONNAME;
  addrinfo *found = nullptr;
  if (auto error = getaddrinfo(name, nullptr, &hints, &found)) {
    return std::to_string(error);
  }
  Endpoint first;
  memcpy(&first.storage, found->ai_addr, found->ai_addrlen);
  if (canonical && found->ai_canonname) {
    *canonical = found->ai_canonname;
  }
  freeaddrinfo(found);
  return hostOf(first);
}

// getnameinfo's name for an IPv4 address, or empty.
std::string nameOf(const char *address) {
  auto from = endpoint(address, 0);
  char host[NI_MAXHOST] = "";
  return getnameinfo(from.address(), from.length, host, sizeof(host), nullptr, 0, NI_NAMEREQD)
             ? std::string()
             : host;
}

// Whom names are asked of beside a tunnel with a DNS server, which AccessProbe is (answerQuery).
void named() {
  constexpr const char *kServer = "198.51.100.53";
  const auto kMissing = std::to_string(EAI_NONAME);
  Reflector tunnel(std::string(kOwn) + "," + kOwn6, kRoutes);
  if (!check(tunnel.name().starts_with("tunnel/"),
             "the provider did not start: " + tunnel.name())) {
    return;
  }
  auto asked = [&](const std::string &name) {
    return ("," + tunnel.ask("asked") + ",").find("," + name + ",") != std::string::npos;
  };
  auto resolvers = [] {
    std::ifstream in("/etc/resolv.conf");
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };

  // Answering for its own domains.
  auto scoped =
      std::string("names ") + kServer + " tunnel.test,100.51.198.in-addr.arpa tunnel.test";
  if (!check(tunnel.ask(scoped) == "0", "a tunnel's DNS server was refused")) {
    return;
  }
  std::string canonical;
  check(lookUp("Host.Tunnel.test.") == kPeer, "a name in the tunnel's domain was not found");
  check((lookUp("host", &canonical) == kPeer) && (canonical == "host.tunnel.test"),
        "a short name was not found in the tunnel's search domain");
  check(nameOf(kPeer) == "host.tunnel.test", "an address in the tunnel has no name");
  check(!run({"/User/Apps/GoFixture/GoFixture", "lookup", "host.tunnel.test"}),
        "a Go program did not find a name in the tunnel's domain");
  check(lookUp("absent.tunnel.test") == kMissing,
        "a name the tunnel's server does not have was found");
  check(asked("absent.tunnel.test"), "the tunnel's server was not asked about a name of its own");
  (void)lookUp("elsewhere.invalid");
  (void)lookUp("host.nottunnel.test");
  check(!asked("elsewhere.invalid") && !asked("host.nottunnel.test"),
        "the tunnel's server was asked about a name that is not its own");
  auto written = resolvers();
  check((written.find(kServer) == std::string::npos) &&
            (written.find("search") == std::string::npos),
        "resolv.conf gives the tunnel's server for every name");

  // A program that reaches the tunnel's network may ask about its names, and no others.
  check(probe("network:local", {"lookup", "host.tunnel.test"}) == kAllowed,
        "network:local may not look up a name in a tunnel");
  check(probe("network:local", {"lookup", "host"}) == kAllowed,
        "network:local may not look up a short name in a tunnel");
  check(probe("network:local", {"lookup", "elsewhere.invalid"}) == kRefused,
        "network:local may look up a name outside a tunnel");
  check(probe("network", {"lookup", "host.tunnel.test"}) == kRefused,
        "a program that reaches no network may look up a name in a tunnel");

  // The provider's own lookups go where they would without it.
  check(tunnel.ask(scoped) == "0", "a tunnel's DNS server was refused a second time");
  check((tunnel.ask("lookup host.tunnel.test") != "0") && !asked("host.tunnel.test"),
        "the provider asked its own DNS server");

  // Answering for everything.
  check(tunnel.ask(std::string("names ") + kServer + " - tunnel.test") == "0",
        "a DNS server for every name was refused");
  check((lookUp("elsewhere.invalid") == kMissing) && asked("elsewhere.invalid"),
        "a tunnel's server for every name was not asked");
  check(lookUp("host") == kPeer, "a short name was not found by a server for every name");
  check((lookUp("host", nullptr, AF_INET6) == kMissing) && !asked("host"),
        "a short name with no IPv6 address in the search domain was looked up outside it");
  written = resolvers();
  check((written.find(std::string("nameserver ") + kServer + "\n") != std::string::npos) &&
            (written.find("search tunnel.test\n") != std::string::npos),
        "resolv.conf does not give the tunnel's server for every name");
  check(probe("network:local", {"lookup", "host.tunnel.test"}) == kRefused,
        "network:local may look up any name through a tunnel");

  // Gone with the tunnel, what was answered too.
  (void)tunnel.end();
  check(waitUntil(5, [] { return sourceFor(kPeer) != kOwn; }) &&
            (lookUp("host.tunnel.test") != kPeer),
        "a name outlived its tunnel");
}

Address parse(const char *text) {
  Address address;
  address.ipv6 = strchr(text, ':') != nullptr;
  (void)inet_pton(address.ipv6 ? AF_INET6 : AF_INET, text, address.bytes.data());
  return address;
}

void refusals() {
  check(probe("network:local,network:internet", {"tunnel", kOwn, kRoutes}) == kRefused,
        "a program without network:tunnel provided one");

  TunnelProvider tunnel;
  if (!check(!tunnel.open(), "the suite could not open a tunnel")) {
    return;
  }
  auto configured = [&](uint32_t mtu, std::vector<const char *> addresses,
                        std::vector<Prefix> routes) {
    TunnelConfiguration configuration{mtu, {}, std::move(routes)};
    for (auto address : addresses) {
      configuration.addresses.push_back(parse(address));
    }
    return tunnel.configure(configuration);
  };
  check(configured(1000, {kOwn}, {}) == EINVAL, "an MTU too small for IPv6 was taken");
  check(configured(70000, {kOwn}, {}) == EINVAL, "an MTU larger than a packet was taken");
  for (auto address : {"127.0.0.5", "0.0.0.0", "224.0.0.1", "255.255.255.255", "::1", "fe80::5"}) {
    check(configured(1280, {address}, {}) == EINVAL,
          std::string("a tunnel was given the address ") + address);
  }
  check(configured(1280, {kOwn, "100.64.77.2"}, {}) == EINVAL, "a tunnel has two IPv4 addresses");
  check(configured(1280, {kOwn}, {{parse(kPeer6), 48}}) == EINVAL,
        "a tunnel has routes of a family it has no address of");
  check(configured(1280, {kOwn}, {{parse(kPeer), 33}}) == EINVAL, "a prefix of 33 bits was taken");
  if (auto device = deviceAddress(); !device.empty()) {
    check(configured(1280, {device.c_str()}, {}) == EADDRINUSE,
          "a tunnel was given another interface's address");
  }
  std::vector<Prefix> many;
  for (int index = 0; index < 600; ++index) {
    auto address = parse("198.18.0.0");
    address.bytes[2] = static_cast<uint8_t>(index >> 8);
    address.bytes[3] = static_cast<uint8_t>(index);
    many.push_back({address, 32});
  }
  check(configured(1280, {kOwn}, many) == ENOSPC, "more routes than the service lists were taken");

  TunnelConfiguration names{1280, {parse(kOwn)}, {}};
  names.dnsDomains = {"tunnel.test"};
  check(tunnel.configure(names) == EINVAL, "domains without a DNS server were taken");
  names.dnsServers = {parse("127.0.0.1")};
  check(tunnel.configure(names) == EINVAL, "a DNS server on loopback was taken");
  names.dnsServers = {parse(kPeer)};
  for (auto domain : {"", ".", "two..dots", "a space"}) {
    names.dnsDomains = {domain};
    check(tunnel.configure(names) == EINVAL, std::string("a domain was taken: ") + domain);
  }
  names.dnsDomains.clear();
  for (int index = 0; index < 300; ++index) {
    names.dnsDomains.push_back(std::to_string(index) + ".test");
  }
  check(tunnel.configure(names) == ENOSPC, "more domains than the service lists were taken");
  names.dnsDomains.clear();
  names.addresses.clear();
  check(tunnel.configure(names) == EINVAL, "a tunnel without an address has a DNS server");
  check(tunnel.name().empty(), "a refused configuration made an interface");

  // Given no address, the interface goes, and comes back with one.
  check(!configured(1280, {kOwn}, {}) && !addressesOf(tunnel.name()).empty(),
        "a tunnel without routes was refused");
  auto name = tunnel.name();
  check(!configured(1280, {}, {}) && tunnel.name().empty() && addressesOf(name).empty(),
        "a tunnel without addresses kept its interface");
  check(!configured(1280, {kOwn6}, {}) && (addressesOf(tunnel.name()).size() == 1),
        "a tunnel's interface did not come back");

  // Closed while a thread waits for a packet, which it then stops doing.
  name = tunnel.name();
  std::vector<uint8_t> taken(2000);
  size_t length = 0;
  while (!tunnel.receive(taken, length, base::Deadline{})) {
  }
  check(tunnel.receive(taken, length, base::Deadline{}) == ETIMEDOUT,
        "a receive without waiting took a packet from an empty ring");
  auto ended = 0;
  std::thread waiting([&] {
    do {
      ended = tunnel.receive(taken, length, base::deadlineAfter(std::chrono::seconds(10)));
    } while (!ended);
  });
  usleep(20'000);
  tunnel.close();
  waiting.join();
  check((ended == ENETDOWN) && tunnel.name().empty(),
        "closing a tunnel did not end a wait for its packets");
  check(addressesOf(name).empty(), "a closed tunnel kept its interface");
}

uint16_t sum(const std::vector<uint8_t> &bytes, size_t start, size_t length) {
  uint32_t total = 0;
  for (size_t index = 0; index < length; index += 2) {
    total += static_cast<uint32_t>(bytes[start + index] << 8) | bytes[start + index + 1];
  }
  while (total >> 16) {
    total = (total & 0xffff) + (total >> 16);
  }
  return static_cast<uint16_t>(~total);
}

// An IPv4 datagram carrying "packet", with no UDP checksum, which IPv4 allows.
std::vector<uint8_t> packet(const char *source, const char *destination, uint16_t port) {
  std::vector<uint8_t> bytes(34);
  bytes[0] = 0x45;
  bytes[3] = static_cast<uint8_t>(bytes.size());
  bytes[8] = 64;
  bytes[9] = IPPROTO_UDP;
  (void)inet_pton(AF_INET, source, &bytes[12]);
  (void)inet_pton(AF_INET, destination, &bytes[16]);
  auto checksum = sum(bytes, 0, 20);
  bytes[10] = static_cast<uint8_t>(checksum >> 8);
  bytes[11] = static_cast<uint8_t>(checksum);
  bytes[21] = 9;
  bytes[22] = static_cast<uint8_t>(port >> 8);
  bytes[23] = static_cast<uint8_t>(port);
  bytes[25] = 14;
  memcpy(&bytes[28], "packet", 6);
  return bytes;
}

// What a provider may say came through its tunnel: only packets for the tunnel's address, from
// where its routes lead.
void injected() {
  TunnelProvider tunnel;
  if (!check(!tunnel.open() && !tunnel.configure({1280, {parse(kOwn)}, {{parse(kPeer), 24}}}),
             "the suite could not provide a tunnel")) {
    return;
  }

  // On every address, so a packet for another of the machine's would be heard.
  uint16_t port = 0;
  int receiver = bound("0.0.0.0", SOCK_DGRAM, port);
  check(receiver >= 0, "binding a socket to hear the tunnel failed");
  auto hears = [&](const std::vector<uint8_t> &bytes, int milliseconds) {
    char buffer[16];
    check(!tunnel.send(bytes), "giving the service a packet failed");
    return readable(receiver, milliseconds) && (recv(receiver, buffer, sizeof(buffer), 0) == 6) &&
           !memcmp(buffer, "packet", 6);
  };

  check(hears(packet(kPeer, kOwn, port), 5'000), "a packet through the tunnel was not heard");
  struct {
    std::vector<uint8_t> bytes;
    const char *what;
  } refused[] = {
      {packet(kInternet, kOwn, port), "from beyond its routes"},
      {packet("127.0.0.1", kOwn, port), "from loopback"},
      {packet(kOwn, kOwn, port), "from this machine"},
      {packet(kPeer, "127.0.0.1", port), "for loopback"},
      {packet(kPeer, "255.255.255.255", port), "for everyone"},
      {packet(kPeer, "100.64.77.2", port), "for another address"},
      {{0x45}, "cut short"},
      {{0x15, 0, 0, 0}, "of no IP version"},
  };
  for (const auto &each : refused) {
    check(!hears(each.bytes, 200), std::string("a packet ") + each.what + " was heard");
  }
  if (auto device = deviceAddress(); !device.empty()) {
    check(!hears(packet(kPeer, device.c_str(), port), 200),
          "a packet for another interface's address was heard");
    check(!tunnel.configure({1280, {parse(kOwn)}, {{parse("0.0.0.0"), 0}}}),
          "a route for everything was refused");
    check(!hears(packet("10.0.2.2", kOwn, port), 200),
          "a packet from the machine's own subnet was heard through a tunnel");
    check(hears(packet(kInternet, kOwn, port), 5'000),
          "a packet from the internet was not heard through a tunnel for everything");
  }

  // Packets the provider does not take fill the ring, and the service goes on. Others may be among
  // them, such as the answer to a packet for a port nothing is bound to.
  auto remote = endpoint("198.51.100.8", 9);
  int sender = bound(kOwn, SOCK_DGRAM, port);
  std::vector<uint8_t> message(1200, 0x5a);
  for (int index = 0; index < 2000; ++index) {
    (void)sendto(sender, message.data(), message.size(), 0, remote.address(), remote.length);
  }
  check(!hears(packet(kPeer, kOwn, 1), 0), "a packet for another port was heard");
  size_t length = 0;
  std::vector<uint8_t> taken(2000);
  auto count = 0;
  while (!tunnel.receive(taken, length, base::deadlineAfter(std::chrono::milliseconds(200)))) {
    constexpr uint8_t kTo[] = {198, 51, 100, 8};
    if (!memcmp(&taken[16], kTo, sizeof(kTo))) {
      check((length == 1228) && std::equal(message.begin(), message.end(), taken.begin() + 28),
            "a packet came out of the ring damaged");
      ++count;
    }
  }
  check((count > 500) && (count < 2000), std::to_string(count) + " packets were kept");
  close(sender);
  close(receiver);
}

// A provider that writes nonsense into its pages breaks only its own tunnel.
void malformed() {
  Service service;
  auto opened = service.client.tunnelRequest().send().wait();
  if (!check(opened.ok(), "opening a tunnel by hand failed")) {
    return;
  }
  auto pages = opened.handles.pages.take();
  auto event = opened.handles.event.take();
  auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kTunnelPagesSize);
  auto *base = reinterpret_cast<uint8_t *>(
      mapping.map(pages, kTunnelPagesSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                  0, mapping.start()));
  auto *header = reinterpret_cast<TunnelHeader *>(base);
  auto *incoming = base + kTunnelHeaderSize + kTunnelRingSize;

  uint32_t state = 12345;
  auto next = [&] { return state = state * 1664525 + 1013904223; };
  for (int round = 0; round < 200; ++round) {
    for (uint32_t offset = 0; offset < 4096; offset += 4) {
      auto value = (round & 1) ? next() : (next() >> 16) & 0xff;
      memcpy(incoming + ((next() >> 8) & (kTunnelRingSize - 4)), &value, 4);
    }
    header->incomingHead = next();
    header->outgoingTail = next();
    header->outgoingHead = next();
    header->incomingTail = next();
    header->incomingWanted = next();
    (void)event.signalPeer(0, kTunnelPackets | kTunnelRoom);
    if (!(round % 20)) {
      usleep(1000);
    }
  }

  // The service still answers, and still has the tunnel.
  Service after;
  auto request = after.client.configurationRequest();
  check(request.send().wait().ok(), "the service did not survive a malformed ring");
  uint32_t bits = 0;
  check((base::objectSignals(event.handle(), &bits) == SystemCallError::kSuccess) &&
            !(bits & kSignalPeerClosed),
        "a malformed ring ended the service");
}

// Whether a datagram into the tunnel at kOwn comes back soon.
bool reflects() {
  uint16_t port = 0;
  int receiver = bound(kOwn, SOCK_DGRAM, port);
  if (receiver < 0) {
    return false;
  }
  auto remote = endpoint(kPeer, port);
  int sender = socket(AF_INET, SOCK_DGRAM, 0);
  auto arrived = (sendto(sender, "packet", 6, 0, remote.address(), remote.length) == 6) &&
                 readable(receiver, 500);
  close(sender);
  close(receiver);
  return arrived;
}

// How the provider whose program is `path` is doing, and where it asks a person to sign in, in
// words; empty for one the settings do not name.
std::string provided(const std::string &path) {
  Service service;
  auto request = service.client.providersRequest();
  auto answer = request.send().wait();
  if (!answer.ok()) {
    return "refused";
  }
  for (auto provider : answer.results().getProviders()) {
    if (path == provider.getPath().cStr()) {
      auto state = provider.getState();
      return std::string((state == ::Network::ProviderState::RUNNING)   ? "running"
                         : (state == ::Network::ProviderState::MISSING) ? "missing"
                                                                        : "other") +
             (provider.getConnected() ? " connected " : " ") + provider.getSignIn().cStr();
    }
  }
  return "";
}

// An installed provider: started once the settings name it, with what its manifest says and what
// was approved of it, started again when it fails, and ended once they do not.
void installed() {
  const std::string approvals = "/User/State/Policy/Approvals.json";
  const std::string bundle = "/User/Apps/TunnelProbe";
  const std::string program = bundle + "/TunnelProbe";
  const std::string manifest = bundle + "/Manifest.json";
  const std::string absent = "/User/Apps/AbsentProbe/AbsentProbe";
  auto contents = [](const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  auto write = [](const std::string &path, const std::string &bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return bool(out.flush());
  };

  auto image = contents(kProbe);
  auto kept = contents(approvals);
  (void)mkdir("/User/Apps", 0755);
  (void)mkdir(bundle.c_str(), 0755);
  (void)mkdir("/User/State/Policy", 0700);
  // Approved, so its first start shows no review sheet.
  auto ready =
      !image.empty() && write(program, image) && !chmod(program.c_str(), 0755) &&
      write(manifest, R"({"program": "TunnelProbe", "uses": ["network:tunnel"],
                                   "tunnel": {"arguments": ["provide", ")" +
                          std::string(kOwn) + "," + kOwn6 + R"(", ")" + kRoutes + R"("]}})") &&
      write(approvals, R"({"applications": {")" + program +
                           R"(": {"approved": [{"uses": "network:tunnel"}],
                                           "declined": []}}})");

  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.network", error);
  auto turn = [&](bool on) {
    settings::Value::Array named;
    named.emplace_back(program);
    named.emplace_back(absent);
    return store &&
           (on ? store->set("tunnels", settings::Value(std::move(named)), error)
               : store->reset("tunnels", error)) &&
           store->save(error);
  };
  if (check(ready, "the provider could not be installed") &&
      check(turn(true), "the provider could not be turned on")) {
    if (check(waitUntil(20, reflects), "a provider turned on did not start")) {
      check(provided(program) == "running connected https://tunnel.test/sign-in",
            "a running provider was reported as \"" + provided(program) + "\"");
      check(waitUntil(5, [&] { return provided(absent) == "missing "; }),
            "a provider that is not installed was reported as \"" + provided(absent) + "\"");
      // It fails, and only another can reflect what follows.
      auto remote = endpoint(kPeer, 9);
      int sender = socket(AF_INET, SOCK_DGRAM, 0);
      check(sendto(sender, "fail", 4, 0, remote.address(), remote.length) == 4,
            "the provider could not be told to fail");
      close(sender);
      check(waitUntil(5, [] { return sourceFor(kPeer) != kOwn; }), "the provider did not fail");
      check(waitUntil(20, reflects), "a provider that failed was not started again");
    }
  }
  check(turn(false), "the provider could not be turned off");
  check(waitUntil(10, [] { return sourceFor(kPeer) != kOwn; }),
        "a provider turned off did not end");
  check(provided(program).empty(),
        "a provider turned off was reported as \"" + provided(program) + "\"");

  // Starting one is the network service's to ask for.
  auto opened = base::openService("open");
  if (check(opened.ok(), "the Open service could not be reached")) {
    base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client open(transport);
    auto request = open.tunnelRequest();
    request.setPath(program.c_str());
    check(request.send().wait().status() == SystemCallError::kAccessDenied,
          "a program without open:tunnel started a provider");
  }

  if (kept.empty()) {
    (void)unlink(approvals.c_str());
  } else {
    (void)write(approvals, kept);
  }
  (void)unlink(manifest.c_str());
  (void)unlink(program.c_str());
  (void)rmdir(bundle.c_str());
}
} // namespace
} // namespace desktop::tunnel_test

int useTunnel() {
  using namespace desktop::tunnel_test;
  failures = 0;
  carried();
  named();
  refusals();
  injected();
  malformed();
  installed();
  return failures;
}
