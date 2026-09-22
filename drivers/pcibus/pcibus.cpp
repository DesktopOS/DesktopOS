/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   PCI bus driver
 *   Desktop Drivers
 **********************************************************/
#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <desktop/device_table.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

namespace {
constexpr size_t kPageSize = 0x1000;

// Configuration space, memory mapped: four kilobytes per function, eight functions per device,
// thirty-two devices per bus. So a function's registers are at
// (bus << 20) | (device << 15) | (function << 12) from the base of the window.
constexpr unsigned kFunctionShift = 12;
constexpr unsigned kDeviceShift = 15;
constexpr unsigned kBusShift = 20;
constexpr unsigned kFunctionsPerDevice = 8;
constexpr unsigned kDevicesPerBus = 32;

// The header fields this reads. Everything else in the first sixty-four bytes is either written by
// firmware or means nothing to enumeration.
constexpr size_t kVendorId = 0x00;
constexpr size_t kDeviceId = 0x02;
constexpr size_t kCommand = 0x04;
constexpr size_t kClassCode = 0x09;
constexpr size_t kHeaderType = 0x0e;
constexpr size_t kBaseAddress = 0x10;
constexpr size_t kSubsystemVendor = 0x2c;
constexpr size_t kSubsystemId = 0x2e;
constexpr size_t kSecondaryBus = 0x19;

constexpr uint16_t kNoVendor = 0xffff;
constexpr uint16_t kCommandMemory = 1 << 1;
constexpr uint8_t kHeaderTypeMask = 0x7f;
constexpr uint8_t kHeaderTypeBridge = 1;
constexpr uint8_t kHeaderMultiFunction = 0x80;

// A base address register that is memory rather than I/O, and how wide it is. An I/O register is
// not something this can publish: a program cannot touch a port at all.
constexpr uint32_t kBaseAddressIo = 1;
constexpr uint32_t kBaseAddressTypeMask = 6;
constexpr uint32_t kBaseAddressType64 = 4;
constexpr uint32_t kBaseAddressMemoryMask = ~uint32_t{0xf};

constexpr unsigned kBaseAddressCount = 6;

// One function found on the bus.
struct Function {
  uint8_t bus;
  uint8_t device;
  uint8_t function;
  uint16_t vendor;
  uint16_t identifier;
  uint16_t subsystemVendor;
  uint16_t subsystem;
  uint8_t classCode;
  uint8_t subclass;
  uint8_t interface;
};

// A function found on the bus, and where its configuration space is.
struct Located {
  Function function;
  volatile uint8_t *space;
};

struct ResourceWindow {
  uint64_t address;
  uint64_t busAddress;
  uint64_t size;
  uint64_t next;
};

// Configuration space is device memory: every access has to be exactly as wide as it is declared,
// and none of them may be merged or reordered with another.
class Configuration {
public:
  void attach(volatile uint8_t *base, size_t extent, uint8_t firstBus) {
    base_ = base;
    extent_ = extent;
    firstBus_ = firstBus;
  }

  bool covers(unsigned bus) const {
    return (bus >= firstBus_) && (size_t{bus - firstBus_ + 1} << kBusShift) <= extent_;
  }

  volatile uint8_t *of(unsigned bus, unsigned device, unsigned function) const {
    return base_ + (size_t{bus - firstBus_} << kBusShift) + (size_t{device} << kDeviceShift) +
           (size_t{function} << kFunctionShift);
  }

  static uint8_t read8(const volatile uint8_t *header, size_t offset) { return header[offset]; }

  static uint16_t read16(const volatile uint8_t *header, size_t offset) {
    return *reinterpret_cast<const volatile uint16_t *>(header + offset);
  }

  static uint32_t read32(const volatile uint8_t *header, size_t offset) {
    return *reinterpret_cast<const volatile uint32_t *>(header + offset);
  }

  static void write32(volatile uint8_t *header, size_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(header + offset) = value;
  }

