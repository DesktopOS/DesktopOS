/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <arpa/inet.h>
#include <base/log.h>
#include <cctype>
#include <cerrno>
#include <ctime>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <settings/registry.h>
#include <string>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <vector>

// The system's host name: the network settings' as gethostname(), uname() and /etc/hostname give
// it, followed as it changes, the names the settings refuse, and the network service's resolver
// answering for it with this machine's addresses. Not that DHCP servers are told it, which QEMU's
// server does not show. See services/network.md#the-host-name.
namespace desktop::host_name_test {
namespace {
struct Checks {
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      base::logError("Host name check failed: %s (errno %d).", message, errno);
      ++failures;
    }
    return okay;
  }
};

std::string fromGethostname() {
  char name[256] = {};
  return gethostname(name, sizeof(name)) == 0 ? name : "";
}

std::string fromUname() {
  struct utsname system = {};
  return uname(&system) == 0 ? system.nodename : "";
}

std::string fromEtc() {
  char text[128] = {};
  int file = open("/etc/hostname", O_RDONLY);
  if (file < 0) {
    return "";
  }
  auto got = read(file, text, sizeof(text) - 1);
  close(file);
  return got > 0 ? text : "";
}

// Waits up to five seconds for every way a program asks to give `wanted`, as the Time service
// publishes a change to the setting.
bool becomes(const std::string &wanted) {
  for (unsigned tries = 0; tries < 100; ++tries) {
    if (fromGethostname() == wanted && fromUname() == wanted && fromEtc() == wanted + "\n") {
      return true;
    }
    timespec pause{0, 50'000'000};
    nanosleep(&pause, nullptr);
  }
  base::logError("Host name: wanted %s; gethostname gave %s, uname %s, /etc/hostname %s.",
                 wanted.c_str(), fromGethostname().c_str(), fromUname().c_str(), fromEtc().c_str());
  return false;
}

// An address as text.
std::string text(const sockaddr *address) {
  char text[INET6_ADDRSTRLEN] = "";
  if (address->sa_family == AF_INET) {
    inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in *>(address)->sin_addr, text,
              sizeof(text));
  } else if (address->sa_family == AF_INET6) {
    inet_ntop(AF_INET6, &reinterpret_cast<const sockaddr_in6 *>(address)->sin6_addr, text,
              sizeof(text));
  }
  return text;
}

// The addresses the host name may stand for, from getifaddrs: those of interfaces that are up,
// other than loopback and IPv6 link-local ones. The first IPv4 one goes in `ipv4`, if there is one.
std::vector<std::string> ownAddresses(std::string &ipv4) {
  std::vector<std::string> own;
  ifaddrs *interfaces = nullptr;
  if (getifaddrs(&interfaces)) {
    return own;
  }
  for (auto *each = interfaces; each; each = each->ifa_next) {
    if (!each->ifa_addr || !(each->ifa_flags & IFF_UP) || (each->ifa_flags & IFF_LOOPBACK)) {
      continue;
    }
    if (each->ifa_addr->sa_family == AF_INET) {
      auto address = text(each->ifa_addr);
      if (address != "0.0.0.0") {
        own.push_back(address);
        if (ipv4.empty()) {
          ipv4 = address;
        }
      }
    } else if (each->ifa_addr->sa_family == AF_INET6 &&
               !IN6_IS_ADDR_LINKLOCAL(
                   &reinterpret_cast<const sockaddr_in6 *>(each->ifa_addr)->sin6_addr)) {
      own.push_back(text(each->ifa_addr));
    }
  }
  freeifaddrs(interfaces);
  return own;
}

// getaddrinfo's addresses as text, in its order, with the canonical name.
int lookup(const std::string &name, int family, std::vector<std::string> &found,
           std::string &canonical) {
  addrinfo hints{};
  hints.ai_family = family;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_CANONNAME;
  addrinfo *results = nullptr;
  found.clear();
  canonical.clear();
  if (auto status = getaddrinfo(name.c_str(), nullptr, &hints, &results)) {
    return status;
  }
  for (auto *each = results; each; each = each->ai_next) {
    found.push_back(text(each->ai_addr));
  }
  if (results->ai_canonname) {
    canonical = results->ai_canonname;
  }
  freeaddrinfo(results);
  return 0;
}

// getnameinfo's name for an IPv4 address, or empty when it failed.
std::string nameOf(const std::string &address) {
  sockaddr_in in{};
  in.sin_family = AF_INET;
  inet_pton(AF_INET, address.c_str(), &in.sin_addr);
  char host[NI_MAXHOST] = "";
  if (getnameinfo(reinterpret_cast<const sockaddr *>(&in), sizeof(in), host, sizeof(host), nullptr,
                  0, NI_NAMEREQD)) {
    return {};
  }
  return host;
}

