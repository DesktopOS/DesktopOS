/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 **********************************************************/
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <cstdio>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <ethernet.capnp.h>
#include <ethernet.rpc.h>
#include <functional>
#include <network.capnp.h>
#include <network.rpc.h>
#include <openssl/evp.h>
#include <settings/registry.h>
#include <string>
#include <wireless.capnp.h>
#include <wireless.rpc.h>
#include <wirelesssim.capnp.h>
#include <wirelesssim.rpc.h>

// Wi-Fi against the simulated radio: the station scans, fails to join with the wrong passphrase,
// joins with the right one, gets a lease from QEMU through the simulated access point's uplink,
// reaches the uplink's gateway, leaves off-link traffic on the wired interface until that goes,
// survives a group rekey, and notices the access point going away. Runs where tools/run.py named
// the uplink with wirelesstest=. See drivers/wireless.md.

namespace desktop::wireless_test {
namespace {
constexpr const char kSsid[] = "DesktopTest";
constexpr const char kPassphrase[] = "correct horse battery staple";
constexpr const char kWrongPassphrase[] = "incorrect horse";
constexpr uint16_t kChannel = 6;
constexpr int16_t kSignal = -45;

// QEMU's user network behind the uplink: tools/run.py gives it 10.0.3.0/24, so its gateway answers
// at 10.0.3.2.
constexpr uint8_t kUplinkGateway[4] = {10, 0, 3, 2};

// Losing the access point takes net80211 about 30 missed beacons and a 5-second probe, so the
// whole check is given longer than the other network suites.
constexpr uint64_t kDeadline = 90'000'000;

struct Test {
  base::Executor &executor;
  int &failures;
  base::Timer timer = base::Timer::create();
  bool done = false;
  bool expired = false;
  std::function<void()> abandon;

