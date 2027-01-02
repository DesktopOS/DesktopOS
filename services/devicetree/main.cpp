/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Devicetree service
 *   Desktop Devicetree Service
 **********************************************************/
#include "powerchip.h"
#include "tree.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/time.h>
#include <base/vmar.h>
#include <desktop/device_table.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <devicetree.capnp.h>
#include <devicetree.rpc.h>
#include <exception>
#include <map>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// Publishes the devices a devicetree describes, and gives each one's driver what its node refers
// to. See services/devicetree/devicetree.md.
namespace desktop::devicetree {
namespace {
constexpr size_t kPageSize = 0x1000;

// The PCI requester of a device that is not a PCI function.
constexpr uint32_t kNoRequester = 0xffffffff;

// A power domain's register: the state asked for, the state it is in, and what it notes when the
// device loses its clock or its power, which writing one clears. The two automatic fields would let
// the hardware change the state by itself.
constexpr uint32_t kTargetMask = 0xf;
constexpr unsigned kActualShift = 4;
constexpr uint32_t kActualMask = 0xf0;
constexpr uint32_t kLostClock = 1u << 9;
constexpr uint32_t kLostPower = 1u << 8;
constexpr uint32_t kAutomatic = 1u << 28;
constexpr uint32_t kOn = 0xf;

// The state of a domain that has power but no clock.
constexpr uint32_t kNoClock = 0x4;

// Two more of its bits reset the device: one keeps others from reaching it and the other is the
// reset, held this long, in nanoseconds.
constexpr uint32_t kDisabled = 1u << 10;
constexpr uint32_t kReset = 1u << 31;
constexpr uint64_t kResetHold = 10 * 1000;

// How long a domain is given to come on, in nanoseconds. It takes a few microseconds.
constexpr uint64_t kPowerPatience = 1000 * 1000;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds;
}

// The registers the service has itself, each page mapped when one in it is first used.
class Registers {
public:
  // Null if they could not be mapped. A register is 32 bits.
  volatile uint32_t *at(uint64_t address) {
    auto start = address & ~uint64_t{kPageSize - 1};
    auto found = pages_.find(start);
    if (found == pages_.end()) {
      try {
        Page page;
        page.pages = base::PagesetRef::createPhysical(base::systemHandle(), start, kPageSize);
        page.mapping = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
        page.registers = reinterpret_cast<volatile uint8_t *>(
            page.mapping.map(page.pages, kPageSize, MemoryPermissions::kReadWrite,
                             MemoryCache::kStrongUncacheable, 0, page.mapping.start()));
        found = pages_.emplace(start, std::move(page)).first;
      } catch (const std::exception &thrown) {
        base::logError("Could not map the registers at %llx: %s.",
                       static_cast<unsigned long long>(start), thrown.what());
        return nullptr;
      }
    }
    return reinterpret_cast<volatile uint32_t *>(found->second.registers + (address - start));
  }

private:
  struct Page {
    base::Pageset pages;
    base::Vmar mapping;
    volatile uint8_t *registers = nullptr;
  };

  std::map<uint64_t, Page> pages_;
};

// The machine's power domains.
class Power {
public:
  explicit Power(Registers &registers) : registers_(registers) {}

  // Turns on each domain in turn. Nothing is written to one that is on, which one clocked from
  // outside is without its clock too.
  SystemCallError turnOn(const std::vector<PowerDomain> &domains) {
    for (const auto &domain : domains) {
      auto state = registers_.at(domain.address);
      if (!state) {
        return SystemCallError::kAccessDenied;
      }
      auto on = [&] {
        auto value = *state;
        auto actual = (value & kActualMask) >> kActualShift;
        return (actual == kOn) ||
               (domain.externallyClocked && (actual >= kNoClock) && ((value & kTargetMask) == kOn));
      };
      if (on()) {
        continue;
      }

      *state = (*state & ~(kTargetMask | kLostClock | kLostPower | kAutomatic)) | kOn;
      auto deadline = now() + kPowerPatience;
      while (!on()) {
        if (now() > deadline) {
          base::logError("Power domain %s did not turn on: %08x.", domain.label.c_str(), *state);
          return SystemCallError::kTimedOut;
        }
      }
      base::logInfo("Turned on power domain %s.", domain.label.c_str());
    }
    return SystemCallError::kSuccess;
  }