  static void write16(volatile uint8_t *header, size_t offset, uint16_t value) {
    *reinterpret_cast<volatile uint16_t *>(header + offset) = value;
  }

private:
  volatile uint8_t *base_ = nullptr;
  size_t extent_ = 0;
  uint8_t firstBus_ = 0;
};

// Two digits of hexadecimal, and four, without pulling a formatting library into a driver.
std::string hex(uint64_t value, int digits) {
  static const char kDigits[] = "0123456789abcdef";
  std::string text(static_cast<size_t>(digits), '0');
  for (int i = digits - 1; i >= 0; --i) {
    text[static_cast<size_t>(i)] = kDigits[value & 0xf];
    value >>= 4;
  }

  return text;
}
} // namespace

// A bus has nothing to say to a caller, and still has to take one: every bound device is reachable
// by the name the manager gave it. What is worth talking to on a PCI bus is the functions on it,
// and each of those is a device of its own.
class Callers : public desktop::rpc::DeviceProvider::Service {
public:
  desktop::base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(desktop::base::ChannelRef(context.paramHandles.client));
    context.reply();
    co_return;
  }

private:
  std::vector<desktop::base::Channel> held_;
};

// What a PCI bus is: a window onto configuration space, and everything findable through it.
//
// This is the one driver that tells the Device Manager things rather than being told them. Nothing
// outside it can see a PCI function -- configuration space is reachable only through this window,
// and a program cannot reach the I/O ports that are the other way to it -- so a function nobody
// publishes is a function no driver can ever be given.
class PciBus : public desktop::rpc::DriverProvider::Service {
public:
  explicit PciBus(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    desktop::base::Channel transport{desktop::base::ChannelRef(context.paramHandles.transport)};

    registers_ = desktop::base::Pageset(desktop::base::PagesetRef(
        context.paramHandles.registers,
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize())));
    dma_ = desktop::base::Pageset(desktop::base::PagesetRef(
        context.paramHandles.dma, static_cast<size_t>(description.getDmaSize())));
    desktop::base::Interrupt line{desktop::base::InterruptRef(context.paramHandles.interrupt)};
    desktop::base::Channel told{desktop::base::ChannelRef(context.paramHandles.manager)};

    if (!registers_.valid() || !told.valid()) {
      desktop::base::logDebug(
          "Declining %s: it was given no configuration space to read, or no way to say "
          "what is on it.",
          name.c_str());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    auto extent = static_cast<size_t>(description.getRegisterSize());

    try {
      auto rounded =
          (static_cast<size_t>(description.getRegisterOffset()) + extent + kPageSize - 1) &
          ~(kPageSize - 1);
      mapping_ = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, rounded);
      auto base = mapping_.map(registers_, rounded, desktop::MemoryPermissions::kReadWrite,
                               desktop::MemoryCache::kStrongUncacheable, 0, mapping_.start());

      firstBus_ = description.getPciStartBus();
      segment_ = description.getPciSegment();
      configuration_.attach(reinterpret_cast<volatile uint8_t *>(base) +
                                description.getRegisterOffset(),
                            extent, firstBus_);
    } catch (const std::exception &thrown) {
      desktop::base::logError("Could not map %s's configuration space: %s.", name.c_str(),
                              thrown.what());
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    desktop::base::logInfo("Took %s: %llu bytes of configuration space at %llx.", name.c_str(),
                           static_cast<unsigned long long>(extent),
                           static_cast<unsigned long long>(description.getRegisterAddress()));

    transport_ = std::make_unique<desktop::base::rpc::Client>(
        executor_, told.handle(), desktop::rpc::DeviceManager::kInterfaceId);
    manager_ = std::make_unique<desktop::rpc::DeviceManager::Client>(*transport_);
    transport_->start();
    told_ = std::move(told);

    node_ = description.getNode();
    base_ = description.getRegisterAddress();
    auto describedRegisters = description.getRegisters();
    for (unsigned i = 1; i < describedRegisters.size(); ++i) {
      auto region = describedRegisters[i];
      if (region.getSize()) {
        auto busAddress = region.getBusAddress() ? region.getBusAddress() : region.getAddress();
        windows_.push_back({region.getAddress(), busAddress, region.getSize(), busAddress});
      }
    }

    // A bus is nothing to open, and still has to take a caller: every bound device is reachable by
    // the name the manager gave it.
    auto pair = desktop::base::Channel::create();
    provider_ = std::move(pair.first);
    providerServer_ = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, provider_.handle(), callers_);
    providerServer_->start();
    context.handles.provider = pair.second.release();

