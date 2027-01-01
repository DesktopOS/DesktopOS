/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   xHCI USB host controller
 *   Desktop Drivers
 **********************************************************/
#include "configuration.h"
#include "ring.h"
#include "stream.h"
#include <pci/pci.h>

#include <algorithm>
#include <atomic>
#include <base/async.h>
#include <base/channel.h>
#include <base/device.h>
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
#include <cstdint>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <limits>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <usb.capnp.h>
#include <usb.rpc.h>
#include <vector>

namespace desktop::xhci {
namespace {
constexpr size_t kDmaPoolSize = 4 * 1024 * 1024;
constexpr size_t kBounceSize = kBoundary;
constexpr unsigned kMaximumSlots = 32;

// The most configurations read from a device, Linux's USB_MAXCONFIG.
constexpr unsigned kMaximumConfigurations = 8;

// HCCPARAMS1, and the two bits this driver reads: 64-bit addressing, and 64-byte rather than
// 32-byte contexts.
constexpr size_t kCapabilityParameters1 = 0x10;
constexpr uint32_t kCapability64Bit = 1u << 0;
constexpr uint32_t kCapabilityLargeContext = 1u << 2;

size_t alignUp(size_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

void relax() {
#ifdef __x86_64__
  asm volatile("pause");
#else
  asm volatile("yield");
#endif
}

uint32_t read32(const volatile uint8_t *base, size_t offset) {
  return *reinterpret_cast<const volatile uint32_t *>(base + offset);
}

void write32(volatile uint8_t *base, size_t offset, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(base + offset) = value;
}

void write64(volatile uint8_t *base, size_t offset, uint64_t value) {
  write32(base, offset, static_cast<uint32_t>(value));
  write32(base, offset + 4, static_cast<uint32_t>(value >> 32));
}

constexpr unsigned kTransferIsochronous = 1;
constexpr unsigned kTransferBulk = 2;
constexpr unsigned kTransferInterrupt = 3;

// A stream's transfers queued at once: as many blocks as there is memory for, up to this many, and
// this many transfers in all, which fit a ring with room to tell one round of it from the next. At
// high speed 192 are 24 ms of an endpoint polled every microframe, which is how long the driver may
// be kept from running before the endpoint goes unread; Linux's uvcvideo queues 20.
constexpr unsigned kStreamBlocks = 8;
constexpr unsigned kStreamTransfers = 192;
constexpr size_t kStreamMemory = 1024 * 1024;

// A client's memory, mapped for as long as this lives.
class BufferWindow {
public:
  BufferWindow(PagesetHandle handle, size_t extent, bool writable) {
    auto rounded = alignUp(extent, kPageSize);
    pages_ = base::Pageset(handle);
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    auto mapped = mapping_.map(pages_, rounded,
                               writable ? MemoryPermissions::kReadWrite : MemoryPermissions::kRead,
                               MemoryCache::kWriteBack, 0, mapping_.start());
    memory_ = reinterpret_cast<uint8_t *>(mapped);
  }
  uint8_t *memory() const { return memory_; }

private:
  base::Pageset pages_;
  base::Vmar mapping_;
  uint8_t *memory_ = nullptr;
};

// An endpoint kept reading (usb.capnp's startStream): the controller's own blocks, `depth` of them,
// each queued again as soon as it is over, and the class driver's, which each is copied to. So a
// class driver that is slow to take a block loses it, and never leaves the endpoint unread. Or one
// that is sent to, where the controller has a block for each of the class driver's.
struct Device;
struct Stream {
  Stream(base::Executor &executor, Device &device) : device(device), changed(executor) {}

  Device &device;

  // Where each transfer of each of the controller's blocks goes, in memory no transfer crosses a
  // 64 KB boundary of.
  struct Place {
    uint8_t *memory = nullptr;
    uint64_t physical = 0;
  };
  std::vector<DmaPool::Allocation> memory;
  std::vector<Place> places;
  unsigned transfers = 0;
  uint32_t transferSize = 0;
  StreamSchedule schedule;

  // The class driver's blocks: which are free, which hold what it has not taken yet, and the one it
  // was given last.
  struct Filled {
    uint32_t block = 0;
    std::vector<StreamPacket> packets;
    uint64_t time = 0;
    uint32_t dropped = 0;
  };
  std::unique_ptr<BufferWindow> window;
  uint32_t blockSize = 0;
  std::deque<uint32_t> free;
  std::deque<Filled> filled;
  std::optional<uint32_t> lent;
  uint32_t dropped = 0;
  bool waiting = false;

  // Whether it sends, and then which blocks are being sent, a bit each.
  bool sends = false;
  uint64_t sending = 0;

  // Set once the stream is over, with what nextBlock answers from then on. Events for it are
  // ignored, and its memory goes back to the pool once the controller is done with it.
  bool over = false;
  SystemCallError reason = SystemCallError::kSuccess;

  // A block was filled or sent, or the stream is over.
  base::Waiters changed;
};

struct Endpoint {
  uint8_t address = 0;
  uint8_t attributes = 0;
  uint16_t maxPacket = 0;
  uint8_t interval = 0;
  uint8_t maxBurst = 0;
  uint8_t mult = 0;
  uint16_t bytesPerInterval = 0;
  unsigned dci = 0;
  ProducerRing ring;
  Completion completion;

  // An interrupt IN transfer legitimately stays pending while the device has nothing to report,
  // possibly for minutes on an idle keyboard, as does a patient bulk IN transfer while a Bluetooth
  // controller has no data. So it cannot use the device's single bounce buffer and transfer lock,
  // which would block every other transfer to the device meanwhile: a composite keyboard and mouse
  // has an interrupt endpoint per interface, and one waiting would stall the other. An interrupt
  // OUT transfer does not either, since a device that is slow to take one would hold the others up
  // until its deadline. These buffers belong to the endpoint, allocated for interrupt endpoints
  // when the device is configured and for a bulk IN endpoint at its first patient transfer, and
  // empty for the rest, which use the device's.
  DmaPool::Allocation bounce;
  std::unique_ptr<base::AsyncMutex> lock;

  // While suspendDevice stops the endpoint: a transfer event with an error then leaves the waiting
  // transfer pending, and `stopError` keeps its completion code. See suspendDevice.
  bool stopping = false;
  unsigned stopError = 0;

  // Whether the controller has the endpoint: it belongs to the alternate setting its interface has
  // selected. Every setting's endpoints exist from enumeration on, so that a transfer holding one
  // outlives a change of setting; one that finds its endpoint gone fails.
  bool configured = false;

  // The stream on the endpoint, or null.
  std::shared_ptr<Stream> stream;

  unsigned transferType() const { return attributes & 3; }

  // Whether a transfer on the endpoint waits until the device has something: an interrupt IN's.
  bool pollsIndefinitely() const {
    return (transferType() == kTransferInterrupt) && (address & 0x80);
  }
};

// One alternate setting of an interface: as the configuration describes it, and its endpoints, in
// Device::endpoints.
struct Alternate {
  AlternateDescription description;
  std::vector<Endpoint *> endpoints;
};

struct Interface {
  uint8_t number = 0;

  // Every setting the configuration offers, and which is selected: setting 0 until a class driver
  // selects another (usb.capnp's selectAlternate). `alternate` and `endpoints` follow the
  // selection, the setting's number and its endpoints' addresses.
  std::vector<Alternate> alternates;
  size_t current = 0;
  uint8_t alternate = 0;
  std::vector<uint8_t> endpoints;

  // Setting 0's class, which the interface is published by.
  uint8_t classCode = 0;
  uint8_t subclass = 0;
  uint8_t protocol = 0;
  uint64_t publication = 0;

  // The interface's servers in usbServers_, closed when the device is removed so that the drivers
  // holding the interface see it go: the one published for the interface, and any a driver opened
  // through another interface's openInterface.
  std::vector<size_t> servers;

  // Whether a driver has called the interface for more than `info`, and is still connected, and
  // whether it allows the device to suspend (usb.capnp's allowSuspend). An interface no driver
  // holds, such as the fingerprint reader's beside the laptop's Bluetooth controller, allows it.
  bool claimed = false;
  bool allowsSuspend = false;
};

struct Device {
  explicit Device(base::Executor &executor) : transferLock(executor), configurationLock(executor) {}

  unsigned slot = 0;
  unsigned rootPort = 0;
  Device *parent = nullptr;
  unsigned parentPort = 0;
  unsigned tier = 0;
  uint32_t route = 0;
  unsigned speed = 0;
  uint8_t address = 0;
  uint16_t vendor = 0;
  uint16_t product = 0;
  uint16_t release = 0;
  uint8_t deviceClass = 0;
  uint8_t deviceSubclass = 0;
  uint8_t deviceProtocol = 0;
  uint8_t configuration = 0;

  // Whether its configuration says it can signal a remote wakeup.
  bool remoteWakeup = false;
  bool connected = true;

  // Selective suspend (Controller::suspendDevice). Whether the device is suspended, or on its way,
  // and whether it was told it may signal a remote wakeup, which a hub does for its ports' too.
  // `busy` counts the transfers under way that would have to be waited out, and `active` is when
  // something last moved or finished; the device suspends once nothing has for kIdleDelay. A device
  // that refused to suspend once is not asked again.
  bool asleep = false;
  bool wakeEnabled = false;
  bool sleepless = false;
  unsigned busy = 0;
  base::Deadline active = base::MonotonicClock::now();

  bool hub = false;
  bool hubSuperSpeed = false;
  bool hubMultiTt = false;
  unsigned hubPorts = 0;

  // A hub's ports whose device failed enumeration and is still connected, by port number, as
  // Controller::failedRootPorts_ is for the controller's own.
  std::vector<bool> failedHubPorts;
  unsigned hubTtThink = 0;

  // How long the hub's ports take to have power once asked, in microseconds, from its descriptor.
  uint64_t hubPowerGood = 0;
  unsigned ttHubSlot = 0;
  unsigned ttPort = 0;

  DmaPool::Allocation deviceContext;
  DmaPool::Allocation inputContext;
  DmaPool::Allocation bounce;
  Endpoint control;

  // The endpoints of every alternate setting of every interface, the controller having those of
  // the selected ones. A deque, so that adding one never moves another a transfer holds.
  std::deque<Endpoint> endpoints;
  std::vector<Interface> interfaces;
  base::AsyncMutex transferLock;

  // Held while a change of alternate setting builds the input context and runs its commands.
  base::AsyncMutex configurationLock;
};

struct CommandResult {
  bool ok = false;
  unsigned code = 0;
  unsigned slot = 0;
};

struct TransferResult {
  bool ok = false;
  bool stalled = false;
  bool timedOut = false;
  bool canceled = false;
  unsigned transferred = 0;

  // When the interrupt that reported it complete arrived, or zero; see usb.capnp.
  uint64_t arrived = 0;

  // The controller's completion code, for saying why a transfer failed.
  unsigned code = 0;

  // Why it failed, for a message: what arrived, if the transfer itself succeeded.
  std::string why() const {
    return ok         ? std::to_string(transferred) + " byte(s)"
           : timedOut ? std::string("it timed out")
           : canceled ? std::string("it was canceled")
                      : "completion code " + std::to_string(code);
  }
};

struct SetupPacket {
  uint8_t requestType;
  uint8_t request;
  uint16_t value;
  uint16_t index;
  uint16_t length;
} __attribute__((packed));
static_assert(sizeof(SetupPacket) == 8);

constexpr uint8_t kRequestGetDescriptor = 6;
constexpr uint8_t kRequestSetConfiguration = 9;
constexpr uint8_t kRequestSetInterface = 11;
constexpr uint8_t kRequestClearFeature = 1;
constexpr uint8_t kRequestSetFeature = 3;
constexpr uint8_t kRequestSetHubDepth = 12;
constexpr uint16_t kFeatureEndpointHalt = 0;
constexpr uint16_t kFeatureDeviceRemoteWakeup = 1;
constexpr uint8_t kConfigurationRemoteWakeup = 1 << 5;
constexpr uint8_t kDescriptorDevice = 1;
constexpr uint8_t kDescriptorConfiguration = 2;
constexpr uint8_t kDescriptorHub = 0x29;
constexpr uint8_t kDescriptorSuperSpeedHub = 0x2a;
constexpr uint16_t kFeaturePortSuspend = 2;
constexpr uint16_t kFeaturePortPower = 8;
constexpr uint16_t kFeaturePortReset = 4;
constexpr uint16_t kFeaturePortConnectionChange = 16;
constexpr uint16_t kFeaturePortSuspendChange = 18;
constexpr uint32_t kHubPortConnected = 1 << 0;
constexpr uint32_t kHubPortEnabled = 1 << 1;
constexpr uint32_t kHubPortSuspended = 1 << 2;
constexpr uint32_t kHubPortSuspendChange = 1 << 18;
constexpr uint32_t kHubPortLowSpeed = 1 << 9;
constexpr uint32_t kHubPortHighSpeed = 1 << 10;
constexpr uint32_t kHubPortConnectionChange = 1 << 16;
} // namespace

class Controller;

class UsbService : public rpc::UsbDevice::Service {
public:
  UsbService(Controller &controller, Device &device, Interface &interface)
      : controller_(controller), device_(device), interface_(interface) {}

  base::rpc::Handled info(InfoContext context) override;
  base::rpc::Handled control(ControlContext context) override;
  base::rpc::Handled transfer(TransferContext context) override;
  base::rpc::Handled clearHalt(ClearHaltContext context) override;
  base::rpc::Handled allowSuspend(AllowSuspendContext context) override;
  base::rpc::Handled selectAlternate(SelectAlternateContext context) override;
  base::rpc::Handled openInterface(OpenInterfaceContext context) override;
  base::rpc::Handled startStream(StartStreamContext context) override;
  base::rpc::Handled nextBlock(NextBlockContext context) override;
  base::rpc::Handled stopStream(StopStreamContext context) override;
  base::rpc::Handled sendBlock(SendBlockContext context) override;

  // The driver holding the interface closed its end.
  void ended();

private:
  void describe(::UsbInterface::Builder result);

  // The endpoint at `address` if the interface's selected setting has it, or null.
  Endpoint *endpointAt(uint8_t address);

  Controller &controller_;
  Device &device_;
  Interface &interface_;
};

// A bus has nothing to say to callers but must accept them. Suspend and resume are the
// controller's.
class BusCallers : public rpc::DeviceProvider::Service {
public:
  explicit BusCallers(Controller &controller) : controller_(controller) {}

  base::rpc::Handled suspend(SuspendContext context) override;
  base::rpc::Handled resume(ResumeContext context) override;

  base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    held_.clear();
    co_await letGo();
    context.reply();
    co_return;
  }

private:
  base::Async<bool> letGo();

  Controller &controller_;
  std::vector<base::Channel> held_;
};

// One host controller. The program drives every controller the Device Manager offers it, each with
// its own registers, pool, rings and interrupt, sharing only the executor; see Driver.
class Controller {
public:
  explicit Controller(base::Executor &executor)
      : executor_(executor), commandLock_(executor), powerLock_(executor), resumed_(executor),
        settled_(executor), busCallers_(*this) {}

  // Holds new transfers and commands, waits out the ones under way, arms what should wake the
  // machine (see allowWakeups and armEmptyPorts), stops the endpoints, suspends the root ports,
  // halts the controller and has it save its state, which is Linux's order.
  // An interrupt endpoint's poll, or a patient transfer, stays pending, as it may for minutes on an
  // idle device: resume queues it again, so the class driver waiting on it never sees the suspend.
  // The class drivers were suspended first. True if a device was armed to wake the machine.
  base::Async<bool> suspend(const std::vector<uint64_t> &wakers, const std::vector<uint64_t> &quiet,
                            bool idle) {
    machineSuspended_ = true;
    while (switching_) {
      co_await settled_;
    }
    if (off_) {
      co_return false;
    }
    suspended_ = true;
    while (inFlight_) {
      co_await settled_;
    }

    // A class driver stops its streams as it suspends; one that did not finds them over.
    for (size_t index = 0; index < devices_.size(); ++index) {
      for (auto &endpoint : devices_[index]->endpoints) {
        (void)co_await closeStream(*devices_[index], endpoint, SystemCallError::kCanceled);
      }
    }

    // A device selectively suspended is resumed, to be treated below as any other; and
    // a device that may signal a remote wakeup for selective suspend's sake is told not to, since
    // with the controller halted that would wake the machine. allowWakeups tells the ones that
    // should.
    {
      auto held = co_await powerLock_.lock();
      for (size_t index = 0; index < devices_.size(); ++index) {
        auto &device = *devices_[index];
        if (device.connected && device.asleep) {
          (void)co_await wake(device);
        }
      }
      for (size_t index = 0; index < devices_.size(); ++index) {
        auto &device = *devices_[index];
        if (device.connected && !device.asleep && device.wakeEnabled) {
          (void)co_await setRemoteWakeup(device, false);
        }
      }
    }

    // Each step is measured on its own where the boot command line asks, and the last by the Device
    // Manager.
    base::SuspendProbe probe;
    auto probing = idle && probe.wanted();
    auto wakePorts = co_await allowWakeups(wakers, quiet);
    (void)co_await stopEndpoints();
    (void)co_await suspendRootPorts();
    auto armed = std::any_of(wakePorts.begin(), wakePorts.end(), [this](unsigned number) {
      return linkState(port(number)) == kLinkU3;
    });
    if (probing) {
      co_await measure(probe, "after suspending the root ports of " + name_);
    }
    armed = armEmptyPorts() || armed;
    if (probing) {
      co_await measure(probe, "after arming the empty root ports of " + name_);
    }
    write32(operational_, kOperationalCommand,
            read32(operational_, kOperationalCommand) & ~(kCommandRun | kCommandInterruptEnable));
    if (!wait32(operational_, kOperationalStatus, kStatusHalted, kStatusHalted)) {
      base::logWarning("%s did not halt for the suspend.", name_.c_str());
    }
    if (probing) {
      co_await measure(probe, "after halting " + name_);
    }
    (void)co_await saveState();
    co_return armed;
  }

  // Stops every running endpoint, telling the controller that it is for a suspend
  // (xHCI 1.2, 4.6.9), as it is to be told before a port is suspended and as Linux does
  // (xhci_stop_device): the devices behind a hub before the hub, and each device's control endpoint
  // last. A poll that is waiting stays pending, and resume queues it again on the controller it
  // resets.
  base::Async<bool> stopEndpoints() {
    auto all = true;
    for (auto index = devices_.size(); index-- > 0;) {
      auto &device = *devices_[index];
      if (!device.connected || !device.slot) {
        continue;
      }
      std::vector<unsigned> running;
      for (const auto &endpoint : device.endpoints) {
        if (endpoint.configured && (endpointState(device, endpoint) == kEndpointRunning)) {
          running.push_back(endpoint.dci);
        }
      }
      running.push_back(kControlDci);
      for (auto dci : running) {
        auto stop = co_await command(
            {0, 0, trbType(kTrbStopEndpoint) | (1u << 23) | (dci << 16) | (device.slot << 24)},
            true);
        // One that an error halted as it was being stopped is not running either.
        if (!stop.ok && (stop.code != kCompletionContextState)) {
          base::logWarning("%s: could not stop endpoint %u of USB %04x:%04x for the suspend: "
                           "completion code %u.",
                           name_.c_str(), dci, device.vendor, device.product, stop.code);
          all = false;
        }
      }
    }
    co_return all;
  }

  // Has the halted controller save its state, as Linux does (xHCI 1.2, 4.23.2). Nothing restores
  // it, since resume resets the controller, but a chipset may not power down a controller that has
  // not: on the Dell XPS 13 DX13260 its USB controller holds up S0ix without this, and not with it.
  base::Async<bool> saveState() {
    write32(operational_, kOperationalCommand,
            read32(operational_, kOperationalCommand) | kCommandSaveState);
    for (uint64_t waited = 0; waited < kSaveDeadline; waited += kSuspendPoll) {
      (void)co_await delay(kSuspendPoll);
      auto status = read32(operational_, kOperationalStatus);
      if (!(status & kStatusSaving)) {
        if (status & kStatusSaveError) {
          base::logWarning("%s failed to save its state.", name_.c_str());
        }
        co_return !(status & kStatusSaveError);
      }
    }
    // Some of AMD's never say they are done (Linux's XHCI_SNPS_BROKEN_SUSPEND).
    base::logInfo("%s did not finish saving its state.", name_.c_str());
    co_return false;
  }

