/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   PCI bus driver
 *   Desktop Drivers
 **********************************************************/
#include "appleports.h"
#include "groups.h"
#include "hostports.h"
#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/suspendprobe.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <desktop/device_table.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <pci.capnp.h>
#include <pci.rpc.h>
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
constexpr size_t kPrimaryBus = 0x18;
constexpr size_t kSecondaryBus = 0x19;
constexpr size_t kSubordinateBus = 0x1a;

// A bridge's non-prefetchable memory window: bits 31-20 of its first and last addresses, in bits
// 15-4 of each register. A base above the limit is a closed window, forwarding nothing. The window
// is 32-bit and aligned to 1 MB.
constexpr size_t kMemoryBase = 0x20;
constexpr size_t kMemoryLimit = 0x22;
constexpr uint64_t kBridgeWindowAlignment = uint64_t{1} << 20;

// Host-bridge windows below this are the legacy VGA and BIOS ranges firmware describes for
// compatibility; nothing is ever assigned there.
constexpr uint64_t kLowestAssignable = uint64_t{1} << 20;
constexpr size_t kCapabilities = 0x34;

// The standard header, saved before a function is powered down and written back if powering it up
// reset it.
constexpr size_t kHeaderSize = 0x40;

// The capability list, and the power management capability's control and status register (PCI Bus
// Power Management Interface 1.2, 3.2.4): the power state in bits 0-1, whether returning to D0
// preserves configuration (No_Soft_Reset) in bit 3, and whether the function may signal a wake
// (PME_En) in bit 8. Bit 15, PME_Status, clears when written as one, so it is written as zero
// except to clear it. The capabilities register before it says, in bits 11-15, from which states
// the function can signal (PME_Support, 3.2.3); bits 14 and 15 are D3hot and D3cold.
constexpr uint16_t kStatusCapabilities = 1 << 4;
constexpr uint8_t kCapabilityPowerManagement = 0x01;

// The interrupt pin a function raises without message interrupts, 1 for INTA to 4 for INTD and zero
// for none, and the capabilities that give it message interrupts instead.
constexpr size_t kInterruptPin = 0x3d;
constexpr uint8_t kPins = 4;
constexpr uint8_t kCapabilityMsi = 0x05;
constexpr uint8_t kCapabilityMsiX = 0x11;
constexpr uint8_t kClassBridge = 0x06;

// The PCI Express capability, and its control registers a suspend keeps: device control (payload
// sizes, error reporting), link control (ASPM, clock power management), and the second versions of
// both, which only a version 2 capability has. Their status registers are not kept; firmware and
// the link set those.
constexpr uint8_t kCapabilityExpress = 0x10;
constexpr size_t kExpressControls[] = {0x08, 0x10, 0x28, 0x30};
constexpr size_t kExpressFlags = 0x02;

// A function level reset (PCI Express Base 6.0, 6.6.2): whether the function has one, bit 28 of its
// device capabilities, and what starts it, bit 15 of device control. The function is first kept
// from making requests, and those it has made, which bit 5 of device status shows, are answered. It
// is asked nothing for 100 ms after, and then until it answers. Bit 15 always reads zero, but some
// functions stay in their reset until device control is written without it, as the Bluetooth half
// of Broadcom's BCM4387 does. The times are in microseconds.
constexpr size_t kExpressDeviceCapabilities = 0x04;
constexpr size_t kExpressDeviceControl = 0x08;
constexpr size_t kExpressDeviceStatus = 0x0a;
constexpr uint32_t kFunctionResets = 1u << 28;
constexpr uint16_t kResetFunction = 1 << 15;
constexpr uint16_t kTransactionsPending = 1 << 5;
constexpr uint64_t kFunctionResetTime = 100'000;
constexpr uint64_t kFunctionResetLook = 10'000;
constexpr unsigned kFunctionResetLooks = 100;
constexpr uint16_t kExpressVersion = 0xf;
constexpr unsigned kExpressTypeShift = 4;
constexpr uint16_t kExpressTypeMask = 0xf;

// The extended capabilities, from 0x100 in a PCI Express function's configuration space (PCI
// Express Base 6.0, 7.6.3): each header has its identifier in bits 0-15 and the next one's offset
// in bits 20-31. Access Control Services has its capability register at 4 and its control register
// at 6 (7.7.8).
constexpr size_t kExtendedCapabilities = 0x100;
constexpr size_t kConfigurationSize = 0x1000;
constexpr uint16_t kExtendedAccessControl = 0x000d;
constexpr size_t kAcsCapability = 4;
constexpr size_t kAcsControl = 6;
constexpr size_t kPowerControl = 4;
constexpr uint16_t kPowerStateMask = 3;
constexpr uint16_t kPowerStateD0 = 0;
constexpr uint16_t kPowerStateD3Hot = 3;
constexpr uint16_t kNoSoftReset = 1 << 3;
constexpr uint16_t kPmeEnable = 1 << 8;
constexpr uint16_t kPmeStatus = 1 << 15;
constexpr size_t kPowerCapabilities = 2;
constexpr uint16_t kPmeFromD3Hot = 1 << 14;
constexpr uint16_t kPmeFromD3Cold = 1 << 15;

// The wait the specification requires after moving a function into or out of D3hot before
// accessing it (3.2.4, table 9), in microseconds.
constexpr uint64_t kD3HotDelay = 10000;

// How often a function asleep for its driver has its PME_Status read, and the slack the timer may
// add so other wakeups can absorb it.
constexpr auto kSleepPoll = std::chrono::seconds(1);
constexpr auto kSleepPollSlack = std::chrono::milliseconds(250);

// A root port's Root Status register, in its PCI Express capability: bit 16, PME Status, is set
// when a function below it sent a PME message, and is cleared by writing it as one (PCI Express
// Base 6.0, 7.5.3.14).
constexpr size_t kExpressRootStatus = 0x20;
constexpr uint32_t kRootPmeStatus = 1u << 16;
constexpr uint16_t kExpressTypeRootPort = 4;

constexpr uint16_t kNoVendor = 0xffff;
constexpr uint16_t kCommandMemory = 1 << 1;
constexpr uint16_t kCommandBusMaster = 1 << 2;
constexpr uint16_t kCommandNoPin = 1 << 10;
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

// What the function presents to an IOMMU and in its messages.
uint16_t requesterOf(const Function &function) {
  return static_cast<uint16_t>((uint32_t{function.bus} << 8) | (uint32_t{function.device} << 3) |
                               function.function);
}

// A function found on the bus, and where its configuration space is, with the bridges between it
// and the root bus, outermost first, and its place among the functions grouping reads.
struct Located {
  Function function;
  volatile uint8_t *space;
  std::vector<volatile uint8_t *> bridges;
  size_t node;
};

// What a function's base address registers decode, by register number, after a slot for its
// configuration space: as published, and the registers firmware left unassigned, with the size and
// type bits each needs.
struct Resources {
  std::vector<uint64_t> addresses;
  std::vector<uint64_t> busAddresses;
  std::vector<uint64_t> sizes;

  struct Unassigned {
    unsigned index;
    uint64_t size;
    bool wide;
    uint32_t type;
  };
  std::vector<Unassigned> unassigned;
};

// A range of bus addresses something already decodes.
struct BusRange {
  uint64_t start;
  uint64_t end;
};

struct ResourceWindow {
  uint64_t address;
  uint64_t busAddress;
  uint64_t size;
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

