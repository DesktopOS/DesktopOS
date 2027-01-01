/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
#include <vector>
#include <wireless.capnp.h>
#include <wirelessnetworks.capnp.h>
#include <wirelessnetworks.rpc.h>

// Shows what the network service has configured: each interface with its addresses, then routes and
// DNS servers. `net ping` sends echo requests from the service, since there are no ICMP sockets for
// a program to send its own, and `net lookup` asks the service's resolver. `net time` shows how the
// service last set the clock and can have it ask its time servers now. `net counters` shows what
// each interface moved and lost, how TCP's data arrived and what TCP sent again. `net connect` is a
// plain TCP client over the C library's sockets. `net wifi` shows and changes what the wireless
// service joins. See services/network.md and drivers/wireless.md.
namespace {
using namespace desktop;

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: net\n");
  fprintf(out, "       net ping HOST [-c COUNT]\n");
  fprintf(out, "       net lookup HOST\n");
  fprintf(out, "       net time [sync]\n");
  fprintf(out, "       net counters\n");
  fprintf(out, "       net connect HOST PORT\n");
  fprintf(out, "       net wifi [scan [NAME] | join NAME [PASSPHRASE] [--hidden] | leave |\n");
  fprintf(out, "                 forget NAME | on | off]\n");
  fprintf(out,
          "  With no command, shows interfaces, addresses, local name, routes and DNS servers.\n");
  fprintf(out,
          "  ping      send COUNT echo requests (default 4), one a second, to a name or address\n");
  fprintf(out, "  lookup    show a host name's addresses, or an address's name\n");
  fprintf(out,
          "  time      show the time servers and what last set the clock; sync asks them now\n");
  fprintf(out, "  counters  show frames moved and lost on each interface, and TCP segments\n");
  fprintf(out, "            reordered, duplicated and resent\n");
  fprintf(out,
          "  connect   open a TCP connection, send standard input and print what comes back\n");
  fprintf(out,
          "  wifi      show each radio, its network and frame counts, and the known networks\n");
  fprintf(out, "    scan    list the networks the first radio hears, probing for NAME if given\n");
  fprintf(out, "    join    join a network and remember it. Without PASSPHRASE, join a known\n");
  fprintf(out, "            network as remembered, or an open one; --hidden finds one that\n");
  fprintf(out, "            hides its name\n");
  fprintf(out, "    leave   disconnect, and join nothing until the next join\n");
  fprintf(out, "    forget  forget a known network\n");
  fprintf(out, "    on, off turn Wi-Fi on or off; this persists across restarts\n");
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
  case SystemCallError::kAccessDenied:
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
  case ::Network::Origin::TUNNEL:
    return "tunnel";
  }
  return "?";
}