  // Tells each device with an interface in `wakers` and none in `quiet` that it may wake the
  // machine: a device's interfaces share its one remote wakeup, so a keyboard sharing a device with
  // a mouse would wake for the mouse. The device and each hub between it and its root port are told
  // they may signal a remote wakeup (USB 2.0, 9.4.5). Once its root port is suspended, a wakeup it
  // signals moves the port to Resume, which a halted controller reports to the platform as a PME
  // once its bus has enabled one. SuperSpeed links signal a function wake differently, and are not
  // armed. Returns the root ports with such a device. Waking resets the controller, so resume
  // undoes none of it.
  base::Async<std::vector<unsigned>> allowWakeups(const std::vector<uint64_t> &wakers,
                                                  const std::vector<uint64_t> &quiet) {
    auto named = [](const std::vector<uint64_t> &ids, const Device &device) {
      return std::any_of(device.interfaces.begin(), device.interfaces.end(), [&](const auto &one) {
        return std::find(ids.begin(), ids.end(), one.publication) != ids.end();
      });
    };

    std::vector<unsigned> rootPorts;
    std::vector<Device *> told;
    for (auto &owned : devices_) {
      auto &device = *owned;
      if (!device.connected || !device.slot || !named(wakers, device)) {
        continue;
      }

      std::vector<Device *> chain;
      const char *why = nullptr;
      if (named(quiet, device)) {
        why = "another of its interfaces must not";
      } else if (!device.remoteWakeup) {
        why = "it cannot signal a remote wakeup";
      }
      for (auto *link = &device; link && !why; link = link->parent) {
        if (link->speed >= 4) {
          why = "only USB 2 links are armed";
        } else if (link != &device && !link->remoteWakeup) {
          why = "a hub before it cannot signal a remote wakeup";
        }
        chain.push_back(link);
      }

      if (why) {
        base::logInfo("%s: USB %04x:%04x on root port %u will not wake the machine: %s.",
                      name_.c_str(), device.vendor, device.product, device.rootPort, why);
        continue;
      }

      auto armed = true;
      for (auto *link : chain) {
        if (std::find(told.begin(), told.end(), link) != told.end()) {
          continue;
        }

        SetupPacket allow{0x00, kRequestSetFeature, kFeatureDeviceRemoteWakeup, 0, 0};
        auto result = co_await controlTransfer(*link, allow, nullptr, true);
        if (!result.ok) {
          base::logWarning("%s: USB %04x:%04x refused remote wakeup: %s.", name_.c_str(),
                           link->vendor, link->product, result.why().c_str());
          armed = false;
          break;
        }
        told.push_back(link);
      }

      if (!armed) {
        continue;
      }

      base::logInfo("%s: USB %04x:%04x on root port %u may wake the machine.", name_.c_str(),
                    device.vendor, device.product, device.rootPort);
      if (std::find(rootPorts.begin(), rootPorts.end(), device.rootPort) == rootPorts.end()) {
        rootPorts.push_back(device.rootPort);
      }
    }

    co_return rootPorts;
  }

  // Sets every root port with nothing on it to wake the machine when something is plugged in (its
  // PORTSC Wake on Connect Enable, xHCI 1.2, 4.15.2.3), so that a keyboard, or a hub or dock with
  // one, can be plugged in to wake it; a device plugged into a hub that was already there does not.
  // True if there was any.
  bool armEmptyPorts() {
    std::string empty;
    for (unsigned number = 1; number <= ports_; ++number) {
      auto status = port(number);
      if (status & kPortConnected) {
        continue;
      }
      writePort(number, (status & kPortNeutral) | kPortWakeOnConnect);
      empty += (empty.empty() ? "" : ", ") + std::to_string(number);
    }
    if (!empty.empty()) {
      base::logInfo("%s: plugging into root port(s) %s may wake the machine.", name_.c_str(),
                    empty.c_str());
    }
    return !empty.empty();
  }

  // Suspends (U3) the root ports with a device on them, as Linux does before it halts a controller.
  // Halting leaves a link as it is, and one left running can keep the processor package out of its
  // deep idle states through a suspend to idle. So, it seems, can halting as soon as the ports say
  // they are in U3: they are given kSuspendSettle more, as Linux gives them (xhci_bus_suspend). A
  // USB 2 port enters U3 once its link has been idle for 3 ms (USB 2.0, 7.1.7.6). False after
  // logging those that did not.
  base::Async<bool> suspendRootPorts() {
    std::vector<unsigned> asked;
    for (unsigned number = 1; number <= ports_; ++number) {
      // U0, and the U1 and U2 a link may rest in: the states a port can be suspended from (xHCI
      // 1.2, 4.15.1).
      auto status = port(number);
      if (!(status & kPortEnabled) || (linkState(status) >= kLinkU3)) {
        continue;
      }
      writePort(number, (status & kPortNeutral & ~(kPortLinkStateMask << kPortLinkStateShift)) |
                            kPortLinkWriteStrobe | (kLinkU3 << kPortLinkStateShift));
      asked.push_back(number);
    }

    auto awake = [this](unsigned number) { return linkState(port(number)) != kLinkU3; };
    for (uint64_t waited = 0; waited < kSuspendDeadline; waited += kSuspendPoll) {
      if (std::none_of(asked.begin(), asked.end(), awake)) {
        break;
      }
      (void)co_await delay(kSuspendPoll);
    }
    if (!asked.empty()) {
      (void)co_await delay(kSuspendSettle);
    }

    std::string down;
    auto all = true;
    for (auto number : asked) {
      if (awake(number)) {
        base::logWarning("%s: root port %u did not suspend (status %08x), so its device cannot "
                         "wake the machine.",
                         name_.c_str(), number, port(number));
        all = false;
        continue;
      }
      down += (down.empty() ? "" : ", ") + std::to_string(number);
    }
    if (!down.empty()) {
      base::logInfo("%s: suspended root port(s) %s.", name_.c_str(), down.c_str());
    }
    co_return all;
  }

  // Waking reset the controller and every device behind it, which lost its address and
  // configuration. The controller is started again over the same memory, each port that had a
  // device is given time to see it again (see settleRootPorts), and each device is addressed and
  // configured again on a slot of its own, hubs before what is behind them, with its
  // interfaces still published: their drivers see the same device, and resume their own class
  // state. A device that is gone, or not the one that was there, is removed, as on unplugging,
  // with whatever was behind it.
  base::Async<bool> resume() {
    machineSuspended_ = false;
    if (off_) {
      resumed_.notify();
      co_return true;
    }
    const char *reason = nullptr;
    auto restarted = restart(reason);
    if (!restarted) {
      base::logError("%s did not start again after waking: %s.", name_.c_str(), reason);
    }

    for (auto &row : activeTransfers_) {
      std::fill(std::begin(row), std::end(row), nullptr);
    }

    auto settled = restarted ? co_await settleRootPorts() : 0;

    // A hub comes before the devices behind it in the list, so each is restored after its hub.
    std::vector<Device *> lost;
    unsigned restored = 0;
    for (auto &device : devices_) {
      if (!device->connected) {
        continue;
      }

      auto parentBack = !device->parent || (device->parent->connected && device->parent->slot);
      if (restarted && parentBack && co_await restoreDevice(*device)) {
        ++restored;
        continue;
      }

      // Its slot belongs to the controller that was reset, and may now be another device's.
      device->slot = 0;
      lost.push_back(device.get());
    }

    suspended_ = false;
    resumed_.notify();
    armIdle();

    // A hub's removal takes what is behind it, so those are already gone by their turn.
    for (auto *device : lost) {
      if (device->connected) {
        (void)co_await removeDevice(*device);
      }
    }

    base::logInfo(
        "%s restored %u USB device(s) after waking, its root ports settling in %llu ms%s.",
        name_.c_str(), restored, static_cast<unsigned long long>(settled / 1000),
        lost.empty() ? "" : "; the rest are found again as if plugged in");

    // Whatever was plugged in while the machine slept, and what was behind a removed hub. A device
    // that failed before is tried once more, the controller and it having been reset since.
    std::fill(failedRootPorts_.begin(), failedRootPorts_.end(), false);
    portChangePending_ = true;
    lookAtRootPorts();
    co_return restarted;
  }

  base::rpc::Handled bind(rpc::DriverProvider::Service::BindContext context) {
    auto description = context.params().getDevice();
    name_ = description.getName().cStr();
    node_ = description.getNode();
    registers_ = base::Pageset(context.paramHandles.registers.release());
    interrupt_ = context.paramHandles.interrupt.take();
    dma_ = base::Pageset(context.paramHandles.dma.release());
    access_ = context.paramHandles.access.take();
    auto told = context.paramHandles.manager.take();

    if (!registers_.valid() || !dma_.valid() || !told.valid() ||
        (description.getDmaSize() != kDmaPoolSize)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    managerTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(told),
                                                            rpc::DeviceManager::kInterfaceId);
    manager_ = std::make_unique<rpc::DeviceManager::Client>(*managerTransport_);
    managerTransport_->start();

    auto onPci = false;
    auto switched = false;
    for (auto identifier : description.getIdentifiers()) {
      onPci = onPci || std::string_view(identifier.cStr()).starts_with("pci:");
      switched = switched || (std::string_view(identifier.cStr()) == "xhci:switched");
    }

    const char *reason = nullptr;
    try {
      auto first = mapInitialRegisters(description);
      if (onPci) {
        pci_.probe(first);
        if (!co_await attachPci(reason)) {
          // An error, not debug output. A driver offered a device matched by class is its only
          // candidate, so declining leaves the controller unused, and the log keeps only info and
          // above.
          base::logError("Declining %s: %s.", name_.c_str(), reason);
          context.fail(SystemCallError::kNotFound);
          co_return;
        }
      } else {
        controller_ = first;
        if (!interrupt_.valid()) {
          base::logError("Declining %s: the platform controller has no wired interrupt.",
                         name_.c_str());
          context.fail(SystemCallError::kNotFound);
          co_return;
        }
      }

      mapDma(description);
      if (switched) {
        switchTransport_ = std::make_unique<base::rpc::Client>(
            executor_, context.paramHandles.transport.take(), rpc::UsbHostSwitch::kInterfaceId);
        switch_ = std::make_unique<rpc::UsbHostSwitch::Client>(*switchTransport_);
        switchTransport_->start();
        off_ = true;
      } else if (!start(reason)) {
        base::logError("Could not start %s: %s.", name_.c_str(), reason);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    } catch (const std::exception &thrown) {
      base::logError("Could not attach %s: %s.", name_.c_str(), thrown.what());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto pair = base::Channel::create();
    providerServer_ = std::make_unique<rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), busCallers_);
    providerServer_->start();
    context.handles.provider = std::move(pair.second);
    // start() reset the controller before giving it anything. One that is off may be what an ended
    // driver left running.
    context.results().setReset(!off_);
    if (!off_) {
      reportStarted();
    }
    context.reply();
    executor_.spawn(pump());
    executor_.spawn(watchDeadlines());
    executor_.spawn(watchIdle());
    if (switch_) {
      executor_.spawn(followSwitch());
    } else {
      executor_.spawn(initialScan());
    }
    co_return;
  }

  void reportStarted() const {
    base::logInfo("Took %s: xHCI %x, %u ports (%s), %u slots, %s addressing%s.", name_.c_str(),
                  version_, ports_, portProtocols().c_str(), slots_, wide_ ? "64-bit" : "32-bit",
                  contextSize_ == 64 ? ", 64-byte contexts" : "");
  }

  // Runs a controller that is there only while something is plugged in, as its switch says
  // (usb.capnp's UsbHostSwitch), until it is taken away. Nothing touches the registers of one that
  // is off, which may have no power. The system does not wait for what is plugged into it.
  base::Task followSwitch() {
    if (!(co_await manager_->enumeratedRequest().send()).ok()) {
      base::logError("%s could not say that it was enumerated.", name_.c_str());
    }
    initialScanComplete_ = true;

    auto running = false;
    while (!gone_) {
      auto request = switch_->nextRequest();
      request.setRunning(running);
      auto answer = co_await request.send();
      if (!answer.ok()) {
        if (!gone_) {
          base::logWarning("%s is turned on and off no longer: %ld.", name_.c_str(),
                           static_cast<long>(answer.status()));
        }
        co_return;
      }
      running = answer.results().getRun();
      if (running) {
        (void)co_await turnOn();
      } else {
        (void)co_await turnOff();
      }
    }
  }

  // Starts a switched controller, over the same memory each time, and looks for what is on it.
  // False if it did not start, which leaves it off until it is turned on again.
  base::Async<bool> turnOn() {
    while (machineSuspended_) {
      co_await resumed_;
    }
    if (!off_ || gone_) {
      co_return false;
    }
    off_ = false;
    for (auto &row : activeTransfers_) {
      std::fill(std::begin(row), std::end(row), nullptr);
    }
    const char *reason = nullptr;
    if (!(started_ ? restart(reason) : start(reason))) {
      off_ = true;
      base::logError("Could not start %s: %s.", name_.c_str(), reason);
      co_return false;
    }
    if (!started_) {
      started_ = true;
      reportStarted();
    }
    std::fill(failedRootPorts_.begin(), failedRootPorts_.end(), false);
    std::fill(training_.begin(), training_.end(), Training{});
    resumed_.notify();
    portChangePending_ = true;
    lookAtRootPorts();
    co_return true;
  }

  // Removes every device on a switched controller, as if each was unplugged, and halts it.
  base::Async<bool> turnOff() {
    while (machineSuspended_ && !gone_) {
      co_await resumed_;
    }
    if (off_ || switching_) {
      co_return false;
    }
    switching_ = true;

    // Every port is empty from here, which also ends whatever is being enumerated.
    unplugged_ = true;
    portChangePending_ = true;
    lookAtRootPorts();
    while (rootChangeRunning_) {
      co_await settled_;
    }

    // What is still under way finishes or fails, and a selective suspend or resume with it.
    suspended_ = true;
    while (inFlight_) {
      co_await settled_;
    }
    {
      auto held = co_await powerLock_.lock();
      write32(operational_, kOperationalCommand,
              read32(operational_, kOperationalCommand) & ~(kCommandRun | kCommandInterruptEnable));
      if (!wait32(operational_, kOperationalStatus, kStatusHalted, kStatusHalted)) {
        base::logWarning("%s did not halt to be turned off.", name_.c_str());
      }
      off_ = true;
    }
    suspended_ = false;
    unplugged_ = false;
    switching_ = false;
    resumed_.notify();
    settled_.notify();
    co_return true;
  }

  // Lets go of a switched controller that is being taken away, so that its interrupt line can be
  // another driver's. Any other kind stays as it is.
  base::Async<bool> letGo() {
    if (!switch_) {
      co_return false;
    }
    gone_ = true;
    resumed_.notify();
    while (switching_) {
      co_await settled_;
    }
    (void)co_await turnOff();
    switchTransport_->stop();
    interrupt_.reset();
    access_.reset();
    dma_.reset();
    co_return true;
  }

  // Has serviceRootChanges run if a root port may have changed and it is not running already.
  void lookAtRootPorts() {
    if (initialScanComplete_ && portChangePending_ && !rootChangeRunning_) {
      rootChangeRunning_ = true;
      executor_.spawn(serviceRootChanges());
    }
  }

  // `restoring` is a transfer power management makes itself, for resume or a selective suspend:
  // it passes the hold the rest wait at, and neither resumes the device nor keeps it awake.
  base::Async<TransferResult> controlTransfer(Device &device, const SetupPacket &setup,
                                              void *buffer, bool restoring = false) {
    while (suspended_ && !restoring) {
      co_await resumed_;
    }
    Settling settling(*this);
    std::optional<Busy> busy;
    if (!restoring) {
      busy.emplace(*this, device);
      if (!(co_await ensureAwake(device))) {
        TransferResult result;
        result.canceled = true;
        co_return result;
      }
    }

    auto held = co_await device.transferLock.lock();
    if (!device.connected || (setup.length > device.bounce.size)) {
      TransferResult result;
      result.canceled = !device.connected;
      co_return result;
    }

    auto input = (setup.requestType & 0x80) != 0;
    if (setup.length && !input) {
      memcpy(device.bounce.memory, buffer, setup.length);
    }

    uint64_t immediate = 0;
    memcpy(&immediate, &setup, sizeof(setup));
    auto transferType = setup.length ? (input ? 3u : 2u) : 0u;
    device.control.ring.enqueue(
        {immediate, 8, trbType(kTrbSetup) | kImmediateData | (transferType << 16)});

    if (setup.length) {
      device.control.ring.enqueue(
          {device.bounce.physical, setup.length,
           trbType(kTrbData) | kInterruptOnShort | (input ? kDirectionIn : 0)});
    }
    auto statusTrb =
        device.control.ring.enqueue({0, 0,
                                     trbType(kTrbStatus) | kInterruptOnCompletion |
                                         ((!setup.length || !input) ? kDirectionIn : 0)});

    prepareTransfer(device.control, statusTrb, setup.length);
    activeTransfers_[device.slot][device.control.dci] = &device.control;
    ringDoorbell(device.slot, device.control.dci);
    co_await CompletionAwaiter(device.control.completion);

    auto result = finishTransfer(device.control, setup.length);
    if (result.ok && setup.length && input) {
      memcpy(buffer, device.bounce.memory, result.transferred);
    }

    // A request the device refuses with a stall halts the default control endpoint in the
    // controller, unlike in the device, where the next setup packet clears it (USB 2.0, 8.5.3.4);
    // until it is reset the controller runs nothing more on it, and every later request times out.
    // A transaction error halts it the same way (xHCI 1.2, 4.10.2.1).
    if (!result.ok && !result.canceled && device.connected) {
      (void)co_await skipTransfer(device, device.control, result.stalled);
    }
    co_return result;
  }

  // `patient` asks a bulk IN transfer to wait with no deadline; see usb.capnp.
  base::Async<TransferResult> endpointTransfer(Device &device, Endpoint &endpoint, void *buffer,
                                               size_t length, bool patient = false) {
    while (suspended_) {
      co_await resumed_;
    }

    // An interrupt IN endpoint's poll, or a patient transfer, is not waited for by suspend; see
    // suspend(). Nor does it keep the device awake, or resume it from a selective suspend: the
    // device signals a remote wakeup when it has something for it.
    patient = patient && patientCapable(endpoint);
    auto waits = endpoint.pollsIndefinitely() || patient;
    Settling settling(*this, !waits);
    std::optional<Busy> busy;
    if (!waits) {
      busy.emplace(*this, device);
      if (!(co_await ensureAwake(device))) {
        TransferResult result;
        result.canceled = true;
        co_return result;
      }
    }

    // The first patient transfer sizes the endpoint's buffer, a page or the transfer's length.
    if (patient && !endpoint.bounce.memory) {
      endpoint.bounce =
          pool_.allocate(alignUp(std::max(length, kPageSize), kPageSize), 64, kBoundary);
      if (!endpoint.bounce.memory) {
        co_return TransferResult{};
      }
      endpoint.lock = std::make_unique<base::AsyncMutex>(executor_);
    }
    auto &bounce = transferBuffer(device, endpoint);
    auto held = co_await (endpoint.lock ? *endpoint.lock : device.transferLock).lock();

    // Gone with its alternate setting while this waited, or the device with it.
    if (!device.connected || !endpoint.configured || (length > bounce.size)) {
      TransferResult result;
      result.canceled = !device.connected || !endpoint.configured;
      co_return result;
    }

    auto input = (endpoint.address & 0x80) != 0;
    if (length && !input) {
      memcpy(bounce.memory, buffer, length);
    }

    auto trb =
        endpoint.ring.enqueue({bounce.physical, static_cast<uint32_t>(length),
                               trbType(kTrbNormal) | kInterruptOnShort | kInterruptOnCompletion});
    prepareTransfer(endpoint, trb, static_cast<unsigned>(length), waits);
    activeTransfers_[device.slot][endpoint.dci] = &endpoint;

    // A suspended device's waiting transfer is started by its resume. One that was not told it may
    // signal a remote wakeup, having had nothing pending when it suspended, is resumed now.
    if (!device.asleep) {
      ringDoorbell(device.slot, endpoint.dci);
    } else if (!device.wakeEnabled) {
      (void)co_await ensureAwake(device);
    }
    co_await CompletionAwaiter(endpoint.completion);

    auto result = finishTransfer(endpoint, length);
    if (result.ok && length && input) {
      memcpy(buffer, bounce.memory, result.transferred);
    }
    if (result.ok) {
      noteActive(device);
    }

    // A stall halts this endpoint in the device as well as the controller, and stays for the class
    // driver to clear with clearHalt, which resets both. Any other error that halts it, such as a
    // transaction error (xHCI 1.2, 4.10.2.1), does so in the controller only, so the endpoint is
    // reset here, as one that timed out is stopped, and the class driver may simply try again; left
    // halted, the controller would run nothing more on it, and a waiting transfer would wait
    // forever. Resetting it starts the controller's data toggle again at DATA0 and leaves the
    // device's alone, as Linux's hard reset of an endpoint does, so a device that had sent a packet
    // with DATA1 has its next one ignored as a repeat.
    if (!result.ok && !result.stalled && !result.canceled && device.connected) {
      if (!result.timedOut) {
        base::logWarning("%s: a transfer on endpoint %02x of USB %04x:%04x failed with completion "
                         "code %u.",
                         name_.c_str(), endpoint.address, device.vendor, device.product,
                         result.code);
      }
      (void)co_await skipTransfer(device, endpoint, false);
    }
    co_return result;
  }