  static void write8(volatile uint8_t *header, size_t offset, uint8_t value) {
    header[offset] = value;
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
    held_.emplace_back(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled idleChild(IdleChildContext context) override;
  desktop::base::rpc::Handled wakeChild(WakeChildContext context) override;
  desktop::base::rpc::Handled suspend(SuspendContext context) override;
  desktop::base::rpc::Handled resume(ResumeContext context) override;

private:
  PciBus &bus_;
  std::vector<desktop::base::Channel> held_;
};

// PciFunction, served for one published function on the channel its driver gets as bind's
// transport. The function's ID is set once the manager has answered the publish.
class FunctionChannel : public desktop::rpc::PciFunction::Service {
public:
  explicit FunctionChannel(PciBus &bus) : bus_(bus) {}

  desktop::base::rpc::Handled sleep(SleepContext context) override;
  desktop::base::rpc::Handled wake(WakeContext context) override;
  desktop::base::rpc::Handled node(NodeContext context) override;
  desktop::base::rpc::Handled reset(ResetContext context) override;

  uint64_t id = 0;

private:
  PciBus &bus_;
};

// A PCI bus: a window onto configuration space, and everything found through it.
//
// The one driver that informs the Device Manager rather than being informed. Nothing else can see a
// PCI function (configuration space is only reachable through this window, and programs cannot use
// the I/O port mechanism), so an unpublished function can never be given to a driver.
class PciBus : public desktop::rpc::DriverProvider::Service {
public:
  explicit PciBus(desktop::base::Executor &executor) : executor_(executor), callers_(*this) {}

  // Powers down a published function no driver took, or whose driver ended: saves its header and
  // moves it to D3hot. Only functions of classes that are peripherals with nothing else depending
  // on them, and only through the power management capability. Anything else answers kNotFound and
  // is left as it is.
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

  // Returns a function idle powered down to D0, and its header if returning reset it, which
  // `reset` reports.
  desktop::base::Async<desktop::SystemCallError> wake(uint64_t deviceId, bool &reset) {
    reset = false;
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
    reset = restoreHeader(child, control);
    desktop::base::logDebug("%s is back in D0.", child.name.c_str());
    co_return desktop::SystemCallError::kSuccess;
  }

  // PciFunction.sleep: see drivers/pci.capnp. Saves the header, clears PME_Status, sets PME_En
  // and moves the function to D3hot, then reads PME_Status every kSleepPoll until it is set or
  // wakeFunction asks, and returns the function to D0 as wake does, with PME_En clear.
  desktop::base::Async<desktop::SystemCallError> sleep(uint64_t deviceId, bool &signaled,
                                                       bool &reset) {
    signaled = reset = false;
    auto found = children_.find(deviceId);
    if (found == children_.end()) {
      co_return desktop::SystemCallError::kNotReady;
    }

    auto &child = found->second;
    if (child.idle || sleepers_.contains(deviceId)) {
      co_return desktop::SystemCallError::kNotReady;
    }

    auto space = child.located.space;
    auto capability = powerCapability(space);
    auto support = capability ? Configuration::read16(space, capability + kPowerCapabilities) : 0;
    if (!(support & kPmeFromD3Hot)) {
      co_return desktop::SystemCallError::kNoCall;
    }

    for (size_t offset = 0; offset < kHeaderSize; offset += 4) {
      child.header[offset / 4] = Configuration::read32(space, offset);
    }

    auto &sleeper = *(sleepers_[deviceId] = std::make_unique<Sleeper>(executor_));
    auto control = Configuration::read16(space, capability + kPowerControl);
    Configuration::write16(space, capability + kPowerControl,
                           (control & ~kPowerStateMask) | kPmeStatus | kPmeEnable |
                               kPowerStateD3Hot);
    co_await pause(kD3HotDelay);

    auto state = Configuration::read16(space, capability + kPowerControl) & kPowerStateMask;
    if (state != kPowerStateD3Hot) {
      desktop::base::logWarning("%s stayed in D%u when its driver asked for D3hot.",
                                child.name.c_str(), static_cast<unsigned>(state));
    } else {
      desktop::base::logDebug("%s is in D3hot until it signals a wake.", child.name.c_str());
      while (!sleeper.asked) {
        if (Configuration::read16(space, capability + kPowerControl) & kPmeStatus) {
          signaled = true;
          break;
        }
        sleeper.timer.setAfter(kSleepPoll, kSleepPollSlack);
        (void)co_await desktop::base::Awaitable(executor_, sleeper.timer.handle());
      }
    }

    control = Configuration::read16(space, capability + kPowerControl);
    Configuration::write16(space, capability + kPowerControl,
                           (control & ~(kPowerStateMask | kPmeEnable)) | kPmeStatus |
                               kPowerStateD0);
    co_await pause(kD3HotDelay);
    if (state == kPowerStateD3Hot) {
      reset = restoreHeader(child, control);
    }
    if (signaled) {
      clearRootPme(child);
    }
    desktop::base::logDebug("%s is back in D0%s.", child.name.c_str(),
                            signaled ? ", having signaled a wake" : "");

    auto ended = std::move(sleepers_[deviceId]);
    sleepers_.erase(deviceId);
    ended->awake.notify();
    co_return state == kPowerStateD3Hot ? desktop::SystemCallError::kSuccess
                                        : desktop::SystemCallError::kUnexpected;
  }

  // PciFunction.wake: ends a sleep, and returns once the function is back in D0.
  desktop::base::Async<bool> wakeFunction(uint64_t deviceId) {
    auto found = sleepers_.find(deviceId);
    if (found == sleepers_.end()) {
      co_return false;
    }

    auto &sleeper = *found->second;
    sleeper.asked = true;
    sleeper.timer.setAfter(std::chrono::nanoseconds(0));
    co_await sleeper.awake;
    co_return true;
  }

  // PciFunction.reset: see drivers/pci.capnp.
  desktop::base::Async<desktop::SystemCallError> resetFunction(uint64_t deviceId) {
    auto found = children_.find(deviceId);
    if ((found == children_.end()) || found->second.idle || found->second.down ||
        sleepers_.contains(deviceId)) {
      co_return desktop::SystemCallError::kNotReady;
    }

    auto &child = found->second;
    auto space = child.located.space;
    auto express = capability(space, kCapabilityExpress);
    if (!express ||
        !(Configuration::read32(space, express + kExpressDeviceCapabilities) & kFunctionResets)) {
      co_return desktop::SystemCallError::kNoCall;
    }

    SavedState state;
    save(space, state);
    Configuration::write16(space, kCommand, kCommandNoPin);
    auto pending = [&] {
      return Configuration::read16(space, express + kExpressDeviceStatus) & kTransactionsPending;
    };
    for (unsigned looks = 0; pending() && (looks < kFunctionResetLooks); ++looks) {
      co_await pause(kFunctionResetLook);
    }
    if (pending()) {
      desktop::base::logWarning("%s is reset with requests it has no answer to.",
                                child.name.c_str());
    }

    auto control = Configuration::read16(space, express + kExpressDeviceControl);
    Configuration::write16(space, express + kExpressDeviceControl, control | kResetFunction);
    co_await pause(kFunctionResetTime);
    auto answers = [&] {
      return Configuration::read16(space, kVendorId) == child.located.function.vendor;
    };
    for (unsigned looks = 0; !answers() && (looks < kFunctionResetLooks); ++looks) {
      co_await pause(kFunctionResetLook);
    }
    if (!answers()) {
      desktop::base::logError("%s did not come back from a reset.", child.name.c_str());
      co_return desktop::SystemCallError::kUnexpected;
    }
    Configuration::write16(space, express + kExpressDeviceControl, control & ~kResetFunction);
    (void)restore(space, state);
    desktop::base::logDebug("%s is reset.", child.name.c_str());
    co_return desktop::SystemCallError::kSuccess;
  }

  // Records every bridge's and function's configuration before a suspend. The manager suspends a
  // bus after every device it published, so what is kept includes what their drivers enabled.
  //
  // Then arms each of `wakers` to signal a wake, as Linux prepares a wake device to sleep: clears
  // its PME_Status, sets PME_En, and moves it to D3hot, where it can signal from D3cold as well, as
  // it will be once power is removed. A function that cannot signal from either is left as it is.
  // The firmware arms the event the signal reaches. True if any was armed.
  //
  // Last, for a suspend to idle, moves each of `unpowered` that is not already armed to D3hot, as
  // Linux does: a function left in D0 can keep the processor package out of its deepest states.
  // `suspendd3=0` leaves them in D0. The functions that could be in D3hot and are not are logged,
  // with those moved there.
  desktop::base::Async<bool> suspend(const std::vector<uint64_t> &wakers,
                                     const std::vector<uint64_t> &unpowered, bool idle) {
    bridgeStates_.resize(bridges_.size());
    for (size_t index = 0; index < bridges_.size(); ++index) {
      save(bridges_[index], bridgeStates_[index]);
    }

    for (auto &[id, child] : children_) {
      save(child.located.space, child.saved);
    }

    // Each function's step is measured on its own where the boot command line asks.
    desktop::base::SuspendProbe probe;
    auto probing = idle && probe.wanted();
    auto armed = false;
    for (auto id : wakers) {
      auto found = children_.find(id);
      if ((found == children_.end()) || found->second.idle) {
        continue;
      }

      auto &child = found->second;
      auto space = child.located.space;
      auto capability = powerCapability(space);
      auto support = capability ? Configuration::read16(space, capability + kPowerCapabilities) : 0;
      if (!(support & (kPmeFromD3Hot | kPmeFromD3Cold))) {
        // Information rather than a warning: every xHCI asks, for its empty ports, and QEMU's
        // cannot.
        desktop::base::logInfo("%s cannot signal a wake from D3, so cannot wake the machine.",
                               child.name.c_str());
        continue;
      }

      auto control = Configuration::read16(space, capability + kPowerControl);
      Configuration::write16(space, capability + kPowerControl,
                             (control & ~kPowerStateMask) | kPmeStatus | kPmeEnable |
                                 ((support & kPmeFromD3Hot) ? kPowerStateD3Hot : kPowerStateD0));
      child.armed = true;
      armed = true;
      desktop::base::logInfo("%s may wake the machine.", child.name.c_str());
      if (probing) {
        co_await measure(probe, "after arming " + child.name);
      }
    }

    auto moved = armed;
    for (auto id : unpowered) {
      auto found = children_.find(id);
      if ((found == children_.end()) || found->second.idle || found->second.armed ||
          (desktop::base::commandLineOption("suspendd3") == "0")) {
        continue;
      }

      auto &child = found->second;
      auto space = child.located.space;
      auto capability = powerCapability(space);
      if (!capability) {
        continue;
      }
      auto control = Configuration::read16(space, capability + kPowerControl);
      Configuration::write16(space, capability + kPowerControl,
                             (control & ~(kPowerStateMask | kPmeEnable)) | kPmeStatus |
                                 kPowerStateD3Hot);
      child.down = true;
      moved = true;
      if (probing) {
        co_await measure(probe, "after " + child.name + " went to D3hot");
      }
    }

    if (moved) {
      co_await pause(kD3HotDelay);
    }

    std::string down;
    for (auto &[id, child] : children_) {
      if (!child.down) {
        continue;
      }
      auto space = child.located.space;
      auto state =
          Configuration::read16(space, powerCapability(space) + kPowerControl) & kPowerStateMask;
      if (state != kPowerStateD3Hot) {
        desktop::base::logWarning("%s stayed in D%u when asked for D3hot.", child.name.c_str(),
                                  static_cast<unsigned>(state));
        continue;
      }
      down += (down.empty() ? "" : ", ") + child.name;
    }
    if (!down.empty()) {
      desktop::base::logInfo("In D3hot while suspended to idle: %s.", down.c_str());
    }

    if (idle) {
      std::string up;
      for (auto &[id, child] : children_) {
        auto space = child.located.space;
        auto capability = powerCapability(space);
        if (capability && ((Configuration::read16(space, capability + kPowerControl) &
                            kPowerStateMask) != kPowerStateD3Hot)) {
          up += (up.empty() ? "" : ", ") + child.name;
        }
      }
      if (!up.empty()) {
        desktop::base::logInfo("Not in D3hot while suspended to idle: %s.", up.c_str());
      }
    }
    co_return armed;
  }

  // Writes back what suspend recorded, for firmware that did not: bridges first, outermost first,
  // so each function's configuration space is reachable and its windows forward, then the
  // functions. A function powered down for having no driver goes back to D3hot, which waking left
  // it out of. The drivers then bring their own devices back.
  desktop::base::Async<bool> resume() {
    // A function asleep for its driver lost its power with the rest, so its sleep ends; its driver
    // normally woke it before suspending.
    for (auto &[id, sleeper] : sleepers_) {
      sleeper->asked = true;
      sleeper->timer.setAfter(std::chrono::nanoseconds(0));
    }

    // A function armed to wake is back in D0 already if the machine slept, since power was
    // removed, but not if the suspend failed. Its PME_Status stays set if it woke the machine, and
    // with it the signal, so it is cleared.
    //
    // One put in D3hot for a suspend to idle is still in it, and leaving may reset it, which its
    // driver's resume expects.
    auto leftD3 = false;
    for (auto &[id, child] : children_) {
      if (!child.armed && !child.down) {
        continue;
      }

      child.armed = false;
      child.down = false;
      auto space = child.located.space;
      auto capability = powerCapability(space);
      auto control = Configuration::read16(space, capability + kPowerControl);
      leftD3 = leftD3 || ((control & kPowerStateMask) != kPowerStateD0);
      if (control & kPmeStatus) {
        desktop::base::logInfo("%s signaled a wake.", child.name.c_str());
      }
      Configuration::write16(space, capability + kPowerControl,
                             (control & ~(kPowerStateMask | kPmeEnable)) | kPmeStatus |
                                 kPowerStateD0);
    }

    if (leftD3) {
      co_await pause(kD3HotDelay);
    }

    size_t restored = 0;
    for (size_t index = 0; index < bridges_.size(); ++index) {
      restored += restore(bridges_[index], bridgeStates_[index]);
    }

    for (auto &[id, child] : children_) {
      restored += restore(child.located.space, child.saved);
    }

    // ACS is past the header, and kept no more than the rest of a function's state.
    for (auto *bridge : bridges_) {
      (void)enableAcs(bridge);
    }
    for (auto &[id, child] : children_) {
      (void)enableAcs(child.located.space);
    }

    for (auto &[id, child] : children_) {
      if (child.idle) {
        child.idle = false;
        (void)co_await idle(id);
      }
    }

    desktop::base::logInfo("Restored the configuration of %zu PCI function(s) after waking.",
                           restored);
    co_return true;
  }

  // PciFunction.node: see drivers/pci.capnp.
  desktop::base::Async<desktop::base::Channel> nodeOf(uint64_t deviceId) {
    auto found = children_.find(deviceId);
    if (ports_ && (found != children_.end())) {
      co_return co_await ports_->nodeOf(requesterOf(found->second.located.function));
    }
    co_return desktop::base::Channel();
  }

  desktop::base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    desktop::base::Channel transport = context.paramHandles.transport.take();

    registers_ = desktop::base::Pageset(context.paramHandles.registers.release());
    desktop::base::Interrupt line = context.paramHandles.interrupt.take();
    desktop::base::Channel told = context.paramHandles.manager.take();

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

#ifdef __aarch64__
    auto identifiers = description.getIdentifiers();
    if (transport.valid() && std::any_of(identifiers.begin(), identifiers.end(),
                                         [](auto each) { return each == "dt:apple,pcie"; })) {
      ports_ = desktop::pcibus::applePorts(executor_, name, std::move(transport));
    }
#endif

    if (transport.valid()) {
      bridgeTransport_ = std::make_unique<desktop::base::rpc::Client>(
          executor_, std::move(transport), desktop::rpc::PciHostBridge::kInterfaceId);
      bridge_ = std::make_unique<desktop::rpc::PciHostBridge::Client>(*bridgeTransport_);
      bridgeTransport_->start();
    }

    transport_ = std::make_unique<desktop::base::rpc::Client>(
        executor_, std::move(told), desktop::rpc::DeviceManager::kInterfaceId);
    manager_ = std::make_unique<desktop::rpc::DeviceManager::Client>(*transport_);
    transport_->start();

    node_ = description.getNode();
    base_ = description.getRegisterAddress();
    auto describedRegisters = description.getRegisters();
    for (unsigned i = 1; i < describedRegisters.size(); ++i) {
      auto region = describedRegisters[i];
      if (region.getSize()) {
        auto busAddress = region.getBusAddress() ? region.getBusAddress() : region.getAddress();
        windows_.push_back({region.getAddress(), busAddress, region.getSize()});
      }
    }

    // A bus has nothing to open but must accept callers, since every bound device is reachable by
    // its manager-assigned name.
    auto pair = desktop::base::Channel::create();
    providerServer_ = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), callers_);
    providerServer_->start();
    context.handles.provider = std::move(pair.second);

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
    // A host firmware has not started is off until now, and its own registers are among the
    // windows. Its ports need the drivers of their pins, which are on the system volume, and that
    // is not mounted until every bus has said it is done. So this one says so first: what is behind
    // such a port is not what the system starts from.
    if (ports_) {
      co_await reportEnumerated();
      auto usable = co_await ports_->start(*manager_);
      windows_.erase(windows_.begin(),
                     windows_.begin() + static_cast<ptrdiff_t>(
                                            std::min(windows_.size(), ports_->ownWindows() - 1)));
      if (!usable) {
        co_return;
      }
    }

