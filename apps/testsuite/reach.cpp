/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <arpa/inet.h>
#include <base/log.h>
#include <netinet/in.h>
#include <poll.h>
#include <spawn.h>
#include <string>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// Network reach: `network` alone reaches this machine, network:local the local network and
// network:internet everywhere else, and loopback stays within a sandbox but for network:guests.
// Checked through copies of AccessProbe, whose manifest declares both scopes, restricted to less.
// Nothing here needs a network attached: a refusal comes before anything is sent, and an allowed
// connection to a machine that is not there is still allowed. See services/network.md#reach.
namespace desktop::reach_test {
namespace {

// AccessProbe's exit codes; see apps/accessprobe/accessprobe.cpp.
constexpr int kAllowed = 0;
constexpr int kMissing = 2;
constexpr int kRefused = 13;
constexpr int kNotStarted = -1;

constexpr const char *kProbe = "/Desktop/Apps/AccessProbe";

// The QEMU gateway, on the local network, and an address on the internet set aside for
// documentation, which nothing answers.
constexpr const char *kLocal = "10.0.2.2";
constexpr const char *kInternet = "192.0.2.1";

// Sandboxes of the suite's own: private /tmp under these names.
constexpr const char *kSandbox = "reach";
constexpr const char *kGuestSandbox = "guest";

int failures = 0;

void expect(int got, int wanted, const std::string &what) {
  if (got != wanted) {
    desktop::base::logError("Network reach: %s gave %d, wanted %d.", what.c_str(), got, wanted);
    ++failures;
  }
}

// Starts AccessProbe restricted to `uses`, in the suite's sandbox unless `temporary` names one,
// with `arguments`, and returns its exit code.
int probe(const char *uses, const char *temporary, std::vector<std::string> arguments) {
  std::vector<std::string> all = {kProbe, "launch", "--uses", uses};
  if (temporary) {
    all.insert(all.end(), {"--temporary", temporary});
  }
  all.insert(all.end(), arguments.begin(), arguments.end());

  std::vector<char *> argv;
  for (auto &argument : all) {
    argv.push_back(argument.data());
  }
  argv.push_back(nullptr);
  char *environment[] = {nullptr};
  pid_t child = -1;
  if (posix_spawn(&child, kProbe, nullptr, nullptr, argv.data(), environment)) {
    return kNotStarted;
  }
  int status = 0;
  if ((waitpid(child, &status, 0) != child) || !WIFEXITED(status)) {
    return kNotStarted;
  }
  return WEXITSTATUS(status);
}

// A socket of the suite's bound to 127.0.0.1 at a port the service chose, which it returns.
int bound(int type, uint16_t &port) {
  int descriptor = socket(AF_INET, type, 0);
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof(local);
  if ((descriptor < 0) || bind(descriptor, reinterpret_cast<sockaddr *>(&local), sizeof(local)) ||
      getsockname(descriptor, reinterpret_cast<sockaddr *>(&local), &length)) {
    if (descriptor >= 0) {
      close(descriptor);
    }
    return -1;
  }
  port = ntohs(local.sin_port);
  return descriptor;
}

// Whether a datagram is waiting, after a moment for one in flight.
bool datagramArrived(int descriptor) {
  pollfd waiting{descriptor, POLLIN, 0};
  if (poll(&waiting, 1, 500) != 1) {
    return false;
  }
  char buffer[16];
  return recv(descriptor, buffer, sizeof(buffer), 0) > 0;
}

void scopes() {
  for (std::string uses : {"network", "network:local", "network:internet"}) {
    auto local = (uses == "network:local") ? kAllowed : kRefused;
    auto internet = (uses == "network:internet") ? kAllowed : kRefused;
    expect(probe(uses.c_str(), nullptr, {"reach", kLocal, "9"}), local,
           "a connection to the local network with " + uses);
    expect(probe(uses.c_str(), nullptr, {"reach", kInternet, "9"}), internet,
           "a connection to the internet with " + uses);
    expect(probe(uses.c_str(), nullptr, {"listen", "0.0.0.0"}), local,
           "listening on every address with " + uses);
    expect(probe(uses.c_str(), nullptr, {"listen", "127.0.0.1"}), kAllowed,
           "listening on loopback with " + uses);
  }
  expect(probe("network", nullptr, {"send", kLocal, "9"}), kAllowed,
         "a datagram to the local network without network:local, which is dropped after sendto");
  expect(probe("network", nullptr, {"lookup", "reach.invalid"}), kRefused,
         "a lookup without network:internet");
  expect(probe("network", nullptr, {"lookup", "reach.local"}), kRefused,
         "a lookup on the local network without network:local");
  if (probe("network:local", nullptr, {"lookup", "reach.local"}) == kRefused) {
    expect(kRefused, kMissing, "a lookup on the local network with network:local");
  }
  expect(probe("network", nullptr, {"lookup", "localhost"}), kAllowed,
         "looking up localhost without network:internet");

  // Given one host, only it may be looked up, and only the addresses it has reached.
  constexpr char kHost[] = "network:internet/reach.invalid";
  constexpr char kNumeric[] = "network:internet/192.0.2.1";
  expect(probe(kHost, nullptr, {"lookup", "other.invalid"}), kRefused,
         "a lookup of a host that was not given");
  expect(probe(kHost, nullptr, {"lookup", "under.reach.invalid"}), kRefused,
         "a lookup of a name under a host that was given");
  if (probe(kHost, nullptr, {"lookup", "reach.invalid"}) == kRefused) {
    expect(kRefused, kMissing, "a lookup of a host that was given");
  }
  expect(probe(kHost, nullptr, {"reach", kInternet, "9"}), kRefused,
         "a connection to an address of no host that was given");
  expect(probe(kNumeric, nullptr, {"reach", kInternet, "9"}), kAllowed,
         "a connection to an address that was given");
  expect(probe(kNumeric, nullptr, {"reach", kLocal, "9"}), kRefused,
         "a connection to the local network with an address on the internet");
}

void loopback() {
  uint16_t port = 0;
  int listener = bound(SOCK_STREAM, port);
  if ((listener < 0) || listen(listener, 4)) {
    desktop::base::logError("Network reach: the suite could not listen on loopback.");
    ++failures;
  } else {
    auto text = std::to_string(port);
    expect(probe("network", nullptr, {"connect", "127.0.0.1", text}), kAllowed,
           "a connection over loopback within the suite's sandbox");
    expect(probe("network", kSandbox, {"connect", "127.0.0.1", text}), kMissing,
           "a connection over loopback from another sandbox");
  }
  if (listener >= 0) {
    close(listener);
  }

  expect(probe("network,loader,vfs", kSandbox, {"pair"}), kAllowed,
         "a connection over loopback between two programs in one sandbox");

  // A listener with network:guests, as VmWorker is, takes connections from
  // other sandboxes with network:local, and only those. Each listener has network:local to give it.
  expect(probe("network:guests,network:local,loader,vfs", kSandbox,
               {"pair", "network:local", kGuestSandbox}),
         kAllowed, "a connection over loopback with network:local to network:guests");
  expect(probe("network:guests,network:local,loader,vfs", kSandbox,
               {"pair", "network", kGuestSandbox}),
         kMissing, "a connection over loopback without network:local to network:guests");
  expect(probe("network:local,loader,vfs", kSandbox, {"pair", "network:local", kGuestSandbox}),
         kMissing, "a connection over loopback with network:local to another sandbox");

  int receiver = bound(SOCK_DGRAM, port);
  if (receiver < 0) {
    desktop::base::logError("Network reach: the suite could not bind a datagram socket.");
    ++failures;
    return;
  }
  auto text = std::to_string(port);
  expect(probe("network", kSandbox, {"send", "127.0.0.1", text}), kAllowed,
         "sending a datagram over loopback from another sandbox");
  expect(datagramArrived(receiver), false, "a datagram over loopback from another sandbox arrived");
  expect(probe("network", nullptr, {"send", "127.0.0.1", text}), kAllowed,
         "sending a datagram over loopback within the suite's sandbox");
  expect(datagramArrived(receiver), true,
         "a datagram over loopback within the suite's sandbox arrived");
  close(receiver);
}
} // namespace
} // namespace desktop::reach_test

int useNetworkReach() {
  using namespace desktop::reach_test;
  failures = 0;
  scopes();
  loopback();
  return failures;
}