  // Takes back from the controller a transfer that ended without its transfer descriptor
  // finishing: one that timed out, which the controller still owns and may yet run, or one that
  // failed, such as a control request the device stalled, which halted the endpoint. The endpoint
  // is stopped, or reset if halted, and its dequeue pointer moved past everything queued, so that
  // the next transfer neither waits behind the abandoned one nor is completed by the abandoned
  // one's late event. The caller holds the lock the transfer was made under. Commands bypass a
  // suspend in progress, which waits for this transfer to finish.
  base::Async<bool> skipTransfer(Device &device, Endpoint &endpoint, bool halted) {
    auto target = (endpoint.dci << 16) | (device.slot << 24);
    if (!halted) {
      auto stopped = co_await command({0, 0, trbType(kTrbStopEndpoint) | target}, true);

      // Not running: halted after all, by an error whose event the timeout overtook, or stopped
      // already, which needs only the dequeue pointer moved.
      auto state = stopped.ok ? kEndpointStopped : endpointState(device, endpoint);
      halted = state == kEndpointHalted;
      if (!stopped.ok &&
          ((stopped.code != kCompletionContextState) || (!halted && (state != kEndpointStopped)))) {
        base::logWarning("%s: could not stop endpoint %02x of USB %04x:%04x after a transfer it "
                         "did not finish: completion code %u, endpoint %s.",
                         name_.c_str(), endpoint.address, device.vendor, device.product,
                         stopped.code, endpointStateName(state));
        co_return false;
      }
    }
    if (halted) {
      auto reset = co_await command({0, 0, trbType(kTrbResetEndpoint) | target}, true);
      if (!reset.ok) {
        base::logWarning("%s: could not reset halted endpoint %02x of USB %04x:%04x: completion "
                         "code %u.",
                         name_.c_str(), endpoint.address, device.vendor, device.product,
                         reset.code);
        co_return false;
      }
    }

    auto pointed =
        co_await command({endpoint.ring.next(), 0, trbType(kTrbSetDequeue) | target}, true);
    if (!pointed.ok) {
      base::logWarning("%s: could not move endpoint %02x of USB %04x:%04x past a transfer it did "
                       "not finish: completion code %u.",
                       name_.c_str(), endpoint.address, device.vendor, device.product,
                       pointed.code);
    }
    co_return pointed.ok;
  }

  // The buffer an endpoint copies through: its own if it has one. See Endpoint::bounce.
  static DmaPool::Allocation &transferBuffer(Device &device, Endpoint &endpoint) {
    return endpoint.bounce.memory ? endpoint.bounce : device.bounce;
  }

  // Whether a transfer on the endpoint may be patient: only a bulk IN's.
  static bool patientCapable(const Endpoint &endpoint) {
    return (endpoint.transferType() == kTransferBulk) && (endpoint.address & 0x80);
  }

  // The most a transfer on the endpoint may move: a patient one copies through a buffer of the
  // endpoint's own, which the first sizes, at most kBoundary.
  static size_t transferCapacity(Device &device, Endpoint &endpoint, bool patient) {
    if (patient && patientCapable(endpoint) && !endpoint.bounce.memory) {
      return kBoundary;
    }
    return transferBuffer(device, endpoint).size;
  }

  base::Async<bool> clearEndpointHalt(Device &device, Endpoint &endpoint) {
    (void)co_await closeStream(device, endpoint, SystemCallError::kCanceled);
    SetupPacket setup{0x02, kRequestClearFeature, kFeatureEndpointHalt, endpoint.address, 0};
    auto cleared = co_await controlTransfer(device, setup, nullptr);
    if (!cleared.ok) {
      co_return false;
    }

    auto reset = co_await command(
        {0, 0, trbType(kTrbResetEndpoint) | (endpoint.dci << 16) | (device.slot << 24)});
    if (!reset.ok) {
      co_return false;
    }
    endpoint.ring.reset();
    auto dequeue =
        co_await command({endpoint.ring.physical() | 1, 0,
                          trbType(kTrbSetDequeue) | (endpoint.dci << 16) | (device.slot << 24)});
    co_return dequeue.ok;
  }

  // The endpoint at `address` among those the controller has: of the alternate settings selected.
  Endpoint *findEndpoint(Device &device, uint8_t address) {
    for (auto &endpoint : device.endpoints) {
      if (endpoint.configured && (endpoint.address == address)) {
        return &endpoint;
      }
    }
    return nullptr;
  }

  // Readies an endpoint for the controller to have: its ring, empty, and for an interrupt endpoint
  // the page and lock its own transfers use (see Endpoint::bounce). Both stay until the device
  // goes, since a transfer finishing as the endpoint leaves may still be copying out of the page.
  bool prepareEndpoint(Endpoint &endpoint) {
    if (endpoint.ring.created()) {
      endpoint.ring.reset();
    } else if (!endpoint.ring.create(pool_)) {
      return false;
    }

    // A page covers any interval a SuperSpeed companion describes, and any report a class driver
    // requests at once.
    if ((endpoint.transferType() == kTransferInterrupt) && !endpoint.bounce.memory) {
      endpoint.bounce = pool_.allocate(kPageSize, 64, kBoundary);
      if (!endpoint.bounce.memory) {
        return false;
      }
      endpoint.lock = std::make_unique<base::AsyncMutex>(executor_);
    }
    return true;
  }

  // Has the controller drop the endpoints in `drop` and add those in `add`, with one Configure
  // Endpoint command (xHCI 1.2, 4.6.6): the device's first configuration, or a change of alternate
  // setting, whose old and new endpoints may share a DCI, as when a setting is selected again. The
  // caller holds the device's configurationLock, or is enumerating or restoring it. False leaves
  // the endpoints as they were.
  base::Async<bool> reconfigure(Device &device, const std::vector<Endpoint *> &drop,
                                const std::vector<Endpoint *> &add, bool restoring) {
    memset(device.inputContext.memory, 0, kPageSize);
    auto *flags = inputContext(device, 0);
    flags[1] = 1;
    for (auto *endpoint : drop) {
      flags[0] |= 1u << endpoint->dci;
    }
    for (auto *endpoint : add) {
      if (!prepareEndpoint(*endpoint)) {
        co_return false;
      }
      flags[1] |= 1u << endpoint->dci;
      buildEndpointContext(device, *endpoint, inputContext(device, endpoint->dci + 1));
    }

    // The slot's last valid context once the command is done.
    unsigned entries = 1;
    for (const auto &endpoint : device.endpoints) {
      auto dropped = std::find(drop.begin(), drop.end(), &endpoint) != drop.end();
      auto added = std::find(add.begin(), add.end(), &endpoint) != add.end();
      if (added || (endpoint.configured && !dropped)) {
        entries = std::max(entries, endpoint.dci);
      }
    }
    buildSlotContext(device, inputContext(device, 1), entries);

    auto configured = co_await command(
        {device.inputContext.physical, 0, trbType(kTrbConfigureEndpoint) | (device.slot << 24)},
        restoring);
    if (!configured.ok) {
      base::logWarning("%s: configuring endpoints of USB %04x:%04x failed with completion code %u.",
                       name_.c_str(), device.vendor, device.product, configured.code);
      co_return false;
    }
    for (auto *endpoint : drop) {
      endpoint->configured = false;
    }
    for (auto *endpoint : add) {
      endpoint->configured = true;
    }
    co_return true;
  }

  // Selects alternate setting `setting` of an interface, as usb.capnp's selectAlternate: the
  // controller drops the old setting's endpoints and adds the new one's, and the device is told
  // with Set_Interface (USB 2.0, 9.4.10), in Linux's order (usb_set_interface). A transfer pending
  // on an endpoint the old setting had is stopped and ends with kCanceled, as Linux kills a URB
  // left on one. A device that stalls the request is taken to have accepted it when the interface
  // has only the one setting, as Linux takes it.
  base::Async<SystemCallError> selectAlternate(Device &device, Interface &interface,
                                               uint8_t setting) {
    size_t wanted = interface.alternates.size();
    for (size_t index = 0; index < interface.alternates.size(); ++index) {
      if (interface.alternates[index].description.setting == setting) {
        wanted = index;
      }
    }
    if (wanted == interface.alternates.size()) {
      co_return SystemCallError::kInvalid;
    }

    Busy busy(*this, device);
    auto held = co_await device.configurationLock.lock();
    if (!(co_await ensureAwake(device))) {
      co_return SystemCallError::kCanceled;
    }

    auto &old = interface.alternates[interface.current].endpoints;
    auto &next = interface.alternates[wanted].endpoints;

    // Another interface's selected endpoint at the same address would share the context.
    for (auto *endpoint : next) {
      for (const auto &other : device.endpoints) {
        if (other.configured && (other.dci == endpoint->dci) &&
            (std::find(old.begin(), old.end(), &other) == old.end())) {
          co_return SystemCallError::kInvalid;
        }
      }
    }

    for (auto *endpoint : old) {
      (void)co_await closeStream(device, *endpoint, SystemCallError::kCanceled);
      auto &completion = endpoint->completion;
      if (!completion.active || completion.done) {
        continue;
      }
      (void)co_await command(
          {0, 0, trbType(kTrbStopEndpoint) | (endpoint->dci << 16) | (device.slot << 24)});
      cancelCompletion(completion);
      activeTransfers_[device.slot][endpoint->dci] = nullptr;
    }

    if (!(co_await reconfigure(device, old, next, false))) {
      co_return device.connected ? SystemCallError::kUnexpected : SystemCallError::kCanceled;
    }

    SetupPacket select{0x01, kRequestSetInterface, setting, interface.number, 0};
    auto selected = co_await controlTransfer(device, select, nullptr);
    if (!selected.ok && !(selected.stalled && (interface.alternates.size() == 1))) {
      base::logWarning("%s: USB %04x:%04x refused alternate setting %u of interface %u: %s.",
                       name_.c_str(), device.vendor, device.product, setting, interface.number,
                       selected.why().c_str());
      if (device.connected) {
        (void)co_await reconfigure(device, next, old, false);
      }
      co_return !device.connected ? SystemCallError::kCanceled
      : selected.stalled          ? SystemCallError::kNotReady
                                  : SystemCallError::kUnexpected;
    }

    interface.current = wanted;
    interface.alternate = setting;
    interface.endpoints.clear();
    for (auto *endpoint : next) {
      interface.endpoints.push_back(endpoint->address);
    }
    co_return SystemCallError::kSuccess;
  }

  // The most a periodic endpoint moves in one service interval: a SuperSpeed companion descriptor's
  // wBytesPerInterval, and otherwise its packets in the interval.
  static uint32_t intervalBytes(const Device &device, const Endpoint &endpoint) {
    if (endpoint.bytesPerInterval) {
      return endpoint.bytesPerInterval;
    }
    auto bursts = uint32_t{maxBurst(device, endpoint)} + 1;
    auto mult = (device.speed >= 4) ? (endpoint.mult & 3u) + 1 : 1u;
    return endpoint.maxPacket * bursts * mult;
  }

  // usb.capnp's startStream. The transfers are queued before this returns.
  base::Async<SystemCallError> startStream(Device &device, Endpoint &endpoint, PagesetHandle buffer,
                                           uint32_t blockSize, uint32_t blocks,
                                           unsigned &transfers) {
    base::Pageset pages(buffer);
    auto isochronous = endpoint.transferType() == kTransferIsochronous;
    auto transferSize = isochronous ? intervalBytes(device, endpoint) : blockSize;
    auto sends = !(endpoint.address & 0x80);
    if ((!isochronous && (sends || (endpoint.transferType() != kTransferBulk))) || (blocks < 2) ||
        (blocks > 64) || !transferSize || (transferSize > kBoundary) ||
        (blockSize < transferSize) || (!isochronous && (blockSize % endpoint.maxPacket))) {
      co_return SystemCallError::kInvalid;
    }
    transfers = isochronous
                    ? std::min(blockSize / transferSize, kStreamTransfers / (sends ? blocks : 2))
                    : 1;

    while (suspended_) {
      co_await resumed_;
    }
    if (!(co_await ensureAwake(device)) || !endpoint.configured) {
      co_return SystemCallError::kCanceled;
    }
    if (endpoint.stream || (endpoint.completion.active && !endpoint.completion.done)) {
      co_return SystemCallError::kNotReady;
    }

    auto stream = std::make_shared<Stream>(executor_, device);
    stream->transfers = transfers;
    stream->transferSize = transferSize;
    stream->blockSize = blockSize;
    stream->sends = sends;
    stream->window =
        std::make_unique<BufferWindow>(pages.release(), size_t{blockSize} * blocks, !sends);
    for (uint32_t block = 0; block < blocks; ++block) {
      stream->free.push_back(block);
    }

    // To read, as many blocks as the memory allows, and at least two, one filling while the other
    // is copied.
    auto depth = sends ? size_t{blocks}
                       : std::clamp<size_t>(kStreamMemory / (size_t{transfers} * transferSize), 2,
                                            std::min(kStreamBlocks, kStreamTransfers / transfers));
    auto perChunk = kBoundary / transferSize;
    while (stream->places.size() < depth * transfers) {
      auto count = std::min(perChunk, depth * transfers - stream->places.size());
      auto chunk = pool_.allocate(count * transferSize, 64, kBoundary);
      if (!chunk.memory) {
        break;
      }
      stream->memory.push_back(chunk);
      for (size_t index = 0; index < count; ++index) {
        stream->places.push_back(
            {chunk.memory + index * transferSize, chunk.physical + index * transferSize});
      }
    }
    depth = stream->places.size() / transfers;
    if (depth < (sends ? blocks : 2)) {
      for (const auto &chunk : stream->memory) {
        pool_.release(chunk);
      }
      co_return SystemCallError::kNoMemory;
    }

    endpoint.stream = stream;
    ++device.busy;
    activeTransfers_[device.slot][endpoint.dci] = &endpoint;
    if (!sends) {
      const std::vector<uint32_t> whole(transfers, transferSize);
      for (size_t block = 0; block < depth; ++block) {
        queueBlock(device, endpoint, block, whole);
      }
      ringDoorbell(device.slot, endpoint.dci);
    }
    base::logDebug("%s: endpoint %02x of USB %04x:%04x streams %u transfer(s) of %u bytes a block, "
                   "%zu blocks ahead.",
                   name_.c_str(), endpoint.address, device.vendor, device.product, transfers,
                   transferSize, depth);
    co_return SystemCallError::kSuccess;
  }

  // usb.capnp's sendBlock, until the block is queued.
  SystemCallError sendBlock(Device &device, Endpoint &endpoint, uint32_t block,
                            const std::vector<uint32_t> &lengths) {
    auto &stream = *endpoint.stream;
    if ((block >= stream.places.size() / stream.transfers) || lengths.empty() ||
        (lengths.size() > stream.transfers) ||
        std::ranges::any_of(lengths, [&](auto each) { return each > stream.transferSize; })) {
      return SystemCallError::kInvalid;
    }
    if (stream.sending & (uint64_t{1} << block)) {
      return SystemCallError::kNotReady;
    }
    stream.sending |= uint64_t{1} << block;
    const auto *from = stream.window->memory() + size_t{block} * stream.blockSize;
    for (size_t index = 0; index < lengths.size(); ++index) {
      memcpy(stream.places[size_t{block} * stream.transfers + index].memory, from, lengths[index]);
      from += lengths[index];
    }
    queueBlock(device, endpoint, block, lengths);
    ringDoorbell(device.slot, endpoint.dci);
    return SystemCallError::kSuccess;
  }

  // Ends an endpoint's stream, if it has one: nextBlock answers `reason` from now on, the endpoint
  // is stopped with its dequeue pointer past what was queued, and the memory is freed. Its commands
  // bypass a suspend in progress, which ends streams itself.
  base::Async<bool> closeStream(Device &device, Endpoint &endpoint, SystemCallError reason,
                                bool halted = false) {
    auto stream = endpoint.stream;
    if (!stream) {
      co_return true;
    }
    if (stream->over) {
      while (endpoint.stream == stream) {
        co_await stream->changed;
      }
      co_return true;
    }
    endStream(*stream, reason);

    auto stopped = co_await skipTransfer(device, endpoint, halted);

    // A device removed meanwhile has its stream freed with its slot. Otherwise memory the
    // controller may still write to is kept from the pool.
    if ((endpoint.stream != stream) || (!stopped && !device.connected)) {
      co_return true;
    }
    if (!stopped) {
      stream->memory.clear();
    }
    freeStream(device, endpoint);
    co_return true;
  }

  // Closes a stream for a caller that does not wait, such as a class driver that ended.
  base::Task abandonStream(Device &device, Endpoint &endpoint, SystemCallError reason,
                           bool halted) {
    (void)co_await closeStream(device, endpoint, reason, halted);
  }

private:
  static constexpr size_t kOperationalCommand = 0x00;
  static constexpr size_t kOperationalStatus = 0x04;
  static constexpr size_t kOperationalPageSize = 0x08;
  static constexpr size_t kOperationalCommandRing = 0x18;
  static constexpr size_t kOperationalDeviceContext = 0x30;
  static constexpr size_t kOperationalConfigure = 0x38;
  static constexpr size_t kOperationalPortBase = 0x400;
  static constexpr size_t kPortStride = 0x10;
  static constexpr uint32_t kCommandRun = 1 << 0;
  static constexpr uint32_t kCommandReset = 1 << 1;
  static constexpr uint32_t kCommandInterruptEnable = 1 << 2;
  static constexpr uint32_t kCommandSaveState = 1 << 8;
  static constexpr uint32_t kStatusHalted = 1 << 0;
  static constexpr uint32_t kStatusEventInterrupt = 1 << 3;
  static constexpr uint32_t kStatusSaving = 1 << 8;
  static constexpr uint32_t kStatusSaveError = 1 << 10;
  static constexpr uint32_t kStatusNotReady = 1 << 11;
  static constexpr uint32_t kPortConnected = 1 << 0;
  static constexpr uint32_t kPortEnabled = 1 << 1;
  static constexpr uint32_t kPortReset = 1 << 4;
  static constexpr uint32_t kPortConnectChange = 1 << 17;
  static constexpr unsigned kPortLinkStateShift = 5;
  static constexpr uint32_t kPortLinkStateMask = 0xf;
  static constexpr unsigned kLinkU0 = 0;
  static constexpr unsigned kLinkU3 = 3;
  static constexpr unsigned kLinkInactive = 6;
  static constexpr unsigned kLinkResume = 15;
  static constexpr uint32_t kPortLinkWriteStrobe = 1 << 16;

  // How often, and how long, a root port is waited for to reach U3, in microseconds.
  static constexpr uint64_t kSuspendPoll = 1000;
  static constexpr uint64_t kSuspendDeadline = 50000;

  // How long the controller is given to save its state, in microseconds, as Linux gives it.
  static constexpr uint64_t kSaveDeadline = 20000;

  // The version from which a controller takes an isochronous transfer's burst counts, and can hold
  // an event's interrupt back.
  static constexpr unsigned kVersion1 = 0x100;

  // The index of a device's control endpoint among its contexts.
  static constexpr unsigned kControlDci = 1;
  static constexpr unsigned kLinkCompliance = 10;
  static constexpr uint32_t kPortWakeOnConnect = 1u << 25;
  static constexpr uint32_t kPortWarmReset = 1u << 31;
  static constexpr uint32_t kPortChangeBits = 0x00fe0000;
  static constexpr uint32_t kPortNeutral = 0x0e00c3e0;

  static constexpr size_t kInterrupterManagement = 0x00;
  static constexpr size_t kInterrupterModeration = 0x04;
  static constexpr size_t kEventRingSegmentCount = 0x08;
  static constexpr size_t kEventRingSegmentBase = 0x10;
  static constexpr size_t kEventRingDequeue = 0x18;
  static constexpr uint32_t kInterruptPending = 1 << 0;
  static constexpr uint64_t kEventHandlerBusy = 1 << 3;

  volatile uint8_t *mapInitialRegisters(::Device::Reader description) {
    auto extent =
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
    auto rounded = alignUp(extent, kPageSize);
    registerMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    auto mapped =
        registerMapping_.map(registers_, rounded, MemoryPermissions::kReadWrite,
                             MemoryCache::kStrongUncacheable, 0, registerMapping_.start());
    return reinterpret_cast<volatile uint8_t *>(mapped) + description.getRegisterOffset();
  }

  void mapDma(::Device::Reader description) {
    dmaMapping_ = base::Vmar::reserve(kCurrentAddressSpace, kDmaPoolSize);
    auto mapped = dmaMapping_.map(dma_, kDmaPoolSize, MemoryPermissions::kReadWrite,
                                  MemoryCache::kWriteBack, 0, dmaMapping_.start());
    poolAddress_ = description.getDmaAddress();
    pool_.attach(reinterpret_cast<uint8_t *>(mapped), poolAddress_, kDmaPoolSize);
  }

