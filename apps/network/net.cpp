/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   net
 *   Desktop Network Utilities
 **********************************************************/
#include <arpa/inet.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <capnp/message.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <network.capnp.h>
#include <network.rpc.h>
#include <string>
#include <string_view>
#include <strings.h>

// Shows what the network service has configured: each interface with its addresses, then routes and
// DNS servers. `net ping` sends echo requests from the service, since there are no ICMP sockets for
// a program to send its own, and `net lookup` asks the service's resolver. See services/network.md.
namespace {
using namespace desktop;

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: net\n");
  fprintf(out, "       net ping HOST [-c COUNT]\n");
  fprintf(out, "       net lookup HOST\n");
  fprintf(out, "  Without arguments, shows interfaces, addresses, routes and DNS servers.\n");
  fprintf(out, "  ping sends COUNT (default 4) echo requests to a host name or an IPv4 or IPv6\n");
  fprintf(out, "  address, one a second, and reports each reply's round trip.\n");
  fprintf(out, "  lookup shows a host name's addresses, or the name an address's reverse record\n");
  fprintf(out, "  gives.\n");
  return status;
}

std::string text(::Network::Address::Reader address) {
  char buffer[INET6_ADDRSTRLEN] = "?";
  if (address.isIpv4() && address.getIpv4().size() == 4) {
    inet_ntop(AF_INET, address.getIpv4().begin(), buffer, sizeof(buffer));
  } else if (address.isIpv6() && address.getIpv6().size() == 16) {
    inet_ntop(AF_INET6, address.getIpv6().begin(), buffer, sizeof(buffer));
  }
  return buffer;
}

// A server on port 53 is shown as its address alone.
std::string text(::Network::DnsServer::Reader server) {
  auto address = text(server.getAddress());
  if (server.getPort() == 53) {
    return address;
  }
  auto port = ":" + std::to_string(server.getPort());
  return server.getAddress().isIpv6() ? "[" + address + "]" + port : address + port;
}

// Why the resolver could not answer, in words.
const char *failure(SystemCallError status) {
  switch (status) {
  case SystemCallError::kNotFound:
    return "not found";
  case SystemCallError::kInvalid:
    return "not a host name";
  case SystemCallError::kNotReady:
    return "no DNS servers are configured";
  case SystemCallError::kTimedOut:
    return "no DNS server answered";
  case SystemCallError::kUnexpected:
    return "the DNS servers failed";
  default:
    return "the lookup failed";
  }
}

// An IPv4 or IPv6 address as the protocol carries it. False if `text` is neither.
bool parse(const std::string &text, ::Network::Address::Builder address) {
  uint8_t bytes[16];
  if (inet_pton(AF_INET6, text.c_str(), bytes) == 1) {
    memcpy(address.initIpv6(16).begin(), bytes, 16);
    return true;
  }
  if (inet_pton(AF_INET, text.c_str(), bytes) == 1) {
    memcpy(address.initIpv4(4).begin(), bytes, 4);
    return true;
  }
  return false;
}

const char *origin(::Network::Origin origin) {
  switch (origin) {
  case ::Network::Origin::LOOPBACK:
    return "loopback";
  case ::Network::Origin::DHCP:
    return "dhcp";
  case ::Network::Origin::STATIC:
    return "static";
  case ::Network::Origin::LINK_LOCAL:
    return "link-local";
  case ::Network::Origin::AUTOCONFIGURED:
    return "autoconfigured";
  }
  return "?";
}

void show(::Network::ConfigurationResults::Reader configuration) {
  for (auto interface : configuration.getInterfaces()) {
    printf("%s", interface.getName().cStr());
    auto hardware = interface.getHardwareAddress();
    if (hardware.size() == 6) {
      printf("  %02x:%02x:%02x:%02x:%02x:%02x", hardware[0], hardware[1], hardware[2], hardware[3],
             hardware[4], hardware[5]);
    }
    printf("  %s  mtu %u\n", interface.getLink() == ::Network::Link::UP ? "up" : "down",
           interface.getMtu());

    for (auto address : interface.getAddresses()) {
      printf("    %s/%u  %s\n", text(address.getAddress()).c_str(), address.getPrefixLength(),
             origin(address.getOrigin()));
    }
  }

  printf("Routes\n");
  for (auto route : configuration.getRoutes()) {
    if (route.isGateway()) {
      printf("    %s/%u  via %s  %s\n", text(route.getDestination()).c_str(),
             route.getPrefixLength(), text(route.getGateway()).c_str(),
             route.getInterface().cStr());
    } else {
      printf("    %s/%u  on %s\n", text(route.getDestination()).c_str(), route.getPrefixLength(),
             route.getInterface().cStr());
    }
  }

  printf("DNS servers\n");
  for (auto server : configuration.getDnsServers()) {
    printf("    %s\n", text(server).c_str());
  }
}

base::Async<int> describe(rpc::Network::Client &network) {
  auto answered = co_await network.configurationRequest().send();
  if (!answered.ok()) {
    fprintf(stderr, "net: the network service did not answer (%ld).\n",
            static_cast<long>(answered.status()));
    co_return 1;
  }

  show(answered.results());
  co_return 0;
}

