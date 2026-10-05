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
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <netdb.h>
#include <network.capnp.h>
#include <network.rpc.h>
#include <poll.h>
#include <string>
#include <string_view>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

// Shows what the network service has configured: each interface with its addresses, then routes and
// DNS servers. `net ping` sends echo requests from the service, since there are no ICMP sockets for
// a program to send its own, and `net lookup` asks the service's resolver. `net time` shows how the
// service last set the clock and can have it ask its time servers now. `net connect` is a plain
// TCP client over the C library's sockets. See services/network.md.
namespace {
using namespace desktop;

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: net\n");
  fprintf(out, "       net ping HOST [-c COUNT]\n");
  fprintf(out, "       net lookup HOST\n");
  fprintf(out, "       net time [sync]\n");
  fprintf(out, "       net connect HOST PORT\n");
  fprintf(out, "  Without arguments, shows interfaces, addresses, routes and DNS servers.\n");
  fprintf(out, "  ping sends COUNT (default 4) echo requests to a host name or an IPv4 or IPv6\n");
  fprintf(out, "  address, one a second, and reports each reply's round trip.\n");
  fprintf(out, "  lookup shows a host name's addresses, or the name an address's reverse record\n");
  fprintf(out, "  gives.\n");
  fprintf(out, "  time shows the time servers and the exchange that last set the clock; sync\n");
  fprintf(out, "  asks the servers now.\n");
  fprintf(out, "  connect opens a TCP connection, sends what it reads from standard input and\n");
  fprintf(out, "  prints what comes back, until the other end closes.\n");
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

// Why a time synchronization failed, in words.
const char *timeFailure(SystemCallError status) {
  switch (status) {
  case SystemCallError::kNotReady:
    return "setting the clock is off, or no time servers are configured";
  case SystemCallError::kAccess:
    return "the network service may not set the clock";
  case SystemCallError::kNotFound:
    return "no time server could be reached";
  case SystemCallError::kTimedOut:
    return "no time server answered";
  case SystemCallError::kUnexpected:
    return "the time servers' answers were unusable";
  default:
    return "synchronization failed";
  }
}

void showSample(::Network::TimeSample::Reader sample) {
  auto when = static_cast<time_t>(sample.getWhenMicroseconds() / 1'000'000);
  tm parts{};
  gmtime_r(&when, &parts);
  char stamp[32];
  strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S UTC", &parts);
  printf("last set %s from %s (%s, stratum %u)\n", stamp, sample.getServer().cStr(),
         text(sample.getAddress()).c_str(), sample.getStratum());
  printf("  offset %+.3f s, delay %.3f s\n",
         static_cast<double>(sample.getOffsetMicroseconds()) / 1e6,
         static_cast<double>(sample.getDelayMicroseconds()) / 1e6);
}

base::Async<int> timeStatus(rpc::Network::Client &network, bool synchronizing) {
  if (synchronizing) {
    auto synchronized = co_await network.synchronizeRequest().send();
    if (!synchronized.ok()) {
      fprintf(stderr, "net: %s.\n", timeFailure(synchronized.status()));
      co_return 1;
    }
    showSample(synchronized.results().getLast());
    co_return 0;
  }

  auto answered = co_await network.timeRequest().send();
  if (!answered.ok()) {
    fprintf(stderr, "net: the time could not be read (%ld).\n",
            static_cast<long>(answered.status()));
    co_return 1;
  }

  auto results = answered.results();
  printf("time servers%s:", results.getEnabled() ? "" : " (off)");
  for (auto server : results.getServers()) {
    printf(" %s", server.cStr());
  }
  printf("%s\n", results.getServers().size() ? "" : " none");
  if (results.getSynchronized()) {
    showSample(results.getLast());
  } else {
    printf("not yet set from a server\n");
  }
  co_return 0;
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
// Connects to each of the host's addresses in turn, then copies standard input to the connection
// and the connection to standard output. The end of input shuts down the sending side, and the
// program ends when the other end closes. Progress goes to standard error, so standard output is
// only what the other end sent.
int connectTo(const std::string &host, const std::string &port) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *found = nullptr;
  if (auto error = getaddrinfo(host.c_str(), port.c_str(), &hints, &found)) {
    fprintf(stderr, "net: %s port %s: %s.\n", host.c_str(), port.c_str(), gai_strerror(error));
    return 1;
  }

  int connection = -1;
  for (auto *candidate = found; candidate && connection < 0; candidate = candidate->ai_next) {
    char address[INET6_ADDRSTRLEN] = "?";
    auto *socketAddress = candidate->ai_addr;
    inet_ntop(
        candidate->ai_family,
        candidate->ai_family == AF_INET6
            ? static_cast<const void *>(&reinterpret_cast<sockaddr_in6 *>(socketAddress)->sin6_addr)
            : &reinterpret_cast<sockaddr_in *>(socketAddress)->sin_addr,
        address, sizeof(address));

    auto descriptor = socket(candidate->ai_family, candidate->ai_socktype, candidate->ai_protocol);
    if (descriptor < 0) {
      fprintf(stderr, "net: no socket for %s: %s.\n", address, strerror(errno));
      continue;
    }

    auto started = std::chrono::steady_clock::now();
    if (connect(descriptor, socketAddress, candidate->ai_addrlen) < 0) {
      fprintf(stderr, "net: could not connect to %s port %s: %s.\n", address, port.c_str(),
              strerror(errno));
      close(descriptor);
      continue;
    }

    auto microseconds = std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - started)
                            .count();
    fprintf(stderr, "Connected to %s port %s in %lld.%03lld ms.\n", address, port.c_str(),
            static_cast<long long>(microseconds / 1000),
            static_cast<long long>(microseconds % 1000));
    connection = descriptor;
  }
  freeaddrinfo(found);