  base::Async<bool> attachPci(const char *&reason) {

    auto needed = pci_.neededRegisters() | 1u;
    for (unsigned bar = 0; bar < 6; ++bar) {
      if (!(needed & (1u << bar))) {
        continue;
      }
      auto request = manager_->regionRequest();
      request.setIndex(1 + bar);
      auto response = co_await request.send();
      if (!response.ok()) {
        reason = "a required PCI BAR was not assigned";
        co_return false;
      }

      auto offset = static_cast<size_t>(response.results().getOffset());
      auto extent = offset + static_cast<size_t>(response.results().getSize());
      auto rounded = alignUp(extent, kPageSize);
      barPages_.emplace_back(response.handles.pages.release());
      barMappings_.push_back(base::Vmar::reserve(kCurrentAddressSpace, rounded));
      auto mapped =
          barMappings_.back().map(barPages_.back(), rounded, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, barMappings_.back().start());
      bars_[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
    }

    controller_ = bars_[0];
    if (!controller_) {
      reason = "BAR 0 containing xHCI registers is absent";
      co_return false;
    }

    try {
      interrupt_ = base::InterruptRef::createMessage(access_, messageAddress_, messageData_);
    } catch (const std::exception &) {
      reason = "the PCI function could not allocate a message interrupt";
      co_return false;
    }
    onPci_ = true;
    if (!pci_.programOneVector(bars_, messageAddress_, messageData_, reason)) {
      co_return false;
    }
    co_return true;
  }

  bool wait32(const volatile uint8_t *base, size_t offset, uint32_t mask, uint32_t wanted) {
    for (unsigned attempt = 0; attempt < 10000000; ++attempt) {
      if ((read32(base, offset) & mask) == wanted) {
        return true;
      }
      relax();
    }
    return false;
  }

  bool takeOwnership(const char *&reason) {
    auto offset = static_cast<size_t>(read32(controller_, kCapabilityParameters1) >> 16) * 4;
    for (unsigned capabilities = 0; offset && capabilities < 256; ++capabilities) {
      auto header = read32(controller_, offset);
      if ((header & 0xff) == 1) {
        write32(controller_, offset, header | (1u << 24));
        if (!wait32(controller_, offset, 1u << 16, 0)) {
          reason = "firmware did not release xHCI ownership";
          return false;
        }

        constexpr uint32_t kSmiEnables = 0x0000e011;
        auto control = read32(controller_, offset + 4);
        write32(controller_, offset + 4, (control & ~kSmiEnables) & 0x0000ffff);
        return true;
      }
      auto next = (header >> 8) & 0xff;
      offset = next ? offset + next * 4 : 0;
    }
    return true;
  }

  // Which ports speak which USB, from the Supported Protocol capabilities, as "USB 2 1-4, USB 3
  // 5-8". A connector has a port of each, so this pairs a SuperSpeed port with its USB 2 half.
  // Some controllers give each port a capability of its own; adjacent ones are joined.
  std::string portProtocols() const {
    std::vector<unsigned> major(ports_ + 1, 0);
    auto offset = static_cast<size_t>(read32(controller_, kCapabilityParameters1) >> 16) * 4;
    for (unsigned capabilities = 0; offset && capabilities < 256; ++capabilities) {
      auto header = read32(controller_, offset);
      if ((header & 0xff) == 2) {
        auto ports = read32(controller_, offset + 8);
        auto first = ports & 0xff;
        auto count = (ports >> 8) & 0xff;
        for (auto number = first; number && (number < first + count) && (number <= ports_);
             ++number) {
          major[number] = header >> 24;
        }
      }
      auto next = (header >> 8) & 0xff;
      offset = next ? offset + next * 4 : 0;
    }

    std::string result;
    for (unsigned number = 1; number <= ports_;) {
      auto last = number;
      while ((last < ports_) && (major[last + 1] == major[number])) {
        ++last;
      }
      if (major[number]) {
        result += std::string(result.empty() ? "" : ", ") + "USB " + std::to_string(major[number]) +
                  " " + std::to_string(number);
        if (last > number) {
          result += "-" + std::to_string(last);
        }
      }
      number = last + 1;
    }
    return result.empty() ? "no protocols listed" : result;
  }

  bool start(const char *&reason) {
    version_ = read32(controller_, 0) >> 16;
    if (version_ < 0x0090) {
      reason = "the register window is not an xHCI controller";
      return false;
    }
    if (!takeOwnership(reason)) {
      return false;
    }

    operational_ = controller_ + (read32(controller_, 0) & 0xff);
    auto parameters1 = read32(controller_, 4);
    auto parameters2 = read32(controller_, 8);
    ports_ = parameters1 >> 24;
    failedRootPorts_.assign(ports_ + 1, false);
    training_.assign(ports_ + 1, {});
    slots_ = std::min<unsigned>(parameters1 & 0xff, kMaximumSlots);
    scratchpads_ = (((parameters2 >> 27) & 0x1f) << 5) | ((parameters2 >> 21) & 0x1f);
    auto parameters = read32(controller_, kCapabilityParameters1);
    wide_ = (parameters & kCapability64Bit) != 0;
    contextSize_ = (parameters & kCapabilityLargeContext) ? 64 : 32;

    // Every pointer this driver programs (the device context array, both rings, the scratchpad
    // array, each device context and every transfer buffer) is 64 bits. A controller without this
    // capability latches the low 32 bits and requires the upper half to be zero, so it would
    // silently DMA a pool above 4 GB to the wrong address. Refusing is the only correct option;
    // see the same check in drivers/ahci.
    if (!wide_ && ((poolAddress_ + kDmaPoolSize) > 0x100000000ull)) {
      reason = "the controller addresses 32 bits and its memory is above four gigabytes";
      return false;
    }
    doorbells_ = controller_ + (read32(controller_, 0x14) & ~uint32_t{3});
    runtime_ = controller_ + (read32(controller_, 0x18) & ~uint32_t{0x1f});
    interrupter_ = runtime_ + 0x20;

    if (!resetController(reason)) {
      return false;
    }

    dcbaa_ = pool_.allocate(kPageSize, kPageSize, kBoundary);
    if (!dcbaa_.memory || !commandRing_.create(pool_) || !eventRing_.create(pool_)) {
      reason = "the controller's DMA pool cannot hold its rings";
      return false;
    }

    if (scratchpads_) {
      scratchpadArray_ =
          pool_.allocate(alignUp(scratchpads_ * sizeof(uint64_t), 64), 64, kBoundary);
      if (!scratchpadArray_.memory) {
        reason = "the controller's DMA pool cannot hold scratchpad pointers";
        return false;
      }
      auto pointers = reinterpret_cast<uint64_t *>(scratchpadArray_.memory);
      for (unsigned i = 0; i < scratchpads_; ++i) {
        auto page = pool_.allocate(kPageSize, kPageSize, kBoundary);
        if (!page.memory) {
          reason = "the controller's DMA pool cannot hold scratchpads";
          return false;
        }
        pointers[i] = page.physical;
      }
      reinterpret_cast<uint64_t *>(dcbaa_.memory)[0] = scratchpadArray_.physical;
    }

    erst_ = pool_.allocate(kPageSize, kPageSize, kBoundary);
    if (!erst_.memory) {
      reason = "the controller's DMA pool cannot hold its event table";
      return false;
    }
    auto eventTable = reinterpret_cast<uint64_t *>(erst_.memory);
    eventTable[0] = eventRing_.physical();
    eventTable[1] = EventRing::count();
    return run(reason);
  }

  // Halts and resets the controller: at bind, and on waking from suspend.
  bool resetController(const char *&reason) {
    write32(operational_, kOperationalCommand,
            read32(operational_, kOperationalCommand) & ~kCommandRun);
    if (!wait32(operational_, kOperationalStatus, kStatusHalted, kStatusHalted)) {
      reason = "the controller would not halt";
      return false;
    }
    write32(operational_, kOperationalCommand,
            read32(operational_, kOperationalCommand) | kCommandReset);
    if (!wait32(operational_, kOperationalCommand, kCommandReset, 0) ||
        !wait32(operational_, kOperationalStatus, kStatusNotReady, 0)) {
      reason = "the controller would not reset";
      return false;
    }
    if (!(read32(operational_, kOperationalPageSize) & 1)) {
      reason = "the controller does not support 4 KB pages";
      return false;
    }
    return true;
  }

  // Starts again a controller waking from suspend reset, over the memory bind gave it, with its
  // rings empty and no device slots.
  bool restart(const char *&reason) {
    if (!takeOwnership(reason) || !resetController(reason)) {
      return false;
    }

    // A device reset clears the MSI-X table, so it is programmed again after.
    if (onPci_ && !pci_.programOneVector(bars_, messageAddress_, messageData_, reason)) {
      return false;
    }

    // Entry zero is the scratchpad array, which is kept.
    memset(dcbaa_.memory + sizeof(uint64_t), 0, dcbaa_.size - sizeof(uint64_t));
    commandRing_.reset();
    eventRing_.reset();
    return run(reason);
  }

  // Points a reset controller at its structures and starts it.
  bool run(const char *&reason) {
    write64(operational_, kOperationalDeviceContext, dcbaa_.physical);
    write64(operational_, kOperationalCommandRing, commandRing_.physical() | 1);
    write32(operational_, kOperationalConfigure, slots_);
    write32(interrupter_, kInterrupterModeration, 0);
    write32(interrupter_, kEventRingSegmentCount, 1);
    write64(interrupter_, kEventRingSegmentBase, erst_.physical);
    write64(interrupter_, kEventRingDequeue, eventRing_.physical());
    write32(interrupter_, kInterrupterManagement, 1 << 1);

    write32(operational_, kOperationalCommand, kCommandRun | kCommandInterruptEnable);
    if (!wait32(operational_, kOperationalStatus, kStatusHalted, 0)) {
      reason = "the controller would not run";
      return false;
    }
    return true;
  }

  void ringDoorbell(unsigned slot, unsigned target) {
    if (off_) {
      return;
    }
    std::atomic_thread_fence(std::memory_order_seq_cst);
    write32(doorbells_, slot * 4, target);
  }

  void prepareTransfer(Endpoint &endpoint, uint64_t expected, unsigned requested,
                       bool waits = false) {
    endpoint.completion = {};
    endpoint.completion.active = true;
    endpoint.completion.expected = expected;
    endpoint.completion.requested = requested;
    endpoint.completion.serial = ++completionSerial_;
    endpoint.completion.waits = waits;

    // Other transfers get a deadline; a device slower than that has stopped responding. Interrupt
    // IN endpoints' polls and patient transfers get none: waiting is their purpose, and a timeout
    // would abandon a queued TRB the controller still owns and will complete, leaving one more
    // transfer on the ring than the driver believes. Removal ends such a transfer, through
    // cancelTransfers.
    if (!waits) {
      startDeadline(endpoint.completion);
    }
  }

  TransferResult finishTransfer(Endpoint &endpoint, size_t requested) {
    auto completion = endpoint.completion;
    endpoint.completion.active = false;
    TransferResult result;
    result.stalled = completion.code == kCompletionStall;
    result.timedOut = completion.timedOut;
    result.canceled = completion.canceled;
    result.ok = (completion.code == kCompletionSuccess) || (completion.code == kCompletionShort) ||
                completion.shortPacket;
    result.arrived = completion.arrived;
    result.code = completion.code;
    if (result.ok) {
      result.transferred =
          completion.shortPacket
              ? completion.shortLength
              : static_cast<unsigned>(requested - std::min<size_t>(requested, completion.residual));
    }
    return result;
  }

  base::Async<CommandResult> command(Trb trb, bool restoring = false) {
    while (suspended_ && !restoring) {
      co_await resumed_;
    }
    Settling settling(*this);

    auto held = co_await commandLock_.lock();
    if (off_) {
      co_return CommandResult{};
    }
    commandCompletion_ = {};
    commandCompletion_.active = true;
    commandCompletion_.expected = commandRing_.enqueue(trb);
    commandCompletion_.serial = ++completionSerial_;
    startDeadline(commandCompletion_);
    ringDoorbell(0, 0);
    co_await CompletionAwaiter(commandCompletion_);
    CommandResult result{commandCompletion_.code == kCompletionSuccess, commandCompletion_.code,
                         commandCompletion_.slot};
    commandCompletion_.active = false;
    co_return result;
  }

  // Queues one of a stream's blocks, whose transfers are each `lengths` long. Each transfer has an
  // event of its own, since that is where the length it moved is, and only the block's last
  // interrupts, where the controller can hold the others' back.
  void queueBlock(Device &device, Endpoint &endpoint, size_t block,
                  const std::vector<uint32_t> &lengths) {
    auto &stream = *endpoint.stream;
    auto isochronous = endpoint.transferType() == kTransferIsochronous;
    std::vector<uint64_t> queued;
    queued.reserve(lengths.size());
    for (size_t index = 0; index < lengths.size(); ++index) {
      auto control = kInterruptOnShort | kInterruptOnCompletion;
      if (isochronous) {
        control |= trbType(kTrbIsochronous) | kStartAsSoonAsPossible;
        if (version_ >= kVersion1) {
          auto bursts =
              isochronousBursts(lengths[index], endpoint.maxPacket, maxBurst(device, endpoint));
          control |= ((bursts.count & 3) << 7) | ((bursts.last & 0xf) << 16);
        }
      } else {
        control |= trbType(kTrbNormal);
      }
      auto quiet = (index + 1 < lengths.size()) && (version_ >= kVersion1);
      const auto &place = stream.places[block * stream.transfers + index];
      queued.push_back(endpoint.ring.enqueue(
          {place.physical, lengths[index], control | (quiet ? kBlockEventInterrupt : 0)}));
    }
    stream.schedule.queued(block, queued);
  }

  // One of a stream's transfers has an event. Blocks it finishes reading are copied to the class
  // driver and queued again.
  void streamEvent(unsigned slot, Endpoint &endpoint, unsigned code, uint64_t transfer,
                   unsigned residual) {
    auto &stream = *endpoint.stream;
    if (stream.over) {
      return;
    }
    auto &device = stream.device;

    // The endpoint ran out of transfers, which name none. What was queued since starts again. What
    // the device sent meanwhile went unread, so the next block says something is missing before it.
    // A stream that sends has nothing to send meanwhile, and only what was queued as it ran out
    // needs the endpoint started again.
    if ((code == kCompletionRingOverrun) || (code == kCompletionRingUnderrun)) {
      ++stream.dropped;
      if (stream.schedule.blocks()) {
        ringDoorbell(slot, endpoint.dci);
      }
      return;
    }

    auto moved = (code == kCompletionSuccess) || (code == kCompletionShort);
    if (!moved && (endpoint.transferType() == kTransferBulk)) {
      auto stalled = code == kCompletionStall;
      if (!stalled) {
        base::logWarning("%s: the stream on endpoint %02x of USB %04x:%04x failed with completion "
                         "code %u.",
                         name_.c_str(), endpoint.address, device.vendor, device.product, code);
      }
      executor_.spawn(
          abandonStream(device, endpoint,
                        stalled ? SystemCallError::kNotReady : SystemCallError::kUnexpected, true));
      return;
    }

    StreamPacket packet{moved ? stream.transferSize - std::min(stream.transferSize, residual) : 0,
                        !moved};
    auto finished = stream.schedule.ended(transfer, packet);
    if (stream.sends) {
      for (const auto &block : finished) {
        stream.sending &= ~(uint64_t{1} << block.block);
      }
      if (!finished.empty()) {
        stream.changed.notify();
      }
      return;
    }
    const std::vector<uint32_t> whole(stream.transfers, stream.transferSize);
    for (auto &block : finished) {
      fillBlock(stream, block);
      queueBlock(device, endpoint, block.block, whole);
    }
    if (!finished.empty()) {
      ringDoorbell(slot, endpoint.dci);
      if (std::find(filledStreams_.begin(), filledStreams_.end(), endpoint.stream) ==
          filledStreams_.end()) {
        filledStreams_.push_back(endpoint.stream);
      }
    }
  }

  // Copies a finished block to one of the class driver's, its packets one after another.
  void fillBlock(Stream &stream, FinishedBlock &finished) {
    if (stream.free.empty()) {
      ++stream.dropped;
      return;
    }
    Stream::Filled filled{stream.free.front(), std::move(finished.packets), 0,
                          std::exchange(stream.dropped, 0)};
    stream.free.pop_front();
    auto *to = stream.window->memory() + size_t{filled.block} * stream.blockSize;
    for (size_t index = 0; index < filled.packets.size(); ++index) {
      auto length = filled.packets[index].length;
      memcpy(to, stream.places[finished.block * stream.transfers + index].memory, length);
      to += length;
    }
    stream.filled.push_back(std::move(filled));
  }

  // Marks a stream over, for nextBlock and events to see.
  void endStream(Stream &stream, SystemCallError reason) {
    stream.over = true;
    stream.reason = reason;
    stream.changed.notify();
  }

  // Lets go of a stream the controller is done with.
  void freeStream(Device &device, Endpoint &endpoint) {
    auto stream = std::exchange(endpoint.stream, nullptr);
    if (!stream) {
      return;
    }
    for (const auto &chunk : std::exchange(stream->memory, {})) {
      pool_.release(chunk);
    }
    if (device.slot && (activeTransfers_[device.slot][endpoint.dci] == &endpoint)) {
      activeTransfers_[device.slot][endpoint.dci] = nullptr;
    }
    stream->window.reset();
    --device.busy;
    noteActive(device);
    stream->changed.notify();
  }

  // Gives a transfer or command under way its deadline, after which it completes as timed out.
  void startDeadline(Completion &completion) {
    deadlines_.push_back({base::deadlineAfter(kDeadline), &completion, completion.serial});
    if (deadlines_.size() == 1) {
      armDeadline();
    }
  }

  // Drops the deadline of a completion that completed, rearming the timer if it was the earliest.
  void endDeadline(Completion &completion) {
    if (deadlines_.empty()) {
      return;
    }
    auto first = deadlines_.front().completion == &completion;
    std::erase_if(deadlines_,
                  [&](const Deadline &deadline) { return deadline.completion == &completion; });
    if (first) {
      armDeadline();
    }
  }

  // Arms the timer for the earliest deadline, the first, since every one is the same time off; or,
  // with none, so that it never fires, since a fired timer stays signaled until armed again.
  void armDeadline() {
    deadlineTimer_.set(deadlines_.empty() ? base::kForever : deadlines_.front().at);
  }

  base::Task watchDeadlines() {
    for (;;) {
      auto status = co_await base::Awaitable(executor_, deadlineTimer_.handle());
      if (status != SystemCallError::kSuccess) {
        base::logError("%s deadline wait failed: %u.", name_.c_str(),
                       static_cast<unsigned>(status));
        co_return;
      }

      auto now = base::MonotonicClock::now();
      while (!deadlines_.empty() && (deadlines_.front().at <= now)) {
        auto passed = deadlines_.front();
        deadlines_.erase(deadlines_.begin());
        auto &completion = *passed.completion;
        // One for an earlier use of the completion that was reset rather than completed.
        if (!completion.active || completion.done || (completion.serial != passed.serial)) {
          continue;
        }
        base::logError("%s timed out waiting for TRB %llx (%u bytes): USBSTS %08x, IMAN %08x, "
                       "event dequeue %llx.",
                       name_.c_str(), static_cast<unsigned long long>(completion.expected),
                       completion.requested, read32(operational_, kOperationalStatus),
                       read32(interrupter_, kInterrupterManagement),
                       static_cast<unsigned long long>(eventRing_.dequeue()));
        completion.timedOut = true;
        complete(completion);
      }
      armDeadline();
    }
  }

  void drainEvents() {
    Trb event;
    while (eventRing_.take(event)) {
      auto type = (event.control >> 10) & 0x3f;
      auto code = event.status >> 24;
      if (type == kTrbCommandCompletion) {
        auto pointer = event.parameter & ~uint64_t{0xf};
        if (commandCompletion_.active && (pointer == commandCompletion_.expected)) {
          commandCompletion_.code = code;
          commandCompletion_.slot = event.control >> 24;
          complete(commandCompletion_);
        }
      } else if (type == kTrbTransferEvent) {
        auto slot = event.control >> 24;
        auto dci = (event.control >> 16) & 0x1f;
        if ((slot <= kMaximumSlots) && (dci < 32)) {
          auto endpoint = activeTransfers_[slot][dci];
          if (endpoint && endpoint->stream) {
            streamEvent(slot, *endpoint, code, event.parameter & ~uint64_t{0xf},
                        event.status & 0xffffff);
          } else if (endpoint && endpoint->completion.active) {
            // A poll that fails while suspending, as one to a device whose root port was suspended
            // may, stays pending, and resume queues it again.
            if (suspended_ && endpoint->completion.waits && (code != kCompletionSuccess) &&
                (code != kCompletionShort)) {
              continue;
            }

            auto pointer = event.parameter & ~uint64_t{0xf};
            auto residual = event.status & 0xffffff;
            auto stopped = (code == kCompletionStopped) ||
                           (code == kCompletionStoppedLengthInvalid) ||
                           (code == kCompletionStoppedShort);

            // Stopping an endpoint can instead cut the transaction under way short with an error
            // that halts it, which suspendDevice resets; the waiting transfer stays pending.
            if (endpoint->stopping && endpoint->completion.waits && !stopped &&
                (code != kCompletionSuccess) && (code != kCompletionShort)) {
              endpoint->stopError = code;
              continue;
            }

            // Stopping an endpoint for a selective suspend ends what it was doing. A waiting
            // transfer that had moved nothing stays pending, and suspendDevice points the endpoint
            // back at it; one that had moved something completes with that, as if short.
            if (stopped) {
              auto requested = endpoint->completion.requested;
              auto moved = (code == kCompletionStoppedLengthInvalid)
                               ? 0u
                               : requested - std::min(requested, residual);
              if (!endpoint->completion.waits || !moved ||
                  (pointer != endpoint->completion.expected)) {
                continue;
              }
              endpoint->completion.shortPacket = true;
              endpoint->completion.shortLength = moved;
              code = kCompletionShort;
            }
            if (code == kCompletionShort) {
              endpoint->completion.shortPacket = true;
              endpoint->completion.shortLength = endpoint->completion.requested -
                                                 std::min(endpoint->completion.requested, residual);
              endpoint->completion.residual = residual;
              if (pointer != endpoint->completion.expected) {
                continue;
              }
            }
            endpoint->completion.code = code;
            endpoint->completion.residual = residual;
            complete(endpoint->completion);
            activeTransfers_[slot][dci] = nullptr;
          }
        }
      } else if (type == kTrbPortStatus) {
        portChangePending_ = true;
      }
    }
  }

  base::Task pump() {
    for (;;) {
      auto status = co_await base::Awaitable(executor_, interrupt_);

      // One from a controller that is off waits, its line masked, for it to be on.
      while (off_ && !gone_) {
        co_await resumed_;
      }
      if (off_) {
        co_return;
      }
      if (status != SystemCallError::kSuccess) {
        base::logError("%s interrupt wait failed: %u.", name_.c_str(),
                       static_cast<unsigned>(status));
        co_return;
      }

      // Clear USBSTS.EINT before IMAN.IP, while EHB still suppresses new interrupts.
      write32(operational_, kOperationalStatus, kStatusEventInterrupt);
      write32(interrupter_, kInterrupterManagement,
              read32(interrupter_, kInterrupterManagement) | kInterruptPending);
      (void)read32(interrupter_, kInterrupterManagement);

      for (;;) {
        draining_ = true;
        drainEvents();
        draining_ = false;

        // Acknowledging discards accumulated kernel notifications, so it precedes the write that
        // clears the busy flag: after that write the controller may raise an interrupt that must
        // not be lost. What it says of the arrival goes on the transfers the drain completed, whose
        // waiters run only after this. Events read without an interrupt of their own have no
        // arrival, and a stream's blocks, which have to be in order, then take the time they were
        // read: before the acknowledgement, so that no later arrival comes before it.
        auto read = std::chrono::duration_cast<std::chrono::microseconds>(
            base::MonotonicClock::now().time_since_epoch());
        auto arrived = interrupt_.acknowledge();
        auto filledAt = arrived ? arrived : static_cast<uint64_t>(read.count());
        for (auto *completion : completed_) {
          completion->arrived = arrived;
        }
        completed_.clear();
        for (auto &stream : std::exchange(filledStreams_, {})) {
          for (auto &filled : stream->filled) {
            filled.time = filled.time ? filled.time : filledAt;
          }
          stream->changed.notify();
        }
        write64(interrupter_, kEventRingDequeue, eventRing_.dequeue() | kEventHandlerBusy);
        (void)read32(interrupter_, kInterrupterManagement);

        // An event posted between the drain above and clearing the busy flag raises no further
        // interrupt: it was suppressed while the flag was set, and the acknowledgement discarded
        // any notification it did send. Check again, and leave only with the ring empty and the
        // flag clear, the state in which a new event does interrupt. Otherwise the driver would
        // wait forever for a completion already in memory.
        if (!eventRing_.pending()) {
          break;
        }
      }

      lookAtRootPorts();
    }
  }

  void complete(Completion &completion) {
    completion.done = true;
    endDeadline(completion);
    if (draining_) {
      completed_.push_back(&completion);
    }
    if (completion.waiter) {
      executor_.ready(std::exchange(completion.waiter, {}));
    }
  }

  void cancelCompletion(Completion &completion) {
    if (completion.active && !completion.done) {
      completion.canceled = true;
      complete(completion);
    }
  }

  void cancelTransfers(Device &device) {
    cancelCompletion(device.control.completion);
    for (auto &endpoint : device.endpoints) {
      cancelCompletion(endpoint.completion);
      if (endpoint.stream && !endpoint.stream->over) {
        endStream(*endpoint.stream, SystemCallError::kCanceled);
      }
    }
    for (unsigned dci = 0; dci < 32; ++dci) {
      activeTransfers_[device.slot][dci] = nullptr;
    }
  }

  base::Async<bool> removeDevice(Device &device) {
    if (!device.connected) {
      co_return true;
    }
    device.connected = false;
    cancelTransfers(device);
    base::logInfo("%s disconnected USB %04x:%04x on root port %u, slot %u.", name_.c_str(),
                  device.vendor, device.product, device.rootPort, device.slot);

    for (auto &candidate : devices_) {
      if (candidate->connected && (candidate->parent == &device)) {
        (void)co_await removeDevice(*candidate);
      }
    }

    for (auto &interface : device.interfaces) {
      if (interface.publication) {
        auto request = manager_->removeRequest();
        request.setDeviceId(interface.publication);
        (void)co_await request.send();
        interface.publication = 0;
      }
      for (auto server : interface.servers) {
        usbServers_[server]->close();
      }
    }

    co_return co_await releaseSlot(device);
  }

  // Disables the device's slot and returns its memory to the pool, for a device removed or one
  // that failed partway through enumeration. Slot zero is a device lost in a suspend, whose slot
  // the reset controller no longer has.
  base::Async<bool> releaseSlot(Device &device) {
    auto disabled = CommandResult{true, kCompletionSuccess, 0};
    if (device.slot) {
      disabled = co_await command({0, 0, trbType(kTrbDisableSlot) | (device.slot << 24)});
      reinterpret_cast<uint64_t *>(dcbaa_.memory)[device.slot] = 0;
    }
    device.control.ring.release(pool_);
    for (auto &endpoint : device.endpoints) {
      freeStream(device, endpoint);
      endpoint.ring.release(pool_);
      pool_.release(endpoint.bounce);
      endpoint.bounce = {};
    }
    pool_.release(device.bounce);
    pool_.release(device.inputContext);
    pool_.release(device.deviceContext);
    device.bounce = {};
    device.inputContext = {};
    device.deviceContext = {};
    co_return disabled.ok;
  }

  // Waits out the probe's period after a step of a suspend to idle, and logs how the package
  // rested.
  base::Async<bool> measure(base::SuspendProbe &probe, std::string step) {
    probe.begin();
    (void)co_await delay(static_cast<uint64_t>(std::chrono::microseconds(probe.period()).count()));
    probe.report(step);
    co_return true;
  }

  base::Async<bool> delay(uint64_t microseconds) {
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::microseconds(microseconds));
    (void)co_await base::Awaitable(executor_, timer.handle());
    co_return true;
  }