  void check(bool okay, const char *message) {
    // Logged rather than printed, so a headless run's console says which check failed.
    if (!okay) {
      base::logError("Wireless check failed: %s.", message);
      ++failures;
    }
  }
};

base::Task watchdog(Test &test) {
  test.timer.set(kSystemCallTimerRelative, kDeadline);
  for (;;) {
    (void)co_await base::Awaitable(test.executor, test.timer.handle());
    if (test.done) {
      test.executor.stop();
      co_return;
    }
    if (!test.expired) {
      test.expired = true;
      test.check(false, "timed out");
      if (test.abandon) {
        test.abandon();
      }
    }
  }
}

// The pairwise master key a WPA2 passphrase stands for: PBKDF2-SHA1 of it with the network name,
// 4096 rounds, 32 bytes.
bool pmkOf(const char *passphrase, const char *ssid, uint8_t (&pmk)[32]) {
  return PKCS5_PBKDF2_HMAC_SHA1(passphrase, static_cast<int>(strlen(passphrase)),
                                reinterpret_cast<const unsigned char *>(ssid),
                                static_cast<int>(strlen(ssid)), 4096, sizeof(pmk), pmk) == 1;
}

bool parseAddress(const std::string &text, uint8_t (&address)[6]) {
  unsigned bytes[6];
  if (sscanf(text.c_str(), "%x:%x:%x:%x:%x:%x", &bytes[0], &bytes[1], &bytes[2], &bytes[3],
             &bytes[4], &bytes[5]) != 6) {
    return false;
  }
  for (int i = 0; i < 6; ++i) {
    address[i] = static_cast<uint8_t>(bytes[i]);
  }
  return true;
}

bool same(capnp::Data::Reader data, const void *expected, size_t size) {
  return data.size() == size && !memcmp(data.begin(), expected, size);
}

std::string addressText(const uint8_t *address) {
  char text[18];
  snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x", address[0], address[1], address[2],
           address[3], address[4], address[5]);
  return text;
}

// Whether off-link traffic of both families leaves through the interface named `name`: the IPv4
// default route, and every IPv6 route to a router, of which there is at least one.
bool defaultsThrough(::Network::ConfigurationResults::Reader configuration,
                     const std::string &name) {
  auto ipv4 = false, ipv6 = false;
  for (auto route : configuration.getRoutes()) {
    if (!route.isGateway() || route.getPrefixLength() != 0) {
      continue;
    }
    if (route.getInterface() != name) {
      return false;
    }
    (route.getDestination().isIpv4() ? ipv4 : ipv6) = true;
  }
  return ipv4 && ipv6;
}

// Waits until the radio's status satisfies `wanted`. False if the connection failed, as it does
// when the watchdog abandons the wait.
template <typename Wanted>
base::Async<bool> waitForStatus(rpc::Wireless::Client &radio, Wanted wanted) {
  uint64_t since = 0;
  for (;;) {
    auto request = radio.statusRequest();
    request.setSince(since);
    auto response = co_await request.send();
    if (!response.ok()) {
      co_return false;
    }
    if (wanted(response.results())) {
      co_return true;
    }
    since = response.results().getGeneration();
  }
}

template <typename Wanted>
base::Async<bool> waitForConfiguration(rpc::Network::Client &network, Wanted wanted) {
  uint64_t since = 0;
  for (;;) {
    auto request = network.configurationRequest();
    request.setSince(since);
    auto response = co_await request.send();
    if (!response.ok()) {
      co_return false;
    }
    if (wanted(response.results())) {
      co_return true;
    }
    since = response.results().getGeneration();
  }
}

base::Async<base::Channel> openService(Test &test, const char *name) {
  auto opened = co_await base::openService(test.executor, name);
  if (!opened.ok()) {
    co_return base::Channel{};
  }
  co_return base::Channel{base::ChannelRef(opened.handles.service)};
}

// The station: the ethernet device whose medium is wireless.
base::Async<base::Channel> findStation(Test &test, uint8_t (&address)[6]) {
  auto registryChannel = co_await openService(test, "devices");
  if (!registryChannel.valid()) {
    co_return base::Channel{};
  }
  base::rpc::Client registryTransport(test.executor, registryChannel.handle(),
                                      rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(registryTransport);
  registryTransport.start();

  base::Channel found;
  auto list = registry.listRequest();
  list.setClass("ethernet");
  auto listed = co_await list.send();
  if (listed.ok()) {
    for (auto name : listed.results().getDevices()) {
      auto open = registry.openRequest();
      open.setName(name);
      auto opened = co_await open.send();
      if (!opened.ok()) {
        continue;
      }
      base::Channel channel{base::ChannelRef(opened.handles.device)};
      base::rpc::Client transport(test.executor, channel.handle(), rpc::Ethernet::kInterfaceId);
      rpc::Ethernet::Client ethernet(transport);
      transport.start();
      auto described = co_await ethernet.infoRequest().send();
      transport.stop();
      if (described.ok() && described.results().getMedium() == ::Ethernet::Medium::WIRELESS &&
          described.results().getAddress().size() == 6) {
        memcpy(address, described.results().getAddress().begin(), 6);
        found = std::move(channel);
        break;
      }
    }
  }
  registryTransport.stop();
  co_return found;
}

base::Task exercise(Test &test, const std::string &uplinkText) {
  auto finish = [&] {
    test.done = true;
    test.timer.set(kSystemCallTimerRelative, 0);
  };

  uint8_t uplink[6];
  if (!parseAddress(uplinkText, uplink)) {
    test.check(false, "wirelesstest= is not a hardware address");
    finish();
    co_return;
  }

  // IEEE 802.11-2020, J.4.2: the passphrase-to-PSK mapping's first vector.
  uint8_t pmk[32], wrongPmk[32];
  static constexpr uint8_t kVector[32] = {0xf4, 0x2c, 0x6f, 0xc5, 0x2d, 0xf0, 0xeb, 0xef,
                                          0x9e, 0xbb, 0x4b, 0x90, 0xb3, 0x8a, 0x5f, 0x90,
                                          0x2e, 0x83, 0xfe, 0x1b, 0x13, 0x5a, 0x70, 0xe2,
                                          0x3a, 0xed, 0x76, 0x2e, 0x97, 0x10, 0xa1, 0x2e};
  test.check(pmkOf("password", "IEEE", pmk) && !memcmp(pmk, kVector, sizeof(pmk)),
             "PBKDF2 did not give the IEEE 802.11 vector");
  test.check(pmkOf(kPassphrase, kSsid, pmk) && pmkOf(kWrongPassphrase, kSsid, wrongPmk),
             "PBKDF2 failed");

  uint8_t stationAddress[6];
  auto stationChannel = co_await findStation(test, stationAddress);
  auto simulatorChannel = co_await openService(test, "wirelesssim");
  auto networkChannel = co_await openService(test, "network");
  if (!stationChannel.valid() || !simulatorChannel.valid() || !networkChannel.valid()) {
    test.check(stationChannel.valid(), "no wireless ethernet device: the simulator did not bind");
    test.check(simulatorChannel.valid(), "the wirelesssim service did not open");
    test.check(networkChannel.valid(), "the network service did not open");
    finish();
    co_return;
  }

  base::rpc::Client stationTransport(test.executor, stationChannel.handle(),
                                     rpc::Ethernet::kInterfaceId);
  rpc::Ethernet::Client station(stationTransport);
  stationTransport.start();
  base::rpc::Client simulatorTransport(test.executor, simulatorChannel.handle(),
                                       rpc::WirelessSim::kInterfaceId);
  rpc::WirelessSim::Client simulator(simulatorTransport);
  simulatorTransport.start();
  base::rpc::Client networkTransport(test.executor, networkChannel.handle(),
                                     rpc::Network::kInterfaceId);
  rpc::Network::Client network(networkTransport);
  networkTransport.start();

  auto controlled = co_await station.wirelessRequest().send();
  if (!controlled.ok()) {
    test.check(false, "Ethernet.wireless failed on the station");
    stationTransport.stop();
    simulatorTransport.stop();
    networkTransport.stop();
    finish();
    co_return;
  }
  base::Channel radioChannel{base::ChannelRef(controlled.handles.control)};
  base::rpc::Client radioTransport(test.executor, radioChannel.handle(),
                                   rpc::Wireless::kInterfaceId);
  rpc::Wireless::Client radio(radioTransport);
  radioTransport.start();

  test.abandon = [&] {
    radioTransport.stop();
    stationTransport.stop();
    simulatorTransport.stop();
    networkTransport.stop();
  };

  // Each step that later ones depend on ends the sequence when it fails, and so does the watchdog,
  // since it stops the connections the remaining steps would use.
  do {
    // The access point, bridged to the uplink QEMU serves 10.0.3.0/24 on.
    auto add = simulator.addAccessPointRequest();
    add.setSsid(capnp::Data::Reader(reinterpret_cast<const uint8_t *>(kSsid), strlen(kSsid)));
    add.setChannel(kChannel);
    add.setPmk(capnp::Data::Reader(pmk, sizeof(pmk)));
    add.setUplink(capnp::Data::Reader(uplink, sizeof(uplink)));
    add.setSignal(kSignal);
    auto added = co_await add.send();
    test.check(added.ok() && added.results().getBssid().size() == 6,
               "the access point could not be added");
    if (!added.ok() || added.results().getBssid().size() != 6) {
      break;
    }
    uint8_t bssid[6];
    memcpy(bssid, added.results().getBssid().begin(), 6);

    auto described = co_await radio.infoRequest().send();
    test.check(described.ok() && same(described.results().getAddress(), stationAddress, 6),
               "Wireless.info does not give the station's address");
    auto hasChannel = false;
    if (described.ok()) {
      for (auto channel : described.results().getChannels()) {
        hasChannel |= channel.getNumber() == kChannel && channel.getFrequency() == 2437 &&
                      channel.getBand() == ::Wireless::Band::BAND2_GHZ;
      }
    }
    test.check(hasChannel, "Wireless.info does not list channel 6 at 2437 MHz");

    // A scan while idle hears the access point.
    auto scanned = co_await radio.scanRequest().send();
    auto heard = false;
    if (scanned.ok()) {
      for (auto network : scanned.results().getNetworks()) {
        if (same(network.getBssid(), bssid, 6)) {
          heard = same(network.getSsid(), kSsid, strlen(kSsid)) &&
                  network.getSecurity() == ::Wireless::Security::WPA2_PERSONAL &&
                  network.getChannel().getNumber() == kChannel && network.getSignal() == kSignal;
        }
      }
    }
    test.check(scanned.ok(), "the scan failed");
    test.check(heard, "the scan did not hear the access point as configured");

    auto join = [&](const uint8_t (&key)[32]) {
      auto request = radio.joinRequest();
      request.setSsid(capnp::Data::Reader(reinterpret_cast<const uint8_t *>(kSsid), strlen(kSsid)));
      request.setSecurity(::Wireless::Security::WPA2_PERSONAL);
      request.setPmk(capnp::Data::Reader(key, sizeof(key)));
      return request.send();
    };

    // The wrong passphrase: the access point gives up on the handshake, and the radio stops trying.
    test.check((co_await join(wrongPmk)).ok(), "joining with the wrong key was refused outright");
    test.check(co_await waitForStatus(radio,
                                      [](auto status) {
                                        return status.getState() == ::Wireless::State::IDLE &&
                                               status.getFailure() ==
                                                   ::Wireless::Failure::WRONG_KEY;
                                      }),
               "the wrong key was not reported as one");

    // The right one.
    test.check((co_await join(pmk)).ok(), "joining was refused");
    auto joined = co_await waitForStatus(
        radio, [&](auto status) { return status.getState() == ::Wireless::State::JOINED; });
    test.check(joined, "the station did not join");
    if (!joined || test.expired) {
      break;
    }
    auto status = co_await radio.statusRequest().send();
    test.check(status.ok() && same(status.results().getBssid(), bssid, 6) &&
                   status.results().getChannel().getNumber() == kChannel &&
                   status.results().getFailure() == ::Wireless::Failure::NONE,
               "the joined status does not name the access point");

    auto link = co_await station.linkStateRequest().send();
    test.check(link.ok() && link.results().getState() == ::Ethernet::Link::UP,
               "the station's link is not up once joined");

    // DHCP over the air, from the uplink's QEMU network.
    auto leased = co_await waitForConfiguration(network, [&](auto configuration) {
      for (auto interface : configuration.getInterfaces()) {
        if (!same(interface.getHardwareAddress(), stationAddress, 6)) {
          continue;
        }
        for (auto address : interface.getAddresses()) {
          auto bytes = address.getAddress();
          if (bytes.isIpv4() && bytes.getIpv4().size() == 4 &&
              !memcmp(bytes.getIpv4().begin(), kUplinkGateway, 3) &&
              address.getOrigin() == ::Network::Origin::DHCP) {
            return true;
          }
        }
      }
      return false;
    });
    test.check(leased, "the station was not leased an address in 10.0.3.0/24");
    if (!leased || test.expired) {
      break;
    }

    auto echo = [&] {
      auto request = network.echoRequest();
      auto bytes = request.initDestination().initIpv4(4);
      memcpy(bytes.begin(), kUplinkGateway, 4);
      request.setTimeoutMilliseconds(5000);
      return request.send();
    };
    test.check((co_await echo()).ok(), "echo to 10.0.3.2 over the air was not answered");

    // Wired and wireless together: off-link traffic stays on the wired interface QEMU's own network
    // leases while the radio is joined, moves to the radio when the wired interface is disabled,
    // and comes back when it returns.
    std::string stationName, wiredName;
    uint8_t wiredAddress[6] = {};
    auto both = co_await waitForConfiguration(network, [&](auto configuration) {
      for (auto interface : configuration.getInterfaces()) {
        if (same(interface.getHardwareAddress(), stationAddress, 6)) {
          stationName = interface.getName();
        }
        for (auto address : interface.getAddresses()) {
          auto bytes = address.getAddress();
          if (bytes.isIpv4() && bytes.getIpv4().size() == 4 && bytes.getIpv4()[2] == 2 &&
              address.getOrigin() == ::Network::Origin::DHCP &&
              interface.getHardwareAddress().size() == 6) {
            wiredName = interface.getName();
            memcpy(wiredAddress, interface.getHardwareAddress().begin(), 6);
          }
        }
      }
      return !stationName.empty() && !wiredName.empty() &&
             defaultsThrough(configuration, wiredName);
    });
    test.check(both, "off-link traffic does not leave through the wired interface with both up");
    if (both) {
      settings::Diagnostic networkError;
      auto networkSettings = settings::domain::open({}, "system.network", networkError);
      auto wiredKey = "interfaces." + addressText(wiredAddress);
      auto disabled =
          networkSettings &&
          networkSettings->set(wiredKey + ".enabled", settings::Value(false), networkError) &&
          networkSettings->save(networkError);
      test.check(disabled, "the wired interface could not be disabled");
      if (disabled) {
        test.check(co_await waitForConfiguration(network,
                                                 [&](auto configuration) {
                                                   return defaultsThrough(configuration,
                                                                          stationName);
                                                 }),
                   "off-link traffic did not move to the radio without the wired interface");
        test.check(networkSettings->reset(wiredKey, networkError) &&
                       networkSettings->save(networkError),
                   "the wired interface could not be enabled again");
        test.check(co_await waitForConfiguration(network,
                                                 [&](auto configuration) {
                                                   return defaultsThrough(configuration, wiredName);
                                                 }),
                   "off-link traffic did not return to the wired interface");
      }
    }

    // A new group key, and traffic after it.
    auto rekey = simulator.rekeyRequest();
    rekey.setBssid(capnp::Data::Reader(bssid, sizeof(bssid)));
    test.check((co_await rekey.send()).ok(), "the access point could not change its group key");
    test.check((co_await echo()).ok(), "echo after a group rekey was not answered");

    // The access point switched off: the station notices and goes back to looking for it.
    auto remove = simulator.removeAccessPointRequest();
    remove.setBssid(capnp::Data::Reader(bssid, sizeof(bssid)));
    test.check((co_await remove.send()).ok(), "the access point could not be removed");
    if (test.expired) {
      break;
    }
    test.check(co_await waitForStatus(radio,
                                      [](auto status) {
                                        auto failure = status.getFailure();
                                        return status.getState() == ::Wireless::State::JOINING &&
                                               (failure == ::Wireless::Failure::LOST ||
                                                failure == ::Wireless::Failure::DEAUTHENTICATED);
                                      }),
               "losing the access point was not reported");

    test.check((co_await radio.leaveRequest().send()).ok(), "leaving failed");
    test.check(co_await waitForStatus(
                   radio, [](auto status) { return status.getState() == ::Wireless::State::IDLE; }),
               "the radio did not go idle after leaving");
  } while (false);

  test.abandon = {};
  radioTransport.stop();
  stationTransport.stop();
  simulatorTransport.stop();
  networkTransport.stop();
  finish();
}
} // namespace
} // namespace desktop::wireless_test

int useWireless() {
  auto uplink = desktop::base::commandLineOption("wirelesstest");
  if (!uplink) {
    return 0;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::wireless_test::Test test{executor, failures};
  executor.spawn(desktop::wireless_test::watchdog(test));
  executor.spawn(desktop::wireless_test::exercise(test, *uplink));
  executor.run();
  executor.drain();
  return failures;
}