  // Resets what is behind each domain. All have to be on, since a device without power would only
  // be reset by what turns it on.
  SystemCallError reset(const std::vector<PowerDomain> &domains) {
    for (const auto &domain : domains) {
      auto state = registers_.at(domain.address);
      if (!state) {
        return SystemCallError::kAccessDenied;
      }
      if (((*state & kActualMask) >> kActualShift) != kOn) {
        base::logError("Power domain %s is not on to be reset: %08x.", domain.label.c_str(),
                       *state);
        return SystemCallError::kInvalid;
      }

      auto kept = *state & ~(kLostClock | kLostPower | kDisabled | kReset);
      *state = kept | kDisabled;
      *state = kept | kDisabled | kReset;
      for (auto held = now() + kResetHold; now() < held;) {
      }
      *state = kept | kDisabled;
      *state = kept;
      base::logDebug("Reset power domain %s.", domain.label.c_str());
    }
    return SystemCallError::kSuccess;
  }

private:
  Registers &registers_;
};

// The registers of the bus a Mac's power chip is on.
class MappedBus : public ChipBus {
public:
  explicit MappedBus(volatile uint32_t *registers) : registers_(registers) {}

  uint32_t read(uint32_t at) override { return registers_[at / sizeof(uint32_t)]; }
  void write(uint32_t at, uint32_t value) override { registers_[at / sizeof(uint32_t)] = value; }

private:
  volatile uint32_t *registers_;
};

class Nodes;

// One node, as its driver sees it.
class NodeService : public rpc::DevicetreeNode::Service {
public:
  NodeService(Nodes &nodes, std::string path) : nodes_(nodes), path_(std::move(path)) {}

  base::rpc::Handled property(PropertyContext context) override;
  base::rpc::Handled powerOn(PowerOnContext context) override;
  base::rpc::Handled pins(PinsContext context) override;
  base::rpc::Handled pin(PinContext context) override;
  base::rpc::Handled interrupt(InterruptContext context) override;
  base::rpc::Handled clock(ClockContext context) override;
  base::rpc::Handled companion(CompanionContext context) override;
  base::rpc::Handled memory(MemoryContext context) override;
  base::rpc::Handled connected(ConnectedContext context) override;
  base::rpc::Handled reset(ResetContext context) override;
  base::rpc::Handled chipValue(ChipValueContext context) override;
  base::rpc::Handled setChipValue(SetChipValueContext context) override;
  base::rpc::Handled machine(MachineContext context) override;
  base::rpc::Handled children(ChildrenContext context) override;
  base::rpc::Handled child(ChildContext context) override;

private:
  Nodes &nodes_;
  std::string path_;
};

// Every node a driver has a channel to.
class Nodes {
public:
  Nodes(base::Executor &executor, const FdtHeader *fdt) : executor_(executor), tree_(fdt) {}

  const Tree &tree() const { return tree_; }
  Power &power() { return power_; }

  // Calls `use` with the bus of the power chip and the value in it that the node at `path` calls
  // `name`.
  template <typename Use>
  SystemCallError withChip(const std::string &path, const char *name, Use &&use) {
    auto which = tree_.chipValue(path, name);
    if (!which) {
      return SystemCallError::kNotFound;
    }
    auto registers = registers_.at(which->bus);
    if (!registers) {
      return SystemCallError::kAccessDenied;
    }
    MappedBus bus(registers);
    return use(bus, *which);
  }

  // A new channel to the node at `path`.
  base::Channel open(const std::string &path) {
    auto pair = base::Channel::create();
    auto node = std::make_unique<Node>(*this, path);
    node->server = std::make_unique<rpc::DevicetreeNode::Server>(executor_, std::move(pair.first),
                                                                 node->service);
    node->server->start();
    nodes_.push_back(std::move(node));
    return std::move(pair.second);
  }

private:
  struct Node {
    Node(Nodes &nodes, const std::string &path) : service(nodes, path) {}

    NodeService service;
    std::unique_ptr<rpc::DevicetreeNode::Server> server;
  };