  uint32_t port(unsigned number) const {
    if (off_ || unplugged_) {
      return 0;
    }
    return read32(operational_, kOperationalPortBase + (number - 1) * kPortStride);
  }

  void writePort(unsigned number, uint32_t value) {
    if (off_ || unplugged_) {
      return;
    }
    write32(operational_, kOperationalPortBase + (number - 1) * kPortStride, value);
  }

  // A device need not answer for 10 ms after its port's reset ends (USB 2.0 7.1.7.5, TRSTRCY), and
  // the address command is the first thing sent it. Linux waits 50 ms, as here.
  static constexpr uint64_t kResetRecovery = 50000;

  // Callers wait kResetRecovery before addressing the device.
  bool resetPort(unsigned number) {
    auto status = port(number);
    if (!(status & kPortConnected)) {
      return false;
    }
    writePort(number, (status & kPortNeutral) | kPortReset | (status & kPortChangeBits));
    for (unsigned attempt = 0; attempt < 10000000; ++attempt) {
      status = port(number);
      if (!(status & kPortConnected)) {
        return false;
      }
      if (!(status & kPortReset) && (status & kPortEnabled)) {
        writePort(number, (status & kPortNeutral) | (status & kPortChangeBits));
        return true;
      }
      relax();
    }
    return false;
  }

  uint32_t *inputContext(Device &device, unsigned index) {
    return reinterpret_cast<uint32_t *>(device.inputContext.memory + index * contextSize_);
  }

  uint32_t *deviceContext(Device &device, unsigned index) {
    return reinterpret_cast<uint32_t *>(device.deviceContext.memory + index * contextSize_);
  }

  // The endpoint's state as the controller keeps it in the output device context (xHCI 1.2,
  // 6.2.3), which says why a command answered kCompletionContextState.
  static constexpr unsigned kEndpointRunning = 1;
  static constexpr unsigned kEndpointHalted = 2;
  static constexpr unsigned kEndpointStopped = 3;
  unsigned endpointState(Device &device, const Endpoint &endpoint) {
    return deviceContext(device, endpoint.dci)[0] & 7;
  }

  static const char *endpointStateName(unsigned state) {
    static const char *const kNames[] = {"disabled", "running", "halted", "stopped", "in error"};
    return (state < std::size(kNames)) ? kNames[state] : "in a reserved state";
  }

  void buildSlotContext(Device &device, uint32_t *slot, unsigned entries) {
    memset(slot, 0, contextSize_);
    slot[0] = (device.route & 0xfffff) | ((device.speed & 0xf) << 20) |
              (device.hubMultiTt ? 1u << 25 : 0) | (device.hub ? 1u << 26 : 0) |
              ((entries & 0x1f) << 27);
    slot[1] = ((device.rootPort & 0xff) << 16) | ((device.hubPorts & 0xff) << 24);
    slot[2] = (device.ttHubSlot & 0xff) | ((device.ttPort & 0xff) << 8) |
              ((device.hub && (device.speed == 3) ? device.hubTtThink : 0) << 16);
  }

  unsigned endpointType(uint8_t address, uint8_t attributes) {
    auto transfer = attributes & 3;
    auto input = (address & 0x80) != 0;
    if (transfer == 0) {
      return 4;
    }
    if (transfer == 1) {
      return input ? 5 : 1;
    }
    if (transfer == 2) {
      return input ? 6 : 2;
    }
    return input ? 7 : 3;
  }

  // The endpoint context's Interval: the period as a power of two of 125 µs. A high- or
  // SuperSpeed endpoint's bInterval is that exponent plus one, and a full-speed isochronous one's
  // the same of milliseconds. A low- or full-speed interrupt endpoint's counts milliseconds, eight
  // units each, rounded down to a power of two as Linux does, and the controller takes only 3 to 10
  // for those (xHCI 1.2, 6.2.3.6).
  unsigned encodedInterval(const Device &device, const Endpoint &endpoint) {
    if (endpoint.transferType() == kTransferBulk) {
      return 0;
    }
    if (device.speed >= 3) {
      return std::clamp<unsigned>(endpoint.interval, 1, 16) - 1;
    }
    if (endpoint.transferType() == kTransferIsochronous) {
      return std::clamp<unsigned>(endpoint.interval, 1, 16) - 1 + 3;
    }
    unsigned value = std::max<unsigned>(1, endpoint.interval) * 8;
    unsigned exponent = 0;
    while ((2u << exponent) <= value) {
      ++exponent;
    }
    return std::clamp(exponent, 3u, 10u);
  }

  // The endpoint context's Max Burst Size, less one. A high-speed periodic endpoint's further
  // transactions a microframe, which wMaxPacketSize carries where a SuperSpeed companion has Mult,
  // are its burst (xHCI 1.2, 6.2.3.4).
  static unsigned maxBurst(const Device &device, const Endpoint &endpoint) {
    if (device.speed >= 4) {
      return endpoint.maxBurst;
    }
    auto periodic = (endpoint.transferType() == kTransferInterrupt) ||
                    (endpoint.transferType() == kTransferIsochronous);
    return ((device.speed == 3) && periodic) ? endpoint.mult & 3u : 0;
  }

  void buildEndpointContext(Device &device, Endpoint &endpoint, uint32_t *context) {
    memset(context, 0, contextSize_);
    auto type = endpointType(endpoint.address, endpoint.attributes);
    auto interval = encodedInterval(device, endpoint);
    auto periodic = (endpoint.transferType() == kTransferInterrupt) ||
                    (endpoint.transferType() == kTransferIsochronous);

    // Mult is SuperSpeed's.
    unsigned mult = (device.speed >= 4) ? endpoint.mult & 3 : 0;
    unsigned burst = maxBurst(device, endpoint);
    unsigned esit = periodic ? intervalBytes(device, endpoint) : 0;

    // Isochronous transfers are not repeated, so they have no error count, and take their
    // interval's bytes whole.
    auto isochronous = endpoint.transferType() == kTransferIsochronous;
    unsigned errors = isochronous ? 0 : 3;
    unsigned average = isochronous ? std::min(esit, 0xffffu) : endpoint.maxPacket;

    context[0] = (mult << 8) | ((interval & 0xff) << 16) | ((esit >> 16) << 24);
    context[1] =
        (errors << 1) | ((type & 7) << 3) | (burst << 8) | (uint32_t{endpoint.maxPacket} << 16);
    auto dequeue = endpoint.ring.physical() | 1;
    context[2] = static_cast<uint32_t>(dequeue);
    context[3] = static_cast<uint32_t>(dequeue >> 32);
    context[4] = std::max<unsigned>(8, average) | ((esit & 0xffff) << 16);
  }

  Endpoint *hubInterruptEndpoint(Device &device) {
    for (auto &interface : device.interfaces) {
      if (interface.classCode != 9) {
        continue;
      }
      for (auto address : interface.endpoints) {
        auto endpoint = findEndpoint(device, address);
        if (endpoint && endpoint->pollsIndefinitely()) {
          return endpoint;
        }
      }
    }
    return nullptr;
  }

  // `restoring` throughout the hub requests is resume's, as for controlTransfer.
  base::Async<bool> hubFeature(Device &hub, unsigned portNumber, uint16_t feature, bool set,
                               bool restoring = false) {
    SetupPacket setup{0x23, set ? kRequestSetFeature : kRequestClearFeature, feature,
                      static_cast<uint16_t>(portNumber), 0};
    auto result = co_await controlTransfer(hub, setup, nullptr, restoring);
    co_return result.ok;
  }