    // Answered before anything is enumerated. The manager is inside the bind that is waiting for
    // this reply and cannot take a published device until it comes back, so a bus that enumerated
    // first would be one talking to somebody who is not listening.
    context.reply();

    // Spawned rather than awaited: Task carries nothing back, and there is nothing to carry. The
    // manager hears about what is on this bus through publish, not through this reply.
    executor_.spawn(enumerate());
    co_return;
  }

private:
  // The root bus, and every bus a bridge on it leads to.
  desktop::base::Task enumerate() {
    auto located = discover();
    auto claimed = claimedFunctions(located);

    for (size_t i = 0; i < located.size(); ++i) {
      auto request = manager_->publishRequest();
      auto name = describe(request, located[i].function, located[i].space, claimed[i]);

      auto response = co_await request.send();
      if (!response.ok()) {
        desktop::base::logError("Publishing %s failed with %ld.", name.c_str(),
                                static_cast<long>(response.status()));
        continue;
      }

      ++published_;
    }

    desktop::base::logInfo("Published %llu function(s).",
                           static_cast<unsigned long long>(published_));

    // The manager is walking its list waiting for this. Everything above arrived after it had gone
    // past the bus that produced it, so until this is said it has no way to know whether more is
    // coming -- and on this machine every disk is one of the functions above.
    auto finished = co_await manager_->enumeratedRequest().send();
    if (!finished.ok()) {
      desktop::base::logError("Saying the bus is enumerated failed with %ld.",
                              static_cast<long>(finished.status()));
    }

    co_return;
  }

  // Every function on the root bus and the buses its bridges lead to. Reads configuration space
  // and writes none of it.
  std::vector<Located> discover() {
    std::vector<Located> located;
    std::vector<uint8_t> buses{firstBus_};

    for (size_t at = 0; at < buses.size(); ++at) {
      auto bus = buses[at];
      if (!configuration_.covers(bus)) {
        continue;
      }

      for (unsigned device = 0; device < kDevicesPerBus; ++device) {
        auto header = configuration_.of(bus, device, 0);
        if (Configuration::read16(header, kVendorId) == kNoVendor) {
          continue;
        }

        // Only a multi-function device has functions past the first, and probing the rest of one
        // that is not is reading registers that alias function zero.
        auto functions = (Configuration::read8(header, kHeaderType) & kHeaderMultiFunction)
                             ? kFunctionsPerDevice
                             : 1;

        for (unsigned function = 0; function < functions; ++function) {
          auto space = configuration_.of(bus, device, function);
          if (Configuration::read16(space, kVendorId) == kNoVendor) {
            continue;
          }

          Function found = {};
          found.bus = bus;
          found.device = static_cast<uint8_t>(device);
          found.function = static_cast<uint8_t>(function);
          found.vendor = Configuration::read16(space, kVendorId);
          found.identifier = Configuration::read16(space, kDeviceId);
          found.interface = Configuration::read8(space, kClassCode);
          found.subclass = Configuration::read8(space, kClassCode + 1);
          found.classCode = Configuration::read8(space, kClassCode + 2);
          found.subsystemVendor = Configuration::read16(space, kSubsystemVendor);
          found.subsystem = Configuration::read16(space, kSubsystemId);

          auto type = Configuration::read8(space, kHeaderType) & kHeaderTypeMask;
          if (type == kHeaderTypeBridge) {
            // A bridge is not published as a device: what is behind it is, and this walks there.
            // Its own registers are how firmware told it which buses it forwards, and firmware has
            // already numbered them.
            auto secondary = Configuration::read8(space, kSecondaryBus);
            if (secondary && (secondary != bus)) {
              buses.push_back(secondary);
            }

            continue;
          }

          located.push_back({found, space});
        }
      }
    }

    return located;
  }

  // Which functions decode a range the device table gives to another device, such as the firmware
  // framebuffer the kernel console and FirmwareFb draw into. Those are published without sizing: it
  // stops the function decoding for the duration. On a Ryzen 5 Pro 3500U, a kernel console write
  // meanwhile left the writing processor unresponsive, and the next TLB shootdown timed out.
  //
  // Registers are read and never written here. Base address ranges do not overlap, so a range that
  // is inside any of them is inside the one with the highest base at or below its start. That
  // register's size is unknown without sizing it, but it is at most the alignment of
  // its base, which bounds the answer when the range is in no register at all.
  std::vector<bool> claimedFunctions(const std::vector<Located> &located) {
    std::vector<bool> claimed(located.size(), false);

    for (auto start : claimedRanges()) {
      size_t owner = located.size();
      uint64_t ownerBase = 0;
      for (size_t i = 0; i < located.size(); ++i) {
        for (auto busAddress : memoryBases(located[i].space)) {
          auto base = cpuAddress(busAddress);
          if ((base <= start) && ((owner == located.size()) || (base > ownerBase))) {
            owner = i;
            ownerBase = base;
          }
        }
      }

      if ((owner == located.size()) || (start - ownerBase >= (ownerBase & -ownerBase))) {
        continue;
      }

      claimed[owner] = true;
    }

    return claimed;
  }

  // The start of every register range in the device table that falls in one of this bus's windows,
  // leaving out this bus's own.
  std::vector<uint64_t> claimedRanges() const {
    std::vector<uint64_t> starts;

    try {
      auto pages = desktop::base::PagesetRef::deviceTable();
      auto mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, pages.size());
      auto address = mapping.map(pages, pages.size(), desktop::MemoryPermissions::kRead,
                                 desktop::MemoryCache::kWriteBack, 0, mapping.start());
      desktop::DeviceTable table(reinterpret_cast<const void *>(address), pages.size());
      if (!table) {
        desktop::base::logError("Could not read the device table: %s.",
                                desktop::deviceTableStatusMessage(table.status()));
        return starts;
      }

      for (auto node : table) {
        auto own = std::any_of(node.registers, node.registers + node.registerCount,
                               [&](const auto &range) { return range.address == base_; });
        if (own) {
          continue;
        }

        for (uint32_t i = 0; i < node.registerCount; ++i) {
          auto start = node.registers[i].address;
          if (std::any_of(windows_.begin(), windows_.end(), [&](const auto &window) {
                return (start >= window.address) && (start - window.address < window.size);
              })) {
            starts.push_back(start);
          }
        }
      }
    } catch (const std::exception &thrown) {
      desktop::base::logError("Could not map the device table: %s.", thrown.what());
    }

    return starts;
  }

  // The bus address each memory base address register holds, as firmware left it.
  static std::vector<uint64_t> memoryBases(const volatile uint8_t *space) {
    std::vector<uint64_t> bases;
    for (unsigned index = 0; index < kBaseAddressCount; ++index) {
      auto low = Configuration::read32(space, kBaseAddress + size_t{index} * 4);
      if (low & kBaseAddressIo) {
        continue;
      }

      uint64_t base = low & kBaseAddressMemoryMask;
      if ((low & kBaseAddressTypeMask) == kBaseAddressType64) {
        ++index;
        if (index < kBaseAddressCount) {
          base |= uint64_t{Configuration::read32(space, kBaseAddress + size_t{index} * 4)} << 32;
        }
      }

      if (base) {
        bases.push_back(base);
      }
    }

    return bases;
  }

  // Where the processor reaches a bus address, through whichever window holds it.
  uint64_t cpuAddress(uint64_t busAddress) const {
    for (const auto &window : windows_) {
      if ((busAddress >= window.busAddress) && (busAddress - window.busAddress < window.size)) {
        return window.address + (busAddress - window.busAddress);
      }
    }

    return busAddress;
  }

  // Sizes every memory base address register, stopping the function decoding memory while it does.
  // Not every machine's firmware enumerates PCI -- the ARM board's does not -- so a zero register
  // is assigned from a host-bridge window; firmware-assigned registers keep their addresses.
  // Indexes are those of describe's vectors.
  void sizeBaseAddresses(volatile uint8_t *space, std::vector<uint64_t> &addresses,
                         std::vector<uint64_t> &busAddresses, std::vector<uint64_t> &sizes) {
    // A BAR pair describes one value. Disable memory decoding while asking it for its mask, and
    // write every half of a 64-bit BAR before reading either half back. Restoring the low half
    // before probing the high half can make hardware return the address rather than the mask,
    // turning a small window above 4 GiB into an almost address-space-sized one.
    auto command = Configuration::read16(space, kCommand);
    Configuration::write16(space, kCommand, static_cast<uint16_t>(command & ~kCommandMemory));

    for (unsigned index = 0; index < kBaseAddressCount; ++index) {
      auto offset = kBaseAddress + size_t{index} * 4;
      auto low = Configuration::read32(space, offset);
      Configuration::write32(space, offset, ~uint32_t{0});
      auto probed = Configuration::read32(space, offset);
      if (!probed || (probed & kBaseAddressIo)) {
        Configuration::write32(space, offset, low);
        continue;
      }

      auto wide = (probed & kBaseAddressTypeMask) == kBaseAddressType64;
      auto high = wide ? Configuration::read32(space, offset + 4) : 0;
      if (wide) {
        Configuration::write32(space, offset + 4, ~uint32_t{0});
      }
      auto probedHigh = wide ? Configuration::read32(space, offset + 4) : ~uint32_t{0};
      Configuration::write32(space, offset, low);
      if (wide) {
        Configuration::write32(space, offset + 4, high);
      }

      uint64_t mask = (uint64_t{probedHigh} << 32) | (probed & kBaseAddressMemoryMask);
      auto size = ~mask + 1;
      uint64_t busAddress = low & kBaseAddressMemoryMask;
      if (wide) {
        busAddress |= uint64_t{high} << 32;
      }

      if (!busAddress && size) {
        for (auto &window : windows_) {
          auto aligned = (window.next + size - 1) & ~(size - 1);
          auto end = aligned + size;
          if ((aligned < window.next) || (end < aligned) || (aligned < window.busAddress) ||
              (end > window.busAddress + window.size) || (!wide && (end > 0x100000000ull))) {
            continue;
          }
          busAddress = aligned;
          window.next = end;
          Configuration::write32(space, offset,
                                 static_cast<uint32_t>(busAddress) |
                                     (probed & ~kBaseAddressMemoryMask));
          if (wide) {
            Configuration::write32(space, offset + 4, static_cast<uint32_t>(busAddress >> 32));
          }
          break;
        }
      }

      if (busAddress && size) {
        auto address = busAddress;
        for (const auto &window : windows_) {
          if ((busAddress >= window.busAddress) &&
              (busAddress - window.busAddress <= window.size) &&
              (size <= window.size - (busAddress - window.busAddress))) {
            address = window.address + (busAddress - window.busAddress);
            break;
          }
        }
        addresses[1 + index] = address;
        busAddresses[1 + index] = busAddress;
        sizes[1 + index] = size;
      }
      if (wide) {
        ++index;
      }
    }
    Configuration::write16(space, kCommand, command);
  }

  // One function, said to the manager in the terms everything else is said in. Returns the name it
  // gave the function, for the diagnostic if the call fails.
  std::string describe(desktop::rpc::DeviceManager::PublishRequest &request, const Function &found,
                       volatile uint8_t *space, bool claimed) {
    request.setParent(node_);

    auto name = "pci" + hex(found.bus, 2) + ":" + hex(found.device, 2) + "." +
                std::to_string(found.function);
    request.setName(capnp::Text::Reader(name.data(), name.size()));

    // Most specific first, which is the order everything downstream depends on: the device this
    // particular vendor made, then that device fitted into a subsystem, then anything of its class.
    // A driver for one card claims the first; a driver for every card of a kind claims the last.
    std::vector<std::string> identifiers;
    identifiers.push_back("pci:" + hex(found.vendor, 4) + ":" + hex(found.identifier, 4));
    if (found.subsystemVendor && (found.subsystemVendor != kNoVendor)) {
      identifiers.push_back("pci-subsystem:" + hex(found.subsystemVendor, 4) + ":" +
                            hex(found.subsystem, 4));
    }

    identifiers.push_back("pci-class:" + hex(found.classCode, 2) + ":" + hex(found.subclass, 2) +
                          ":" + hex(found.interface, 2));

    auto names = request.initIdentifiers(static_cast<unsigned>(identifiers.size()));
    for (unsigned i = 0; i < identifiers.size(); ++i) {
      names.set(i, capnp::Text::Reader(identifiers[i].data(), identifiers[i].size()));
    }

    // Configuration space first, which is the same rule a host bridge's own registers follow: what
    // a driver maps first is what tells it what it has. A virtio function's capabilities are in
    // here, and so is the MSI-X capability it programs to be interrupted at all -- neither is in a
    // base address register, and a driver given only those could not start.
    std::vector<uint64_t> addresses;
    std::vector<uint64_t> busAddresses;
    std::vector<uint64_t> sizes;

    addresses.push_back(base_ + (static_cast<uint64_t>(found.bus - firstBus_) << kBusShift) +
                        (uint64_t{found.device} << kDeviceShift) +
                        (uint64_t{found.function} << kFunctionShift));
    busAddresses.push_back(addresses.back());
    sizes.push_back(uint64_t{1} << kFunctionShift);

    // One slot per base address register, empty ones included, so that a register's number is its
    // index here. A driver reads which register a structure is in out of a capability, and that
    // number has to mean something without it having to know which of them this driver decided to
    // leave out.
    addresses.resize(1 + kBaseAddressCount, 0);
    busAddresses.resize(1 + kBaseAddressCount, 0);
    sizes.resize(1 + kBaseAddressCount, 0);

    // A claimed function keeps decoding throughout and is published with configuration space alone:
    // its registers' sizes cannot be learned without moving them. See claimedFunctions.
    if (claimed) {
      desktop::base::logInfo("Not sizing %s's base address registers: another device is using "
                             "a range it decodes.",
                             name.c_str());
    } else {
      sizeBaseAddresses(space, addresses, busAddresses, sizes);
    }

    auto regions = request.initRegisters(static_cast<unsigned>(addresses.size()));
    for (unsigned i = 0; i < addresses.size(); ++i) {
      regions[i].setAddress(addresses[i]);
      regions[i].setSize(sizes[i]);
      regions[i].setBusAddress(busAddresses[i]);
    }

    // No interrupt yet. A function's line is either a message it sends, which needs a vector this
    // driver cannot allocate, or a pin routed through tables neither firmware description puts in
    // the device table -- and publishing a number that is not the one the device raises would be
    // worse than publishing none.
    request.setInterruptNumber(0);
    request.setInterruptFlags(0);
    request.setMessageRequester((uint32_t{segment_} << 16) | (uint32_t{found.bus} << 8) |
                                (uint32_t{found.device} << 3) | found.function);
    return name;
  }

  desktop::base::Executor &executor_;
  desktop::base::Pageset registers_;
  desktop::base::Pageset dma_;
  desktop::base::Vmar mapping_;
  desktop::base::Channel told_;
  std::unique_ptr<desktop::base::rpc::Client> transport_;
  std::unique_ptr<desktop::rpc::DeviceManager::Client> manager_;
  Configuration configuration_;
  desktop::base::Channel provider_;
  std::unique_ptr<desktop::rpc::DeviceProvider::Server> providerServer_;
  Callers callers_;
  uint64_t base_ = 0;
  uint16_t segment_ = 0;
  uint8_t firstBus_ = 0;
  std::vector<ResourceWindow> windows_;
  uint32_t node_ = 0;
  size_t published_ = 0;
};

// What the Loader says to this process when the Device Manager opened the name it declared.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, PciBus &driver)
      : executor_(executor), driver_(driver) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<desktop::rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client, driver_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  PciBus &driver_;
  std::vector<std::unique_ptr<desktop::rpc::DriverProvider::Server>> callers_;
};

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  PciBus driver(executor);
  ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.run();

  desktop::base::logError("The loop ended, which it should not have.");
  return 1;
}