  if (connection < 0) {
    return 1;
  }

  // Standard input is read until it ends or fails; a program started with none simply sends
  // nothing.
  auto sending = true;
  char buffer[4096];
  for (;;) {
    pollfd waiting[2] = {{connection, POLLIN, 0}, {STDIN_FILENO, POLLIN, 0}};
    if (poll(waiting, sending ? 2 : 1, -1) < 0) {
      if (errno == EINTR) {
        continue;
      }
      fprintf(stderr, "net: waiting failed: %s.\n", strerror(errno));
      close(connection);
      return 1;
    }

    if (waiting[0].revents) {
      auto received = recv(connection, buffer, sizeof(buffer), 0);
      if (received < 0) {
        fprintf(stderr, "net: the connection failed: %s.\n", strerror(errno));
        close(connection);
        return 1;
      }
      if (!received) {
        fprintf(stderr, "The other end closed the connection.\n");
        break;
      }
      fwrite(buffer, 1, static_cast<size_t>(received), stdout);
      fflush(stdout);
    }

    if (sending && waiting[1].revents) {
      auto read = ::read(STDIN_FILENO, buffer, sizeof(buffer));
      if (read <= 0) {
        sending = false;
        shutdown(connection, SHUT_WR);
        continue;
      }

      for (ssize_t sent = 0; sent < read;) {
        auto wrote = send(connection, buffer + sent, static_cast<size_t>(read - sent), 0);
        if (wrote < 0) {
          fprintf(stderr, "net: sending failed: %s.\n", strerror(errno));
          close(connection);
          return 1;
        }
        sent += wrote;
      }
    }
  }

  close(connection);
  return 0;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  std::string target;
  unsigned count = 4;
  auto pinging = argc > 1 && std::string_view(argv[1]) == "ping";
  auto looking = argc > 1 && std::string_view(argv[1]) == "lookup";
  auto timing = argc > 1 && std::string_view(argv[1]) == "time";
  auto synchronizing = false;
  if (argc > 1 && std::string_view(argv[1]) == "connect") {
    return argc == 4 ? connectTo(argv[2], argv[3]) : usage(1);
  }
  if (timing) {
    synchronizing = argc == 3 && std::string_view(argv[2]) == "sync";
    if (argc > 3 || (argc == 3 && !synchronizing)) {
      return usage(1);
    }
  } else if (looking) {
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
    } else if (timing) {
      status = co_await timeStatus(network, synchronizing);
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
