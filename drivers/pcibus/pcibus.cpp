/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   PCI bus driver
 *   Desktop Drivers
 **********************************************************/
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <desktop/device_table.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <map>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

namespace {
constexpr size_t kPageSize = 0x1000;

// Memory-mapped configuration space: 4 KB per function, 8 functions per device, 32 devices per
// bus, so a function's registers are at (bus << 20) | (device << 15) | (function << 12) from the
// window base.
constexpr unsigned kFunctionShift = 12;
constexpr unsigned kDeviceShift = 15;
constexpr unsigned kBusShift = 20;
constexpr unsigned kFunctionsPerDevice = 8;
constexpr unsigned kDevicesPerBus = 32;

// The header fields used. Everything else in the first 64 bytes is written by firmware or
// irrelevant to enumeration.
constexpr size_t kVendorId = 0x00;
constexpr size_t kDeviceId = 0x02;
constexpr size_t kCommand = 0x04;
constexpr size_t kStatus = 0x06;
constexpr size_t kClassCode = 0x09;
constexpr size_t kHeaderType = 0x0e;
constexpr size_t kBaseAddress = 0x10;
constexpr size_t kSubsystemVendor = 0x2c;
constexpr size_t kSubsystemId = 0x2e;
constexpr size_t kSecondaryBus = 0x19;
constexpr size_t kCapabilities = 0x34;

// The standard header, saved before a function is powered down and written back if powering it up
// reset it.
constexpr size_t kHeaderSize = 0x40;

// The capability list, and the power management capability's control and status register (PCI Bus
// Power Management Interface 1.2, 3.2.4): the power state in bits 0-1, and whether returning to D0
// preserves configuration (No_Soft_Reset) in bit 3. Bit 15, PME_Status, clears when written as one,
// so it is written as zero.
constexpr uint16_t kStatusCapabilities = 1 << 4;
constexpr uint8_t kCapabilityPowerManagement = 0x01;
constexpr size_t kPowerControl = 4;
constexpr uint16_t kPowerStateMask = 3;
constexpr uint16_t kPowerStateD0 = 0;
constexpr uint16_t kPowerStateD3Hot = 3;
constexpr uint16_t kNoSoftReset = 1 << 3;
constexpr uint16_t kPmeStatus = 1 << 15;

// The wait the specification requires after moving a function into or out of D3hot before
// accessing it (3.2.4, table 9), in microseconds.
constexpr uint64_t kD3HotDelay = 10000;

constexpr uint16_t kNoVendor = 0xffff;
constexpr uint16_t kCommandMemory = 1 << 1;
constexpr uint8_t kHeaderTypeMask = 0x7f;
constexpr uint8_t kHeaderTypeBridge = 1;
constexpr uint8_t kHeaderMultiFunction = 0x80;

// A memory (rather than I/O) base address register, and its width. I/O registers cannot be
// published, since programs cannot access ports this way.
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

// Configuration space is device memory: every access must be exactly its declared width, and none
// may be merged or reordered.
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

// Two and four hex digits, without a formatting library.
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

class PciBus;

// A bus has nothing to say to callers but must accept them, since every bound device is reachable
// by its manager-assigned name. The functions on a PCI bus are each devices of their own. The
// manager also asks it to power down functions no driver took; see PciBus::idle.
class Callers : public desktop::rpc::DeviceProvider::Service {
public:
  explicit Callers(PciBus &bus) : bus_(bus) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(desktop::base::ChannelRef(context.paramHandles.client));
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled idleChild(IdleChildContext context) override;
  desktop::base::rpc::Handled wakeChild(WakeChildContext context) override;

private:
  PciBus &bus_;
  std::vector<desktop::base::Channel> held_;
};

// A PCI bus: a window onto configuration space, and everything found through it.
//
// The one driver that informs the Device Manager rather than being informed. Nothing else can see a
// PCI function (configuration space is only reachable through this window, and programs cannot use
// the I/O port mechanism), so an unpublished function can never be given to a driver.
class PciBus : public desktop::rpc::DriverProvider::Service {
public:
  explicit PciBus(desktop::base::Executor &executor) : executor_(executor), callers_(*this) {}