    auto located = discover();
    for (const auto &each : located) {
      if (ports_ && !ports_->identify(requesterOf(each.function))) {
        desktop::base::logWarning("pci%s:%s.%u has no place in the devicetree's iommu-map.",
                                  hex(each.function.bus, 2).c_str(),
                                  hex(each.function.device, 2).c_str(), each.function.function);
      }
    }
    auto claimed = claimedFunctions(located);

    // Every register sized before any is assigned, so an assignment knows every range in use.
    std::vector<Resources> resources;
    for (size_t i = 0; i < located.size(); ++i) {
      resources.push_back(measure(located[i], claimed[i]));
    }
    assign(located, resources);
    auto groups = desktop::pcibus::isolationGroups(topology_);

    // The manager's IDs for what was published, by position in `located`, for naming suppliers.
    std::vector<uint64_t> published(located.size(), 0);
    for (size_t i = 0; i < located.size(); ++i) {
      auto request = manager_->publishRequest();
      auto name = describe(request, located[i].function, resources[i]);
      co_await routeInterrupt(request, located[i], name);

      // Numbered from one, since zero is no group.
      request.setIsolationGroup(static_cast<uint32_t>(groups[located[i].node]) + 1);

      auto supplier = supplierOf(located, i);
      if (supplier && published[*supplier]) {
        request.setSupplier(published[*supplier]);
      }

      // A function's driver reaches its power state through PciFunction.
      FunctionChannel *channel = nullptr;
      if (located[i].function.classCode != 0x06) {
        auto pair = desktop::base::Channel::create();
        functionChannels_.push_back(std::make_unique<FunctionChannel>(*this));
        channel = functionChannels_.back().get();
        functionServers_.push_back(std::make_unique<desktop::rpc::PciFunction::Server>(
            executor_, std::move(pair.first), *channel));
        functionServers_.back()->start();
        request.handles.transport = std::move(pair.second);
      }

      auto response = co_await request.send();
      if (!response.ok()) {
        desktop::base::logError("Publishing %s failed with %ld.", name.c_str(),
                                static_cast<long>(response.status()));
        continue;
      }

      published[i] = response.results().getDeviceId();
      children_[published[i]] = {located[i], name};
      if (channel) {
        channel->id = published[i];
      }
      ++published_;
    }