base::Async<int> lookup(rpc::Network::Client &network, std::string target) {
  auto reverse = network.resolveAddressRequest();
  if (parse(target, reverse.initAddress())) {
    auto answered = co_await reverse.send();
    if (!answered.ok()) {
      fprintf(stderr, "net: %s: %s.\n", target.c_str(), failure(answered.status()));
      co_return 1;
    }
    printf("%s\n", answered.results().getName().cStr());
    co_return 0;
  }

  auto request = network.resolveRequest();
  request.setName(target);
  request.setIpv4(true);
  request.setIpv6(true);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    fprintf(stderr, "net: %s: %s.\n", target.c_str(), failure(answered.status()));
    co_return 1;
  }

  // The resolver answers with the name lowercased and without a trailing dot, which is no alias.
  auto results = answered.results();
  std::string_view canonical = results.getCanonicalName().cStr();
  std::string_view asked = target;
  if (asked.ends_with('.')) {
    asked.remove_suffix(1);
  }
  if (canonical.size() != asked.size() ||
      strncasecmp(canonical.data(), asked.data(), asked.size())) {
    printf("%s is an alias for %s.\n", target.c_str(), results.getCanonicalName().cStr());
  }
  for (auto address : results.getAddresses()) {
    printf("%s\n", text(address).c_str());
  }
  co_return 0;
}

base::Async<int> ping(base::Executor &executor, rpc::Network::Client &network, std::string target,
                      unsigned count) {
  // A host name is looked up first, and its first address is the one pinged.
  capnp::MallocMessageBuilder held;
  auto destination = held.initRoot<::Network::Address>();
  if (!parse(target, destination)) {
    auto request = network.resolveRequest();
    request.setName(target);
    request.setIpv4(true);
    request.setIpv6(true);
    auto answered = co_await request.send();
    if (!answered.ok() || !answered.results().getAddresses().size()) {
      fprintf(stderr, "net: %s: %s.\n", target.c_str(),
              failure(answered.ok() ? SystemCallError::kNotFound : answered.status()));
      co_return 1;
    }
    held.setRoot(answered.results().getAddresses()[0]);
    destination = held.getRoot<::Network::Address>();
    printf("Pinging %s (%s).\n", target.c_str(), text(destination.asReader()).c_str());
  }

  auto timer = base::Timer::create();
  unsigned answered = 0;
  for (unsigned sent = 0; sent < count; ++sent) {
    if (sent) {
      timer.set(kSystemCallTimerRelative, 1'000'000);
      (void)co_await base::Awaitable(executor, timer.handle());
    }

    auto request = network.echoRequest();
    request.setDestination(destination.asReader());
    request.setTimeoutMilliseconds(2000);

    auto reply = co_await request.send();
    if (reply.ok()) {
      ++answered;
      auto microseconds = reply.results().getRoundTripMicroseconds();
      printf("Reply from %s: %llu.%03llu ms\n", target.c_str(),
             static_cast<unsigned long long>(microseconds / 1000),
             static_cast<unsigned long long>(microseconds % 1000));
    } else if (reply.status() == SystemCallError::kTimedOut) {
      printf("No reply from %s.\n", target.c_str());
    } else if (reply.status() == SystemCallError::kNotFound) {
      printf("No route to %s.\n", target.c_str());
    } else {
      printf("Echo to %s failed (%ld).\n", target.c_str(), static_cast<long>(reply.status()));
    }
  }

  printf("%u sent, %u answered.\n", count, answered);
  co_return answered ? 0 : 1;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  std::string target;
  unsigned count = 4;
  auto pinging = argc > 1 && std::string_view(argv[1]) == "ping";
  auto looking = argc > 1 && std::string_view(argv[1]) == "lookup";
  if (looking) {
    if (argc != 3) {
      return usage(1);
    }
    target = argv[2];
  } else if (argc > 1 && !pinging) {
    return usage(std::string_view(argv[1]) == "--help" ? 0 : 1);
  }

  for (int index = 2; pinging && index < argc; ++index) {
    std::string_view argument = argv[index];
    if (argument == "-c" && index + 1 < argc) {
      char *end = nullptr;
      count = static_cast<unsigned>(strtoul(argv[++index], &end, 10));
      if (*end || !count) {
        return usage(1);
      }
    } else if (target.empty() && !argument.starts_with("-")) {
      target = argument;
    } else {
      return usage(1);
    }
  }

  if (pinging && target.empty()) {
    return usage(1);
  }

  base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "net: no executor.\n");
    return 1;
  }

  int status = 0;
  auto connect = [&]() -> base::Task {
    auto opened = co_await base::openService(executor, "network");
    if (!opened.ok()) {
      fprintf(stderr, "net: no network service (%ld).\n", static_cast<long>(opened.status()));
      status = 1;
      executor.stop();
      co_return;
    }

    base::Channel channel{base::ChannelRef(opened.handles.service)};
    base::rpc::Client transport(executor, channel.handle(), rpc::Network::kInterfaceId);
    rpc::Network::Client network(transport);
    transport.start();

    if (pinging) {
      status = co_await ping(executor, network, target, count);
    } else if (looking) {
      status = co_await lookup(network, target);
    } else {
      status = co_await describe(network);
    }
    transport.stop();
    executor.stop();
  };

  executor.spawn(connect());
  executor.run();
  executor.drain();
  return status;
}