  // Powers down a published function no driver took: saves its header and moves it to D3hot. Only
  // functions of classes that are peripherals with nothing else depending on them, and only through
  // the power management capability. Anything else answers kNotFound and is left as it is.
  //
  // Bridges, host and system functions, storage, displays and the platform's own controllers (an
  // ISA bridge reaches the embedded controller, an SMBus controller and a security processor may
  // serve firmware) are never touched. A function in D3hot still answers configuration cycles, so
  // wake can bring it back.
  desktop::base::Async<desktop::SystemCallError> idle(uint64_t deviceId) {
    auto found = children_.find(deviceId);
    if ((found == children_.end()) || !idleable(found->second.located.function)) {
      co_return desktop::SystemCallError::kNotFound;
    }

    auto &child = found->second;
    auto space = child.located.space;
    auto capability = powerCapability(space);
    if (!capability) {
      desktop::base::logDebug("%s has no driver, but no power management capability either.",
                              child.name.c_str());
      co_return desktop::SystemCallError::kNotFound;
    }

    if (child.idle) {
      co_return desktop::SystemCallError::kSuccess;
    }

    for (size_t offset = 0; offset < kHeaderSize; offset += 4) {
      child.header[offset / 4] = Configuration::read32(space, offset);
    }

    auto control = Configuration::read16(space, capability + kPowerControl);
    Configuration::write16(space, capability + kPowerControl,
                           (control & ~(kPowerStateMask | kPmeStatus)) | kPowerStateD3Hot);
    co_await pause(kD3HotDelay);

    auto now = Configuration::read16(space, capability + kPowerControl) & kPowerStateMask;
    if (now != kPowerStateD3Hot) {
      desktop::base::logWarning("%s stayed in D%u when asked for D3hot.", child.name.c_str(),
                                static_cast<unsigned>(now));
      co_return desktop::SystemCallError::kNotFound;
    }

    child.idle = true;
    desktop::base::logDebug("%s is in D3hot.", child.name.c_str());
    co_return desktop::SystemCallError::kSuccess;
  }

  // Returns a function idle powered down to D0, and its header if returning reset it.
  desktop::base::Async<desktop::SystemCallError> wake(uint64_t deviceId) {
    auto found = children_.find(deviceId);
    if ((found == children_.end()) || !found->second.idle) {
      co_return desktop::SystemCallError::kNotFound;
    }

    auto &child = found->second;
    auto space = child.located.space;
    auto capability = powerCapability(space);
    auto control = Configuration::read16(space, capability + kPowerControl);
    Configuration::write16(space, capability + kPowerControl,
                           (control & ~(kPowerStateMask | kPmeStatus)) | kPowerStateD0);
    co_await pause(kD3HotDelay);
    child.idle = false;

    // Without No_Soft_Reset, D3hot to D0 resets the function. The command register goes last, so
    // the function decodes nothing until its base addresses are back.
    if (!(control & kNoSoftReset)) {
      for (size_t index = kHeaderSize / 4; index-- > 2;) {
        if (Configuration::read32(space, index * 4) != child.header[index]) {
          Configuration::write32(space, index * 4, child.header[index]);
        }
      }
      Configuration::write16(space, kCommand, static_cast<uint16_t>(child.header[1]));
    }

    desktop::base::logDebug("%s is back in D0.", child.name.c_str());
    co_return desktop::SystemCallError::kSuccess;
  }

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

    // A bus has nothing to open but must accept callers, since every bound device is reachable by
    // its manager-assigned name.
    auto pair = desktop::base::Channel::create();
    provider_ = std::move(pair.first);
    providerServer_ = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, provider_.handle(), callers_);
    providerServer_->start();
    context.handles.provider = pair.second.release();

    // Replied before enumerating. The manager is inside the bind waiting for this reply and cannot
    // accept published devices until it returns.
    context.reply();

    // Spawned rather than awaited: the manager learns about the bus's devices through publish, not
    // this reply.
    executor_.spawn(enumerate());
    co_return;
  }