    desktop::base::logInfo("Published %llu function(s).",
                           static_cast<unsigned long long>(published_));

    // The manager is waiting for this. It already walked past this bus when the devices above
    // arrived, so until this call it cannot know whether more are coming; on QEMU, every disk is
    // one of these functions.
    if (!ports_) {
      co_await reportEnumerated();
    }
  }

  desktop::base::Async<bool> reportEnumerated() {
    auto finished = co_await manager_->enumeratedRequest().send();
    if (!finished.ok()) {
      desktop::base::logError("Reporting enumeration complete failed with %ld.",
                              static_cast<long>(finished.status()));
    }
    co_return finished.ok();
  }

  // Publishes the line a function without MSI or MSI-X raises its interrupt pin on, as the ACPI
  // namespace routes it, asked through the channel the ACPI service published the host bridge with
  // (PciHostBridge). A function with either is left without one: its driver allocates message
  // interrupts, and a wired line claimed for it would be held for nothing and keep a function
  // sharing the line from having it. A bridge a devicetree describes comes with no channel, and its
  // functions use message interrupts. See drivers/README.md#wired-lines.
  desktop::base::Async<bool> routeInterrupt(desktop::rpc::DeviceManager::PublishRequest &request,
                                            const Located &found, const std::string &name) {
    auto pin = Configuration::read8(found.space, kInterruptPin);
    if (!bridge_ || !pin || (pin > kPins) || (found.function.classCode == kClassBridge) ||
        capability(found.space, kCapabilityMsi) || capability(found.space, kCapabilityMsiX)) {
      co_return false;
    }

    auto query = bridge_->functionRequest();
    query.setRequester(requesterOf(found.function));
    query.setPin(pin);
    auto answer = co_await query.send();
    auto letter = static_cast<char>('A' + pin - 1);
    if (!answer.ok() || !answer.results().getRouted()) {
      desktop::base::logInfo("%s raises INT%c, which the namespace routes to no interrupt%s%s.",
                             name.c_str(), letter,
                             answer.ok() && answer.results().getLink().size() ? " through " : "",
                             answer.ok() ? answer.results().getLink().cStr() : "");
      co_return false;
    }

    auto results = answer.results();
    uint32_t flags = 0;
    if (results.getLevel()) {
      flags |= desktop::kInterruptLevel;
    }
    if (results.getActiveLow()) {
      flags |= desktop::kInterruptActiveLow;
    }
    request.setInterruptNumber(results.getInterrupt());
    request.setInterruptFlags(flags);
    auto described =
        results.getPath().size() ? name + " (" + std::string(results.getPath().cStr()) + ")" : name;
    desktop::base::logInfo("%s raises INT%c on interrupt %u, %s, active %s%s%s.", described.c_str(),
                           letter, results.getInterrupt(),
                           results.getLevel() ? "level-triggered" : "edge-triggered",
                           results.getActiveLow() ? "low" : "high",
                           results.getLink().size() ? ", through " : "", results.getLink().cStr());
    co_return true;
  }

  // The function in `located` that function `at` depends on beyond the bus, if any: function 0 of
  // the same device when `at` is an HD audio function and function 0 a display controller, whose
  // driver brings up the display engine the audio function's codec belongs to. Linux links the two
  // the same way (quirk_gpu_hda in drivers/pci/quirks.c). Discovery is depth first, so function 0
  // comes earlier and has been published by the time `at` is.
  static std::optional<size_t> supplierOf(const std::vector<Located> &located, size_t at) {
    constexpr uint8_t kClassMultimedia = 0x04;
    constexpr uint8_t kSubclassHdAudio = 0x03;
    constexpr uint8_t kClassDisplay = 0x03;

    const auto &audio = located[at].function;
    if ((audio.function == 0) || (audio.classCode != kClassMultimedia) ||
        (audio.subclass != kSubclassHdAudio)) {
      return std::nullopt;
    }

    for (size_t i = 0; i < at; ++i) {
      const auto &candidate = located[i].function;
      if ((candidate.bus == audio.bus) && (candidate.device == audio.device) &&
          (candidate.function == 0) && (candidate.classCode == kClassDisplay)) {
        return i;
      }
    }
    return std::nullopt;
  }

  // Every function on the root bus and the buses behind its bridges, depth first. Reads
  // configuration space without writing it, unless firmware numbered no bus: then each bridge is
  // given the next bus number as it is found, which keeps the buses behind a bridge contiguous, as
  // its subordinate number requires.
  std::vector<Located> discover() {
    std::vector<Located> located;
    bridges_.clear();
    topology_.clear();
    auto numbering = ports_ || !firmwareNumbered();
    unsigned next = firstBus_ + 1u;
    scan(firstBus_, {}, -1, numbering, next, located);

    auto enabled = std::count_if(topology_.begin(), topology_.end(),
                                 [](const auto &function) { return function.acsControl; });
    desktop::base::logDebug("ACS is in force on %zu of %zu function(s).",
                            static_cast<size_t>(enabled), topology_.size());
    return located;
  }

  // Whether any bridge on the root bus leads to a numbered bus.
  bool firmwareNumbered() const {
    for (unsigned device = 0; device < kDevicesPerBus; ++device) {
      for (unsigned function = 0; function < kFunctionsPerDevice; ++function) {
        auto space = configuration_.of(firstBus_, device, function);
        if (Configuration::read16(space, kVendorId) != kNoVendor &&
            (Configuration::read8(space, kHeaderType) & kHeaderTypeMask) == kHeaderTypeBridge &&
            Configuration::read8(space, kSecondaryBus)) {
          return true;
        }
      }
    }
    return false;
  }

  // Walks one bus. `parent` is the index in topology_ of the bridge leading to it, or -1 for the
  // root bus.
  void scan(unsigned bus, const std::vector<volatile uint8_t *> &path, int parent, bool numbering,
            unsigned &next, std::vector<Located> &located) {
    if (!configuration_.covers(bus)) {
      return;
    }

    for (unsigned device = 0; device < kDevicesPerBus; ++device) {
      // The devicetree numbers the buses behind a host's own ports, and its iommu-map goes by that.
      auto port = ports_ && (parent < 0);
      if (port && !ports_->busBehind(device)) {
        continue;
      }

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
        found.bus = static_cast<uint8_t>(bus);
        found.device = static_cast<uint8_t>(device);
        found.function = static_cast<uint8_t>(function);
        found.vendor = Configuration::read16(space, kVendorId);
        found.identifier = Configuration::read16(space, kDeviceId);
        found.interface = Configuration::read8(space, kClassCode);
        found.subclass = Configuration::read8(space, kClassCode + 1);
        found.classCode = Configuration::read8(space, kClassCode + 2);
        found.subsystemVendor = Configuration::read16(space, kSubsystemVendor);
        found.subsystem = Configuration::read16(space, kSubsystemId);

        auto node = topology_.size();
        topology_.push_back(groupFunction(space, found, parent));

        auto type = Configuration::read8(space, kHeaderType) & kHeaderTypeMask;
        if (type == kHeaderTypeBridge) {
          // Bridges are not published; the devices behind them are, and this walks there.
          auto behind = path;
          behind.push_back(space);
          auto secondary = Configuration::read8(space, kSecondaryBus);
          if (port) {
            next = ports_->busBehind(device);
            secondary = 0;
          }
          if (!secondary && numbering && configuration_.covers(next)) {
            secondary = static_cast<uint8_t>(next++);
            Configuration::write8(space, kPrimaryBus, static_cast<uint8_t>(bus));
            Configuration::write8(space, kSecondaryBus, secondary);
            Configuration::write8(space, kSubordinateBus, 0xff);
            bridges_.push_back(space);
            scan(secondary, behind, static_cast<int>(node), numbering, next, located);
            Configuration::write8(space, kSubordinateBus, static_cast<uint8_t>(next - 1));
          } else if (secondary && (secondary != bus)) {
            bridges_.push_back(space);
            scan(secondary, behind, static_cast<int>(node), numbering, next, located);
          }

          continue;
        }

        located.push_back({found, space, path, node});
      }
    }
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
  // Firmware-assigned registers keep their addresses; a zero register is noted for assign, since
  // not all firmware assigns every function (the ARM board's assigns none, and the laptop's leaves
  // its Wi-Fi card unassigned).
  void sizeBaseAddresses(volatile uint8_t *space, Resources &resources) {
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
        resources.unassigned.push_back({index, size, wide, probed & ~kBaseAddressMemoryMask});
      } else if (busAddress && size) {
        record(index, busAddress, size, resources);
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
  void sizeClaimedBaseAddresses(volatile uint8_t *space, uint64_t claimed, Resources &resources) {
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
          record(index, busAddress, size, resources);
        }
      }

      if (wide) {
        ++index;
      }
    }
  }

  // Fills base address register `index`'s slot, translating its bus address through whichever
  // window contains the whole range.
  void record(unsigned index, uint64_t busAddress, uint64_t size, Resources &resources) const {
    auto address = busAddress;
    for (const auto &window : windows_) {
      if ((busAddress >= window.busAddress) && (busAddress - window.busAddress <= window.size) &&
          (size <= window.size - (busAddress - window.busAddress))) {
        address = window.address + (busAddress - window.busAddress);
        break;
      }
    }
    resources.addresses[1 + index] = address;
    resources.busAddresses[1 + index] = busAddress;
    resources.sizes[1 + index] = size;
  }

  // An open bridge's non-prefetchable window, as [start, end), or an empty range when closed. Both
  // registers reset to zero, which reads as a window over the first megabyte; a window there is
  // never real, so it counts as closed.
  static BusRange bridgeWindow(const volatile uint8_t *bridge) {
    uint64_t base = uint64_t{Configuration::read16(bridge, kMemoryBase) & 0xfff0u} << 16;
    uint64_t limit = (uint64_t{Configuration::read16(bridge, kMemoryLimit) & 0xfff0u} << 16) |
                     (kBridgeWindowAlignment - 1);
    return base && base <= limit ? BusRange{base, limit + 1} : BusRange{0, 0};
  }

  // The lowest address in [start, end) aligned to `alignment` where `size` bytes overlap nothing in
  // `used`, or zero.
  static uint64_t findFree(uint64_t start, uint64_t end, uint64_t size, uint64_t alignment,
                           const std::vector<BusRange> &used) {
    auto at = (start + alignment - 1) & ~(alignment - 1);
    for (;;) {
      if (at < start || at + size < at || at + size > end) {
        return 0;
      }
      auto overlapping = std::find_if(used.begin(), used.end(), [&](const BusRange &range) {
        return range.start < at + size && at < range.end;
      });
      if (overlapping == used.end()) {
        return at;
      }
      at = (overlapping->end + alignment - 1) & ~(alignment - 1);
    }
  }

  // Bus addresses from a host-bridge window for `size` bytes, below 4 GB when `low`, or zero.
  uint64_t fromHost(uint64_t size, uint64_t alignment, bool low,
                    const std::vector<BusRange> &used) {
    for (const auto &window : windows_) {
      auto start = std::max(window.busAddress, kLowestAssignable);
      auto end = window.busAddress + window.size;
      if (low) {
        end = std::min<uint64_t>(end, uint64_t{1} << 32);
      }
      if (start >= end) {
        continue;
      }
      if (auto found = findFree(start, end, size, alignment, used)) {
        return found;
      }
    }
    return 0;
  }

  // Gives every register firmware left unassigned an address its function can be reached at, the
  // largest of all first so alignment wastes least. On the root bus that is any free range of a
  // host window. Behind bridges it must also be inside each bridge's memory window: a free range of
  // the innermost one if it is open, or, when every bridge on the way is closed, a range of a host
  // window they are all opened onto, with room for every register behind the innermost. A function
  // behind a mix of the two is left unassigned and published without the register.
  void assign(const std::vector<Located> &located, std::vector<Resources> &resources) {
    std::vector<BusRange> used;
    for (const auto &each : resources) {
      for (size_t i = 1; i < each.sizes.size(); ++i) {
        if (each.sizes[i]) {
          used.push_back({each.busAddresses[i], each.busAddresses[i] + each.sizes[i]});
        }
      }
    }
    for (auto *bridge : bridges_) {
      auto window = bridgeWindow(bridge);
      if (window.end) {
        used.push_back(window);
      }
    }

    std::vector<std::pair<size_t, Resources::Unassigned>> pending;
    for (size_t i = 0; i < located.size(); ++i) {
      for (const auto &bar : resources[i].unassigned) {
        pending.emplace_back(i, bar);
      }
      resources[i].unassigned.clear();
    }
    std::stable_sort(pending.begin(), pending.end(),
                     [](const auto &a, const auto &b) { return a.second.size > b.second.size; });

    for (const auto &[i, bar] : pending) {
      auto name = "pci" + hex(located[i].function.bus, 2) + ":" +
                  hex(located[i].function.device, 2) + "." +
                  std::to_string(located[i].function.function);
      const auto &bridges = located[i].bridges;
      uint64_t busAddress = 0;
      if (bridges.empty()) {
        busAddress = fromHost(bar.size, bar.size, !bar.wide, used);
      } else {
        auto innermost = bridgeWindow(bridges.back());
        auto closed = std::all_of(bridges.begin(), bridges.end(),
                                  [](auto *bridge) { return !bridgeWindow(bridge).end; });
        if (innermost.end) {
          // The window itself is in `used`; only what is inside it counts here.
          std::vector<BusRange> inside;
          std::copy_if(used.begin(), used.end(), std::back_inserter(inside),
                       [&](const BusRange &r) {
                         return !(r.start == innermost.start && r.end == innermost.end) &&
                                r.start < innermost.end && innermost.start < r.end;
                       });
          busAddress = findFree(innermost.start, innermost.end, bar.size, bar.size, inside);
        } else if (closed) {
          uint64_t span = 0;
          for (const auto &[other, each] : pending) {
            if (!located[other].bridges.empty() &&
                (located[other].bridges.back() == bridges.back())) {
              span += each.size;
            }
          }
          span = (span + kBridgeWindowAlignment - 1) & ~(kBridgeWindowAlignment - 1);
          auto window = fromHost(span, std::max(bar.size, kBridgeWindowAlignment), true, used);
          if (window) {
            for (auto *bridge : bridges) {
              openBridge(bridge, window, span);
            }
            used.push_back({window, window + span});
            busAddress = window;
            desktop::base::logInfo("Opened the memory window of the bridge%s in front of %s at "
                                   "%llx, %llu KB.",
                                   bridges.size() > 1 ? "s" : "", name.c_str(),
                                   static_cast<unsigned long long>(window),
                                   static_cast<unsigned long long>(span >> 10));
          }
        }
      }

      if (!busAddress) {
        desktop::base::logWarning("Could not assign %s's base address register %u (%llu bytes).",
                                  name.c_str(), bar.index,
                                  static_cast<unsigned long long>(bar.size));
        continue;
      }

      auto offset = kBaseAddress + size_t{bar.index} * 4;
      Configuration::write32(located[i].space, offset,
                             static_cast<uint32_t>(busAddress) | bar.type);
      if (bar.wide) {
        Configuration::write32(located[i].space, offset + 4,
                               static_cast<uint32_t>(busAddress >> 32));
      }
      record(bar.index, busAddress, bar.size, resources[i]);
      used.push_back({busAddress, busAddress + bar.size});
      desktop::base::logInfo("Assigned %s's base address register %u: %llx, %llu bytes.",
                             name.c_str(), bar.index, static_cast<unsigned long long>(busAddress),
                             static_cast<unsigned long long>(bar.size));
    }
  }

  // Points a closed bridge's memory window at [start, start + size) and lets it forward there, and
  // forward what the functions behind it send upstream, which their DMA needs.
  static void openBridge(volatile uint8_t *bridge, uint64_t start, uint64_t size) {
    Configuration::write16(bridge, kMemoryBase, static_cast<uint16_t>((start >> 16) & 0xfff0));
    Configuration::write16(bridge, kMemoryLimit,
                           static_cast<uint16_t>(((start + size - 1) >> 16) & 0xfff0));
    Configuration::write16(bridge, kCommand,
                           static_cast<uint16_t>(Configuration::read16(bridge, kCommand) |
                                                 kCommandMemory | kCommandBusMaster));
  }

  // Sizes one function's registers. `claimed` is the bus address of a base address register
  // another device is using, or zero.
  Resources measure(const Located &located, uint64_t claimed) {
    const auto &found = located.function;
    Resources resources;

    // Configuration space first, as for a host bridge's registers: the first window a driver maps
    // tells it what it has. A virtio function's capabilities are here, as is the MSI-X capability
    // it needs for interrupts; neither is in a base address register, so a driver given only those
    // could not start.
    resources.addresses.push_back(
        base_ + (static_cast<uint64_t>(found.bus - firstBus_) << kBusShift) +
        (uint64_t{found.device} << kDeviceShift) + (uint64_t{found.function} << kFunctionShift));
    resources.busAddresses.push_back(resources.addresses.back());
    resources.sizes.push_back(uint64_t{1} << kFunctionShift);

    // One slot per base address register, including empty ones, so a register's number is its
    // index. Drivers read register numbers from capabilities, and those must be valid without
    // knowing which were omitted.
    resources.addresses.resize(1 + kBaseAddressCount, 0);
    resources.busAddresses.resize(1 + kBaseAddressCount, 0);
    resources.sizes.resize(1 + kBaseAddressCount, 0);

    // A claimed function keeps decoding, and the register another device is using is published
    // empty, since its size cannot be learned without moving it. See claimedFunctions.
    if (claimed) {
      sizeClaimedBaseAddresses(located.space, claimed, resources);
      desktop::base::logInfo(
          "Not sizing pci%s:%s.%u's base address register at %llx: another device is using a "
          "range it decodes. Sized %zu other(s) while decoding.",
          hex(found.bus, 2).c_str(), hex(found.device, 2).c_str(), found.function,
          static_cast<unsigned long long>(claimed),
          static_cast<size_t>(std::count_if(resources.sizes.begin() + 1, resources.sizes.end(),
                                            [](auto size) { return size; })));
    } else {
      sizeBaseAddresses(located.space, resources);
    }
    return resources;
  }

  // Publishes one function to the manager. Returns the name it used, for the diagnostic if the call
  // fails.
  std::string describe(desktop::rpc::DeviceManager::PublishRequest &request, const Function &found,
                       const Resources &resources) {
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

    const auto &addresses = resources.addresses;
    auto regions = request.initRegisters(static_cast<unsigned>(addresses.size()));
    for (unsigned i = 0; i < addresses.size(); ++i) {
      regions[i].setAddress(addresses[i]);
      regions[i].setSize(resources.sizes[i]);
      regions[i].setBusAddress(resources.busAddresses[i]);
    }

    // No wired interrupt unless routeInterrupt finds one: a function with message interrupts has
    // its driver allocate them, and a pin nothing routes is worse published than not.
    request.setInterruptNumber(0);
    request.setInterruptFlags(0);
    request.setMessageRequester((uint32_t{segment_} << 16) | (uint32_t{found.bus} << 8) |
                                (uint32_t{found.device} << 3) | found.function);
    return name;
  }

  // What a function's configuration needs to be after waking: its header, and the control
  // registers of its PCI Express capability, where it has one (zero otherwise), which hold its link
  // power management and payload sizes.
  struct SavedState {
    uint32_t header[kHeaderSize / 4] = {};
    size_t express = 0;
    size_t controlCount = 0;
    uint16_t controls[std::size(kExpressControls)] = {};
  };

  // A function asleep for its driver, until it signals a PME or `asked` says its driver wants it
  // back; `awake` is told once it is in D0 again.
  struct Sleeper {
    explicit Sleeper(desktop::base::Executor &executor)
        : timer(desktop::base::Timer::create()), awake(executor) {}
    desktop::base::Timer timer;
    desktop::base::Waiters awake;
    bool asked = false;
  };

  // A published function, by the manager's ID for it.
  struct Child {
    Located located;
    std::string name;
    bool idle = false;

    // Set by suspend to signal a wake, until resume.
    bool armed = false;

    // Put in D3hot by a suspend to idle, until resume.
    bool down = false;
    uint32_t header[kHeaderSize / 4] = {};
    SavedState saved;
  };

  static void save(volatile uint8_t *space, SavedState &state) {
    for (size_t offset = 0; offset < kHeaderSize; offset += 4) {
      state.header[offset / 4] = Configuration::read32(space, offset);
    }

    // A version 1 capability ends before the second pair, and what follows it may be another
    // capability.
    state.express = capability(space, kCapabilityExpress);
    state.controlCount = 0;
    if (state.express) {
      auto version = Configuration::read16(space, state.express + kExpressFlags) & kExpressVersion;
      state.controlCount = (version >= 2) ? std::size(kExpressControls) : 2;
      for (size_t index = 0; index < state.controlCount; ++index) {
        state.controls[index] =
            Configuration::read16(space, state.express + kExpressControls[index]);
      }
    }
  }

  // Writes back whatever differs, command register last so the function decodes nothing until its
  // base addresses are back, as wake does. Returns whether anything did differ.
  static bool restore(volatile uint8_t *space, const SavedState &state) {
    if (Configuration::read16(space, kVendorId) == kNoVendor) {
      return false;
    }

    auto changed = false;
    for (size_t index = kHeaderSize / 4; index-- > 2;) {
      if (Configuration::read32(space, index * 4) != state.header[index]) {
        Configuration::write32(space, index * 4, state.header[index]);
        changed = true;
      }
    }

    if (state.express) {
      for (size_t index = 0; index < state.controlCount; ++index) {
        auto offset = state.express + kExpressControls[index];
        if (Configuration::read16(space, offset) != state.controls[index]) {
          Configuration::write16(space, offset, state.controls[index]);
          changed = true;
        }
      }
    }

    auto command = static_cast<uint16_t>(state.header[1]);
    if (Configuration::read16(space, kCommand) != command) {
      Configuration::write16(space, kCommand, command);
      changed = true;
    }
    return changed;
  }

  // Network, multimedia, communication, wireless, and USB and IPMI controllers: the classes whose
  // functions only a driver of their own uses. On the HP EliteBook 745 G6 these are the Realtek
  // Ethernet and its four companion functions, the Intel Wi-Fi card, the second USB controller and
  // the audio functions. Every other class is left alone; see idle.
  // Without No_Soft_Reset in `control`, D3hot to D0 reset the function, and its header is put back
  // from what powering it down saved. The command register goes last, so the function decodes
  // nothing until its base addresses are back. True if it was reset.
  static bool restoreHeader(Child &child, uint16_t control) {
    if (control & kNoSoftReset) {
      return false;
    }

    auto space = child.located.space;
    for (size_t index = kHeaderSize / 4; index-- > 2;) {
      if (Configuration::read32(space, index * 4) != child.header[index]) {
        Configuration::write32(space, index * 4, child.header[index]);
      }
    }
    Configuration::write16(space, kCommand, static_cast<uint16_t>(child.header[1]));
    return true;
  }

  // Clears the PME Status a function's message set in the root port above it, which otherwise
  // holds back the port's next one.
  static void clearRootPme(const Child &child) {
    if (child.located.bridges.empty()) {
      return;
    }

    auto port = child.located.bridges.back();
    auto express = capability(port, kCapabilityExpress);
    if (!express || (((Configuration::read16(port, express + kExpressFlags) >> kExpressTypeShift) &
                      kExpressTypeMask) != kExpressTypeRootPort)) {
      return;
    }

    if (Configuration::read32(port, express + kExpressRootStatus) & kRootPmeStatus) {
      Configuration::write32(port, express + kExpressRootStatus, kRootPmeStatus);
    }
  }

  static bool idleable(const Function &function) {
    switch (function.classCode) {
    case 0x02: // network
    case 0x04: // multimedia
    case 0x07: // communication
    case 0x0d: // wireless
    case 0x12: // processing accelerators, such as Intel's NPU
      return true;
    case 0x0c: // serial bus: USB and IPMI only
      return (function.subclass == 0x03) || (function.subclass == 0x07);
    default:
      return false;
    }
  }

  // The offset of a function's capability with this identifier, or zero.
  static size_t capability(volatile uint8_t *space, uint8_t identifier) {
    if (!(Configuration::read16(space, kStatus) & kStatusCapabilities)) {
      return 0;
    }

    // Bounded, since a malformed list could loop: 48 is the most that fit after the header.
    auto at = Configuration::read8(space, kCapabilities) & ~3u;
    for (unsigned steps = 0; at && (steps < 48); ++steps) {
      if (Configuration::read8(space, at) == identifier) {
        return at;
      }
      at = Configuration::read8(space, at + 1) & ~3u;
    }
    return 0;
  }

  static size_t powerCapability(volatile uint8_t *space) {
    return capability(space, kCapabilityPowerManagement);
  }

  // The offset of a PCI Express function's extended capability with this identifier, or zero.
  static size_t extendedCapability(volatile uint8_t *space, uint16_t identifier) {
    // Bounded, since a malformed list could loop: no more than fit in the extended space.
    size_t at = kExtendedCapabilities;
    for (size_t steps = 0; steps < (kConfigurationSize - kExtendedCapabilities) / 4; ++steps) {
      auto header = Configuration::read32(space, at);
      if (!header || (header == 0xffffffffu)) {
        return 0;
      }
      if ((header & 0xffff) == identifier) {
        return at;
      }
      at = (header >> 20) & ~size_t{3};
      if (at < kExtendedCapabilities) {
        return 0;
      }
    }
    return 0;
  }

  // What a function's ACS offers and what is in force, after putting in force whatever of
  // kAcsEnabled it offers. Linux does the same (pci_std_enable_acs) before it forms its groups;
  // firmware that leaves ACS off would otherwise put every function behind a root complex's ports
  // in one group. Only a PCI Express function has the extended space ACS is in.
  struct Acs {
    bool present = false;
    uint16_t capabilities = 0;
    uint16_t control = 0;
  };

  static Acs enableAcs(volatile uint8_t *space) {
    Acs acs;
    if (!capability(space, kCapabilityExpress)) {
      return acs;
    }

    auto at = extendedCapability(space, kExtendedAccessControl);
    if (!at) {
      return acs;
    }

    acs.present = true;
    acs.capabilities = Configuration::read16(space, at + kAcsCapability);
    auto control = Configuration::read16(space, at + kAcsControl);
    auto wanted =
        static_cast<uint16_t>(control | (acs.capabilities & desktop::pcibus::kAcsEnabled));
    if (wanted != control) {
      Configuration::write16(space, at + kAcsControl, wanted);
    }
    acs.control = Configuration::read16(space, at + kAcsControl);
    return acs;
  }

  // A function as isolationGroups reads it, its ACS put in force first.
  static desktop::pcibus::GroupFunction groupFunction(volatile uint8_t *space,
                                                      const Function &found, int parent) {
    desktop::pcibus::GroupFunction function;
    function.bus = found.bus;
    function.device = found.device;
    function.function = found.function;
    function.multifunction = (Configuration::read8(space, kHeaderType) & kHeaderMultiFunction) != 0;
    function.parent = parent;

    auto express = capability(space, kCapabilityExpress);
    if (express) {
      function.express = true;
      function.type = static_cast<desktop::pcibus::PortType>(
          (Configuration::read16(space, express + kExpressFlags) >> kExpressTypeShift) &
          kExpressTypeMask);
    }

    auto acs = enableAcs(space);
    function.acs = acs.present;
    function.acsCapabilities = acs.capabilities;
    function.acsControl = acs.control;
    return function;
  }

  // Waits out the probe's period after a step of a suspend to idle, and logs how the package
  // rested.
  desktop::base::Async<bool> measure(desktop::base::SuspendProbe &probe, std::string step) {
    probe.begin();
    co_await pause(static_cast<uint64_t>(std::chrono::microseconds(probe.period()).count()));
    probe.report(step);
    co_return true;
  }

  desktop::base::Async<bool> pause(uint64_t microseconds) {
    auto timer = desktop::base::Timer::create();
    timer.setAfter(std::chrono::microseconds(microseconds));
    (void)co_await desktop::base::Awaitable(executor_, timer.handle());
    co_return true;
  }

  desktop::base::Executor &executor_;
  desktop::base::Pageset registers_;
  desktop::base::Vmar mapping_;
  std::unique_ptr<desktop::base::rpc::Client> transport_;
  std::unique_ptr<desktop::rpc::DeviceManager::Client> manager_;
  Configuration configuration_;
  std::unique_ptr<desktop::rpc::DeviceProvider::Server> providerServer_;
  Callers callers_;
  uint64_t base_ = 0;
  uint16_t segment_ = 0;
  uint8_t firstBus_ = 0;

  // What the ACPI namespace says about the bridge's functions, where it published the bridge.
  std::unique_ptr<desktop::base::rpc::Client> bridgeTransport_;
  std::unique_ptr<desktop::rpc::PciHostBridge::Client> bridge_;
  std::vector<ResourceWindow> windows_;

  // The host's ports, if firmware left them to us to start.
  std::unique_ptr<desktop::pcibus::HostPorts> ports_;

  // Every bridge discover found, whose memory windows assignment must respect.
  std::vector<volatile uint8_t *> bridges_;

  // Every function discover found, bridges included, as isolationGroups reads them; each Located
  // records its index here.
  std::vector<desktop::pcibus::GroupFunction> topology_;
  uint32_t node_ = 0;
  size_t published_ = 0;
  std::map<uint64_t, Child> children_;
  std::map<uint64_t, std::unique_ptr<Sleeper>> sleepers_;

  // PciFunction for each published function that is not a bridge.
  std::vector<std::unique_ptr<FunctionChannel>> functionChannels_;
  std::vector<std::unique_ptr<desktop::rpc::PciFunction::Server>> functionServers_;

  // Each of bridges_, as suspend found it.
  std::vector<SavedState> bridgeStates_;
};