  base::Executor &executor_;
  Tree tree_;
  Registers registers_;
  Power power_{registers_};
  std::vector<std::unique_ptr<Node>> nodes_;
};

base::rpc::Handled NodeService::property(PropertyContext context) {
  auto value = nodes_.tree().property(path_, context.params().getName().cStr());
  context.results().setPresent(value.has_value());
  if (value) {
    context.results().setValue(capnp::Data::Reader(value->data(), value->size()));
  }
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::powerOn(PowerOnContext context) {
  auto domains = nodes_.tree().powerDomains(path_);
  if (!domains) {
    base::logError("%s needs a power domain there is no driver for.", path_.c_str());
    context.fail(SystemCallError::kNotFound);
    co_return;
  }
  auto status = nodes_.power().turnOn(*domains);
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::pins(PinsContext context) {
  auto functions = nodes_.tree().pinFunctions(path_);
  auto pins = context.results().initPins(static_cast<unsigned>(functions.size()));
  for (unsigned i = 0; i < functions.size(); ++i) {
    pins[i].setController(functions[i].controller.c_str());
    pins[i].setPin(functions[i].pin);
    pins[i].setFunction(static_cast<uint8_t>(functions[i].flags));
  }
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::pin(PinContext context) {
  // The binding's flag for a pin whose device takes a low level as on.
  constexpr uint32_t kActiveLow = 1;

  auto found =
      nodes_.tree().pin(path_, context.params().getProperty().cStr(), context.params().getIndex());
  if (!found) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }
  auto pin = context.results().initPin();
  pin.setController(found->controller.c_str());
  pin.setPin(found->pin);
  pin.setActiveLow(found->flags & kActiveLow);
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::interrupt(InterruptContext context) {
  // The binding's triggers.
  constexpr uint32_t kEdgeFalling = 2;
  constexpr uint32_t kLevelHigh = 4;
  constexpr uint32_t kLevelLow = 8;

  auto interrupt = context.results().initInterrupt();
  if (auto found = nodes_.tree().pinInterrupt(path_)) {
    interrupt.setPresent(true);
    interrupt.setController(found->controller.c_str());
    interrupt.setPin(found->pin);
    interrupt.setLevel((found->flags == kLevelHigh) || (found->flags == kLevelLow));
    interrupt.setActiveLow((found->flags == kEdgeFalling) || (found->flags == kLevelLow));
  }
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::clock(ClockContext context) {
  auto hertz = nodes_.tree().clock(path_, context.params().getIndex());
  if (!hertz) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }
  context.results().setHertz(*hertz);
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::companion(CompanionContext context) {
  auto found = nodes_.tree().companion(path_, context.params().getProperty().cStr());
  if (!found) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }
  context.results().setRegion(found->registers);
  context.results().setHasInterrupt(found->interrupt.has_value());
  context.results().setInterrupt(found->interrupt.value_or(0));
  context.results().setRegions(found->registerCount);
  context.handles.node = nodes_.open(found->path);
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::memory(MemoryContext context) {
  auto region = nodes_.tree().memory(path_, context.params().getName().cStr());
  if (!region) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }
  context.results().setRegion(*region);
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::connected(ConnectedContext context) {
  auto device = nodes_.tree().connected(path_, context.params().getPort());
  if (!device) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }
  context.results().setDevice(device->c_str());
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::reset(ResetContext context) {
  auto domains = nodes_.tree().resets(path_);
  auto status = domains ? nodes_.power().reset(*domains) : SystemCallError::kNotFound;
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::chipValue(ChipValueContext context) {
  uint64_t value = 0;
  auto status = nodes_.withChip(
      path_, context.params().getName().cStr(),
      [&](ChipBus &bus, const ChipValue &which) { return readChip(bus, which, value); });
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  context.results().setValue(value);
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::setChipValue(SetChipValueContext context) {
  auto value = context.params().getValue();
  auto status = nodes_.withChip(
      path_, context.params().getName().cStr(),
      [&](ChipBus &bus, const ChipValue &which) { return writeChip(bus, which, value); });
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::machine(MachineContext context) {
  auto found = nodes_.tree().machine();
  auto identifiers = context.results().initIdentifiers(static_cast<unsigned>(found.size()));
  for (unsigned i = 0; i < found.size(); ++i) {
    identifiers.set(i, found[i].c_str());
  }
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::children(ChildrenContext context) {
  auto found = nodes_.tree().children(path_);
  auto children = context.results().initChildren(static_cast<unsigned>(found.size()));
  for (unsigned i = 0; i < found.size(); ++i) {
    children[i].setName(found[i].path.c_str());
    children[i].setAddress(found[i].address);
    auto identifiers =
        children[i].initIdentifiers(static_cast<unsigned>(found[i].identifiers.size()));
    for (unsigned j = 0; j < found[i].identifiers.size(); ++j) {
      identifiers.set(j, found[i].identifiers[j].c_str());
    }
  }
  context.reply();
  co_return;
}

base::rpc::Handled NodeService::child(ChildContext context) {
  std::string wanted = context.params().getName().cStr();
  for (const auto &each : nodes_.tree().children(path_)) {
    if (each.path == wanted) {
      context.handles.node = nodes_.open(wanted);
      context.reply();
      co_return;
    }
  }
  context.fail(SystemCallError::kNotFound);
  co_return;
}

// Opening the service's own device provides nothing, as with every bus.
class Callers : public rpc::DeviceProvider::Service {
public:
  base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

private:
  std::vector<base::Channel> held_;
};

// The service, bound to the firmware:devicetree device the kernel publishes, whose register window
// is the tree.
class Bus : public rpc::DriverProvider::Service {
public:
  explicit Bus(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    base::Channel told = context.paramHandles.manager.take();
    base::Channel transport = context.paramHandles.transport.take();
    base::Pageset dma = context.paramHandles.dma.take();
    pages_ = base::Pageset{context.paramHandles.registers.release()};

    if (nodes_ || !pages_.valid() || !told.valid() ||
        !map(description.getRegisterOffset(), description.getRegisterSize())) {
      base::logError("Declining the devicetree: it could not be read.");
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    manager_ = std::make_unique<base::rpc::Client>(executor_, std::move(told),
                                                   rpc::DeviceManager::kInterfaceId);
    devices_ = std::make_unique<rpc::DeviceManager::Client>(*manager_);
    manager_->start();
    node_ = description.getNode();

    auto pair = base::Channel::create();
    provider_ =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first), callers_);
    provider_->start();
    context.handles.provider = std::move(pair.second);

    // Replied before enumerating, as every bus does: the manager is inside this bind call and
    // cannot accept published devices until it returns.
    context.reply();
    executor_.spawn(enumerate());
    co_return;
  }

private:
  bool map(uint64_t offset, uint64_t size) {
    auto extent = (offset + size + kPageSize - 1) & ~uint64_t{kPageSize - 1};
    try {
      mapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
      auto start = mapping_.map(pages_, extent, MemoryPermissions::kRead, MemoryCache::kWriteBack,
                                0, mapping_.start());
      nodes_ =
          std::make_unique<Nodes>(executor_, reinterpret_cast<const FdtHeader *>(start + offset));
      return true;
    } catch (const std::exception &thrown) {
      base::logError("Could not map the devicetree: %s.", thrown.what());
      return false;
    }
  }

  base::Task enumerate() {
    size_t published = 0;
    for (const auto &path : nodes_->tree().withheldDevices()) {
      base::logInfo("Leaving %s alone: nothing may drive it.", path.c_str());
    }

    for (const auto &device : nodes_->tree().devices()) {
      auto request = devices_->publishRequest();
      request.setParent(node_);
      request.setName(device.path.c_str());

      auto identifiers = request.initIdentifiers(static_cast<unsigned>(device.identifiers.size()));
      for (unsigned i = 0; i < device.identifiers.size(); ++i) {
        identifiers.set(i, device.identifiers[i].c_str());
      }

      auto registers = request.initRegisters(static_cast<unsigned>(device.registers.size()));
      for (unsigned i = 0; i < device.registers.size(); ++i) {
        registers[i].setAddress(device.registers[i].address);
        registers[i].setSize(device.registers[i].size);
        registers[i].setBusAddress(device.registers[i].busAddress);
      }

      auto flagsOf = [](const DevicetreeInterrupt &interrupt) {
        return (interrupt.level ? kInterruptLevel : 0) |
               (interrupt.activeLow ? kInterruptActiveLow : 0);
      };
      if (device.interrupt) {
        request.setInterruptNumber(device.interrupt->line);
        request.setInterruptFlags(flagsOf(*device.interrupt));
      }
      auto more = request.initMoreInterrupts(static_cast<unsigned>(device.moreInterrupts.size()));
      for (unsigned i = 0; i < more.size(); ++i) {
        more[i].setNumber(device.moreInterrupts[i].line);
        more[i].setFlags(flagsOf(device.moreInterrupts[i]));
      }
      request.setMessageRequester(kNoRequester);
      request.handles.transport = nodes_->open(device.path);

      auto response = co_await request.send();
      if (!response.ok()) {
        base::logError("Publishing %s failed with %ld.", device.path.c_str(),
                       static_cast<long>(response.status()));
        continue;
      }
      ++published;
    }

    base::logInfo("The devicetree describes %zu device(s).", published);

    // The manager is waiting for this: the disk the system is on is behind one of them.
    auto finished = co_await devices_->enumeratedRequest().send();
    if (!finished.ok()) {
      base::logError("Reporting devicetree enumeration complete failed with %ld.",
                     static_cast<long>(finished.status()));
    }
  }

  base::Executor &executor_;
  base::Pageset pages_;
  base::Vmar mapping_;
  std::unique_ptr<Nodes> nodes_;
  std::unique_ptr<base::rpc::Client> manager_;
  std::unique_ptr<rpc::DeviceManager::Client> devices_;
  std::unique_ptr<rpc::DeviceProvider::Server> provider_;
  Callers callers_;
  uint32_t node_ = 0;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, Bus &bus) : executor_(executor), bus_(bus) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), bus_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Bus &bus_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace
} // namespace desktop::devicetree

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  desktop::devicetree::Bus bus(executor);
  desktop::devicetree::Provider answering(executor, bus);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