private:
  // The root bus and every bus its bridges lead to.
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

      children_[response.results().getDeviceId()] = {located[i], name};
      ++published_;
    }

    desktop::base::logInfo("Published %llu function(s).",
                           static_cast<unsigned long long>(published_));

    // The manager is waiting for this. It already walked past this bus when the devices above
    // arrived, so until this call it cannot know whether more are coming; on QEMU, every disk is
    // one of these functions.
    auto finished = co_await manager_->enumeratedRequest().send();
    if (!finished.ok()) {
      desktop::base::logError("Reporting enumeration complete failed with %ld.",
                              static_cast<long>(finished.status()));
    }

    co_return;
  }

  // Every function on the root bus and the buses behind its bridges. Reads configuration space
  // without writing it.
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

        // Only multi-function devices have functions past zero; probing the others reads registers
        // that alias function zero.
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
            // Bridges are not published; the devices behind them are, and this walks there. The
            // bridge's registers say which buses it forwards, already numbered by firmware.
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

  // Functions decoding a range the device table assigns to another device, such as the firmware
  // framebuffer the kernel console and FirmwareFb draw into, and for each the bus address of the
  // base address register holding it; zero for a function nothing claims. Such a function must keep
  // decoding: sizing ordinarily stops it for the duration, and on a Ryzen 5 Pro 3500U a kernel
  // console write meanwhile hung the writing processor, and the next TLB shootdown timed out.
  //
  // Registers are only read here. Base address ranges do not overlap, so a range inside any of them
  // is inside the one with the highest base at or below its start. That register's size is unknown
  // without sizing, but is at most its base's alignment, which bounds the answer when the range is
  // in no register.
  std::vector<uint64_t> claimedFunctions(const std::vector<Located> &located) {
    std::vector<uint64_t> claimed(located.size(), 0);

    for (auto start : claimedRanges()) {
      size_t owner = located.size();
      uint64_t ownerBase = 0;
      uint64_t ownerBusBase = 0;
      for (size_t i = 0; i < located.size(); ++i) {
        for (auto busAddress : memoryBases(located[i].space)) {
          auto base = cpuAddress(busAddress);
          if ((base <= start) && ((owner == located.size()) || (base > ownerBase))) {
            owner = i;
            ownerBase = base;
            ownerBusBase = busAddress;
          }
        }
      }

      if ((owner == located.size()) || (start - ownerBase >= (ownerBase & -ownerBase))) {
        continue;
      }

      claimed[owner] = ownerBusBase;
    }

    return claimed;
  }

  // The start of every device table register range inside one of this bus's windows, excluding the
  // bus's own.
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

  // The processor address for a bus address, through whichever window contains it.
  uint64_t cpuAddress(uint64_t busAddress) const {
    for (const auto &window : windows_) {
      if ((busAddress >= window.busAddress) && (busAddress - window.busAddress < window.size)) {
        return window.address + (busAddress - window.busAddress);
      }
    }

    return busAddress;
  }

  // Sizes every memory base address register, disabling the function's memory decoding meanwhile.
  // Not all firmware enumerates PCI (the ARM board's does not), so a zero register is assigned from
  // a host-bridge window; firmware-assigned registers keep their addresses. Indexes match
  // describe's vectors.
  void sizeBaseAddresses(volatile uint8_t *space, std::vector<uint64_t> &addresses,
                         std::vector<uint64_t> &busAddresses, std::vector<uint64_t> &sizes) {
    // A BAR pair describes one value. Disable memory decoding while probing its mask, and write
    // both halves of a 64-bit BAR before reading either back. Restoring the low half before probing
    // the high half can make hardware return the address rather than the mask, turning a small
    // window above 4 GB into one nearly the size of the address space.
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
        record(index, busAddress, size, addresses, busAddresses, sizes);
      }
      if (wide) {
        ++index;
      }
    }
    Configuration::write16(space, kCommand, command);
  }

  // Sizes the memory base address registers of a function that must keep decoding, except the one
  // at `claimed`, which is left alone and published empty. Registers firmware left unassigned stay
  // unassigned. Indexes match describe's vectors.
  //
  // Memory decoding stays enabled, so each register decodes its probe value until restored. A
  // 64-bit register has its high half written first, which keeps every intermediate address at or
  // above 0xffffffff00000000. A 32-bit register briefly decodes the top of the 32-bit space. Either
  // way the claimed range keeps decoding throughout. Behind a bridge, requests reach a function
  // only within the bridge's forwarding windows, which sizing leaves unchanged, so nothing is
  // routed to an intermediate address outside them.
  void sizeClaimedBaseAddresses(volatile uint8_t *space, uint64_t claimed,
                                std::vector<uint64_t> &addresses,
                                std::vector<uint64_t> &busAddresses, std::vector<uint64_t> &sizes) {
    for (unsigned index = 0; index < kBaseAddressCount; ++index) {
      auto offset = kBaseAddress + size_t{index} * 4;
      auto low = Configuration::read32(space, offset);
      if (low & kBaseAddressIo) {
        continue;
      }

      auto wide =
          ((low & kBaseAddressTypeMask) == kBaseAddressType64) && (index + 1 < kBaseAddressCount);
      auto high = wide ? Configuration::read32(space, offset + 4) : 0;
      uint64_t busAddress = (uint64_t{high} << 32) | (low & kBaseAddressMemoryMask);

      if (busAddress && (busAddress != claimed)) {
        if (wide) {
          Configuration::write32(space, offset + 4, ~uint32_t{0});
        }
        Configuration::write32(space, offset, ~uint32_t{0});
        auto probed = Configuration::read32(space, offset);
        auto probedHigh = wide ? Configuration::read32(space, offset + 4) : ~uint32_t{0};
        Configuration::write32(space, offset, low);
        if (wide) {
          Configuration::write32(space, offset + 4, high);
        }

        uint64_t mask = (uint64_t{probedHigh} << 32) | (probed & kBaseAddressMemoryMask);
        auto size = ~mask + 1;
        if (size) {
          record(index, busAddress, size, addresses, busAddresses, sizes);
        }
      }

      if (wide) {
        ++index;
      }
    }
  }

  // Fills base address register `index`'s slot, translating its bus address through whichever
  // window contains the whole range.
  void record(unsigned index, uint64_t busAddress, uint64_t size, std::vector<uint64_t> &addresses,
              std::vector<uint64_t> &busAddresses, std::vector<uint64_t> &sizes) const {
    auto address = busAddress;
    for (const auto &window : windows_) {
      if ((busAddress >= window.busAddress) && (busAddress - window.busAddress <= window.size) &&
          (size <= window.size - (busAddress - window.busAddress))) {
        address = window.address + (busAddress - window.busAddress);
        break;
      }
    }
    addresses[1 + index] = address;
    busAddresses[1 + index] = busAddress;
    sizes[1 + index] = size;
  }

  // Publishes one function to the manager. Returns the name it used, for the diagnostic if the call
  // fails.
  // `claimed` is the bus address of a base address register another device is using, or zero.
  std::string describe(desktop::rpc::DeviceManager::PublishRequest &request, const Function &found,
                       volatile uint8_t *space, uint64_t claimed) {
    request.setParent(node_);

    auto name = "pci" + hex(found.bus, 2) + ":" + hex(found.device, 2) + "." +
                std::to_string(found.function);
    request.setName(capnp::Text::Reader(name.data(), name.size()));

    // Most specific first, the order everything downstream relies on: this vendor's device, then
    // the device in a subsystem, then its class. A driver for one card matches the first; a driver
    // for every card of a kind matches the last.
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

    // Configuration space first, as for a host bridge's registers: the first window a driver maps
    // tells it what it has. A virtio function's capabilities are here, as is the MSI-X capability
    // it needs for interrupts; neither is in a base address register, so a driver given only those
    // could not start.
    std::vector<uint64_t> addresses;
    std::vector<uint64_t> busAddresses;
    std::vector<uint64_t> sizes;

    addresses.push_back(base_ + (static_cast<uint64_t>(found.bus - firstBus_) << kBusShift) +
                        (uint64_t{found.device} << kDeviceShift) +
                        (uint64_t{found.function} << kFunctionShift));
    busAddresses.push_back(addresses.back());
    sizes.push_back(uint64_t{1} << kFunctionShift);

    // One slot per base address register, including empty ones, so a register's number is its
    // index. Drivers read register numbers from capabilities, and those must be valid without
    // knowing which were omitted.
    addresses.resize(1 + kBaseAddressCount, 0);
    busAddresses.resize(1 + kBaseAddressCount, 0);
    sizes.resize(1 + kBaseAddressCount, 0);

    // A claimed function keeps decoding, and the register another device is using is published
    // empty, since its size cannot be learned without moving it. See claimedFunctions.
    if (claimed) {
      sizeClaimedBaseAddresses(space, claimed, addresses, busAddresses, sizes);
      desktop::base::logInfo("Not sizing %s's base address register at %llx: another device is "
                             "using a range it decodes. Sized %zu other(s) while decoding.",
                             name.c_str(), static_cast<unsigned long long>(claimed),
                             static_cast<size_t>(std::count_if(sizes.begin() + 1, sizes.end(),
                                                               [](auto size) { return size; })));
    } else {
      sizeBaseAddresses(space, addresses, busAddresses, sizes);
    }

    auto regions = request.initRegisters(static_cast<unsigned>(addresses.size()));
    for (unsigned i = 0; i < addresses.size(); ++i) {
      regions[i].setAddress(addresses[i]);
      regions[i].setSize(sizes[i]);
      regions[i].setBusAddress(busAddresses[i]);
    }

    // No interrupt yet. A function's interrupt is either a message, which needs a vector this
    // driver cannot allocate, or a pin routed through tables the device table does not include, and
    // publishing a number the device does not raise would be worse than none.
    request.setInterruptNumber(0);
    request.setInterruptFlags(0);
    request.setMessageRequester((uint32_t{segment_} << 16) | (uint32_t{found.bus} << 8) |
                                (uint32_t{found.device} << 3) | found.function);
    return name;
  }

  // A published function, by the manager's ID for it.
  struct Child {
    Located located;
    std::string name;
    bool idle = false;
    uint32_t header[kHeaderSize / 4] = {};
  };

  // Network, multimedia, communication, wireless, and USB and IPMI controllers: the classes whose
  // functions only a driver of their own uses. On the HP EliteBook 745 G6 these are the Realtek
  // Ethernet and its four companion functions, the Intel Wi-Fi card, the second USB controller and
  // the audio functions. Every other class is left alone; see idle.
  static bool idleable(const Function &function) {
    switch (function.classCode) {
    case 0x02: // network
    case 0x04: // multimedia
    case 0x07: // communication
    case 0x0d: // wireless
      return true;
    case 0x0c: // serial bus: USB and IPMI only
      return (function.subclass == 0x03) || (function.subclass == 0x07);
    default:
      return false;
    }
  }

  // The offset of a function's power management capability, or zero.
  static size_t powerCapability(volatile uint8_t *space) {
    if (!(Configuration::read16(space, kStatus) & kStatusCapabilities)) {
      return 0;
    }

    // Bounded, since a malformed list could loop: 48 is the most that fit after the header.
    auto at = Configuration::read8(space, kCapabilities) & ~3u;
    for (unsigned steps = 0; at && (steps < 48); ++steps) {
      if (Configuration::read8(space, at) == kCapabilityPowerManagement) {
        return at;
      }
      at = Configuration::read8(space, at + 1) & ~3u;
    }
    return 0;
  }

  desktop::base::Async<bool> pause(uint64_t microseconds) {
    auto timer = desktop::base::Timer::create();
    timer.set(desktop::kSystemCallTimerRelative, microseconds);
    (void)co_await desktop::base::Awaitable(executor_, timer.handle());
    co_return true;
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
  std::map<uint64_t, Child> children_;
};

desktop::base::rpc::Handled Callers::idleChild(IdleChildContext context) {
  auto result = co_await bus_.idle(context.params().getDeviceId());
  if (result != desktop::SystemCallError::kSuccess) {
    context.fail(result);
    co_return;
  }
  context.reply();
  co_return;
}

desktop::base::rpc::Handled Callers::wakeChild(WakeChildContext context) {
  auto result = co_await bus_.wake(context.params().getDeviceId());
  if (result != desktop::SystemCallError::kSuccess) {
    context.fail(result);
    co_return;
  }
  context.reply();
  co_return;
}

// Called by the Loader when the Device Manager opens the name this process declares.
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
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  PciBus driver(executor);
  ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
