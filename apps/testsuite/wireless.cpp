/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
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
#include <keys.capnp.h>
#include <keys.rpc.h>
#include <network.capnp.h>
#include <network.rpc.h>
#include <openssl/evp.h>
#include <optional>
#include <settings/registry.h>
#include <string>
#include <wireless.capnp.h>
#include <wireless.rpc.h>
#include <wirelessnetworks.capnp.h>
#include <wirelessnetworks.rpc.h>
#include <wirelesssim.capnp.h>
#include <wirelesssim.rpc.h>

// Wi-Fi against the simulated radio: the station scans, fails to join with the wrong passphrase,
// joins with the right one, gets a lease from QEMU through the simulated access point's uplink,
// reaches the uplink's gateway, leaves off-link traffic on the wired interface until that goes,
// survives a group rekey and its kill switch, and notices the access point going away. Runs where
// tools/run.py named the uplink with wirelesstest=. See drivers/wireless.md.
//
// useWireless drives the radio's Wireless interface directly, so the wireless service is told to
// leave the radio alone for the length of it. useWirelessService then checks the service: joining a
// stored network when it appears, turning Wi-Fi off and on, roaming, rejoining, an open network, a
// hidden one and a wrong passphrase.

namespace desktop::wireless_test {
namespace {
constexpr const char kSsid[] = "DesktopTest";
constexpr const char kPassphrase[] = "correct horse battery staple";
constexpr const char kWrongPassphrase[] = "incorrect horse";
constexpr uint16_t kChannel = 6;

// The wireless service's networks, kept apart from useWireless's so neither leaves state the other
// reads.
constexpr const char kHomeSsid[] = "DesktopHome";
constexpr const char kCafeSsid[] = "DesktopCafe";
constexpr const char kHiddenSsid[] = "DesktopHidden";
constexpr int16_t kSignal = -45;

// QEMU's user network behind the uplink: tools/run.py gives it 10.0.3.0/24, so its gateway answers
// at 10.0.3.2.
constexpr uint8_t kUplinkGateway[4] = {10, 0, 3, 2};

// Losing the access point takes net80211 about 30 missed beacons and a 5-second probe, so the
// whole check is given longer than the other network suites.
constexpr uint64_t kDeadline = 90'000'000;

// The service's check waits for a roam, a lost access point and a wrong key's two handshake
// timeouts in turn.
constexpr uint64_t kServiceDeadline = 180'000'000;

struct Test {
  base::Executor &executor;
  int &failures;
  uint64_t deadline = kDeadline;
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
  test.timer.setAfter(std::chrono::microseconds(test.deadline));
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
  co_return opened.handles.service.take();
}

template <typename Wanted>
base::Async<bool> waitForWireless(rpc::WirelessNetworks::Client &service, Wanted wanted) {
  uint64_t since = 0;
  for (;;) {
    auto request = service.statusRequest();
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

// The wireless service's view of the radio with this address, or null when it has none yet.
template <typename Status>
auto radioOf(Status status, const uint8_t (&address)[6])
    -> std::optional<decltype(status.getRadios()[0])> {
  for (auto radio : status.getRadios()) {
    if (same(radio.getAddress(), address, 6)) {
      return radio;
    }
  }
  return std::nullopt;
}

// Waits until the wireless service says whether it manages the radio.
base::Async<bool> waitForService(Test &test, const uint8_t (&address)[6], bool managed) {
  auto opened = co_await base::openService(test.executor, "wireless");
  if (!opened.ok()) {
    co_return false;
  }
  base::Channel channel = opened.handles.service.take();
  base::rpc::Client transport(test.executor, std::move(channel),
                              rpc::WirelessNetworks::kInterfaceId);
  rpc::WirelessNetworks::Client service(transport);
  transport.start();
  auto abandon = test.abandon;
  test.abandon = [&] {
    if (abandon) {
      abandon();
    }
    transport.stop();
  };
  auto done = co_await waitForWireless(service, [&](auto status) {
    auto radio = radioOf(status, address);
    return radio && radio->getManaged() == managed;
  });
  test.abandon = abandon;
  transport.stop();
  co_return done;
}

// The station: the ethernet device whose medium is wireless.
base::Async<base::Channel> findStation(Test &test, uint8_t (&address)[6]) {
  auto registryChannel = co_await openService(test, "devices");
  if (!registryChannel.valid()) {
    co_return base::Channel{};
  }
  base::rpc::Client registryTransport(test.executor, std::move(registryChannel),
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
      base::rpc::Client transport(test.executor, opened.handles.device.take(),
                                  rpc::Ethernet::kInterfaceId);
      rpc::Ethernet::Client ethernet(transport);
      transport.start();
      auto described = co_await ethernet.infoRequest().send();
      if (described.ok() && described.results().getMedium() == ::Ethernet::Medium::WIRELESS &&
          described.results().getAddress().size() == 6) {
        memcpy(address, described.results().getAddress().begin(), 6);
        found = transport.take();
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
    test.timer.setAfter(std::chrono::microseconds(0));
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

  base::rpc::Client stationTransport(test.executor, std::move(stationChannel),
                                     rpc::Ethernet::kInterfaceId);
  rpc::Ethernet::Client station(stationTransport);
  stationTransport.start();
  base::rpc::Client simulatorTransport(test.executor, std::move(simulatorChannel),
                                       rpc::WirelessSim::kInterfaceId);
  rpc::WirelessSim::Client simulator(simulatorTransport);
  simulatorTransport.start();
  base::rpc::Client networkTransport(test.executor, std::move(networkChannel),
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
  base::Channel radioChannel = controlled.handles.control.take();
  base::rpc::Client radioTransport(test.executor, std::move(radioChannel),
                                   rpc::Wireless::kInterfaceId);
  rpc::Wireless::Client radio(radioTransport);
  radioTransport.start();

  test.abandon = [&] {
    radioTransport.stop();
    stationTransport.stop();
    simulatorTransport.stop();
    networkTransport.stop();
  };

  // The wireless service manages every radio it finds; this one is left to the test in its
  // settings, and the service is waited for until it says it let go.
  settings::Diagnostic error;
  auto wirelessSettings = settings::domain::open({}, "system.wireless", error);
  auto radioKey = "radios." + addressText(stationAddress);
  auto released = wirelessSettings &&
                  wirelessSettings->set(radioKey + ".enabled", settings::Value(false), error) &&
                  wirelessSettings->save(error);
  test.check(released, "the radio could not be left out of the wireless settings");
  if (released) {
    test.check(co_await waitForService(test, stationAddress, false),
               "the wireless service did not let the radio go");
  }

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

    // The simulated radios negotiate only 802.11a/b/g, heard at the signal the access point was
    // added with. Reading again measures afresh without advancing the generation.
    test.check(
        status.ok() && status.results().getSignal() == kSignal && status.results().hasRate() &&
            status.results().getRate().getStandard() == ::Wireless::Standard::LEGACY &&
            status.results().getRate().getWidth() == 20 && status.results().getBitsPerSecond() > 0,
        "the joined status does not report the signal and a legacy rate");
    auto again = co_await radio.statusRequest().send();
    test.check(again.ok() && status.ok() &&
                   again.results().getGeneration() == status.results().getGeneration(),
               "measuring the status again advanced its generation");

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

    // What the radio received is counted: the frames the lease and echo came in, and the key
    // handshake's messages.
    auto counted = co_await radio.statusRequest().send();
    test.check(counted.ok() && counted.results().getReceived().getFrames() > 0 &&
                   counted.results().getReceived().getKeyMessages() > 0,
               "the joined status does not count the frames and key messages the radio received");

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

    // The kill switch stops the radio without counting the network lost, refuses scans, and lets
    // it rejoin once released.
    auto kill = [&](bool on) {
      auto request = simulator.setKillSwitchRequest();
      request.setOn(on);
      return request.send();
    };
    test.check((co_await kill(true)).ok(), "the kill switch could not be set");
    test.check(co_await waitForStatus(radio,
                                      [](auto status) {
                                        return status.getRadioOff() &&
                                               status.getState() == ::Wireless::State::JOINING &&
                                               status.getFailure() == ::Wireless::Failure::NONE;
                                      }),
               "the kill switch did not turn the radio off");
    auto killedScan = co_await radio.scanRequest().send();
    test.check(!killedScan.ok() && killedScan.status() == SystemCallError::kNotReady,
               "a radio its kill switch holds off scanned");
    test.check((co_await kill(false)).ok(), "the kill switch could not be released");
    test.check(co_await waitForStatus(radio,
                                      [](auto status) {
                                        return !status.getRadioOff() &&
                                               status.getState() == ::Wireless::State::JOINED;
                                      }),
               "the radio did not rejoin once its kill switch was released");
    if (test.expired) {
      break;
    }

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
  if (wirelessSettings) {
    test.check(wirelessSettings->reset(radioKey, error) && wirelessSettings->save(error),
               "the radio could not be given back to the wireless service");
  }
  finish();
}
// The wireless service against simulated access points: a stored network joined when it appears,
// with a lease through the uplink; a roam to the second access point of that network as their
// signals cross; a rejoin to the first when the second goes; an open network and a hidden one
// joined and remembered by request; a wrong passphrase neither joined nor remembered; and leaving
// and forgetting.
base::Task exerciseService(Test &test, const std::string &uplinkText) {
  auto finish = [&] {
    test.done = true;
    test.timer.setAfter(std::chrono::microseconds(0));
  };

  uint8_t uplink[6];
  uint8_t pmk[32];
  if (!parseAddress(uplinkText, uplink) || !pmkOf(kPassphrase, kHomeSsid, pmk)) {
    test.check(false, "wirelesstest= is not a hardware address, or PBKDF2 failed");
    finish();
    co_return;
  }

  uint8_t stationAddress[6];
  auto stationChannel = co_await findStation(test, stationAddress);
  auto simulatorChannel = co_await openService(test, "wirelesssim");
  auto serviceChannel = co_await openService(test, "wireless");
  auto networkChannel = co_await openService(test, "network");
  if (!stationChannel.valid() || !simulatorChannel.valid() || !serviceChannel.valid() ||
      !networkChannel.valid()) {
    test.check(stationChannel.valid(), "no wireless ethernet device: the simulator did not bind");
    test.check(simulatorChannel.valid(), "the wirelesssim service did not open");
    test.check(serviceChannel.valid(), "the wireless service did not open");
    test.check(networkChannel.valid(), "the network service did not open");
    finish();
    co_return;
  }

  base::rpc::Client simulatorTransport(test.executor, std::move(simulatorChannel),
                                       rpc::WirelessSim::kInterfaceId);
  rpc::WirelessSim::Client simulator(simulatorTransport);
  simulatorTransport.start();
  base::rpc::Client serviceTransport(test.executor, std::move(serviceChannel),
                                     rpc::WirelessNetworks::kInterfaceId);
  rpc::WirelessNetworks::Client service(serviceTransport);
  serviceTransport.start();
  base::rpc::Client networkTransport(test.executor, std::move(networkChannel),
                                     rpc::Network::kInterfaceId);
  rpc::Network::Client network(networkTransport);
  networkTransport.start();
  test.abandon = [&] {
    simulatorTransport.stop();
    serviceTransport.stop();
    networkTransport.stop();
  };

  auto ssidOf = [](const char *ssid) {
    return capnp::Data::Reader(reinterpret_cast<const uint8_t *>(ssid), strlen(ssid));
  };
  auto addAccessPoint = [&](const char *ssid, uint16_t channel, const uint8_t *key, bool bridged,
                            int16_t signal, bool hidden, uint8_t (&bssid)[6]) -> base::Async<bool> {
    auto add = simulator.addAccessPointRequest();
    add.setSsid(ssidOf(ssid));
    add.setChannel(channel);
    if (key) {
      add.setPmk(capnp::Data::Reader(key, 32));
    }
    if (bridged) {
      add.setUplink(capnp::Data::Reader(uplink, sizeof(uplink)));
    }
    add.setSignal(signal);
    add.setHidden(hidden);
    auto added = co_await add.send();
    if (!added.ok() || added.results().getBssid().size() != 6) {
      co_return false;
    }
    memcpy(bssid, added.results().getBssid().begin(), 6);
    co_return true;
  };
  auto removeAccessPoint = [&](const uint8_t (&bssid)[6]) {
    auto remove = simulator.removeAccessPointRequest();
    remove.setBssid(capnp::Data::Reader(bssid, 6));
    return remove.send();
  };
  auto setSignal = [&](const uint8_t (&bssid)[6], int16_t signal) {
    auto set = simulator.setSignalRequest();
    set.setBssid(capnp::Data::Reader(bssid, 6));
    set.setSignal(signal);
    return set.send();
  };
  auto joinedThrough = [&](const char *ssid, const uint8_t (&bssid)[6]) {
    return waitForWireless(service, [&](auto status) {
      auto radio = radioOf(status, stationAddress);
      return radio && radio->getState() == ::Wireless::State::JOINED &&
             same(radio->getSsid(), ssid, strlen(ssid)) && same(radio->getBssid(), bssid, 6);
    });
  };
  auto knows = [&](auto status,
                   const char *ssid) -> std::optional<::WirelessNetworks::Known::Reader> {
    for (auto known : status.getKnown()) {
      if (same(known.getSsid(), ssid, strlen(ssid))) {
        return known;
      }
    }
    return std::nullopt;
  };
  auto setOff = [&](bool off) {
    auto request = service.setOffRequest();
    request.setOff(off);
    return request.send();
  };
  auto join = [&](const char *ssid, const char *passphrase, bool hidden) {
    auto request = service.joinRequest();
    request.setSsid(ssidOf(ssid));
    request.setSecurity(passphrase ? ::Wireless::Security::WPA2_PERSONAL
                                   : ::Wireless::Security::OPEN);
    if (passphrase) {
      request.setPassphrase(passphrase);
    }
    request.setHidden(hidden);
    return request.send();
  };
  auto joinKnown = [&](const char *ssid) {
    auto request = service.joinKnownRequest();
    request.setSsid(ssidOf(ssid));
    return request.send();
  };

  do {
    // The service manages the radio, and remembers nothing a failed run may have left.
    test.check(co_await waitForService(test, stationAddress, true),
               "the wireless service does not manage the radio");
    auto initial = co_await service.statusRequest().send();
    if (initial.ok()) {
      for (auto known : initial.results().getKnown()) {
        auto forget = service.forgetRequest();
        forget.setSsid(known.getSsid());
        (void)co_await forget.send();
      }
    }

    // A stored network, joined as soon as it is stored and heard, with a lease from the uplink.
    uint8_t first[6], second[6];
    auto added = co_await addAccessPoint(kHomeSsid, 6, pmk, true, -45, false, first);
    test.check(added, "the first access point could not be added");
    if (!added) {
      break;
    }
    char key[65];
    for (int i = 0; i < 32; ++i) {
      snprintf(key + i * 2, 3, "%02x", pmk[i]);
    }
    settings::Diagnostic error;
    auto settings = settings::domain::open({}, "system.wireless", error);
    settings::Value::Object stored;
    stored.emplace_back("ssid", settings::Value(kHomeSsid));
    stored.emplace_back("key", settings::Value(std::string(key)));
    auto saved =
        settings &&
        settings->set("networks",
                      settings::Value(settings::Value::Array{settings::Value(std::move(stored))}),
                      error) &&
        settings->save(error);
    test.check(saved, "the known network could not be stored");
    if (!saved || test.expired) {
      break;
    }
    auto joined = co_await joinedThrough(kHomeSsid, first);
    test.check(joined, "the stored network was not joined when it appeared");
    if (!joined || test.expired) {
      break;
    }
    auto leased = co_await waitForConfiguration(network, [&](auto configuration) {
      for (auto interface : configuration.getInterfaces()) {
        for (auto address : interface.getAddresses()) {
          auto bytes = address.getAddress();
          if (same(interface.getHardwareAddress(), stationAddress, 6) && bytes.isIpv4() &&
              bytes.getIpv4().size() == 4 && !memcmp(bytes.getIpv4().begin(), kUplinkGateway, 3)) {
            return true;
          }
        }
      }
      return false;
    });
    test.check(leased, "the stored network gave no lease");

    // The key written beside the network was moved to the key agent, which gives it to the
    // service and to this suite, which is given keys:wireless, and to no one else.
    {
      auto reread = settings::domain::open({}, "system.wireless", error);
      const auto *networks = reread ? reread->get("networks") : nullptr;
      auto inSettings = !networks || !networks->isArray() || networks->asArray().empty() ||
                        networks->asArray().front().find("key");
      test.check(!inSettings, "the network's key was left in the settings");
      auto channel = co_await openService(test, "keys");
      auto agentHolds = false;
      if (channel.valid()) {
        base::rpc::Client keysTransport(test.executor, std::move(channel), rpc::Keys::kInterfaceId);
        rpc::Keys::Client keys(keysTransport);
        keysTransport.start();
        auto held = co_await keys.wirelessKeysRequest().send();
        keysTransport.stop();
        for (auto network : held.results().getKeys()) {
          agentHolds =
              agentHolds ||
              ((network.getSsid().size() == strlen(kHomeSsid)) &&
               !memcmp(network.getSsid().begin(), kHomeSsid, strlen(kHomeSsid)) &&
               (network.getKey().size() == 32) && !memcmp(network.getKey().begin(), pmk, 32));
        }
      }
      test.check(agentHolds, "the key agent does not hold the network's key");
    }

    // Wi-Fi turned off leaves the network and refuses joins; turned on, the radio rejoins.
    test.check((co_await setOff(true)).ok(), "Wi-Fi could not be turned off");
    test.check(co_await waitForWireless(service,
                                        [&](auto status) {
                                          auto radio = radioOf(status, stationAddress);
                                          return status.getOff() && radio &&
                                                 radio->getState() == ::Wireless::State::IDLE;
                                        }),
               "turning Wi-Fi off did not leave the network");
    auto offJoin = co_await join(kHomeSsid, kPassphrase, false);
    test.check(!offJoin.ok() && offJoin.status() == SystemCallError::kNotReady,
               "a join was accepted with Wi-Fi off");
    auto offKnown = co_await joinKnown(kHomeSsid);
    test.check(!offKnown.ok() && offKnown.status() == SystemCallError::kNotReady,
               "a stored network join was accepted with Wi-Fi off");
    test.check((co_await setOff(false)).ok(), "Wi-Fi could not be turned on");
    test.check(co_await joinedThrough(kHomeSsid, first),
               "turning Wi-Fi on did not rejoin the stored network");
    if (test.expired) {
      break;
    }

    // A second access point of the network, heard weakly until the signals cross.
    test.check(co_await addAccessPoint(kHomeSsid, 40, pmk, true, -85, false, second),
               "the second access point could not be added");
    test.check((co_await setSignal(first, -85)).ok() && (co_await setSignal(second, -45)).ok(),
               "the signals could not be changed");
    test.check(co_await joinedThrough(kHomeSsid, second),
               "the radio did not roam to the stronger access point");
    if (test.expired) {
      break;
    }
    auto echo = network.echoRequest();
    memcpy(echo.initDestination().initIpv4(4).begin(), kUplinkGateway, 4);
    echo.setTimeoutMilliseconds(5000);
    test.check((co_await echo.send()).ok(), "echo to 10.0.3.2 after roaming was not answered");

    // The access point joined goes away: the radio finds the other one, weak as it is.
    test.check((co_await removeAccessPoint(second)).ok(), "the second access point could not go");
    test.check(co_await joinedThrough(kHomeSsid, first),
               "the radio did not rejoin through the remaining access point");
    test.check((co_await removeAccessPoint(first)).ok(), "the first access point could not go");
    if (test.expired) {
      break;
    }

    // An open network, joined by request and remembered as open.
    uint8_t cafe[6];
    test.check(co_await addAccessPoint(kCafeSsid, 11, nullptr, false, -50, false, cafe),
               "the open access point could not be added");
    auto cafeJoined = co_await join(kCafeSsid, nullptr, false);
    test.check(cafeJoined.ok() && cafeJoined.results().getFailure() == ::Wireless::Failure::NONE,
               "the open network could not be joined");
    auto cafeStatus = co_await service.statusRequest().send();
    test.check(cafeStatus.ok() && knows(cafeStatus.results(), kCafeSsid) &&
                   knows(cafeStatus.results(), kCafeSsid)->getSecurity() ==
                       ::Wireless::Security::OPEN,
               "the open network was not remembered");
    test.check((co_await removeAccessPoint(cafe)).ok(), "the open access point could not go");
    if (test.expired) {
      break;
    }

    // A hidden network: heard without its name, found by it, and joined by request. A wrong
    // passphrase first is reported and not remembered.
    uint8_t hiddenPmk[32], hidden[6];
    test.check(pmkOf(kPassphrase, kHiddenSsid, hiddenPmk), "PBKDF2 failed");
    test.check(co_await addAccessPoint(kHiddenSsid, 1, hiddenPmk, false, -50, true, hidden),
               "the hidden access point could not be added");
    auto leave = co_await service.leaveRequest().send();
    test.check(leave.ok(), "leaving failed");
    auto scan = [&](const char *probe) {
      auto request = service.scanRequest();
      if (probe) {
        request.setSsid(ssidOf(probe));
      }
      return request.send();
    };
    auto listed = co_await scan(nullptr);
    auto nameless = false;
    if (listed.ok()) {
      for (auto heard : listed.results().getNetworks()) {
        nameless |= heard.getSsid().size() == 0 && heard.getChannel().getNumber() == 1;
      }
    }
    test.check(nameless, "the hidden network was not heard without its name");
    auto probed = co_await scan(kHiddenSsid);
    auto named = false;
    if (probed.ok()) {
      for (auto heard : probed.results().getNetworks()) {
        named |= same(heard.getSsid(), kHiddenSsid, strlen(kHiddenSsid)) &&
                 heard.getSecurity() == ::Wireless::Security::WPA2_PERSONAL && !heard.getKnown();
      }
    }
    test.check(named, "probing did not find the hidden network by its name");

    auto wrong = co_await join(kHiddenSsid, kWrongPassphrase, true);
    test.check(wrong.ok() && wrong.results().getFailure() == ::Wireless::Failure::WRONG_KEY,
               "a wrong passphrase was not reported as one");
    auto afterWrong = co_await service.statusRequest().send();
    test.check(afterWrong.ok() && !knows(afterWrong.results(), kHiddenSsid),
               "a network joined with a wrong passphrase was remembered");
    if (test.expired) {
      break;
    }

    auto right = co_await join(kHiddenSsid, kPassphrase, true);
    test.check(right.ok() && right.results().getFailure() == ::Wireless::Failure::NONE,
               "the hidden network could not be joined");
    auto afterRight = co_await service.statusRequest().send();
    test.check(afterRight.ok() && knows(afterRight.results(), kHiddenSsid) &&
                   knows(afterRight.results(), kHiddenSsid)->getHidden(),
               "the hidden network was not remembered as hidden");

    // A picker can rejoin a saved hidden network without reading its key or asking for it again.
    test.check((co_await service.leaveRequest().send()).ok(), "leaving the hidden network failed");
    auto rejoined = co_await joinKnown(kHiddenSsid);
    test.check(rejoined.ok() && rejoined.results().getFailure() == ::Wireless::Failure::NONE,
               "rejoining a saved hidden network without its passphrase failed");
    test.check(co_await joinedThrough(kHiddenSsid, hidden),
               "the saved hidden network did not rejoin through its access point");
    // Forgetting leaves the network a radio is joined to.
    auto forget = service.forgetRequest();
    forget.setSsid(ssidOf(kHiddenSsid));
    test.check((co_await forget.send()).ok(), "the hidden network could not be forgotten");
    test.check(co_await waitForWireless(service,
                                        [&](auto status) {
                                          auto radio = radioOf(status, stationAddress);
                                          return radio &&
                                                 radio->getState() == ::Wireless::State::IDLE &&
                                                 !knows(status, kHiddenSsid);
                                        }),
               "forgetting the joined network did not leave it");
    auto unknown = co_await joinKnown(kHiddenSsid);
    test.check(!unknown.ok() && unknown.status() == SystemCallError::kNotFound,
               "a forgotten network could still be joined with its saved key");
    (void)co_await removeAccessPoint(hidden);

    auto paused = co_await service.leaveRequest().send();
    auto pausedStatus = co_await service.statusRequest().send();
    auto radio = pausedStatus.ok() ? radioOf(pausedStatus.results(), stationAddress) : std::nullopt;
    test.check(paused.ok() && radio && radio->getPaused(), "leaving did not pause the radio");
  } while (false);

  // Nothing remembered outlives the check, and Wi-Fi is left on.
  (void)co_await setOff(false);
  auto remaining = co_await service.statusRequest().send();
  if (remaining.ok()) {
    for (auto known : remaining.results().getKnown()) {
      auto forget = service.forgetRequest();
      forget.setSsid(known.getSsid());
      (void)co_await forget.send();
    }
  }

  test.abandon = {};
  simulatorTransport.stop();
  serviceTransport.stop();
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

int useWirelessService() {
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
  test.deadline = desktop::wireless_test::kServiceDeadline;
  executor.spawn(desktop::wireless_test::watchdog(test));
  executor.spawn(desktop::wireless_test::exerciseService(test, *uplink));
  executor.run();
  executor.drain();
  return failures;
}