  base::Async<uint32_t> hubPortStatus(Device &hub, unsigned portNumber, bool restoring = false) {
    uint8_t bytes[4] = {};
    SetupPacket setup{0xa3, 0, 0, static_cast<uint16_t>(portNumber), sizeof(bytes)};
    auto result = co_await controlTransfer(hub, setup, bytes, restoring);
    if (!result.ok || (result.transferred < sizeof(bytes))) {
      co_return 0xffffffffu;
    }
    co_return uint32_t{bytes[0]} | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2]} << 16) |
        (uint32_t{bytes[3]} << 24);
  }

  base::Async<bool> clearHubChanges(Device &hub, unsigned portNumber, uint32_t status,
                                    bool restoring = false) {
    auto changes = status >> 16;
    for (unsigned bit = 0; bit < 8; ++bit) {
      if ((changes & (1u << bit)) &&
          !(co_await hubFeature(hub, portNumber,
                                static_cast<uint16_t>(kFeaturePortConnectionChange + bit), false,
                                restoring))) {
        co_return false;
      }
    }
    co_return true;
  }

  base::Async<unsigned> resetHubPort(Device &hub, unsigned portNumber, bool restoring = false) {
    if (!(co_await hubFeature(hub, portNumber, kFeaturePortReset, true, restoring))) {
      co_return 0;
    }
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
      (void)co_await delay(10000);
      auto status = co_await hubPortStatus(hub, portNumber, restoring);
      if ((status == 0xffffffffu) || !(status & kHubPortConnected)) {
        co_return 0;
      }
      if ((status & kHubPortEnabled) || (status & (1u << 20))) {
        (void)co_await clearHubChanges(hub, portNumber, status, restoring);
        (void)co_await delay(kResetRecovery);
        if (hub.hubSuperSpeed) {
          co_return 4;
        }
        if (status & kHubPortHighSpeed) {
          co_return 3;
        }
        co_return (status & kHubPortLowSpeed) ? 2 : 1;
      }
    }
    co_return 0;
  }

  Device *childOn(Device &hub, unsigned portNumber) {
    for (auto &candidate : devices_) {
      if (candidate->connected && (candidate->parent == &hub) &&
          (candidate->parentPort == portNumber)) {
        return candidate.get();
      }
    }
    return nullptr;
  }

  base::Async<bool> handleHubPort(Device &hub, unsigned portNumber) {
    // The hub stays awake while a device on it is found, which takes more than its own transfers.
    Busy busy(*this, hub);
    auto status = co_await hubPortStatus(hub, portNumber);
    if (status == 0xffffffffu) {
      co_return false;
    }
    (void)co_await clearHubChanges(hub, portNumber, status);

    auto existing = childOn(hub, portNumber);
    if (existing && existing->asleep && (status & kHubPortConnected) &&
        !(status & kHubPortSuspended)) {
      executor_.spawn(deviceSignaled(*existing));
    }
    if (!(status & kHubPortConnected)) {
      hub.failedHubPorts[portNumber] = false;
      if (existing) {
        (void)co_await removeDevice(*existing);
      }
      co_return true;
    }
    if (status & kHubPortConnectionChange) {
      hub.failedHubPorts[portNumber] = false;
    }
    if (existing || hub.failedHubPorts[portNumber]) {
      co_return true;
    }

    auto speed = co_await resetHubPort(hub, portNumber);
    if (!speed) {
      co_return false;
    }
    std::string failure;
    auto child = co_await enumeratePort(hub.rootPort, failure, &hub, portNumber, speed);
    if (!child) {
      base::logError("%s could not enumerate port %u of the hub on root port %u: %s.",
                     name_.c_str(), portNumber, hub.rootPort, failure.c_str());
      hub.failedHubPorts[portNumber] = true;
      co_return false;
    }
    co_return co_await acceptDevice(std::move(child));
  }

  base::Task monitorHub(Device &hub, Endpoint &endpoint) {
    std::vector<uint8_t> changes((hub.hubPorts + 1 + 7) / 8);
    while (hub.connected) {
      std::fill(changes.begin(), changes.end(), 0);
      auto result = co_await endpointTransfer(hub, endpoint, changes.data(), changes.size());
      if (result.canceled || !hub.connected) {
        co_return;
      }
      if (!result.ok) {
        if (result.stalled) {
          (void)co_await clearEndpointHalt(hub, endpoint);
        }
        (void)co_await delay(100000);
        continue;
      }
      for (unsigned portNumber = 1; portNumber <= hub.hubPorts; ++portNumber) {
        if (changes[portNumber / 8] & (1u << (portNumber % 8))) {
          (void)co_await handleHubPort(hub, portNumber);
        }
      }
    }
  }

  base::Async<bool> configureHub(Device &hub) {
    auto endpoint = hubInterruptEndpoint(hub);
    if (!endpoint) {
      co_return false;
    }

    hub.hubSuperSpeed = hub.speed >= 4;
    uint8_t descriptor[64] = {};
    auto descriptorType = hub.hubSuperSpeed ? kDescriptorSuperSpeedHub : kDescriptorHub;
    SetupPacket getHub{0xa0, kRequestGetDescriptor, static_cast<uint16_t>(descriptorType << 8), 0,
                       sizeof(descriptor)};
    auto result = co_await controlTransfer(hub, getHub, descriptor);
    if (!result.ok || (result.transferred < 7) || (descriptor[1] != descriptorType) ||
        !descriptor[2]) {
      co_return false;
    }

    hub.hub = true;
    hub.hubPorts = descriptor[2];
    hub.failedHubPorts.assign(hub.hubPorts + 1, false);
    auto characteristics = descriptor[3] | (uint16_t{descriptor[4]} << 8);
    hub.hubTtThink = (characteristics >> 5) & 3;
    for (const auto &interface : hub.interfaces) {
      if (interface.classCode == 9) {
        hub.hubMultiTt = !hub.hubSuperSpeed && (interface.protocol == 2);
        break;
      }
    }
    if (hub.hubSuperSpeed) {
      SetupPacket setDepth{0x20, kRequestSetHubDepth, static_cast<uint16_t>(hub.tier), 0, 0};
      if (!(co_await controlTransfer(hub, setDepth, nullptr)).ok) {
        co_return false;
      }
    }

    memset(hub.inputContext.memory, 0, kPageSize);
    inputContext(hub, 0)[1] = 1;
    buildSlotContext(hub, inputContext(hub, 1),
                     static_cast<unsigned>(deviceContext(hub, 0)[0] >> 27));
    auto evaluated = co_await command(
        {hub.inputContext.physical, 0, trbType(kTrbEvaluateContext) | (hub.slot << 24)});
    if (!evaluated.ok) {
      co_return false;
    }

    for (unsigned portNumber = 1; portNumber <= hub.hubPorts; ++portNumber) {
      if (!(co_await hubFeature(hub, portNumber, kFeaturePortPower, true))) {
        co_return false;
      }
    }
    hub.hubPowerGood = std::max<uint64_t>(2000, uint64_t{descriptor[5]} * 2000);
    (void)co_await delay(hub.hubPowerGood);
    for (unsigned portNumber = 1; portNumber <= hub.hubPorts; ++portNumber) {
      (void)co_await handleHubPort(hub, portNumber);
    }
    executor_.spawn(monitorHub(hub, *endpoint));
    co_return true;
  }

  // The speed identifiers the port status register reports, in order.
  static const char *speedName(unsigned speed) {
    switch (speed) {
    case 1:
      return "full speed";
    case 2:
      return "low speed";
    case 3:
      return "high speed";
    case 4:
      return "SuperSpeed";
    case 5:
      return "SuperSpeed+";
    default:
      return "an unnamed speed";
    }
  }

  base::Async<bool> acceptDevice(std::unique_ptr<Device> device) {
    auto raw = device.get();
    raw->active = base::MonotonicClock::now();
    devices_.push_back(std::move(device));
    auto published = co_await publishInterfaces(*raw);

    // The speed belongs in the line announcing a disk, since it largely determines how long a
    // volume takes to read, and a device that negotiated below its port's capability otherwise
    // looks identical here and is just mysteriously slow later.
    base::logInfo("%s port %u has USB %04x:%04x at %s with %u published interface(s).",
                  name_.c_str(), raw->rootPort, raw->vendor, raw->product, speedName(raw->speed),
                  published);
    armIdle();
    if (hubInterruptEndpoint(*raw) && !(co_await configureHub(*raw))) {
      base::logError("%s could not configure the hub on root port %u.", name_.c_str(),
                     raw->rootPort);
      (void)co_await removeDevice(*raw);
      co_return false;
    }
    co_return true;
  }

  // Addresses and configures again a device after the controller was reset, on a new slot, as
  // enumeratePort did the first time, and queues again any interrupt poll a class driver is still
  // waiting on. A hub has its ports powered again. False if the port is empty, or holds a
  // different device. A device behind a hub is restored after the hub.
  base::Async<bool> restoreDevice(Device &device) {
    unsigned speed = 0;
    if (device.parent) {
      if (co_await settleHubPort(*device.parent, device.parentPort)) {
        speed = co_await resetHubPort(*device.parent, device.parentPort, true);
      }
    } else if (resetPort(device.rootPort)) {
      speed = (port(device.rootPort) >> 10) & 0xf;
      (void)co_await delay(kResetRecovery);
    }
    if (!speed || (speed != device.speed)) {
      co_return false;
    }

    auto enabled = co_await command({0, 0, trbType(kTrbEnableSlot)}, true);
    if (!enabled.ok || !enabled.slot || (enabled.slot > slots_)) {
      co_return false;
    }

    device.slot = enabled.slot;
    device.asleep = false;
    device.wakeEnabled = false;
    device.active = base::MonotonicClock::now();

    // The transaction translator is named by its hub's slot, which changed with it.
    if (device.parent && (device.speed <= 2)) {
      device.ttHubSlot =
          (device.parent->speed == 3) ? device.parent->slot : device.parent->ttHubSlot;
    }
    reinterpret_cast<uint64_t *>(dcbaa_.memory)[device.slot] = device.deviceContext.physical;
    memset(device.deviceContext.memory, 0, kPageSize);
    device.control.ring.reset();

    // The control endpoint's packet size is known now, so the address command carries it and no
    // evaluate command follows.
    memset(device.inputContext.memory, 0, kPageSize);
    inputContext(device, 0)[1] = 3;
    buildSlotContext(device, inputContext(device, 1), 1);
    buildEndpointContext(device, device.control, inputContext(device, 2));
    auto addressed = co_await command(
        {device.inputContext.physical, 0, trbType(kTrbAddressDevice) | (device.slot << 24)}, true);
    if (!addressed.ok) {
      co_return false;
    }
    device.address = static_cast<uint8_t>(deviceContext(device, 0)[3] >> 24);

    uint8_t descriptor[18] = {};
    SetupPacket getDevice{0x80, kRequestGetDescriptor,
                          static_cast<uint16_t>(kDescriptorDevice << 8), 0, sizeof(descriptor)};
    auto gotDevice = co_await controlTransfer(device, getDevice, descriptor, true);
    if (!gotDevice.ok || (gotDevice.transferred < sizeof(descriptor)) ||
        ((descriptor[8] | (uint16_t{descriptor[9]} << 8)) != device.vendor) ||
        ((descriptor[10] | (uint16_t{descriptor[11]} << 8)) != device.product)) {
      co_return false;
    }

    // The selected settings' endpoints, each ring emptied, then the configuration, which puts every
    // interface in setting 0, and then the settings class drivers had selected.
    std::vector<Endpoint *> selected;
    for (auto &endpoint : device.endpoints) {
      if (endpoint.configured) {
        endpoint.configured = false;
        selected.push_back(&endpoint);
      }
    }
    SetupPacket select{0x00, kRequestSetConfiguration, device.configuration, 0, 0};
    if (!(co_await reconfigure(device, {}, selected, true)) ||
        !(co_await controlTransfer(device, select, nullptr, true)).ok) {
      co_return false;
    }
    for (auto &interface : device.interfaces) {
      if (interface.alternate == 0) {
        continue;
      }
      SetupPacket setInterface{0x01, kRequestSetInterface, interface.alternate, interface.number,
                               0};
      if (!(co_await controlTransfer(device, setInterface, nullptr, true)).ok) {
        co_return false;
      }
    }

    // A hub's slot context already says it is one, from the configure command above. What it lost
    // is its depth, for a SuperSpeed hub, and power on its ports, which configureHub gave them.
    if (device.hub) {
      if (device.hubSuperSpeed) {
        SetupPacket setDepth{0x20, kRequestSetHubDepth, static_cast<uint16_t>(device.tier), 0, 0};
        if (!(co_await controlTransfer(device, setDepth, nullptr, true)).ok) {
          co_return false;
        }
      }
      for (unsigned portNumber = 1; portNumber <= device.hubPorts; ++portNumber) {
        if (!(co_await hubFeature(device, portNumber, kFeaturePortPower, true, true))) {
          co_return false;
        }
      }
      (void)co_await delay(device.hubPowerGood);
    }

    for (auto &endpoint : device.endpoints) {
      auto &completion = endpoint.completion;
      if (!endpoint.configured || !completion.waits || !completion.active || completion.done) {
        continue;
      }

      completion.expected =
          endpoint.ring.enqueue({endpoint.bounce.physical, completion.requested,
                                 trbType(kTrbNormal) | kInterruptOnShort | kInterruptOnCompletion});
      activeTransfers_[device.slot][endpoint.dci] = &endpoint;
      ringDoorbell(device.slot, endpoint.dci);
    }
    co_return true;
  }

  // On failure, `failure` says which step failed, for the caller's message.
  base::Async<std::unique_ptr<Device>> enumeratePort(unsigned rootPort, std::string &failure,
                                                     Device *parent = nullptr,
                                                     unsigned parentPort = 0,
                                                     unsigned childSpeed = 0) {
    if (!parent) {
      if (!resetPort(rootPort)) {
        failure = (port(rootPort) & kPortConnected) ? "the port did not finish its reset"
                                                    : "the device left the port as it was reset";
        co_return nullptr;
      }
      childSpeed = (port(rootPort) >> 10) & 0xf;
      (void)co_await delay(kResetRecovery);
    } else if (!parentPort || (parentPort > 15) || (parent->tier >= 5)) {
      failure = "the hub is too deep";
      co_return nullptr;
    }

    auto enabled = co_await command({0, 0, trbType(kTrbEnableSlot)});
    if (!enabled.ok || !enabled.slot || (enabled.slot > slots_)) {
      failure = "enabling a slot failed with completion code " + std::to_string(enabled.code);
      co_return nullptr;
    }

    auto device = std::make_unique<Device>(executor_);
    device->slot = enabled.slot;
    device->rootPort = rootPort;
    device->parent = parent;
    device->parentPort = parentPort;
    device->tier = parent ? parent->tier + 1 : 0;
    device->route = parent ? parent->route | (parentPort << (parent->tier * 4)) : 0;
    device->speed = childSpeed;
    if (parent && (childSpeed <= 2)) {
      if (parent->speed == 3) {
        device->ttHubSlot = parent->slot;
        device->ttPort = parentPort;
      } else {
        device->ttHubSlot = parent->ttHubSlot;
        device->ttPort = parent->ttPort;
      }
    }
    device->deviceContext = pool_.allocate(kPageSize, kPageSize, kBoundary);
    device->inputContext = pool_.allocate(kPageSize, kPageSize, kBoundary);
    device->bounce = pool_.allocate(kBounceSize, 64, kBoundary);
    device->control.dci = 1;
    device->control.maxPacket = device->speed >= 4 ? 512 : (device->speed == 3 ? 64 : 8);
    if (!device->deviceContext.memory || !device->inputContext.memory || !device->bounce.memory ||
        !device->control.ring.create(pool_)) {
      failure = "the DMA pool is full";
      (void)co_await releaseSlot(*device);
      co_return nullptr;
    }

    reinterpret_cast<uint64_t *>(dcbaa_.memory)[device->slot] = device->deviceContext.physical;
    memset(device->inputContext.memory, 0, kPageSize);
    inputContext(*device, 0)[1] = 3;
    buildSlotContext(*device, inputContext(*device, 1), 1);
    buildEndpointContext(*device, device->control, inputContext(*device, 2));

    auto addressed = co_await command(
        {device->inputContext.physical, 0, trbType(kTrbAddressDevice) | (device->slot << 24)});
    if (!addressed.ok) {
      failure = "addressing it failed with completion code " + std::to_string(addressed.code);
      (void)co_await releaseSlot(*device);
      co_return nullptr;
    }
    device->address = static_cast<uint8_t>(deviceContext(*device, 0)[3] >> 24);

    // The control endpoint's packet size, from the device descriptor, given to the controller.
    auto setPacket = [&](unsigned packet) -> base::Async<bool> {
      if (!packet || (packet == device->control.maxPacket)) {
        co_return true;
      }
      device->control.maxPacket = static_cast<uint16_t>(packet);
      memset(device->inputContext.memory, 0, kPageSize);
      inputContext(*device, 0)[1] = 1 << 1;
      buildEndpointContext(*device, device->control, inputContext(*device, 2));
      auto evaluated = co_await command(
          {device->inputContext.physical, 0, trbType(kTrbEvaluateContext) | (device->slot << 24)});
      if (!evaluated.ok) {
        failure =
            "setting its packet size failed with completion code " + std::to_string(evaluated.code);
      }
      co_return evaluated.ok;
    };

    // A low- or full-speed device's control packets are 8 to 64 bytes, which only its descriptor
    // says, and one bigger than the controller was told is an error. So the descriptor's first 8
    // bytes come first, a packet whatever the size, and say the size for the whole of it. Linux
    // reads 64 bytes at a 64-byte packet size instead, which a smaller packet ends early.
    uint8_t descriptor[18] = {};
    if (device->speed < 3) {
      SetupPacket getStart{0x80, kRequestGetDescriptor,
                           static_cast<uint16_t>(kDescriptorDevice << 8), 0, 8};
      auto gotStart = co_await controlTransfer(*device, getStart, descriptor);
      if (!gotStart.ok || (gotStart.transferred < 8) || (descriptor[1] != 1)) {
        failure = "it did not give the start of its device descriptor: " + gotStart.why();
        (void)co_await releaseSlot(*device);
        co_return nullptr;
      }
      if (!(co_await setPacket(descriptor[7]))) {
        (void)co_await releaseSlot(*device);
        co_return nullptr;
      }
    }

    SetupPacket getDevice{0x80, kRequestGetDescriptor,
                          static_cast<uint16_t>(kDescriptorDevice << 8), 0, sizeof(descriptor)};
    auto gotDevice = co_await controlTransfer(*device, getDevice, descriptor);
    if (!gotDevice.ok || (gotDevice.transferred < sizeof(descriptor)) || (descriptor[1] != 1)) {
      failure = "it did not give its device descriptor: " + gotDevice.why();
      (void)co_await releaseSlot(*device);
      co_return nullptr;
    }
    device->deviceClass = descriptor[4];
    device->deviceSubclass = descriptor[5];
    device->deviceProtocol = descriptor[6];
    device->vendor = descriptor[8] | (uint16_t{descriptor[9]} << 8);
    device->product = descriptor[10] | (uint16_t{descriptor[11]} << 8);
    device->release = descriptor[12] | (uint16_t{descriptor[13]} << 8);

    if (!(co_await setPacket(device->speed >= 4 ? 512u : descriptor[7]))) {
      (void)co_await releaseSlot(*device);
      co_return nullptr;
    }

    // Every configuration the device offers, read in turn. One that cannot be read ends the list,
    // unless it is the first.
    std::vector<ConfigurationDescription> configurations;
    auto offered = std::clamp<unsigned>(descriptor[17], 1, kMaximumConfigurations);
    for (unsigned index = 0; index < offered; ++index) {
      uint8_t header[9] = {};
      auto value = static_cast<uint16_t>((kDescriptorConfiguration << 8) | index);
      SetupPacket getHeader{0x80, kRequestGetDescriptor, value, 0, sizeof(header)};
      auto gotHeader = co_await controlTransfer(*device, getHeader, header);
      auto total = static_cast<size_t>(header[2] | (uint16_t{header[3]} << 8));
      std::vector<uint8_t> bytes;
      auto gotWhole = gotHeader;
      if (gotHeader.ok && (gotHeader.transferred >= sizeof(header)) && (total >= sizeof(header)) &&
          (total <= device->bounce.size)) {
        bytes.resize(total);
        SetupPacket getConfiguration{0x80, kRequestGetDescriptor, value, 0,
                                     static_cast<uint16_t>(total)};
        gotWhole = co_await controlTransfer(*device, getConfiguration, bytes.data());
      }
      ConfigurationDescription parsed;
      if (bytes.empty() || !gotWhole.ok || (gotWhole.transferred < total) ||
          !parseConfiguration(bytes.data(), total, parsed)) {
        if (index == 0) {
          failure = "it did not give its configuration descriptor: " + gotWhole.why();
          (void)co_await releaseSlot(*device);
          co_return nullptr;
        }
        break;
      }
      configurations.push_back(std::move(parsed));
    }

    auto chosen = chooseConfiguration(device->deviceClass, configurations);
    auto &configuration = configurations[chosen];
    if (configurations.size() > 1) {
      base::logInfo("%s: USB %04x:%04x offers %zu configurations; selecting value %u, whose first "
                    "interface is %02x:%02x:%02x.",
                    name_.c_str(), device->vendor, device->product, configurations.size(),
                    configuration.value, configuration.firstClass, configuration.firstSubclass,
                    configuration.firstProtocol);
    }
    device->configuration = configuration.value;
    device->remoteWakeup = (configuration.attributes & kConfigurationRemoteWakeup) != 0;

    for (auto &described : configuration.interfaces) {
      auto &interface = device->interfaces.emplace_back();
      interface.number = described.number;
      for (auto &setting : described.alternates) {
        auto &alternate = interface.alternates.emplace_back();
        for (const auto &found : setting.endpoints) {
          auto &endpoint = device->endpoints.emplace_back();
          endpoint.address = found.address;
          endpoint.attributes = found.attributes;
          endpoint.maxPacket = found.maxPacket;
          endpoint.mult = found.mult;
          endpoint.interval = found.interval;
          endpoint.maxBurst = found.maxBurst;
          endpoint.bytesPerInterval = found.bytesPerInterval;
          endpoint.dci = (endpoint.address & 0xf) * 2 + ((endpoint.address & 0x80) ? 1 : 0);
          if (!endpoint.dci || (endpoint.dci >= 32)) {
            failure = "an endpoint is invalid";
            (void)co_await releaseSlot(*device);
            co_return nullptr;
          }
          alternate.endpoints.push_back(&endpoint);
        }
        alternate.description = std::move(setting);
        if (alternate.description.setting == 0) {
          interface.current = interface.alternates.size() - 1;
        }
      }

      // Published by setting 0, which is what the device runs until told otherwise.
      auto &selected = interface.alternates[interface.current];
      interface.alternate = selected.description.setting;
      interface.classCode = selected.description.classCode;
      interface.subclass = selected.description.subclass;
      interface.protocol = selected.description.protocol;
      for (auto *endpoint : selected.endpoints) {
        interface.endpoints.push_back(endpoint->address);
      }
    }

    std::vector<Endpoint *> initial;
    for (auto &interface : device->interfaces) {
      for (auto *endpoint : interface.alternates[interface.current].endpoints) {
        initial.push_back(endpoint);
      }
    }
    if (!(co_await reconfigure(*device, {}, initial, false))) {
      failure = "configuring its endpoints failed, or the DMA pool is full";
      (void)co_await releaseSlot(*device);
      co_return nullptr;
    }

    SetupPacket select{0x00, kRequestSetConfiguration, device->configuration, 0, 0};
    auto selected = co_await controlTransfer(*device, select, nullptr);
    if (!selected.ok) {
      failure = "it refused its configuration";
      (void)co_await releaseSlot(*device);
      co_return nullptr;
    }
    co_return device;
  }

  // Root ports do not report attached devices as soon as the controller starts. USB debounces a
  // connection for 100 ms, and a SuperSpeed port spends about as long training its link, so the
  // first look at a machine with a disk attached sees an empty port. The hot-plug path does not
  // recover this: the report at the end of this scan tells the manager enumeration is complete, and
  // mounting the system volume waits on it, so a disk arriving later arrives after the boot has
  // given up.
  //
  // So ports are sampled until the deadline rather than once. How long a port takes depends on the
  // device and cable, and a fixed wait would be the same guess, less visibly. A machine with
  // nothing attached pays the deadline once, at boot.
  static constexpr uint64_t kPortPollInterval = 20000;
  static constexpr uint64_t kPortSettleDeadline = 500000;

  // A port reset with the controller, or powered again on a hub, shows the device on it only once
  // it has seen it again, as at bind: USB 2 debounces the connection, and a SuperSpeed link trains
  // from the start, its port reading empty until the link is up. Resume watches each port that had
  // a device until it shows one again, for as long as Linux's wait_for_connected does; only a port
  // whose device was taken away while the machine slept waits out the deadline.
  static constexpr uint64_t kResumeSettleDeadline = 2000000;

  // Brings back a SuperSpeed root port whose link failed, most often while it trained with a device
  // just found. That leaves the link Inactive or in Compliance mode and the port reading empty, and
  // only a warm reset brings it out of either. The port reports a change when the reset ends, and
  // when the link fails again. It is given kTrainingTries, and as many again once it has had a
  // device or some time has passed, by when it may be another device.
  static constexpr unsigned kTrainingTries = 3;
  static constexpr auto kTrainingForgotten = std::chrono::seconds(10);

  void rescueRootPort(unsigned number) {
    auto status = port(number);
    auto link = linkState(status);
    auto &training = training_[number];
    if (status & kPortConnected) {
      training = {};
      return;
    }
    if ((status & kPortReset) || ((link != kLinkInactive) && (link != kLinkCompliance))) {
      return;
    }
    auto now = base::MonotonicClock::now();
    if (training.tries && (now - training.last > kTrainingForgotten)) {
      training = {};
    }
    if (training.tries > kTrainingTries) {
      return;
    }
    ++training.tries;
    training.last = now;
    if (training.tries > kTrainingTries) {
      base::logWarning("%s: the USB 3 link of root port %u keeps failing (status %08x).",
                       name_.c_str(), number, status);
      return;
    }
    base::logInfo("%s: resetting root port %u, whose USB 3 link failed (status %08x).",
                  name_.c_str(), number, status);
    writePort(number, (status & kPortNeutral) | kPortWarmReset);
  }

  // Waits for every root port that had a device to show one again, and returns how long that took.
  base::Async<uint64_t> settleRootPorts() {
    std::fill(training_.begin(), training_.end(), Training{});
    std::vector<unsigned> waiting;
    for (auto &device : devices_) {
      if (device->connected && !device->parent) {
        waiting.push_back(device->rootPort);
      }
    }
    uint64_t waited = 0;
    for (;;) {
      std::erase_if(waiting, [&](unsigned number) { return (port(number) & kPortConnected) != 0; });
      for (auto number : waiting) {
        rescueRootPort(number);
      }
      if (waiting.empty() || (waited >= kResumeSettleDeadline)) {
        co_return waited;
      }
      (void)co_await delay(kPortPollInterval);
      waited += kPortPollInterval;
    }
  }

  // The same for a port on a hub that resume powered again. False if it shows no device by the
  // deadline, or the hub does not answer.
  base::Async<bool> settleHubPort(Device &hub, unsigned portNumber) {
    for (uint64_t waited = 0;; waited += kPortPollInterval) {
      auto status = co_await hubPortStatus(hub, portNumber, true);
      if (status == 0xffffffffu) {
        co_return false;
      }
      if (status & kHubPortConnected) {
        co_return true;
      }
      if (waited >= kResumeSettleDeadline) {
        co_return false;
      }
      (void)co_await delay(kPortPollInterval);
    }
  }

  base::Task initialScan() {
    std::vector<bool> attempted(ports_ + 1, false);

    for (uint64_t waited = 0; waited < kPortSettleDeadline; waited += kPortPollInterval) {
      (void)co_await delay(kPortPollInterval);

      for (unsigned portNumber = 1; portNumber <= ports_; ++portNumber) {
        rescueRootPort(portNumber);
        if (attempted[portNumber] || !(port(portNumber) & kPortConnected)) {
          continue;
        }

        // Once per port however long the scan takes: a port that failed to enumerate is not retried
        // every interval; hot plug handles later attempts.
        attempted[portNumber] = true;

        std::string failure;
        auto device = co_await enumeratePort(portNumber, failure);
        if (!device) {
          reportEnumerationFailure(portNumber, failure);
          continue;
        }
        (void)co_await acceptDevice(std::move(device));
      }
    }

    auto response = co_await manager_->enumeratedRequest().send();
    if (!response.ok()) {
      base::logError("%s could not complete its initial scan.", name_.c_str());
    }
    initialScanComplete_ = true;
    lookAtRootPorts();
    co_return;
  }

  Device *rootDevice(unsigned portNumber) {
    for (auto &device : devices_) {
      if (device->connected && !device->parent && (device->rootPort == portNumber)) {
        return device.get();
      }
    }
    return nullptr;
  }

  // A connection is enumerated only once it has held for 100 ms, as USB 2 requires of a host and as
  // Linux's hub_port_debounce does, sampling every 25 ms for at most 1.5 s. Besides a plug bouncing
  // on its way in, this passes over a SuperSpeed device appearing for a moment on its connector's
  // USB 2 port, as one may while its link trains on waking. True if the port settled connected.
  static constexpr uint64_t kDebounceStep = 25000;
  static constexpr uint64_t kDebounceStable = 100000;
  static constexpr uint64_t kDebounceDeadline = 1500000;

  base::Async<bool> debounceRootPort(unsigned number) {
    auto connected = (port(number) & kPortConnected) != 0;
    uint64_t stable = 0;
    for (uint64_t waited = 0; waited < kDebounceDeadline; waited += kDebounceStep) {
      (void)co_await delay(kDebounceStep);
      auto status = port(number);
      auto now = (status & kPortConnected) != 0;
      if ((status & kPortConnectChange) || (now != connected)) {
        if (status & kPortConnectChange) {
          writePort(number, (status & kPortNeutral) | kPortConnectChange);
        }
        connected = now;
        stable = 0;
        continue;
      }
      stable += kDebounceStep;
      if (stable >= kDebounceStable) {
        co_return connected;
      }
    }
    co_return false;
  }

  // A device that left while it was being enumerated is not an error: the scan finds the port
  // empty next time, or the device on the connector's other port. One still there is not tried
  // again until it is plugged in again (see serviceRootChanges).
  void reportEnumerationFailure(unsigned number, const std::string &failure) {
    auto status = port(number);
    if (status & kPortConnected) {
      failedRootPorts_[number] = true;
      base::logError("%s could not enumerate root port %u (status %08x): %s.", name_.c_str(),
                     number, status, failure.c_str());
    } else {
      base::logInfo("%s: the device on root port %u left while being enumerated (status %08x): %s.",
                    name_.c_str(), number, status, failure.c_str());
    }
  }

  base::Task serviceRootChanges() {
    while (portChangePending_) {
      portChangePending_ = false;
      for (unsigned portNumber = 1; portNumber <= ports_; ++portNumber) {
        auto status = port(portNumber);
        if (status & kPortChangeBits) {
          writePort(portNumber, (status & kPortNeutral) | (status & kPortChangeBits));
        }
        rescueRootPort(portNumber);
        auto existing = rootDevice(portNumber);
        if (!(status & kPortConnected)) {
          failedRootPorts_[portNumber] = false;
          if (existing) {
            (void)co_await removeDevice(*existing);
          }
          continue;
        }
        if (existing && existing->asleep && (linkState(status) != kLinkU3)) {
          executor_.spawn(deviceSignaled(*existing));
        }

        // Resetting a port to enumerate it reports a change, so without this a device that fails
        // enumeration would be enumerated again for as long as it fails. Only a new connection
        // brings a second try.
        if (status & kPortConnectChange) {
          failedRootPorts_[portNumber] = false;
        }
        if (existing || failedRootPorts_[portNumber] || !(co_await debounceRootPort(portNumber))) {
          continue;
        }
        std::string failure;
        auto device = co_await enumeratePort(portNumber, failure);
        if (!device) {
          reportEnumerationFailure(portNumber, failure);
        } else if (!(co_await acceptDevice(std::move(device)))) {
          base::logError("%s could not publish the device on root port %u.", name_.c_str(),
                         portNumber);
        }
      }
    }
    rootChangeRunning_ = false;
    lookAtRootPorts();
    settled_.notify();
  }

  // Selective suspend (USB 2.0, 7.1.7.6 and 11.9). A USB 2 device suspends once nothing has moved
  // on it for kIdleDelay, which is Linux's autosuspend delay, if every interface a driver holds
  // allows it; a hub as soon as the last device behind it does (see suspendDevice). Waiting
  // transfers stay pending, the device or hub told it may signal a remote wakeup, which ends the
  // suspend from its side: a root port reports Resume through a port status change, and an awake
  // hub reports a port that resumed through its status change endpoint. Any other transfer resumes
  // the device, and every hub before it, from the host's side. Only USB 2 is suspended, since
  // SuperSpeed signals a function wake differently. Suspends and resumes run one at a time, under
  // powerLock_; a device that is awake has every hub before it awake.
  static constexpr auto kIdleDelay = std::chrono::seconds(2);
  static constexpr auto kIdleSlack = std::chrono::milliseconds(250);

  // How long a resume is signaled before the port is told to end it (TDRSMDN is 20 ms; Linux's
  // USB_RESUME_TIMEOUT is 40 ms, since some devices want longer), how long a device is given
  // before its first transfer after one (TRSMRCY), and how long it is given to suspend once its
  // hub port is told to, or its root port says it has, all in microseconds.
  static constexpr uint64_t kResumeSignaling = 40000;
  static constexpr uint64_t kResumeRecovery = 10000;
  static constexpr uint64_t kSuspendSettle = 10000;

  // How long a hub port is waited for to finish a resume the host asked for, in microseconds.
  static constexpr uint64_t kHubResumeDeadline = 100000;

  // Keeps a device awake while a transfer that is not a waiting one is under way, and counts it as
  // activity once that is done.
  class Busy {
  public:
    Busy(Controller &controller, Device &device) : controller_(controller), device_(device) {
      ++device_.busy;
    }
    Busy(const Busy &) = delete;
    Busy &operator=(const Busy &) = delete;
    ~Busy() {
      --device_.busy;
      controller_.noteActive(device_);
    }

  private:
    Controller &controller_;
    Device &device_;
  };

  // Something moved on the device, so its idle time starts again. The timer is armed if it was not,
  // and otherwise finds this when it fires.
  void noteActive(Device &device) {
    device.active = base::MonotonicClock::now();
    if ((idleAt_ == base::kForever) && canSleep(device)) {
      armIdle();
    }
  }

  // Whether a transfer that waits for the device is pending on one of its endpoints.
  static bool waitsOn(const Device &device) {
    return std::any_of(device.endpoints.begin(), device.endpoints.end(), [](const auto &endpoint) {
      return endpoint.completion.active && !endpoint.completion.done && endpoint.completion.waits;
    });
  }

  // Whether the device may be suspended now, however long it has been idle.
  bool canSleep(const Device &device) const {
    if (suspended_ || !device.connected || !device.slot || device.asleep || device.sleepless ||
        !device.speed || (device.speed > 3) || device.busy) {
      return false;
    }
    for (const auto &interface : device.interfaces) {
      if (interface.claimed && !interface.allowsSuspend) {
        return false;
      }
    }
    if (device.hub) {
      for (const auto &candidate : devices_) {
        if (candidate->connected && (candidate->parent == &device) && !candidate->asleep) {
          return false;
        }
      }
    }
    return device.remoteWakeup || !(device.hub || waitsOn(device));
  }

  // Arms the idle timer for the first device that may suspend, or so that it never fires.
  void armIdle() {
    auto earliest = base::kForever;
    for (const auto &device : devices_) {
      if (canSleep(*device)) {
        earliest = std::min(earliest, device->active + kIdleDelay);
      }
    }
    if (earliest == idleAt_) {
      return;
    }
    idleAt_ = earliest;
    if (earliest == base::kForever) {
      idleTimer_.set(earliest);
    } else {
      idleTimer_.set(earliest, kIdleSlack);
    }
  }

  base::Task watchIdle() {
    for (;;) {
      auto status = co_await base::Awaitable(executor_, idleTimer_.handle());
      if (status != SystemCallError::kSuccess) {
        base::logError("%s idle wait failed: %u.", name_.c_str(), static_cast<unsigned>(status));
        co_return;
      }

      // The timer stays signaled until armed again, which armIdle below does whatever it finds.
      idleAt_ = base::Deadline::min();
      {
        auto held = co_await powerLock_.lock();
        // From the end, so that a device suspends before the hub it is behind is considered.
        for (auto index = devices_.size(); index-- > 0;) {
          auto &device = *devices_[index];
          if (canSleep(device) && (device.active + kIdleDelay <= base::MonotonicClock::now())) {
            (void)co_await suspendDevice(device);
          }
        }
      }
      armIdle();
    }
  }

  // Tells a device whether it may signal a remote wakeup (USB 2.0, 9.4.1 and 9.4.9).
  base::Async<bool> setRemoteWakeup(Device &device, bool enabled) {
    SetupPacket setup{0x00, enabled ? kRequestSetFeature : kRequestClearFeature,
                      kFeatureDeviceRemoteWakeup, 0, 0};
    auto result = co_await controlTransfer(device, setup, nullptr, true);
    if (result.ok) {
      device.wakeEnabled = enabled;
    } else {
      base::logWarning("%s: USB %04x:%04x would not %s remote wakeup: %s.", name_.c_str(),
                       device.vendor, device.product, enabled ? "enable" : "disable",
                       result.why().c_str());
    }
    co_return result.ok;
  }

  // Suspends an idle device, with powerLock_ held: tells it whether it may signal a remote wakeup,
  // stops the endpoints whose transfers are waiting, so that the controller stops polling them, and
  // suspends its port. A device or port that refuses is resumed again and not asked again.
  base::Async<bool> suspendDevice(Device &device) {
    auto wanted = device.hub || waitsOn(device);
    if ((wanted != device.wakeEnabled) && !(co_await setRemoteWakeup(device, wanted))) {
      device.sleepless = true;
      co_return false;
    }

    // What changed while that was under way.
    if (!canSleep(device) || ((device.hub || waitsOn(device)) && !device.wakeEnabled)) {
      co_return false;
    }
    device.asleep = true;

    // A stopped endpoint goes on, once rung again, at its dequeue pointer, which a controller may
    // have moved past the stopped transfer (QEMU's does). So it is pointed at the transfer still
    // pending, or past one the stop completed, explicitly.
    auto stopped = true;
    for (auto &endpoint : device.endpoints) {
      auto &completion = endpoint.completion;
      if (!completion.active || completion.done || !completion.waits) {
        continue;
      }
      auto target = (endpoint.dci << 16) | (device.slot << 24);
      endpoint.stopping = true;
      endpoint.stopError = 0;
      auto stop = co_await command({0, 0, trbType(kTrbStopEndpoint) | (1u << 23) | target}, true);

      // The stop can instead find the endpoint halted by an error in the transaction under way,
      // and answer that it was not running. On the laptop the Bluetooth controller's event
      // endpoint, polled with split transactions through a hub, has halted so as it was stopped. As
      // Linux does (xhci_handle_cmd_stop_ep), the endpoint is reset, which starts the controller's
      // data toggle again at DATA0; ClearFeature(ENDPOINT_HALT) starts the device's again too (USB
      // 2.0, 9.4.5), so that neither side takes the other's next packet for a repeat. The transfer
      // stays pending, as a stopped one does, and the class driver never hears of it.
      auto state = stop.ok ? kEndpointStopped : endpointState(device, endpoint);
      if (!stop.ok && (stop.code == kCompletionContextState) && (state == kEndpointHalted)) {
        auto reset = co_await command({0, 0, trbType(kTrbResetEndpoint) | target}, true);
        if (reset.ok) {
          stop = reset;
          SetupPacket clear{0x02, kRequestClearFeature, kFeatureEndpointHalt, endpoint.address, 0};
          auto cleared = co_await controlTransfer(device, clear, nullptr, true);
          base::logInfo("%s: stopping endpoint %02x of USB %04x:%04x to suspend it halted it, its "
                        "transfer ending with completion code %u; reset it%s%s.",
                        name_.c_str(), endpoint.address, device.vendor, device.product,
                        endpoint.stopError, cleared.ok ? "" : ", but the device's toggle was not: ",
                        cleared.ok ? "" : cleared.why().c_str());
        }
      }

      auto pointer = (completion.active && !completion.done)
                         ? endpoint.ring.pointerTo(completion.expected)
                         : endpoint.ring.next();
      auto pointed = co_await command({pointer, 0, trbType(kTrbSetDequeue) | target}, true);
      endpoint.stopping = false;
      if (!stop.ok || !pointed.ok) {
        base::logWarning("%s: could not stop endpoint %02x of USB %04x:%04x to suspend it: "
                         "completion codes %u and %u, endpoint %s.",
                         name_.c_str(), endpoint.address, device.vendor, device.product, stop.code,
                         pointed.code, endpointStateName(endpointState(device, endpoint)));

        // An error the stop kept from the transfer goes to it after all, so that endpointTransfer
        // resets the endpoint and the class driver tries again, rather than waiting forever on an
        // endpoint the controller has halted.
        if (endpoint.stopError && completion.active && !completion.done) {
          completion.code = endpoint.stopError;
          complete(completion);
          activeTransfers_[device.slot][endpoint.dci] = nullptr;
        }
        stopped = false;
        break;
      }
    }

    auto suspended = stopped && co_await suspendPort(device);
    if (!suspended) {
      base::logWarning("%s: USB %04x:%04x on %s did not suspend, and stays awake.", name_.c_str(),
                       device.vendor, device.product, where(device).c_str());
      device.sleepless = true;
      finishResume(device);
      co_return false;
    }

    base::logDebug("%s: suspended USB %04x:%04x on %s%s.", name_.c_str(), device.vendor,
                   device.product, where(device).c_str(),
                   device.wakeEnabled ? ", which may signal a remote wakeup" : "");

    // A hub whose last running device this was suspends with it, as Linux's do (hub_probe gives
    // them no autosuspend delay). Awake with everything behind it suspended, it could report a
    // wakeup from behind it only at its next status poll, which may be 256 ms away, where once
    // suspended it passes the wakeup straight up. A hub that wakes with its devices still suspended
    // waits kIdleDelay as any device does, giving its status poll time to report one that had not
    // finished resuming when its ports were read.
    if (device.parent && canSleep(*device.parent)) {
      (void)co_await suspendDevice(*device.parent);
    }
    co_return true;
  }

  // Suspends the device's port, a root port's link going to U3 once it has been idle 3 ms.
  base::Async<bool> suspendPort(Device &device) {
    if (device.parent) {
      if (!(co_await hubFeature(*device.parent, device.parentPort, kFeaturePortSuspend, true,
                                true))) {
        co_return false;
      }
      (void)co_await delay(kSuspendSettle);
      co_return true;
    }

    auto status = port(device.rootPort);
    if (!(status & kPortEnabled) || (linkState(status) != kLinkU0)) {
      co_return false;
    }
    writePort(device.rootPort,
              (status & kPortNeutral & ~(kPortLinkStateMask << kPortLinkStateShift)) |
                  kPortLinkWriteStrobe | (kLinkU3 << kPortLinkStateShift));
    for (uint64_t waited = 0; waited < kSuspendDeadline; waited += kSuspendPoll) {
      (void)co_await delay(kSuspendPoll);
      if (linkState(port(device.rootPort)) == kLinkU3) {
        co_return true;
      }
    }
    co_return false;
  }

  // Where the device is, for a message.
  static std::string where(const Device &device) {
    auto root = "root port " + std::to_string(device.rootPort);
    return device.parent ? "port " + std::to_string(device.parentPort) + " of the hub on " + root
                         : root;
  }

  static unsigned linkState(uint32_t status) {
    return (status >> kPortLinkStateShift) & kPortLinkStateMask;
  }

  // Resumes a suspended device for a transfer, or for its driver no longer allowing it to be, and
  // every hub before it, with powerLock_ held.
  base::Async<bool> wake(Device &device) {
    if (!device.connected) {
      co_return false;
    }
    if (!device.asleep) {
      co_return true;
    }
    if (device.parent && device.parent->asleep && !(co_await wake(*device.parent))) {
      co_return false;
    }

    auto began = base::MonotonicClock::now();
    if (co_await resumePort(device, false) != Resumed::kYes) {
      (void)co_await resumeFailed(device);
      co_return false;
    }
    finishResume(device);
    base::logDebug("%s: resumed USB %04x:%04x on %s in %lld ms.", name_.c_str(), device.vendor,
                   device.product, where(device).c_str(),
                   static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              base::MonotonicClock::now() - began)
                                              .count()));
    co_return true;
  }

  // Resumes the device before a transfer that needs it awake.
  base::Async<bool> ensureAwake(Device &device) {
    if (!device.asleep) {
      co_return device.connected;
    }
    auto held = co_await powerLock_.lock();
    co_return co_await wake(device);
  }

  // A suspended device's port showed it signaling a remote wakeup, or a hub said the port resumed.
  base::Task deviceSignaled(Device &device) {
    auto noticed = base::MonotonicClock::now();
    auto held = co_await powerLock_.lock();
    if (!device.connected || !device.asleep) {
      co_return;
    }
    if (!(co_await resumeSignaled(device, noticed)) || !device.hub) {
      co_return;
    }

    // A suspended hub passes a wakeup from a port behind it upstream as its own, and has finished
    // that port's resume by the time its own is over. So its ports with a device suspended are read
    // now, as Linux's hub_activate does, rather than at the hub's next status poll, which a
    // high-speed hub may make only every 256 ms. One still suspended did not signal, or is not
    // done, and the status poll reports it when it is.
    auto resumed = base::MonotonicClock::now();
    for (size_t index = 0; index < devices_.size(); ++index) {
      auto &child = *devices_[index];
      if (child.connected && child.asleep && (child.parent == &device)) {
        (void)co_await resumeSignaled(child, resumed);
      }
    }
  }

  // Resumes a device whose port shows it signaled, which was noticed at `noticed`. False if it
  // did not signal, or did not resume.
  base::Async<bool> resumeSignaled(Device &device, base::Deadline noticed) {
    auto resumed = co_await resumePort(device, true);
    if (resumed == Resumed::kFailed) {
      (void)co_await resumeFailed(device);
    }
    if (resumed != Resumed::kYes) {
      co_return false;
    }

    // The times are the monotonic clock's in microseconds, as the Bluetooth driver's HCI dump
    // gives them, to compare with when a woken device's first packet arrived.
    finishResume(device);
    auto microseconds = [](base::Deadline time) {
      return static_cast<unsigned long long>(
          std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count());
    };
    auto now = base::MonotonicClock::now();
    base::logDebug("%s: USB %04x:%04x on %s woke the bus: noticed at %llu us, running again at "
                   "%llu us.",
                   name_.c_str(), device.vendor, device.product, where(device).c_str(),
                   microseconds(noticed), microseconds(now));
    co_return true;
  }

  enum class Resumed { kYes, kNotSignaled, kFailed };

  // Resumes the device's port. `signaled`, the device began it, and a port that shows no sign of it
  // is left suspended. A root port is driven: on a remote wakeup it shows Resume, and the host
  // times the signaling and ends it. A hub port times its own, the hub reporting it done.
  base::Async<Resumed> resumePort(Device &device, bool signaled) {
    if (device.parent) {
      auto &hub = *device.parent;
      auto status = co_await hubPortStatus(hub, device.parentPort, true);
      if ((status == 0xffffffffu) || !(status & kHubPortConnected)) {
        co_return Resumed::kFailed;
      }
      if (status & kHubPortSuspended) {
        if (signaled) {
          co_return Resumed::kNotSignaled;
        }
        if (!(co_await hubFeature(hub, device.parentPort, kFeaturePortSuspend, false, true))) {
          co_return Resumed::kFailed;
        }
        (void)co_await delay(kResumeSignaling);
        for (uint64_t waited = 0;; waited += kSuspendPoll) {
          status = co_await hubPortStatus(hub, device.parentPort, true);
          if ((status == 0xffffffffu) || !(status & kHubPortConnected)) {
            co_return Resumed::kFailed;
          }
          if (!(status & kHubPortSuspended)) {
            break;
          }
          if (waited >= kHubResumeDeadline) {
            co_return Resumed::kFailed;
          }
          (void)co_await delay(kSuspendPoll);
        }
      }
      if ((status & kHubPortSuspendChange) &&
          !(co_await hubFeature(hub, device.parentPort, kFeaturePortSuspendChange, false, true))) {
        co_return Resumed::kFailed;
      }
      (void)co_await delay(kResumeRecovery);
      co_return Resumed::kYes;
    }

    auto number = device.rootPort;
    auto status = port(number);
    if (!(status & kPortConnected)) {
      co_return Resumed::kFailed;
    }
    auto link = linkState(status);
    if (link == kLinkU3) {
      if (signaled) {
        co_return Resumed::kNotSignaled;
      }
      setLink(number, kLinkResume);
      link = kLinkResume;
    }
    if (link == kLinkResume) {
      (void)co_await delay(kResumeSignaling);
      setLink(number, kLinkU0);
    }
    for (uint64_t waited = 0; linkState(port(number)) != kLinkU0; waited += kSuspendPoll) {
      if (!(port(number) & kPortConnected) || (waited >= kSuspendDeadline)) {
        co_return Resumed::kFailed;
      }
      (void)co_await delay(kSuspendPoll);
    }
    (void)co_await delay(kResumeRecovery);
    co_return Resumed::kYes;
  }

  void setLink(unsigned number, unsigned state) {
    auto status = port(number);
    writePort(number, (status & kPortNeutral & ~(kPortLinkStateMask << kPortLinkStateShift)) |
                          kPortLinkWriteStrobe | (state << kPortLinkStateShift));
  }

  // The device is awake again: its waiting transfers start where they were.
  void finishResume(Device &device) {
    device.asleep = false;
    for (auto &endpoint : device.endpoints) {
      if (endpoint.completion.active && !endpoint.completion.done) {
        ringDoorbell(device.slot, endpoint.dci);
      }
    }
    auto now = base::MonotonicClock::now();
    device.active = now;
    if (device.parent) {
      device.parent->active = now;
    }
    armIdle();
  }

  // A device that did not resume is removed, as if unplugged, and found again as if plugged in.
  // While the machine suspends, it is left for resume, which addresses every device again and
  // removes one that does not answer.
  base::Async<bool> resumeFailed(Device &device) {
    if (suspended_) {
      device.asleep = false;
      co_return false;
    }
    if (!device.connected) {
      co_return true;
    }
    base::logWarning("%s: USB %04x:%04x on %s did not resume, so is found again.", name_.c_str(),
                     device.vendor, device.product, where(device).c_str());
    (void)co_await removeDevice(device);
    if (device.parent) {
      executor_.spawn(rediscoverHubPort(*device.parent, device.parentPort));
    } else {
      portChangePending_ = true;
      lookAtRootPorts();
    }
    co_return true;
  }

  base::Task rediscoverHubPort(Device &hub, unsigned portNumber) {
    if (hub.connected) {
      (void)co_await handleHubPort(hub, portNumber);
    }
  }

  // Whether a driver holds the interface: it called for more than `info`, or allowed suspend.
  void claim(Interface &interface) { interface.claimed = true; }

  // The interface's driver let it go, as when the driver ends.
  void release(Interface &interface) {
    interface.claimed = false;
    interface.allowsSuspend = false;
    armIdle();
  }

  // An interface's driver allows the device to suspend, or no longer does, in which case a device
  // suspended meanwhile is resumed, as Linux's usb_autopm_get_interface does. A machine suspend
  // resumes every device anyway.
  base::Async<bool> allowSuspend(Device &device, Interface &interface, bool allowed) {
    interface.claimed = true;
    interface.allowsSuspend = allowed;
    armIdle();
    if (allowed || suspended_) {
      co_return true;
    }
    co_return co_await ensureAwake(device);
  }

  static std::string hex(unsigned value, unsigned digits) {
    static const char characters[] = "0123456789abcdef";
    std::string result(digits, '0');
    while (digits) {
      result[--digits] = characters[value & 0xf];
      value >>= 4;
    }
    return result;
  }

  base::Async<unsigned> publishInterfaces(Device &device) {
    unsigned published = 0;
    for (auto &interface : device.interfaces) {
      if (interface.classCode == 9) {
        continue;
      }

      auto transport = serve(device, interface);
      auto request = manager_->publishRequest();
      request.setParent(node_);
      auto childName = name_ + "/port" + std::to_string(device.rootPort) + "/interface" +
                       std::to_string(interface.number);
      request.setName(capnp::Text::Reader(childName.data(), childName.size()));

      std::vector<std::string> identifiers;
      identifiers.push_back("usb:" + hex(device.vendor, 4) + ":" + hex(device.product, 4) + ":" +
                            hex(interface.number, 2));
      identifiers.push_back("usb-device:" + hex(device.vendor, 4) + ":" + hex(device.product, 4));
      identifiers.push_back("usb-class:" + hex(interface.classCode, 2) + ":" +
                            hex(interface.subclass, 2) + ":" + hex(interface.protocol, 2));
      auto names = request.initIdentifiers(static_cast<unsigned>(identifiers.size()));
      for (unsigned i = 0; i < identifiers.size(); ++i) {
        names.set(i, capnp::Text::Reader(identifiers[i].data(), identifiers[i].size()));
      }
      request.initRegisters(0);
      request.setInterruptNumber(0);
      request.setInterruptFlags(0);
      request.setMessageRequester(0xffffffffu);
      request.handles.transport = std::move(transport);
      auto response = co_await request.send();
      if (!response.ok()) {
        continue;
      }
      interface.publication = response.results().getDeviceId();
      ++published;
    }
    co_return published;
  }

  // Serves UsbDevice for one interface, and returns the client's end: the channel published for
  // the interface, or one a driver opened through a sibling's openInterface.
  base::Channel serve(Device &device, Interface &interface) {
    auto pair = base::Channel::create();
    auto service = std::make_unique<UsbService>(*this, device, interface);
    auto server =
        std::make_unique<rpc::UsbDevice::Server>(executor_, std::move(pair.first), *service);
    server->onEnded([](void *state) { static_cast<UsbService *>(state)->ended(); }, service.get());
    server->start();
    interface.servers.push_back(usbServers_.size());
    usbServices_.push_back(std::move(service));
    usbServers_.push_back(std::move(server));
    return std::move(pair.second);
  }

  // usb.capnp's openInterface: another interface of the same device, for a driver whose function
  // spans interfaces. Refused while a driver holds it, as Linux's usb_driver_claim_interface is.
  SystemCallError openInterface(Device &device, uint8_t number, base::Channel &opened) {
    if (!device.connected) {
      return SystemCallError::kCanceled;
    }
    for (auto &interface : device.interfaces) {
      if (interface.number != number) {
        continue;
      }
      if (interface.claimed) {
        return SystemCallError::kNotReady;
      }
      opened = serve(device, interface);
      return SystemCallError::kSuccess;
    }
    return SystemCallError::kNotFound;
  }

  // Counts a transfer or command under way, for suspend to wait out.
  class Settling {
  public:
    explicit Settling(Controller &controller, bool counted = true)
        : controller_(counted ? &controller : nullptr) {
      if (controller_) {
        ++controller_->inFlight_;
      }
    }
    Settling(const Settling &) = delete;
    Settling &operator=(const Settling &) = delete;
    ~Settling() {
      if (controller_ && !--controller_->inFlight_) {
        controller_->settled_.notify();
      }
    }

  private:
    Controller *controller_;
  };

  base::Executor &executor_;
  base::AsyncMutex commandLock_;

  // Held by each selective suspend or resume, and by suspend while it resumes the devices that
  // are. idleAt_ is the deadline idleTimer_ is armed for, or kForever.
  base::AsyncMutex powerLock_;
  base::Timer idleTimer_ = base::Timer::create();
  base::Deadline idleAt_ = base::kForever;

  // Set between suspend and resume. Transfers and commands arriving meanwhile wait in `resumed_`,
  // and suspend waits in `settled_` for the `inFlight_` ones.
  bool suspended_ = false;

  // While the pump drains the event ring, and the completions it finished, for the acknowledgement
  // that follows to stamp with the interrupt's arrival.
  bool draining_ = false;
  std::vector<Completion *> completed_;
  std::vector<std::shared_ptr<Stream>> filledStreams_;

  // The transfers and commands under way with a deadline, in the order they started, and the one
  // timer armed for the earliest. A completion leaves the list as it completes, so a transfer that
  // finished leaves nothing to wake the driver, and since each is waited for until it completes,
  // the list never names a completion whose device is gone.
  struct Deadline {
    base::Deadline at;
    Completion *completion;
    uint64_t serial;
  };
  static constexpr auto kDeadline = std::chrono::seconds(5);
  std::vector<Deadline> deadlines_;
  base::Timer deadlineTimer_ = base::Timer::create();

  base::Waiters resumed_;
  base::Waiters settled_;
  unsigned inFlight_ = 0;

  // For a controller that runs only while something is plugged in, its switch (see followSwitch);
  // whether it has started before, is off, is being turned off, and has every port taken for empty
  // for that; and whether it was taken away for good.
  std::unique_ptr<base::rpc::Client> switchTransport_;
  std::unique_ptr<rpc::UsbHostSwitch::Client> switch_;
  bool started_ = false;
  bool off_ = false;
  bool switching_ = false;
  bool unplugged_ = false;
  bool gone_ = false;

  // Set between suspend and resume of the machine, on or off.
  bool machineSuspended_ = false;

  std::string name_;
  uint32_t node_ = 0;

  base::Pageset registers_;
  base::Vmar registerMapping_;
  // The kernel's record of the device, through which its message interrupt is allocated and which
  // holds its DMA pool.
  base::Device access_;
  base::Pageset dma_;
  base::Vmar dmaMapping_;
  base::Interrupt interrupt_;
  bool onPci_ = false;
  uint64_t messageAddress_ = 0;
  uint32_t messageData_ = 0;
  pci::Function pci_;
  std::vector<base::Pageset> barPages_;
  std::vector<base::Vmar> barMappings_;
  volatile uint8_t *bars_[6] = {};

  volatile uint8_t *controller_ = nullptr;
  volatile uint8_t *operational_ = nullptr;
  volatile uint8_t *runtime_ = nullptr;
  volatile uint8_t *interrupter_ = nullptr;
  volatile uint8_t *doorbells_ = nullptr;
  unsigned version_ = 0;
  unsigned ports_ = 0;
  unsigned slots_ = 0;
  unsigned scratchpads_ = 0;
  unsigned contextSize_ = 32;
  bool wide_ = false;
  uint64_t poolAddress_ = 0;

  DmaPool pool_;
  DmaPool::Allocation dcbaa_;
  DmaPool::Allocation scratchpadArray_;
  DmaPool::Allocation erst_;
  ProducerRing commandRing_;
  EventRing eventRing_;
  Completion commandCompletion_;
  Endpoint *activeTransfers_[kMaximumSlots + 1][32] = {};
  bool portChangePending_ = false;

  // Root ports whose device failed enumeration and is still connected, by port number.
  std::vector<bool> failedRootPorts_;

  // How often, and when last, each root port was reset because its link failed.
  struct Training {
    unsigned tries = 0;
    base::MonotonicClock::time_point last{};
  };
  std::vector<Training> training_;
  bool initialScanComplete_ = false;
  bool rootChangeRunning_ = false;
  uint64_t completionSerial_ = 0;

  BusCallers busCallers_;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer_;
  std::unique_ptr<base::rpc::Client> managerTransport_;
  std::unique_ptr<rpc::DeviceManager::Client> manager_;
  std::vector<std::unique_ptr<Device>> devices_;
  std::vector<std::unique_ptr<UsbService>> usbServices_;
  std::vector<std::unique_ptr<rpc::UsbDevice::Server>> usbServers_;

  friend class UsbService;
};