// The resolver answers for `name` itself: with this machine's addresses of the families asked for,
// whatever the case and with a trailing dot, naming it as it is set; and it names this machine's
// IPv4 address for it. With no address but loopback's, the name is loopback's.
void resolves(Checks &checks, const std::string &name) {
  std::string ipv4;
  auto own = ownAddresses(ipv4);
  auto mine = [&](const std::string &address) {
    return std::find(own.begin(), own.end(), address) != own.end();
  };

  // The network service follows the setting apart from the Time service, so this waits for it to
  // name this machine's address, which it answers without a server, before asking about the name,
  // which until then would be asked of DNS servers.
  if (!ipv4.empty()) {
    auto named = false;
    for (unsigned tries = 0; tries < 100 && !named; ++tries) {
      named = nameOf(ipv4) == name;
      if (!named) {
        timespec pause{0, 50'000'000};
        nanosleep(&pause, nullptr);
      }
    }
    checks.check(named, "this machine's IPv4 address is not named for the host name");
  }

  auto asked = name + ".";
  std::transform(asked.begin(), asked.end(), asked.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  std::vector<std::string> found;
  std::string canonical;
  if (checks.check(!lookup(asked, AF_UNSPEC, found, canonical) && !found.empty(),
                   "the host name was not found")) {
    checks.check(canonical == name, "the host name's canonical name is not the name as set");
    if (own.empty()) {
      checks.check(found == std::vector<std::string>{"127.0.0.1", "::1"},
                   "the host name of a machine with no address is not loopback's");
    } else {
      checks.check(std::all_of(found.begin(), found.end(), mine),
                   "the host name stands for an address that is not this machine's");
      checks.check(ipv4.empty() || std::find(found.begin(), found.end(), ipv4) != found.end(),
                   "the host name does not stand for this machine's IPv4 address");
    }
  }

  if (checks.check(!lookup(asked, AF_INET, found, canonical) && !found.empty(),
                   "the host name's IPv4 addresses were not found")) {
    checks.check(std::all_of(found.begin(), found.end(),
                             [&](const auto &address) {
                               return address.find(':') == std::string::npos &&
                                      (mine(address) || address == "127.0.0.1");
                             }),
                 "the host name's IPv4 addresses are not this machine's");
  }
  if (checks.check(!lookup(asked, AF_INET6, found, canonical) && !found.empty(),
                   "the host name's IPv6 addresses were not found")) {
    checks.check(std::all_of(found.begin(), found.end(),
                             [&](const auto &address) {
                               return address.find(':') != std::string::npos &&
                                      (mine(address) || address == "::1");
                             }),
                 "the host name's IPv6 addresses are not this machine's");
  }
}

void follows(Checks &checks) {
  settings::Diagnostic error;
  auto store = settings::domain::open({}, "system.network", error);
  if (!checks.check(store != nullptr, "the network settings could not be opened")) {
    return;
  }

  // A run that failed partway may have left a name set.
  checks.check(store->reset("hostname", error) && store->save(error),
               "the host name could not be reset");
  checks.check(becomes("desktop"), "the default host name is not desktop");
  resolves(checks, "desktop");

  checks.check(store->set("hostname", settings::Value("Suite-Host-7"), error) && store->save(error),
               "the host name could not be set");
  checks.check(becomes("Suite-Host-7"), "the host name did not follow the setting");
  resolves(checks, "Suite-Host-7");

  char small[8] = {};
  errno = 0;
  checks.check(gethostname(small, sizeof(small)) < 0 && errno == ENAMETOOLONG,
               "gethostname into too small a buffer did not fail with ENAMETOOLONG");

  for (const auto &refused :
       {std::string(), std::string("-host"), std::string("host-"), std::string("two words"),
        std::string("host.example"), std::string(64, 'a')}) {
    settings::Diagnostic expected;
    checks.check(!store->set("hostname", settings::Value(refused), expected),
                 "the network settings took a name that is not a host name");
  }
  const auto *kept = store->get("hostname");
  checks.check(kept && kept->isString() && kept->asString() == "Suite-Host-7",
               "a refused name changed the setting");

  checks.check(store->reset("hostname", error) && store->save(error),
               "the host name could not be reset");
  checks.check(becomes("desktop"), "the reset host name is not desktop");
}
} // namespace
} // namespace desktop::host_name_test

int useHostName() {
  using namespace desktop::host_name_test;
  Checks checks;
  follows(checks);
  return checks.failures;
}
