/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/channel.h>
#include <base/commandline.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <ethernet.capnp.h>
#include <ethernet.rpc.h>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <netinet/in.h>
#include <network.capnp.h>
#include <network.rpc.h>
#include <network/socket.h>
#include <optional>
#include <poll.h>
#include <settings/registry.h>
#include <string>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace desktop::network_test {
namespace {
// QEMU's user-mode network: the gateway it answers ARP for, and the address its DHCP server would
// give the guest. Nothing here needs DHCP; the gateway answers a request from any address on its
// subnet.
constexpr uint8_t kGateway[4] = {10, 0, 2, 2};
constexpr uint8_t kGuest[4] = {10, 0, 2, 15};

// A subnet's gateway, which answers ARP, and an address on it to ask from: QEMU's user-mode
// network, and the one run.py gives the USB adapter it plugs in for useUsbEthernet, the uplink
// taking 10.0.3.0/24.
struct Subnet {
  uint8_t gateway[4];
  uint8_t guest[4];
};
constexpr Subnet kUserNetwork{{10, 0, 2, 2}, {10, 0, 2, 15}};
constexpr Subnet kUsbNetwork{{10, 0, 4, 2}, {10, 0, 4, 15}};

// Its IPv6 side: the prefix its router advertises, the router's address in it, and the prefix every
// link-local address has.
constexpr uint8_t kSitePrefix[8] = {0xfe, 0xc0, 0, 0, 0, 0, 0, 0};
constexpr uint8_t kRouter6[16] = {0xfe, 0xc0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2};
constexpr uint8_t kLinkLocalPrefix[8] = {0xfe, 0x80, 0, 0, 0, 0, 0, 0};

constexpr uint16_t kTypeArp = 0x0806;
constexpr uint16_t kArpRequest = 1;
constexpr uint16_t kArpReply = 2;

// The shortest Ethernet frame without its check sequence. An ARP packet is shorter, and padding it
// is the sender's job.
constexpr uint32_t kMinimumFrame = 60;

// How long the whole check may take before its waits are abandoned. QEMU answers at once; this only
// turns a lost frame into a failure rather than a hung suite.
constexpr uint64_t kDeadline = 20'000'000;

void put16(uint8_t *at, uint16_t value) {
  at[0] = static_cast<uint8_t>(value >> 8);
  at[1] = static_cast<uint8_t>(value);
}

uint16_t get16(const uint8_t *at) { return static_cast<uint16_t>((at[0] << 8) | at[1]); }

// A broadcast ARP request asking who has the gateway's address.
void writeRequest(uint8_t *frame, const uint8_t *address, const Subnet &subnet) {
  memset(frame, 0, kMinimumFrame);
  memset(frame, 0xff, 6);
  memcpy(frame + 6, address, 6);
  put16(frame + 12, kTypeArp);

  auto arp = frame + 14;
  put16(arp, 1);
  put16(arp + 2, 0x0800);
  arp[4] = 6;
  arp[5] = 4;
  put16(arp + 6, kArpRequest);
  memcpy(arp + 8, address, 6);
  memcpy(arp + 14, subnet.guest, 4);
  memcpy(arp + 24, subnet.gateway, 4);
}

// Whether a frame is the gateway's answer to that request.
bool isReply(const uint8_t *frame, uint32_t length, const uint8_t *address, const Subnet &subnet) {
  if (length < 42 || get16(frame + 12) != kTypeArp || memcmp(frame, address, 6)) {
    return false;
  }

  auto arp = frame + 14;
  return get16(arp + 6) == kArpReply && !memcmp(arp + 14, subnet.gateway, 4) &&
         !memcmp(arp + 18, address, 6);
}

struct Test {
  base::Executor &executor;
  int &failures;
  base::Timer timer = base::Timer::create();
  bool done = false;
  bool expired = false;

  // The network the device under test is on, and that device's address, when the test wants one
  // in particular rather than the first wired device.
  Subnet subnet = kUserNetwork;
  std::optional<std::string> wanted;
  uint64_t deadline = kDeadline;

  // Stops whichever connection is waiting, so an abandoned wait fails rather than hangs.
  std::function<void()> abandon;