// A tunnel's domains, leaving out those of addresses' names, of which a VPN's network has many.
std::string domains(capnp::List<capnp::Text>::Reader list) {
  std::string named;
  for (auto domain : list) {
    std::string_view name = domain.cStr();
    if (!name.ends_with(".in-addr.arpa") && !name.ends_with(".ip6.arpa")) {
      named += (named.empty() ? "" : " ") + std::string(name);
    }
  }
  return named.empty() ? "addresses" : named;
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
    if (interface.getDnsDomains().size()) {
      printf("    DNS for %s", domains(interface.getDnsDomains()).c_str());
      for (auto server : interface.getDnsServers()) {
        printf("  %s", text(server).c_str());
      }
      printf("\n");
    }
    if (interface.getSearchDomains().size()) {
      printf("    searches %s\n", domains(interface.getSearchDomains()).c_str());
    }
  }

  if (configuration.getLocalName().size()) {
    printf("Name on the local network\n    %s\n", configuration.getLocalName().cStr());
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

std::string ssidText(capnp::Data::Reader ssid) {
  std::string text;
  for (auto byte : ssid) {
    text += byte >= 0x20 && byte < 0x7f ? static_cast<char>(byte) : '?';
  }
  return text.empty() ? "(hidden)" : text;
}

const char *securityName(::Wireless::Security security) {
  switch (security) {
  case ::Wireless::Security::OPEN:
    return "open";
  case ::Wireless::Security::WEP:
    return "wep";
  case ::Wireless::Security::WPA2_PERSONAL:
    return "wpa2";
  case ::Wireless::Security::WPA3_PERSONAL:
    return "wpa3";
  case ::Wireless::Security::ENTERPRISE:
    return "802.1x";
  }
  return "?";
}

// Why a radio is not joined, in words.
std::string failureText(::Wireless::Failure failure, uint16_t reason) {
  switch (failure) {
  case ::Wireless::Failure::NONE:
    return "";
  case ::Wireless::Failure::NOT_FOUND:
    return "not found";
  case ::Wireless::Failure::REJECTED:
    return "refused by the access point (status " + std::to_string(reason) + ")";
  case ::Wireless::Failure::NO_ANSWER:
    return "the access point stopped answering";
  case ::Wireless::Failure::WRONG_KEY:
    return "wrong passphrase";
  case ::Wireless::Failure::DEAUTHENTICATED:
    return "disconnected by the access point (reason " + std::to_string(reason) + ")";
  case ::Wireless::Failure::LOST:
    return "lost the access point";
  }
  return "?";
}

// "802.11ac MCS 9, 2 streams, 80 MHz, short guard interval, aggregating 1 out and 2 in".
std::string rateText(::Wireless::Rate::Reader rate) {
  std::string text;
  switch (rate.getStandard()) {
  case ::Wireless::Standard::LEGACY:
    text = "802.11a/b/g";
    break;
  case ::Wireless::Standard::HT:
    text = "802.11n";
    break;
  case ::Wireless::Standard::VHT:
    text = "802.11ac";
    break;
  case ::Wireless::Standard::HE:
    text = "802.11ax";
    break;
  }
  if (rate.getStreams()) {
    text += " MCS " + std::to_string(rate.getMcs()) + ", " + std::to_string(rate.getStreams()) +
            (rate.getStreams() == 1 ? " stream" : " streams");
  }
  text += ", " + std::to_string(rate.getWidth()) + " MHz";
  if (rate.getShortGuard()) {
    text += ", short guard interval";
  }
  if (rate.getTransmitAggregation() || rate.getReceiveAggregation()) {
    text += ", aggregating " + std::to_string(rate.getTransmitAggregation()) + " out and " +
            std::to_string(rate.getReceiveAggregation()) + " in";
  }
  return text;
}

std::string channelText(::Wireless::Channel::Reader channel) {
  return "channel " + std::to_string(channel.getNumber()) + " (" +
         std::to_string(channel.getFrequency()) + " MHz)";
}

void showWireless(::WirelessNetworks::StatusResults::Reader status) {
  if (status.getOff()) {
    printf("Wi-Fi is off.\n");
  }
  if (status.getRadios().size() == 0) {
    printf("No radios.\n");
  }
  for (auto radio : status.getRadios()) {
    auto address = radio.getAddress();
    printf("%s", radio.getName().cStr());
    if (address.size() == 6) {
      printf("  %02x:%02x:%02x:%02x:%02x:%02x", address[0], address[1], address[2], address[3],
             address[4], address[5]);
    }
    if (!radio.getManaged()) {
      printf("  left to other programs\n");
      continue;
    }
    if (radio.getRadioOff()) {
      printf("  off by its kill switch\n");
      continue;
    }
    switch (radio.getState()) {
    case ::Wireless::State::IDLE:
      printf("  idle%s", radio.getPaused() ? ", paused" : "");
      break;
    case ::Wireless::State::JOINING:
      printf("  joining %s", ssidText(radio.getSsid()).c_str());
      break;
    case ::Wireless::State::JOINED:
      printf("  joined %s", ssidText(radio.getSsid()).c_str());
      break;
    }
    auto failure = failureText(radio.getFailure(), radio.getReason());
    printf("%s%s\n", failure.empty() ? "" : ": ", failure.c_str());
    auto bssid = radio.getBssid();
    if (radio.getState() != ::Wireless::State::IDLE && bssid.size() == 6) {
      printf("    access point %02x:%02x:%02x:%02x:%02x:%02x, %s, %d dBm", bssid[0], bssid[1],
             bssid[2], bssid[3], bssid[4], bssid[5], channelText(radio.getChannel()).c_str(),
             radio.getSignal());
      if (radio.getBitsPerSecond()) {
        printf(", %llu Mb/s",
               static_cast<unsigned long long>(radio.getBitsPerSecond() / 1'000'000));
      }
      printf("\n");
      if (radio.getState() == ::Wireless::State::JOINED && radio.hasRate()) {
        printf("    %s\n", rateText(radio.getRate()).c_str());
      }
    }
    if (radio.hasReceived()) {
      auto received = radio.getReceived();
      printf("    received %llu frames, %llu dropped; %u key messages, %u refused\n",
             static_cast<unsigned long long>(received.getFrames()),
             static_cast<unsigned long long>(received.getDropped()), received.getKeyMessages(),
             received.getKeyRefused());
      printf("    refused %u undecryptable, %u replayed, %u unprotected, %u before the key "
             "handshake; %llu receive errors\n",
             received.getUndecryptable(), received.getReplayed(), received.getUnprotected(),
             received.getUnauthorized(), static_cast<unsigned long long>(received.getErrors()));
      printf("    dropped %u duplicates, %u too late for their block acknowledgment\n",
             received.getDuplicates(), received.getLate());
    }
    if (radio.hasSent()) {
      auto sent = radio.getSent();
      printf("    sent %llu frames, %llu dropped, %llu errors",
             static_cast<unsigned long long>(sent.getFrames()),
             static_cast<unsigned long long>(sent.getDropped()),
             static_cast<unsigned long long>(sent.getErrors()));
      if (sent.getAggregated()) {
        printf("; %llu in %llu aggregates, %llu of them acknowledged",
               static_cast<unsigned long long>(sent.getAggregated()),
               static_cast<unsigned long long>(sent.getAggregates()),
               static_cast<unsigned long long>(sent.getAcknowledged()));
      }
      printf("\n");
      if (sent.getFinished()) {
        printf("    each with the radio for %.1f ms on average, %.1f ms at most\n",
               static_cast<double>(sent.getMicroseconds()) / 1000.0 /
                   static_cast<double>(sent.getFinished()),
               static_cast<double>(sent.getLongestMicroseconds()) / 1000.0);
      }
    }
  }

  printf("Known networks\n");
  for (auto known : status.getKnown()) {
    printf("    %s  %s%s%s\n", ssidText(known.getSsid()).c_str(), securityName(known.getSecurity()),
           known.getHidden() ? ", hidden" : "",
           known.getAutoJoin() ? "" : ", not joined automatically");
  }
}

capnp::Data::Reader dataOf(const std::string &text) {
  return capnp::Data::Reader(reinterpret_cast<const uint8_t *>(text.data()), text.size());
}

// `net wifi` and its commands, through the wireless service.
base::Async<int> wifi(base::Executor &executor, std::vector<std::string> arguments) {
  auto opened = co_await base::openService(executor, "wireless");
  if (!opened.ok()) {
    fprintf(stderr, "net: no wireless service (%ld).\n", static_cast<long>(opened.status()));
    co_return 1;
  }
  base::Channel channel = opened.handles.service.take();
  base::rpc::Client transport(executor, std::move(channel), rpc::WirelessNetworks::kInterfaceId);
  rpc::WirelessNetworks::Client wireless(transport);
  transport.start();

  auto fail = [&](const char *what, SystemCallError status) {
    auto reason = status == SystemCallError::kNotFound ? "no radio"
                  : status == SystemCallError::kNotReady
                      ? "Wi-Fi is off, or the radio is off, busy or left to others"
                  : status == SystemCallError::kInvalid ? "not a valid name or passphrase"
                                                        : nullptr;
    if (reason) {
      fprintf(stderr, "net: %s: %s.\n", what, reason);
    } else {
      fprintf(stderr, "net: %s failed (%ld).\n", what, static_cast<long>(status));
    }
    return 1;
  };

  int status = 0;
  auto command = arguments.empty() ? std::string("status") : arguments[0];
  if (command == "status" && arguments.size() <= 1) {
    auto answered = co_await wireless.statusRequest().send();
    if (!answered.ok()) {
      status = fail("status", answered.status());
    } else {
      showWireless(answered.results());
    }
  } else if (command == "scan" && arguments.size() <= 2) {
    auto request = wireless.scanRequest();
    if (arguments.size() == 2) {
      request.setSsid(dataOf(arguments[1]));
    }
    auto answered = co_await request.send();
    if (!answered.ok()) {
      status = fail("scan", answered.status());
    } else {
      for (auto network : answered.results().getNetworks()) {
        printf("%-32s  %-6s  %4d dBm  %s", ssidText(network.getSsid()).c_str(),
               securityName(network.getSecurity()), network.getSignal(),
               channelText(network.getChannel()).c_str());
        if (network.getAccessPoints() > 1) {
          printf("  %u access points", network.getAccessPoints());
        }
        printf("%s\n", network.getKnown() ? "  known" : "");
      }
    }
  } else if (command == "join" && arguments.size() >= 2) {
    auto request = wireless.joinRequest();
    request.setSsid(dataOf(arguments[1]));
    request.setSecurity(::Wireless::Security::OPEN);
    auto valid = true;
    for (size_t index = 2; index < arguments.size(); ++index) {
      if (arguments[index] == "--hidden") {
        request.setHidden(true);
      } else if (request.getPassphrase().size() == 0 && !arguments[index].empty()) {
        request.setPassphrase(arguments[index]);
        request.setSecurity(::Wireless::Security::WPA2_PERSONAL);
      } else {
        valid = false;
      }
    }
    if (!valid) {
      co_return usage(1);
    }
    auto joined = [&](::Wireless::Failure failure, uint16_t reason) {
      if (failure == ::Wireless::Failure::NONE) {
        printf("Joined %s.\n", arguments[1].c_str());
        return 0;
      }
      fprintf(stderr, "net: %s was not joined: %s.\n", arguments[1].c_str(),
              failureText(failure, reason).c_str());
      return 1;
    };
    // By name alone, a known network is joined with what is remembered of it, and any other as an
    // open one.
    if (arguments.size() == 2) {
      auto known = wireless.joinKnownRequest();
      known.setSsid(dataOf(arguments[1]));
      auto answered = co_await known.send();
      if (answered.ok()) {
        transport.stop();
        co_return joined(answered.results().getFailure(), answered.results().getReason());
      }
      if (answered.status() != SystemCallError::kNotFound) {
        transport.stop();
        co_return fail("join", answered.status());
      }
    }
    auto answered = co_await request.send();
    status = answered.ok() ? joined(answered.results().getFailure(), answered.results().getReason())
                           : fail("join", answered.status());
  } else if (command == "leave" && arguments.size() == 1) {
    auto answered = co_await wireless.leaveRequest().send();
    if (!answered.ok()) {
      status = fail("leave", answered.status());
    }
  } else if ((command == "on" || command == "off") && arguments.size() == 1) {
    auto request = wireless.setOffRequest();
    request.setOff(command == "off");
    auto answered = co_await request.send();
    if (!answered.ok()) {
      status = fail(command.c_str(), answered.status());
    }
  } else if (command == "forget" && arguments.size() == 2) {
    auto request = wireless.forgetRequest();
    request.setSsid(dataOf(arguments[1]));
    auto answered = co_await request.send();
    if (!answered.ok()) {
      if (answered.status() == SystemCallError::kNotFound) {
        fprintf(stderr, "net: %s is not a known network.\n", arguments[1].c_str());
        status = 1;
      } else {
        status = fail("forget", answered.status());
      }
    }
  } else {
    status = usage(1);
  }

  transport.stop();
  co_return status;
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

// Frames an interface lost before the service had them are its driver's overruns; the drops are the
// service's own.
base::Async<int> showCounters(rpc::Network::Client &network) {
  auto counted = co_await network.countersRequest().send();
  if (!counted.ok()) {
    fprintf(stderr, "net: the counters could not be read (%ld).\n",
            static_cast<long>(counted.status()));
    co_return 1;
  }

  auto number = [](uint64_t value) { return static_cast<unsigned long long>(value); };
  for (auto interface : counted.results().getInterfaces()) {
    printf("%s\n", interface.getName().cStr());
    printf("    received %llu frames, %llu bytes; %llu overruns, %llu dropped\n",
           number(interface.getReceivedFrames()), number(interface.getReceivedBytes()),
           number(interface.getOverruns()), number(interface.getReceiveDrops()));
    printf("    sent %llu frames, %llu bytes; %llu refused, %llu acknowledgments merged\n",
           number(interface.getSentFrames()), number(interface.getSentBytes()),
           number(interface.getSendDrops()), number(interface.getMergedAcknowledgments()));
  }

  auto tcp = counted.results().getTcpOrder();
  printf("TCP data\n");
  printf("    %llu gaps, %llu segments out of order, %llu duplicates\n", number(tcp.getGaps()),
         number(tcp.getOutOfOrder()), number(tcp.getDuplicates()));
  auto again = counted.results().getTcpRetransmissions();
  printf("    %llu segments sent again at once, %llu timeouts\n", number(again.getFast()),
         number(again.getTimeouts()));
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
      timer.setAfter(std::chrono::microseconds(1'000'000));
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
  auto counting = argc > 1 && std::string_view(argv[1]) == "counters";
  auto synchronizing = false;
  if (argc > 1 && std::string_view(argv[1]) == "connect") {
    return argc == 4 ? connectTo(argv[2], argv[3]) : usage(1);
  }
  if (argc > 1 && std::string_view(argv[1]) == "wifi") {
    base::Executor executor;
    if (!executor.valid()) {
      fprintf(stderr, "net: no executor.\n");
      return 1;
    }
    int status = 0;
    auto run = [&]() -> base::Task {
      status = co_await wifi(executor, std::vector<std::string>(argv + 2, argv + argc));
      executor.stop();
    };
    executor.spawn(run());
    executor.run();
    executor.drain();
    return status;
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
  } else if (counting) {
    if (argc != 2) {
      return usage(1);
    }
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

    base::Channel channel = opened.handles.service.take();
    base::rpc::Client transport(executor, std::move(channel), rpc::Network::kInterfaceId);
    rpc::Network::Client network(transport);
    transport.start();

    if (pinging) {
      status = co_await ping(executor, network, target, count);
    } else if (looking) {
      status = co_await lookup(network, target);
    } else if (timing) {
      status = co_await timeStatus(network, synchronizing);
    } else if (counting) {
      status = co_await showCounters(network);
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