base::rpc::Handled BusCallers::suspend(SuspendContext context) {
  std::vector<uint64_t> wakers;
  std::vector<uint64_t> quiet;
  for (auto id : context.params().getWakers()) {
    wakers.push_back(id);
  }
  for (auto id : context.params().getQuiet()) {
    quiet.push_back(id);
  }

  if (co_await controller_.suspend(wakers, quiet, context.params().getIdle())) {
    context.results().setWake(::Wake::WAKE);
  }
  context.reply();
  co_return;
}

base::Async<bool> BusCallers::letGo() { return controller_.letGo(); }

base::rpc::Handled BusCallers::resume(ResumeContext context) {
  if (!co_await controller_.resume()) {
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }
  context.reply();
  co_return;
}

void UsbService::describe(::UsbInterface::Builder result) {
  result.setDeviceVendor(device_.vendor);
  result.setDeviceProduct(device_.product);
  result.setDeviceRelease(device_.release);
  result.setDeviceClass(device_.deviceClass);
  result.setDeviceSubclass(device_.deviceSubclass);
  result.setDeviceProtocol(device_.deviceProtocol);
  result.setAddress(device_.address);
  result.setConfiguration(device_.configuration);
  result.setInterfaceNumber(interface_.number);
  result.setAlternateSetting(interface_.alternate);

  // The current setting's class: a setting may differ from setting 0, which the interface was
  // published by.
  const auto &selected = interface_.alternates[interface_.current].description;
  result.setInterfaceClass(selected.classCode);
  result.setInterfaceSubclass(selected.subclass);
  result.setInterfaceProtocol(selected.protocol);
  switch (device_.speed) {
  case 1:
    result.setSpeed(::UsbSpeed::FULL);
    break;
  case 2:
    result.setSpeed(::UsbSpeed::LOW);
    break;
  case 3:
    result.setSpeed(::UsbSpeed::HIGH);
    break;
  case 4:
    result.setSpeed(::UsbSpeed::SUPER);
    break;
  case 5:
    result.setSpeed(::UsbSpeed::SUPER_PLUS);
    break;
  default:
    result.setSpeed(::UsbSpeed::UNKNOWN);
    break;
  }

  auto describeEndpoints = [](const Alternate &alternate, auto endpoints) {
    for (unsigned i = 0; i < alternate.endpoints.size(); ++i) {
      const auto &endpoint = *alternate.endpoints[i];
      endpoints[i].setAddress(endpoint.address);
      endpoints[i].setAttributes(endpoint.attributes);
      endpoints[i].setMaxPacketSize(endpoint.maxPacket);
      endpoints[i].setInterval(endpoint.interval);
      endpoints[i].setMaxBurst(endpoint.maxBurst);
      endpoints[i].setMult(endpoint.mult);
      endpoints[i].setBytesPerInterval(endpoint.bytesPerInterval);
    }
  };
  const auto &current = interface_.alternates[interface_.current];
  describeEndpoints(current, result.initEndpoints(static_cast<unsigned>(current.endpoints.size())));

  result.setDescriptors(
      capnp::Data::Reader(selected.descriptors.data(), selected.descriptors.size()));
  auto settings = result.initAlternateSettings(static_cast<unsigned>(interface_.alternates.size()));
  for (unsigned i = 0; i < interface_.alternates.size(); ++i) {
    const auto &alternate = interface_.alternates[i];
    settings[i].setNumber(alternate.description.setting);
    describeEndpoints(alternate,
                      settings[i].initEndpoints(static_cast<unsigned>(alternate.endpoints.size())));
    const auto &descriptors = alternate.description.descriptors;
    settings[i].setDescriptors(capnp::Data::Reader(descriptors.data(), descriptors.size()));
  }
}

