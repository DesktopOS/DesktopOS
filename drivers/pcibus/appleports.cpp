/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The PCIe ports of an Apple silicon Mac
 *   Desktop Drivers
 **********************************************************/
#include "appleports.h"

#include "../firmware/pins.h"
#include "../registers/registers.h"

#include <algorithm>
#include <base/log.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <desktop/interrupt_lines.h>
#include <devicetree.rpc.h>
#include <iterator>
#include <utility>
#include <vector>

// OpenBSD's aplpcie.c is the reference.
namespace desktop::pcibus {
namespace {
// The host's windows, in the order the devicetree gives them: configuration space, what the ports
// share, and then one for each port.
constexpr size_t kSharedWindow = 1;
constexpr size_t kFirstPortWindow = 2;
constexpr size_t kPortWindow = 0x1000;

// In the shared window, 16 KB for each port's lane: what gives its device the reference clock.
constexpr size_t kLanes = 0x84000;
constexpr size_t kLaneStride = 0x4000;
constexpr size_t kLaneClocks = 0x00;
constexpr uint32_t kClockWanted[] = {1u << 0, 1u << 1};
constexpr uint32_t kClockGiven[] = {1u << 2, 1u << 3};
constexpr uint32_t kClocksOut = (1u << 9) | (1u << 10);
constexpr size_t kLaneControl = 0x04;
constexpr uint32_t kLaneConfiguring = 1u << 15;

// A port's registers.
constexpr size_t kTraining = 0x080;
constexpr uint32_t kTrain = 1u << 0;
constexpr size_t kMessages = 0x124;
constexpr uint32_t kMessagesOn = 1u << 0;
constexpr uint32_t kMessages32 = 5u << 4;
constexpr size_t kMessageBase = 0x128;
constexpr size_t kMessageAddress = 0x168;
constexpr size_t kLink = 0x208;
constexpr uint32_t kLinkUp = 1u << 0;
constexpr size_t kPortClock = 0x800;
constexpr size_t kStatus = 0x804;
constexpr uint32_t kReady = 1u << 0;
constexpr size_t kReferenceClock = 0x810;
constexpr uint32_t kClockOn = 1u << 0;
constexpr uint32_t kClockAlways = 1u << 8;
constexpr size_t kReset = 0x814;
constexpr uint32_t kResetOff = 1u << 0;
constexpr size_t kIdentities = 0x828;
constexpr unsigned kIdentityCount = 64;
constexpr uint32_t kIdentityValid = 1u << 31;
constexpr unsigned kIdentityStream = 16;

// PCI Express's times: a device's reset lasts 100 ms from when it is powered and 100 us from when
// its clock is steady, and it has 100 ms after its link is up before it is asked anything.
constexpr uint64_t kPowerTime = 100'000;
constexpr uint64_t kResetTime = 100;
constexpr uint64_t kSettleTime = 100'000;

// How often what the hardware is to do is looked for, and how many times.
constexpr uint64_t kLook = 1000;
constexpr unsigned kClockLooks = 50;
constexpr unsigned kReadyLooks = 250;
constexpr unsigned kLinkLooks = 200;

// Of a requester: its bus, and what the devicetree gives as a function's address on a bus.
constexpr uint8_t kFunctionMask = 0xff;
constexpr unsigned kAddressFunction = 8;
constexpr unsigned kAddressDevice = 11;
constexpr unsigned kMaxPorts = 32;

uint32_t read(const volatile uint8_t *base, size_t offset) {
  return *reinterpret_cast<const volatile uint32_t *>(base + offset);
}

void write(volatile uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
}

void set(volatile uint8_t *base, size_t offset, uint32_t bits) {
  write(base, offset, read(base, offset) | bits);
}

void clear(volatile uint8_t *base, size_t offset, uint32_t bits) {
  write(base, offset, read(base, offset) & ~bits);
}

class ApplePorts : public HostPorts {
public:
  ApplePorts(base::Executor &executor, std::string name, base::Channel node);

  base::Async<bool> start(rpc::DeviceManager::Client &manager) override;
  size_t ownWindows() const override { return ownWindows_; }
  uint8_t busBehind(unsigned device) const override;
  bool identify(uint16_t requester) override;
  base::Async<base::Channel> nodeOf(uint16_t requester) override;

private:
  struct Port {
    std::string name;
    std::unique_ptr<base::rpc::Client> transport;
    std::unique_ptr<rpc::DevicetreeNode::Client> node;
    drivers::Registers registers;
    unsigned number = 0;
    uint8_t bus = 0;
    unsigned identified = 0;
  };

  // The host's iommu-map, as the kernel reads it (kernel/machine/arm64/devicetree.cpp).
  struct Streams {
    uint32_t requester;
    uint32_t stream;
    uint32_t count;
  };

  base::Async<bool> bringUp(Port &port);
  base::Async<bool> turnOn(Port &port);

  // Drives a pin the port's node names.
  base::Async<SystemCallError> drive(const Port &port, const char *property, bool asserted) {
    return drivers::drivePin(executor_, port.name, *port.node, property, asserted);
  }