desktop::base::rpc::Handled Callers::suspend(SuspendContext context) {
  std::vector<uint64_t> wakers;
  for (auto id : context.params().getWakers()) {
    wakers.push_back(id);
  }

  std::vector<uint64_t> unpowered;
  for (auto id : context.params().getUnpowered()) {
    unpowered.push_back(id);
  }

  if (co_await bus_.suspend(wakers, unpowered, context.params().getIdle())) {
    context.results().setWake(::Wake::WAKE);
  }
  context.reply();
  co_return;
}

desktop::base::rpc::Handled Callers::resume(ResumeContext context) {
  (void)co_await bus_.resume();
  context.reply();
  co_return;
}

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
  auto reset = false;
  auto result = co_await bus_.wake(context.params().getDeviceId(), reset);
  if (result != desktop::SystemCallError::kSuccess) {
    context.fail(result);
    co_return;
  }
  context.results().setReset(reset);
  context.reply();
  co_return;
}

desktop::base::rpc::Handled FunctionChannel::sleep(SleepContext context) {
  auto signaled = false;
  auto reset = false;
  auto result = co_await bus_.sleep(id, signaled, reset);
  if (result != desktop::SystemCallError::kSuccess) {
    context.fail(result);
    co_return;
  }
  context.results().setSignaled(signaled);
  context.results().setReset(reset);
  context.reply();
}

desktop::base::rpc::Handled FunctionChannel::node(NodeContext context) {
  auto found = co_await bus_.nodeOf(id);
  if (!found.valid()) {
    context.fail(desktop::SystemCallError::kNotFound);
    co_return;
  }
  context.handles.node = std::move(found);
  context.reply();
}

desktop::base::rpc::Handled FunctionChannel::reset(ResetContext context) {
  auto result = co_await bus_.resetFunction(id);
  if (result != desktop::SystemCallError::kSuccess) {
    context.fail(result);
    co_return;
  }
  context.reply();
}

desktop::base::rpc::Handled FunctionChannel::wake(WakeContext context) {
  (void)co_await bus_.wakeFunction(id);
  context.reply();
}

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, PciBus &driver)
      : executor_(executor), driver_(driver) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<desktop::rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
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
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