Endpoint *UsbService::endpointAt(uint8_t address) {
  auto selected = std::find(interface_.endpoints.begin(), interface_.endpoints.end(), address);
  return (selected == interface_.endpoints.end()) ? nullptr
                                                  : controller_.findEndpoint(device_, address);
}

base::rpc::Handled UsbService::info(InfoContext context) {
  describe(context.results().initInterface());
  context.reply();
  co_return;
}

base::rpc::Handled UsbService::control(ControlContext context) {
  controller_.claim(interface_);
  auto params = context.params();
  auto length = static_cast<size_t>(params.getLength());
  auto offset = static_cast<size_t>(params.getOffset());
  auto input = (params.getRequestType() & 0x80) != 0;
  if ((length > 0xffff) || (offset > std::numeric_limits<size_t>::max() - length)) {
    context.fail(SystemCallError::kOutOfBounds);
    co_return;
  }
  try {
    std::unique_ptr<BufferWindow> window;
    if (length) {
      window = std::make_unique<BufferWindow>(context.paramHandles.buffer.release(),
                                              offset + length, input);
    }
    SetupPacket setup{params.getRequestType(), params.getRequest(), params.getValue(),
                      params.getIndex(), static_cast<uint16_t>(length)};
    auto result = co_await controller_.controlTransfer(
        device_, setup, length ? window->memory() + offset : nullptr);
    if (!result.ok) {
      context.fail(result.canceled   ? SystemCallError::kCanceled
                   : result.stalled  ? SystemCallError::kNotReady
                   : result.timedOut ? SystemCallError::kTimedOut
                                     : SystemCallError::kUnexpected);
      co_return;
    }
    context.results().setTransferred(result.transferred);
    context.reply();
  } catch (...) {
    context.fail(SystemCallError::kAccessDenied);
  }
  co_return;
}

base::rpc::Handled UsbService::transfer(TransferContext context) {
  controller_.claim(interface_);
  auto params = context.params();
  auto endpoint = endpointAt(params.getEndpoint());
  if (!endpoint || (endpoint->transferType() == kTransferIsochronous)) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  if (endpoint->stream) {
    context.fail(SystemCallError::kNotReady);
    co_return;
  }

  auto length = static_cast<size_t>(params.getLength());
  auto offset = static_cast<size_t>(params.getOffset());
  auto capacity = Controller::transferCapacity(device_, *endpoint, params.getPatient());
  if (!length || (length > capacity) || (offset > std::numeric_limits<size_t>::max() - length)) {
    context.fail(SystemCallError::kOutOfBounds);
    co_return;
  }
  try {
    BufferWindow window(context.paramHandles.buffer.release(), offset + length,
                        (endpoint->address & 0x80) != 0);
    auto result = co_await controller_.endpointTransfer(
        device_, *endpoint, window.memory() + offset, length, params.getPatient());
    if (!result.ok) {
      context.fail(result.canceled   ? SystemCallError::kCanceled
                   : result.stalled  ? SystemCallError::kNotReady
                   : result.timedOut ? SystemCallError::kTimedOut
                                     : SystemCallError::kUnexpected);
      co_return;
    }
    context.results().setTransferred(result.transferred);
    context.results().setTime(result.arrived);
    context.reply();
  } catch (...) {
    context.fail(SystemCallError::kAccessDenied);
  }
  co_return;
}

base::rpc::Handled UsbService::clearHalt(ClearHaltContext context) {
  controller_.claim(interface_);
  auto endpoint = endpointAt(context.params().getEndpoint());
  if (!endpoint) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  if (!(co_await controller_.clearEndpointHalt(device_, *endpoint))) {
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }
  context.reply();
  co_return;
}

base::rpc::Handled UsbService::allowSuspend(AllowSuspendContext context) {
  if (!(co_await controller_.allowSuspend(device_, interface_, context.params().getAllowed()))) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }
  context.reply();
  co_return;
}

base::rpc::Handled UsbService::selectAlternate(SelectAlternateContext context) {
  controller_.claim(interface_);
  auto status =
      co_await controller_.selectAlternate(device_, interface_, context.params().getSetting());
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  describe(context.results().initInterface());
  context.reply();
  co_return;
}

base::rpc::Handled UsbService::openInterface(OpenInterfaceContext context) {
  base::Channel opened;
  auto status = controller_.openInterface(device_, context.params().getNumber(), opened);
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  context.handles.device = std::move(opened);
  context.reply();
  co_return;
}

base::rpc::Handled UsbService::startStream(StartStreamContext context) {
  controller_.claim(interface_);
  auto params = context.params();
  auto endpoint = endpointAt(params.getEndpoint());
  if (!endpoint) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  unsigned transfers = 0;
  auto status = SystemCallError::kAccessDenied;
  try {
    status =
        co_await controller_.startStream(device_, *endpoint, context.paramHandles.buffer.release(),
                                         params.getBlockSize(), params.getBlocks(), transfers);
  } catch (...) {
    // The buffer could not be mapped.
  }
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  context.results().setPackets(transfers);
  context.reply();
  co_return;
}

base::rpc::Handled UsbService::nextBlock(NextBlockContext context) {
  auto endpoint = endpointAt(context.params().getEndpoint());
  auto stream = endpoint ? endpoint->stream : nullptr;
  if (!stream || stream->sends || stream->waiting) {
    context.fail(stream && !stream->sends ? SystemCallError::kNotReady : SystemCallError::kInvalid);
    co_return;
  }
  if (stream->lent) {
    stream->free.push_back(*std::exchange(stream->lent, {}));
  }

  stream->waiting = true;
  while (!stream->over && stream->filled.empty()) {
    co_await stream->changed;
  }
  stream->waiting = false;
  if (stream->over) {
    context.fail(stream->reason);
    co_return;
  }

  auto filled = std::move(stream->filled.front());
  stream->filled.pop_front();
  stream->lent = filled.block;
  auto results = context.results();
  results.setBlock(filled.block);
  results.setTime(filled.time);
  results.setDropped(filled.dropped);
  auto packets = results.initPackets(static_cast<unsigned>(filled.packets.size()));
  for (unsigned i = 0; i < filled.packets.size(); ++i) {
    packets[i].setLength(filled.packets[i].length);
    packets[i].setLost(filled.packets[i].lost);
  }
  context.reply();
  co_return;
}

base::rpc::Handled UsbService::sendBlock(SendBlockContext context) {
  auto params = context.params();
  auto endpoint = endpointAt(params.getEndpoint());
  auto stream = endpoint ? endpoint->stream : nullptr;
  if (!stream || !stream->sends) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }
  auto status = stream->reason;
  if (!stream->over) {
    std::vector<uint32_t> lengths;
    for (auto length : params.getLengths()) {
      lengths.push_back(length);
    }
    status = controller_.sendBlock(device_, *endpoint, params.getBlock(), lengths);
  }
  auto sent = uint64_t{1} << (params.getBlock() & 63);
  while ((status == SystemCallError::kSuccess) && (stream->sending & sent)) {
    co_await stream->changed;
    status = stream->over ? stream->reason : status;
  }
  if (status != SystemCallError::kSuccess) {
    context.fail(status);
    co_return;
  }
  context.reply();
  co_return;
}

base::rpc::Handled UsbService::stopStream(StopStreamContext context) {
  if (auto endpoint = endpointAt(context.params().getEndpoint())) {
    (void)co_await controller_.closeStream(device_, *endpoint, SystemCallError::kCanceled);
  }
  context.reply();
  co_return;
}

void UsbService::ended() {
  for (auto address : interface_.endpoints) {
    auto endpoint = controller_.findEndpoint(device_, address);
    if (endpoint && endpoint->stream) {
      controller_.executor_.spawn(
          controller_.abandonStream(device_, *endpoint, SystemCallError::kCanceled, false));
    }
  }
  controller_.release(interface_);
}

// A machine can have several controllers, such as the two on an AMD Raven, and every one the
// manifest's class matches is offered here.
class Driver : public rpc::DriverProvider::Service {
public:
  explicit Driver(base::Executor &executor) : executor_(executor) {}

  // Kept whether or not the bind succeeds, since the bind runs as the controller's own coroutine
  // and continues after this returns.
  base::rpc::Handled bind(BindContext context) override {
    controllers_.push_back(std::make_unique<Controller>(executor_));
    return controllers_.back()->bind(std::move(context));
  }

private:
  base::Executor &executor_;
  std::vector<std::unique_ptr<Controller>> controllers_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Driver &driver)
      : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Driver &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::xhci

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    return 1;
  }
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return 1;
  }
  desktop::xhci::Driver driver(executor);
  desktop::xhci::ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  return 1;
}