  base::Async<std::vector<uint32_t>> cells(rpc::DevicetreeNode::Client &node, const char *name);
  base::Async<bool> until(const volatile uint8_t *reg, uint32_t bit, unsigned looks);
  base::Async<bool> sleep(uint64_t microseconds);

  base::Executor &executor_;
  const std::string name_;
  base::rpc::Client transport_;
  rpc::DevicetreeNode::Client node_;
  size_t ownWindows_ = 1;
  drivers::Registers shared_;
  std::vector<std::unique_ptr<Port>> ports_;
  std::vector<Streams> streams_;
  uint32_t requesterMask_ = 0xffffffff;
};

ApplePorts::ApplePorts(base::Executor &executor, std::string name, base::Channel node)
    : executor_(executor), name_(std::move(name)),
      transport_(executor, std::move(node), rpc::DevicetreeNode::kInterfaceId), node_(transport_) {
  transport_.start();
}

base::Async<bool> ApplePorts::start(rpc::DeviceManager::Client &manager) {
  auto powered = co_await node_.powerOnRequest().send();
  if (!powered.ok()) {
    base::logError("%s has no power: %ld.", name_.c_str(), static_cast<long>(powered.status()));
    co_return false;
  }
  if (!co_await drivers::selectPins(executor_, name_, node_)) {
    co_return false;
  }

  // Each window of its own has a name, and there is a port for each after the first two.
  auto names = node_.propertyRequest();
  names.setName("reg-names");
  auto named = co_await names.send();
  if (named.ok()) {
    auto text = named.results().getValue();
    ownWindows_ = static_cast<size_t>(std::count(text.begin(), text.end(), 0));
  }
  shared_ = co_await drivers::window(manager, kSharedWindow);
  if ((ownWindows_ <= kFirstPortWindow) || !shared_.base()) {
    base::logError("%s's registers are not all there.", name_.c_str());
    co_return false;
  }

  // Requester base, the IOMMU's phandle, the stream and how many.
  constexpr size_t kMapCells = 4;
  auto map = co_await cells(node_, "iommu-map");
  for (size_t at = 0; at + kMapCells <= map.size(); at += kMapCells) {
    streams_.push_back({map[at], map[at + 2], map[at + 3]});
  }
  if (auto mask = co_await cells(node_, "iommu-map-mask"); !mask.empty()) {
    requesterMask_ = mask[0];
  }

  auto children = co_await node_.childrenRequest().send();
  if (!children.ok()) {
    co_return false;
  }
  for (auto child : children.results().getChildren()) {
    auto port = std::make_unique<Port>();
    port->name = child.getName().cStr();
    port->number = (child.getAddress() >> kAddressDevice) & (kMaxPorts - 1);
    auto request = node_.childRequest();
    request.setName(port->name.c_str());
    auto opened = co_await request.send();
    if (!opened.ok()) {
      continue;
    }
    port->transport = std::make_unique<base::rpc::Client>(executor_, opened.handles.node.take(),
                                                          rpc::DevicetreeNode::kInterfaceId);
    port->node = std::make_unique<rpc::DevicetreeNode::Client>(*port->transport);
    port->transport->start();

    auto window = kFirstPortWindow + port->number;
    if (window >= ownWindows_) {
      continue;
    }
    port->registers = co_await drivers::window(manager, static_cast<uint32_t>(window));
    auto buses = co_await cells(*port->node, "bus-range");
    if ((port->registers.size() < kPortWindow) || buses.empty() ||
        (shared_.size() < kLanes + (port->number + 1) * kLaneStride)) {
      base::logError("%s is not all there.", port->name.c_str());
      continue;
    }
    if (co_await bringUp(*port)) {
      port->bus = static_cast<uint8_t>(buses[0]);
      ports_.push_back(std::move(port));
    }
  }
  co_return true;
}

base::Async<bool> ApplePorts::bringUp(Port &port) {
  auto registers = port.registers.base();

  // The ports share the host's interrupts, so a message means the same one at each.
  write(registers, kMessages, kMessages32 | kMessagesOn);
  write(registers, kMessageBase, 0);
  write(registers, kMessageAddress, static_cast<uint32_t>(kPortMessageAddress));
  for (unsigned i = 0; i < kIdentityCount; ++i) {
    write(registers, kIdentities + i * sizeof(uint32_t), 0);
  }

  if (!(read(registers, kLink) & kLinkUp) && !co_await turnOn(port)) {
    co_return false;
  }
  base::logInfo("%s has a link.", port.name.c_str());
  co_return true;
}

base::Async<bool> ApplePorts::turnOn(Port &port) {
  auto registers = port.registers.base();
  set(registers, kPortClock, kClockOn);

  // The device is held in reset until it has power and a clock. One whose power this may not turn
  // on is left off, and one that names no pin for it has it already.
  if (co_await drive(port, "reset-gpios", true) != SystemCallError::kSuccess) {
    co_return false;
  }
  auto power = co_await drive(port, "pwren-gpios", true);
  if ((power != SystemCallError::kSuccess) && (power != SystemCallError::kNotFound)) {
    base::logInfo("%s is left off.", port.name.c_str());
    co_return false;
  }

  auto lane = shared_.base() + kLanes + port.number * kLaneStride;
  set(lane, kLaneControl, kLaneConfiguring);
  for (size_t i = 0; i < std::size(kClockWanted); ++i) {
    set(lane, kLaneClocks, kClockWanted[i]);
    if (!co_await until(lane + kLaneClocks, kClockGiven[i], kClockLooks)) {
      base::logError("%s has no reference clock.", port.name.c_str());
      co_return false;
    }
  }
  clear(lane, kLaneControl, kLaneConfiguring);
  set(lane, kLaneClocks, kClocksOut);
  set(registers, kReferenceClock, kClockOn);

  (void)co_await sleep(kPowerTime + kResetTime);
  set(registers, kReset, kResetOff);
  if (co_await drive(port, "reset-gpios", false) != SystemCallError::kSuccess) {
    co_return false;
  }
  if (!co_await until(registers + kStatus, kReady, kReadyLooks)) {
    base::logError("%s did not become ready.", port.name.c_str());
    co_return false;
  }
  clear(registers, kReferenceClock, kClockAlways);
  clear(registers, kPortClock, kClockAlways);

  write(registers, kTraining, kTrain);
  if (!co_await until(registers + kLink, kLinkUp, kLinkLooks)) {
    base::logInfo("%s has no link.", port.name.c_str());
    co_return false;
  }
  co_return co_await sleep(kSettleTime);
}

uint8_t ApplePorts::busBehind(unsigned device) const {
  auto port = std::find_if(ports_.begin(), ports_.end(),
                           [&](const auto &each) { return each->number == device; });
  return (port != ports_.end()) ? (*port)->bus : 0;
}

bool ApplePorts::identify(uint16_t requester) {
  auto port = std::find_if(ports_.begin(), ports_.end(),
                           [&](const auto &each) { return each->bus == (requester >> 8); });
  auto seen = requester & requesterMask_;
  auto map = std::find_if(streams_.begin(), streams_.end(), [&](const Streams &each) {
    return (seen >= each.requester) && (seen - each.requester < each.count);
  });
  if ((port == ports_.end()) || (map == streams_.end()) ||
      ((*port)->identified == kIdentityCount)) {
    return false;
  }

  auto stream = map->stream + (seen - map->requester);
  write((*port)->registers.base(), kIdentities + (*port)->identified++ * sizeof(uint32_t),
        kIdentityValid | (stream << kIdentityStream) | requester);
  return true;
}

base::Async<base::Channel> ApplePorts::nodeOf(uint16_t requester) {
  auto port = std::find_if(ports_.begin(), ports_.end(),
                           [&](const auto &each) { return each->bus == (requester >> 8); });
  if (port == ports_.end()) {
    co_return base::Channel();
  }

  auto &node = *(*port)->node;
  auto children = co_await node.childrenRequest().send();
  if (!children.ok()) {
    co_return base::Channel();
  }
  for (auto child : children.results().getChildren()) {
    if (((child.getAddress() >> kAddressFunction) & kFunctionMask) != (requester & kFunctionMask)) {
      continue;
    }
    auto request = node.childRequest();
    request.setName(child.getName());
    auto opened = co_await request.send();
    co_return opened.ok() ? opened.handles.node.take() : base::Channel();
  }
  co_return base::Channel();
}

base::Async<std::vector<uint32_t>> ApplePorts::cells(rpc::DevicetreeNode::Client &node,
                                                     const char *name) {
  std::vector<uint32_t> all;
  auto request = node.propertyRequest();
  request.setName(name);
  auto found = co_await request.send();
  if (found.ok()) {
    auto bytes = found.results().getValue();
    for (size_t at = 0; at + sizeof(uint32_t) <= bytes.size(); at += sizeof(uint32_t)) {
      all.push_back((uint32_t{bytes[at]} << 24) | (uint32_t{bytes[at + 1]} << 16) |
                    (uint32_t{bytes[at + 2]} << 8) | bytes[at + 3]);
    }
  }
  co_return all;
}

base::Async<bool> ApplePorts::until(const volatile uint8_t *reg, uint32_t bit, unsigned looks) {
  for (unsigned look = 0; !(read(reg, 0) & bit); ++look) {
    if (look == looks) {
      co_return false;
    }
    (void)co_await sleep(kLook);
  }
  co_return true;
}

base::Async<bool> ApplePorts::sleep(uint64_t microseconds) {
  auto timer = base::Timer::create();
  timer.setAfter(std::chrono::microseconds(microseconds));
  (void)co_await base::Awaitable(executor_, timer.handle());
  co_return true;
}
} // namespace

std::unique_ptr<HostPorts> applePorts(base::Executor &executor, std::string name,
                                      base::Channel node) {
  return std::make_unique<ApplePorts>(executor, std::move(name), std::move(node));
}
} // namespace desktop::pcibus