  void check(bool okay, const char *message) {
    // Logged rather than printed, so a headless run's console says which check failed.
    if (!okay) {
      base::logError("Network check failed: %s.", message);
      ++failures;
    }
  }
};

// Ends the executor once the test is done, or abandons the test's waits at the deadline first.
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

// Claims the frame path on `device`, asks the gateway for its address and waits for the answer,
// then closes. False if it stopped early. Every buffer received is returned with the next receive.
base::Async<bool> exchange(Test &test, rpc::Ethernet::Client &device, const uint8_t *address,
                           uint32_t headroom) {
  auto opened = co_await device.openRequest().send();
  if (!opened.ok()) {
    test.check(false, "open failed");
    co_return false;
  }

  auto stride = opened.results().getStride();
  auto bufferSize = opened.results().getBufferSize();
  auto receiveBuffers = opened.results().getReceiveBuffers();
  auto transmitBuffers = opened.results().getTransmitBuffers();
  base::Pageset pages = opened.handles.pages.take();
  auto size = size_t{stride} * (receiveBuffers + transmitBuffers);
  if (!receiveBuffers || !transmitBuffers || bufferSize > stride || size > pages.size() ||
      headroom + kMinimumFrame > bufferSize) {
    test.check(false, "pool layout is inconsistent");
    co_return false;
  }

  auto mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
  auto *pool = reinterpret_cast<uint8_t *>(mapping.map(pages, size, MemoryPermissions::kReadWrite));
  test.check(base::pagesetRevoke(pages.handle()) == SystemCallError::kAccessDenied,
             "client received revocation authority");

  auto unheld = device.releaseRequest();
  unheld.initBuffers(1).set(0, receiveBuffers);
  test.check((co_await unheld.send()).status() == SystemCallError::kInvalid,
             "release of a buffer the client does not hold accepted");

  auto acquire = device.acquireRequest();
  acquire.setCount(1);
  auto acquired = co_await acquire.send();
  if (!acquired.ok() || acquired.results().getBuffers().size() != 1) {
    test.check(false, "acquire failed");
    co_return false;
  }

  auto buffer = acquired.results().getBuffers()[0];
  if (buffer < receiveBuffers || buffer >= receiveBuffers + transmitBuffers) {
    test.check(false, "acquire granted a receive buffer");
    co_return false;
  }

  writeRequest(pool + size_t{buffer} * stride + headroom, address, test.subnet);
  auto transmit = device.transmitRequest();
  auto frame = transmit.initFrames(1)[0];
  frame.setBuffer(buffer);
  frame.setOffset(headroom);
  frame.setLength(kMinimumFrame);
  if (!(co_await transmit.send()).ok()) {
    test.check(false, "transmit failed");
    co_return false;
  }

  // Other traffic can arrive first, so frames are read until the answer or the deadline.
  std::vector<uint32_t> returned;
  auto answered = false;
  while (!answered) {
    auto receive = device.receiveRequest();
    auto list = receive.initReturned(static_cast<unsigned>(returned.size()));
    for (size_t index = 0; index < returned.size(); ++index) {
      list.set(static_cast<unsigned>(index), returned[index]);
    }
    returned.clear();

    auto received = co_await receive.send();
    if (!received.ok()) {
      test.check(false, "receive failed");
      co_return false;
    }

    for (auto frame : received.results().getFrames()) {
      if (frame.getBuffer() >= receiveBuffers ||
          uint64_t{frame.getOffset()} + frame.getLength() > bufferSize) {
        test.check(false, "a received frame is outside its buffer");
        co_return false;
      }

      auto bytes = pool + size_t{frame.getBuffer()} * stride + frame.getOffset();
      answered |= isReply(bytes, frame.getLength(), address, test.subnet);
      returned.push_back(frame.getBuffer());
    }
  }

  auto release = device.releaseRequest();
  auto list = release.initBuffers(static_cast<unsigned>(returned.size()));
  for (size_t index = 0; index < returned.size(); ++index) {
    list.set(static_cast<unsigned>(index), returned[index]);
  }
  test.check((co_await release.send()).ok(), "release of received buffers failed");
  test.check((co_await device.closeRequest().send()).ok(), "close failed");
  co_return true;
}

// Waits until the network service's configuration satisfies `wanted`. False if the connection
// failed, as it does when the watchdog abandons the wait.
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

bool listsInterface(::Network::ConfigurationResults::Reader configuration,
                    const std::string &name) {
  for (auto interface : configuration.getInterfaces()) {
    if (name == interface.getName().cStr()) {
      return true;
    }
  }
  return false;
}

// A TCP connection to run.py's echo server through the device `name`, once the network service has
// leased it the address the device's subnet gives, checked by one byte echoed. The descriptor, or
// -1 if there is none.
base::Async<int> holdConnection(Test &test, rpc::Network::Client &network, const std::string &name,
                                uint16_t port) {
  auto leased = co_await waitForConfiguration(network, [&](auto configuration) {
    for (auto interface : configuration.getInterfaces()) {
      if (name != interface.getName().cStr()) {
        continue;
      }
      for (auto address : interface.getAddresses()) {
        auto bytes = address.getAddress();
        if (bytes.isIpv4() && bytes.getIpv4().size() == 4 &&
            !memcmp(bytes.getIpv4().begin(), test.subnet.guest, 4)) {
          return true;
        }
      }
    }
    return false;
  });
  if (!leased) {
    test.check(false, "the network service did not lease the USB adapter its address");
    co_return -1;
  }

  auto connection = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in host{};
  host.sin_family = AF_INET;
  host.sin_port = htons(port);
  memcpy(&host.sin_addr, test.subnet.gateway, 4);
  char byte = 'u';
  pollfd ready{connection, POLLIN, 0};
  auto echoed = connection >= 0 &&
                !connect(connection, reinterpret_cast<sockaddr *>(&host), sizeof(host)) &&
                send(connection, &byte, 1, 0) == 1 && poll(&ready, 1, 5000) == 1 &&
                recv(connection, &byte, 1, 0) == 1 && byte == 'u';
  if (!echoed) {
    test.check(false, "no connection through the USB adapter to the host's echo server");
    if (connection >= 0) {
      close(connection);
    }
    co_return -1;
  }
  co_return connection;
}

std::string settingsKey(const uint8_t *address) {
  char key[32];
  snprintf(key, sizeof(key), "interfaces.%02x:%02x:%02x:%02x:%02x:%02x", address[0], address[1],
           address[2], address[3], address[4], address[5]);
  return key;
}

// /etc/resolv.conf, which PosixFs makes from the configuration each time it is opened. See
// services/files.md#settings-files.
std::string resolverFile() {
  std::string text;
  int file = open("/etc/resolv.conf", O_RDONLY);
  if (file >= 0) {
    char buffer[1024];
    ssize_t got;
    while ((got = read(file, buffer, sizeof(buffer))) > 0) {
      text.append(buffer, static_cast<size_t>(got));
    }
    close(file);
  }
  return text;
}

// Claims and releases the frame path every way a client can, with one ARP exchange in between.
base::Async<bool> exerciseFramePath(Test &test, rpc::Ethernet::Client &one,
                                    rpc::Ethernet::Client &two,
                                    std::unique_ptr<base::rpc::Client> &secondTransport,
                                    const uint8_t *address, uint32_t headroom) {
  // The previous owner's disconnect reaches the driver on its own schedule.
  auto timer = base::Timer::create();
  for (unsigned attempt = 0; attempt < 100; ++attempt) {
    auto free = co_await one.openRequest().send();
    if (free.ok()) {
      base::Pageset pages = free.handles.pages.take();
      test.check((co_await one.closeRequest().send()).ok(), "close of a free frame path failed");
      break;
    }
    if (free.status() != SystemCallError::kNotReady) {
      break;
    }
    timer.setAfter(std::chrono::microseconds(10'000));
    (void)co_await base::Awaitable(test.executor, timer.handle());
  }

  // One owner at a time: the second connection is refused while the first holds the frame path,
  // and gets it once the first closes.
  auto opened = co_await one.openRequest().send();
  test.check(opened.ok(), "first open failed");
  if (opened.ok()) {
    base::Pageset pages = opened.handles.pages.take();
    test.check((co_await two.openRequest().send()).status() == SystemCallError::kNotReady,
               "second owner accepted");
    test.check((co_await one.closeRequest().send()).ok(), "close failed");
  }

  (void)co_await exchange(test, two, address, headroom);

  // Disconnecting must release the frame path without a close. Release is asynchronous to the
  // disconnect, so the first connection asks until it is free.
  auto held = co_await two.openRequest().send();
  test.check(held.ok(), "reopen after close failed");
  if (held.ok()) {
    base::Pageset pages = held.handles.pages.take();
    secondTransport.reset();

    auto status = SystemCallError::kNotReady;
    for (unsigned attempt = 0; attempt < 100 && status == SystemCallError::kNotReady; ++attempt) {
      auto reopened = co_await one.openRequest().send();
      status = reopened.status();
      if (reopened.ok()) {
        base::Pageset reopenedPages = reopened.handles.pages.take();
        test.check((co_await one.closeRequest().send()).ok(), "close after reopen failed");
        break;
      }
      timer.setAfter(std::chrono::microseconds(10'000));
      (void)co_await base::Awaitable(test.executor, timer.handle());
    }
    test.check(status == SystemCallError::kSuccess, "disconnect did not release the frame path");
  }
  co_return true;
}

base::Task exercise(Test &test) {
  auto finish = [&] {
    test.done = true;
    test.timer.setAfter(std::chrono::microseconds(0));
  };

  auto registryOpened = co_await base::openService(test.executor, "devices");
  if (!registryOpened.ok()) {
    test.check(false, "device registry did not open");
    finish();
    co_return;
  }

  base::Channel registryChannel = registryOpened.handles.service.take();
  base::rpc::Client registryTransport(test.executor, std::move(registryChannel),
                                      rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client devices(registryTransport);
  registryTransport.start();

  test.abandon = [&] { registryTransport.stop(); };

  // The device wanted, or else the first wired device that is neither the simulated radio's uplink,
  // which the network service leaves alone for WirelessSim to claim (see drivers/wireless.md), nor
  // the USB adapter useUsbEthernet plugs in. Empty if there is none in `listed`.
  auto uplink = base::commandLineOption("wirelesstest");
  auto adapter = base::commandLineOption("usbnettest");
  auto choose = [&](capnp::List<capnp::Text>::Reader listed) -> base::Async<std::string> {
    for (auto device : listed) {
      auto open = devices.openRequest();
      open.setName(device);
      auto opened = co_await open.send();
      if (!opened.ok()) {
        continue;
      }
      base::Channel channel = opened.handles.device.take();
      base::rpc::Client transport(test.executor, std::move(channel), rpc::Ethernet::kInterfaceId);
      rpc::Ethernet::Client ethernet(transport);
      transport.start();
      auto described = co_await ethernet.infoRequest().send();
      transport.stop();
      if (!described.ok() || described.results().getMedium() != ::Ethernet::Medium::WIRED ||
          described.results().getAddress().size() != 6) {
        continue;
      }
      auto address = described.results().getAddress();
      char text[18];
      snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x", address[0], address[1],
               address[2], address[3], address[4], address[5]);
      auto chosen = test.wanted ? (*test.wanted == text)
                                : !(uplink && *uplink == text) && !(adapter && *adapter == text);
      if (chosen) {
        co_return std::string(device.cStr());
      }
    }
    co_return std::string();
  };

  // The USB adapter is plugged in now, and waited for until a driver has published it.
  std::string name;
  if (test.wanted) {
    base::logInfo("USB-NET plug");
    uint64_t generation = 0;
    while (name.empty()) {
      auto watch = devices.watchRequest();
      watch.setClass("ethernet");
      watch.setGeneration(generation);
      auto watched = co_await watch.send();
      if (!watched.ok()) {
        break;
      }
      generation = watched.results().getGeneration();
      name = co_await choose(watched.results().getDevices());
    }
    if (name.empty()) {
      test.check(false, "the USB network adapter was plugged in but no driver published it");
      base::logInfo("USB-NET unplug");
      registryTransport.stop();
      finish();
      co_return;
    }
  } else {
    auto list = devices.listRequest();
    list.setClass("ethernet");
    auto listed = co_await list.send();
    if (!listed.ok() || !listed.results().getDevices().size()) {
      test.check(listed.ok() && base::commandLineOption("nettest") != "required",
                 "a network device was attached but no driver bound");
      registryTransport.stop();
      finish();
      co_return;
    }
    name = co_await choose(listed.results().getDevices());
    if (name.empty()) {
      test.check(false, "no wired network device other than the uplink");
      registryTransport.stop();
      finish();
      co_return;
    }
  }

  auto connect = [&]() -> base::Async<base::Channel> {
    auto open = devices.openRequest();
    open.setName(name);
    auto opened = co_await open.send();
    if (!opened.ok()) {
      co_return base::Channel{};
    }
    co_return opened.handles.device.take();
  };

  auto first = co_await connect();
  auto second = co_await connect();
  if (!first.valid() || !second.valid()) {
    test.check(false, "device did not open");
    if (test.wanted) {
      base::logInfo("USB-NET unplug");
    }
    registryTransport.stop();
    finish();
    co_return;
  }

  base::rpc::Client firstTransport(test.executor, std::move(first), rpc::Ethernet::kInterfaceId);
  rpc::Ethernet::Client one(firstTransport);
  firstTransport.start();
  auto secondTransport = std::make_unique<base::rpc::Client>(test.executor, std::move(second),
                                                             rpc::Ethernet::kInterfaceId);
  rpc::Ethernet::Client two(*secondTransport);
  secondTransport->start();
  test.abandon = [&] {
    firstTransport.stop();
    if (secondTransport) {
      secondTransport->stop();
    }
  };

  auto described = co_await one.infoRequest().send();
  if (!described.ok() || described.results().getAddress().size() != 6) {
    test.check(false, "info failed");
  } else {
    auto results = described.results();
    uint8_t address[6];
    memcpy(address, results.getAddress().begin(), sizeof(address));
    test.check(!(address[0] & 1), "address is not unicast");
    test.check(results.getMtu() >= 576 && results.getMaxFrame() >= results.getMtu() + 14,
               "MTU or maximum frame is too small");
    auto headroom = results.getHeadroom();

    // The user-mode network's link is up from the start, but a driver may only learn so after
    // binding, so this waits for the transition if it has not happened.
    auto link = co_await one.linkStateRequest().send();
    while (link.ok() && link.results().getState() != ::Ethernet::Link::UP) {
      auto request = one.linkStateRequest();
      request.setSince(link.results().getGeneration());
      link = co_await request.send();
    }
    test.check(link.ok() && link.results().getGeneration(), "link did not come up");

    // The network service claims every enabled interface, so this one is disabled in its settings
    // for the length of the check and given back at the end. The service is waited for both ways,
    // since it starts at boot alongside the suite and follows settings asynchronously.
    auto networkOpened = co_await base::openService(test.executor, "network");
    if (!networkOpened.ok()) {
      test.check(false, "network service did not open");
    } else {
      base::Channel networkChannel = networkOpened.handles.service.take();
      base::rpc::Client networkTransport(test.executor, std::move(networkChannel),
                                         rpc::Network::kInterfaceId);
      rpc::Network::Client network(networkTransport);
      networkTransport.start();
      auto abandonDevice = test.abandon;
      test.abandon = [&] {
        abandonDevice();
        networkTransport.stop();
      };

      test.check(
          co_await waitForConfiguration(
              network, [&](auto configuration) { return listsInterface(configuration, name); }),
          "network service did not take the interface");

      settings::Diagnostic error;
      auto store = settings::domain::open({}, "system.network", error);
      auto key = settingsKey(address);
      auto disabled = store && store->set(key + ".enabled", settings::Value(false), error) &&
                      store->save(error);
      test.check(disabled, "interface could not be disabled in the network settings");
      if (disabled) {
        test.check(
            co_await waitForConfiguration(
                network, [&](auto configuration) { return !listsInterface(configuration, name); }),
            "network service did not let the interface go");
        (void)co_await exerciseFramePath(test, one, two, secondTransport, address, headroom);
        test.check(store->reset(key, error) && store->save(error),
                   "interface could not be enabled again in the network settings");
      }

      test.abandon = abandonDevice;
      networkTransport.stop();
    }
  }

  if (secondTransport) {
    secondTransport->stop();
  }
  firstTransport.stop();

  // Taking the adapter away removes its device. A connection through it is open as it goes, so
  // the network service, which ends the connection as the interface goes, would send its reset
  // through the frame pool of a driver that has let go of the device.
  if (test.wanted) {
    std::unique_ptr<base::rpc::Client> networkTransport;
    std::optional<rpc::Network::Client> network;
    int held = -1;
    auto echo = base::commandLineOption("netecho");
    if (echo && !echo->empty()) {
      auto opened = co_await base::openService(test.executor, "network");
      if (opened.ok()) {
        networkTransport = std::make_unique<base::rpc::Client>(
            test.executor, opened.handles.service.take(), rpc::Network::kInterfaceId);
        network.emplace(*networkTransport);
        networkTransport->start();
        test.abandon = [&] {
          registryTransport.stop();
          networkTransport->stop();
        };
        held = co_await holdConnection(test, *network, name,
                                       static_cast<uint16_t>(strtoul(echo->c_str(), nullptr, 10)));
      } else {
        test.check(false, "network service did not open");
      }
    }

    test.abandon = [&] {
      registryTransport.stop();
      if (networkTransport) {
        networkTransport->stop();
      }
    };
    base::logInfo("USB-NET unplug");
    auto present = true;
    uint64_t generation = 0;
    while (present) {
      auto watch = devices.watchRequest();
      watch.setClass("ethernet");
      watch.setGeneration(generation);
      auto watched = co_await watch.send();
      if (!watched.ok()) {
        break;
      }
      generation = watched.results().getGeneration();
      present = false;
      for (auto device : watched.results().getDevices()) {
        present |= name == device.cStr();
      }
    }
    test.check(!present, "the USB network adapter's device stayed after it was taken away");

    if (network) {
      // Answered by the process that answered before, which ended the connection rather than
      // crashing.
      test.check((co_await network->configurationRequest().send()).ok(),
                 "the network service ended when the USB adapter was taken away");
      networkTransport->stop();
    }
    if (held >= 0) {
      close(held);
    }
  }

  test.abandon = {};
  registryTransport.stop();
  finish();
}
// A client writes its transmit ring as it likes. A wrap marker skipping more than the client
// published is malformed like any other record, so the service drops what is left, moves its tail
// to the client's head and says so, rather than skipping on forever in the one thread that serves
// every socket. False if it did not.
base::Async<bool> refuseOverlongWrap(Test &test, rpc::Network::Client &network) {
  auto request = network.socketRequest();
  request.setFamily(::Network::Family::IPV4);
  request.setType(::Network::SocketType::DATAGRAM);
  auto opened = co_await request.send();
  if (!opened.ok()) {
    test.check(false, "a datagram socket did not open");
    co_return true;
  }

  // The channel is the socket, so it stays open until the end.
  base::Channel socket = opened.handles.socket.take();
  base::Pageset pages = opened.handles.pages.take();
  base::Event event = opened.handles.event.take();
  auto size = pages.size();
  auto mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
  auto *start = reinterpret_cast<uint8_t *>(mapping.map(
      pages, size, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0, mapping.start()));
  auto &header = *reinterpret_cast<desktop::network::SocketHeader *>(start);

  // A marker at the start of the ring skips all of it, but only 8 bytes are published.
  auto wrap = desktop::network::kDatagramWrap;
  memcpy(start + header.transmitOffset, &wrap, sizeof(wrap));
  auto head =
      header.transmitTail.load(std::memory_order_acquire) + desktop::network::kDatagramAlignment;
  header.transmitHead.store(head, std::memory_order_release);

  // Abandoning sets the bit waited for, so the wait ends at the deadline.
  auto abandon = test.abandon;
  test.abandon = [&] {
    abandon();
    event.signal(0, desktop::network::kSocketSent);
  };
  (void)event.signalPeer(0, desktop::network::kSocketTransmitted);
  for (;;) {
    event.signal(desktop::network::kSocketSent, 0);
    if (header.transmitTail.load(std::memory_order_acquire) == head || test.expired) {
      break;
    }

    base::Awaitable sent(test.executor, event.handle(),
                         desktop::network::kSocketSent | kSignalPeerClosed);
    (void)co_await sent;
    if (sent.observed() & kSignalPeerClosed) {
      break;
    }
  }
  test.abandon = abandon;
  co_return header.transmitTail.load(std::memory_order_acquire) == head;
}

// The network service's view, once QEMU's DHCP server has answered: the lease, the routes and DNS
// server it implies, loopback, and echoes over both.
base::Task exerciseService(Test &test) {
  auto finish = [&] {
    test.done = true;
    test.timer.setAfter(std::chrono::microseconds(0));
  };

  auto opened = co_await base::openService(test.executor, "network");
  if (!opened.ok()) {
    test.check(false, "network service did not open");
    finish();
    co_return;
  }

  base::Channel channel = opened.handles.service.take();
  base::rpc::Client transport(test.executor, std::move(channel), rpc::Network::kInterfaceId);
  rpc::Network::Client network(transport);
  transport.start();
  test.abandon = [&] { transport.stop(); };

  auto isAddress = [](::Network::Address::Reader address, const uint8_t (&expected)[4]) {
    return address.isIpv4() && address.getIpv4().size() == 4 &&
           !memcmp(address.getIpv4().begin(), expected, 4);
  };

  // The lease is checked only where the machine has the user-mode network.
  auto required = base::commandLineOption("nettest") == "required";
  if (required) {
    auto leased = co_await waitForConfiguration(network, [&](auto configuration) {
      for (auto interface : configuration.getInterfaces()) {
        for (auto address : interface.getAddresses()) {
          if (isAddress(address.getAddress(), kGuest) &&
              address.getOrigin() == ::Network::Origin::DHCP && address.getPrefixLength() == 24) {
            return true;
          }
        }
      }
      return false;
    });
    test.check(leased, "no interface was leased 10.0.2.15/24");

    // IPv6 configures itself: a link-local address, then one in the prefix QEMU advertises.
    auto autoconfigured = co_await waitForConfiguration(network, [&](auto configuration) {
      auto linkLocal = false;
      auto advertised = false;
      for (auto interface : configuration.getInterfaces()) {
        for (auto address : interface.getAddresses()) {
          auto bytes = address.getAddress();
          if (!bytes.isIpv6() || bytes.getIpv6().size() != 16 || address.getPrefixLength() != 64) {
            continue;
          }
          linkLocal |= !memcmp(bytes.getIpv6().begin(), kLinkLocalPrefix, 8) &&
                       address.getOrigin() == ::Network::Origin::LINK_LOCAL;
          advertised |= !memcmp(bytes.getIpv6().begin(), kSitePrefix, 8) &&
                        address.getOrigin() == ::Network::Origin::AUTOCONFIGURED;
        }
      }
      return linkLocal && advertised;
    });
    test.check(autoconfigured, "no link-local and autoconfigured fec0::/64 addresses");

    // QEMU's router advertisements name its DNS forwarder's IPv6 address where the host has an IPv6
    // DNS server of its own.
    if (base::commandLineOption("netdns6") == "required") {
      constexpr uint8_t kResolver6[16] = {0xfe, 0xc0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3};
      auto advertised = co_await waitForConfiguration(network, [&](auto configuration) {
        for (auto server : configuration.getDnsServers()) {
          auto address = server.getAddress();
          if (address.isIpv6() && address.getIpv6().size() == 16 &&
              !memcmp(address.getIpv6().begin(), kResolver6, 16) && server.getPort() == 53) {
            return true;
          }
        }
        return false;
      });
      test.check(advertised, "the router advertisement's DNS server fec0::3 is missing");
    }
  }

  auto now = network.configurationRequest();
  auto configuration = co_await now.send();
  if (!configuration.ok()) {
    test.check(false, "configuration failed");
  } else {
    auto results = configuration.results();
    constexpr uint8_t kLoopback[4] = {127, 0, 0, 1};
    constexpr uint8_t kResolver[4] = {10, 0, 2, 3};
    constexpr uint8_t kAny[4] = {0, 0, 0, 0};

    auto loopback = false;
    for (auto interface : results.getInterfaces()) {
      for (auto address : interface.getAddresses()) {
        loopback |= isAddress(address.getAddress(), kLoopback) &&
                    address.getOrigin() == ::Network::Origin::LOOPBACK;
      }
    }
    test.check(loopback, "loopback is missing");

    if (required) {
      auto routed = false;
      for (auto route : results.getRoutes()) {
        routed |= isAddress(route.getDestination(), kAny) && !route.getPrefixLength() &&
                  route.isGateway() && isAddress(route.getGateway(), kGateway);
      }
      test.check(routed, "no default route through 10.0.2.2");

      auto resolver = false;
      for (auto server : results.getDnsServers()) {
        resolver |= isAddress(server.getAddress(), kResolver) && server.getPort() == 53;
      }
      test.check(resolver, "DHCP's DNS server 10.0.2.3 is missing");
      test.check(resolverFile().find("\nnameserver 10.0.2.3\n") != std::string::npos,
                 "/etc/resolv.conf does not name DHCP's DNS server");
    }
  }

  auto echo = [&](const uint8_t (&to)[4], uint32_t milliseconds) {
    auto request = network.echoRequest();
    auto bytes = request.initDestination().initIpv4(4);
    memcpy(bytes.begin(), to, 4);
    request.setTimeoutMilliseconds(milliseconds);
    return request.send();
  };

  constexpr uint8_t kLoopback[4] = {127, 0, 0, 1};
  test.check((co_await echo(kLoopback, 2000)).ok(), "echo over loopback was not answered");
  test.check((co_await echo(kLoopback, 0)).status() == SystemCallError::kInvalid,
             "echo with no time to wait accepted");
  test.check(co_await refuseOverlongWrap(test, network),
             "the service did not stop at a wrap marker beyond the client's head");
  test.check((co_await echo(kLoopback, 2000)).ok(),
             "echo over loopback was not answered after a malformed transmit ring");
  if (required) {
    test.check((co_await echo(kGateway, 5000)).ok(), "echo to 10.0.2.2 was not answered");

    auto echo6 = network.echoRequest();
    auto bytes = echo6.initDestination().initIpv6(16);
    memcpy(bytes.begin(), kRouter6, 16);
    echo6.setTimeoutMilliseconds(5000);
    test.check((co_await echo6.send()).ok(), "echo to fec0::2 was not answered");

    // The same address set statically, with a DNS server of the settings' own in place of DHCP's,
    // then DHCP again.
    // The interface QEMU leased the address to, which is not the simulated radio's.
    std::string key;
    for (auto interface : configuration.results().getInterfaces()) {
      for (auto address : interface.getAddresses()) {
        if (interface.getHardwareAddress().size() == 6 && isAddress(address.getAddress(), kGuest)) {
          key = settingsKey(interface.getHardwareAddress().begin());
        }
      }
    }

    settings::Diagnostic error;
    auto store = settings::domain::open({}, "system.network", error);
    settings::Value::Array dns;
    dns.emplace_back("10.0.2.4");
    auto configured = store && !key.empty() &&
                      store->setMany({{key + ".method", settings::Value("static")},
                                      {key + ".address", settings::Value("10.0.2.15/24")},
                                      {key + ".gateway", settings::Value("10.0.2.2")},
                                      {key + ".dns", settings::Value(std::move(dns))}},
                                     error) &&
                      store->save(error);
    test.check(configured, "static addressing could not be set");
    if (configured) {
      constexpr uint8_t kOverride[4] = {10, 0, 2, 4};
      auto applied = co_await waitForConfiguration(network, [&](auto configuration) {
        auto addressed = false;
        for (auto interface : configuration.getInterfaces()) {
          for (auto address : interface.getAddresses()) {
            addressed |= isAddress(address.getAddress(), kGuest) &&
                         address.getOrigin() == ::Network::Origin::STATIC;
          }
        }
        auto servers = configuration.getDnsServers();
        return addressed && servers.size() == 1 && isAddress(servers[0].getAddress(), kOverride);
      });
      test.check(applied, "static address and DNS server were not applied");
      auto resolvers = resolverFile();
      test.check((resolvers.find("\nnameserver 10.0.2.4\n") != std::string::npos) &&
                     (resolvers.find("10.0.2.3") == std::string::npos),
                 "/etc/resolv.conf does not follow the settings' DNS server");
      test.check((co_await echo(kGateway, 5000)).ok(),
                 "echo to 10.0.2.2 was not answered with a static address");

      test.check(store->reset(key, error) && store->save(error), "addressing could not be reset");
      test.check(
          co_await waitForConfiguration(network,
                                        [&](auto configuration) {
                                          for (auto interface : configuration.getInterfaces()) {
                                            for (auto address : interface.getAddresses()) {
                                              if (address.getOrigin() == ::Network::Origin::DHCP) {
                                                return true;
                                              }
                                            }
                                          }
                                          return false;
                                        }),
          "DHCP did not resume after the settings were reset");
    }
  }

  test.abandon = {};
  transport.stop();
  finish();
}
} // namespace
} // namespace desktop::network_test

int useEthernet() {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::network_test::Test test{executor, failures};
  executor.spawn(desktop::network_test::watchdog(test));
  executor.spawn(desktop::network_test::exercise(test));
  executor.run();
  executor.drain();
  return failures;
}

// QEMU's usb-net, which run.py plugs in when the suite asks and takes away at the end: a CDC
// Ethernet adapter on the second xHCI controller, on a user-mode network of its own. UsbEthernet's
// frame path is checked as useEthernet checks the virtio device's, and its removal after. Runs
// where run.py passes the adapter's address, which needs QMP; elsewhere there is nothing to plug
// in.
int useUsbEthernet() {
  auto adapter = desktop::base::commandLineOption("usbnettest");
  if (!adapter) {
    return 0;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::network_test::Test test{executor, failures};
  test.subnet = desktop::network_test::kUsbNetwork;
  test.wanted = *adapter;
  test.deadline = 60'000'000;
  executor.spawn(desktop::network_test::watchdog(test));
  executor.spawn(desktop::network_test::exercise(test));
  executor.run();
  executor.drain();
  return failures;
}

int useNetwork() {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }

  int failures = 0;
  desktop::network_test::Test test{executor, failures};
  executor.spawn(desktop::network_test::watchdog(test));
  executor.spawn(desktop::network_test::exerciseService(test));
  executor.run();
  executor.drain();
  return failures;
}
