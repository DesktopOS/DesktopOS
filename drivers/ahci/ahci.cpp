/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AHCI SATA host controller
 *   Desktop Drivers
 **********************************************************/
#include "ahci.h"

#include "../block/buffers.h"
#include <pci/pci.h>

#include <algorithm>
#include <ata.capnp.h>
#include <ata.rpc.h>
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
#include <base/timer.h>
#include <base/vmar.h>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <limits>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

namespace desktop::ahci {
namespace {
// The DMA pool the manifest requests, and its division. Each port needs one page of engine
// structures (command list, received frames and the single command table) and a data buffer, since
// callers' pagesets are scattered pages and the engine addresses memory physically.
constexpr size_t kDmaPoolSize = 4 * 1024 * 1024;

// The maximum and minimum amount one command moves. Each port gets an equal share of what the
// engine structures leave, capped at the maximum, since a controller with few ports would otherwise
// get buffers far larger than any request, and one with 32 ports would not fit a fixed share. Below
// the minimum there is no point continuing, since a file system read spans several pages and would
// be split into many commands.
constexpr size_t kMaximumTransfer = 128 * 1024;
constexpr size_t kMinimumTransfer = 32 * 1024;

// One scatter/gather entry per command, sufficient because the buffer is contiguous and no larger
// than one entry can describe.
static_assert(kMaximumTransfer <= kRegionMaximum);

// How long a command may take before the device is considered unresponsive. The same five seconds
// xHCI allows a control transfer, for the same reason.
constexpr uint64_t kCommandTimeout = 5ull * 1000 * 1000;

// The most a caller may allow one command instead: the thirty seconds Linux gives a disk to spin
// up.
constexpr uint64_t kLongestTimeout = 30ull * 1000 * 1000;

// The limit for the specification's register waits. A reset is specified at up to a second; the
// others settle much faster, and the loop below spins rather than sleeps.
constexpr unsigned kRegisterAttempts = 2000000;

// The limit for a link still negotiating. Shorter, since it applies per port at boot, and a
// controller with most ports empty must not spend a full register wait on each.
constexpr unsigned kDetectionAttempts = 200000;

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

// A command's completion result, which the issuing coroutine waits on.
struct Completion {
  bool active = false;
  bool done = false;
  bool timedOut = false;
  bool canceled = false;
  bool failed = false;
  uint64_t serial = 0;
  uint32_t transferred = 0;
  uint8_t status = 0;
  uint8_t error = 0;
  std::coroutine_handle<> waiter;
};

class CompletionAwaiter {
public:
  explicit CompletionAwaiter(Completion &completion) : completion_(completion) {}
  bool await_ready() const { return completion_.done; }
  void await_suspend(std::coroutine_handle<> waiter) { completion_.waiter = waiter; }
  void await_resume() const {}

private:
  Completion &completion_;
};

// One controller port: the memory its engine reads and its command state.
struct Port {
  explicit Port(base::Executor &executor) : lock(executor) {}

  unsigned index = 0;
  volatile uint8_t *registers = nullptr;

  uint8_t *engine = nullptr;
  uint64_t engineAddress = 0;
  uint8_t *transfer = nullptr;
  uint64_t transferAddress = 0;
  size_t transferSize = 0;

  uint32_t signature = 0;
  unsigned speed = 0;
  bool atapi = false;
  bool online = false;

  // One command at a time, as non-queued commands require: it owns the task file registers until
  // the device releases them.
  base::AsyncMutex lock;
  Completion completion;

  uint64_t publication = 0;
};

// One command's data, as the caller's buffer rather than the port's. Empty for a command that
// transfers nothing.
struct Transfer {
  uint8_t *memory = nullptr;
  size_t length = 0;
  bool writing = false;
};
} // namespace

class Controller;

// The transport given to one disk driver: one port of this controller.
class PortService : public rpc::AtaPort::Service {
public:
  PortService(Controller &controller, Port &port) : controller_(controller), port_(port) {}

  base::rpc::Handled info(InfoContext context) override;
  base::rpc::Handled command(CommandContext context) override;

  base::rpc::Handled allocate(AllocateContext context) override {
    block::answerAllocate(buffers_, context);
    co_return;
  }

  base::rpc::Handled release(ReleaseContext context) override {
    block::answerRelease(buffers_, context);
    co_return;
  }

  // The disk driver went: the buffers it lent go with it.
  static void ended(void *state) { static_cast<PortService *>(state)->buffers_.clear(); }

private:
  Controller &controller_;
  Port &port_;

  // No count or total limit: the disk driver is the only caller, and limits what each of its own
  // callers holds. See drivers/ata.capnp.
  block::Buffers buffers_{std::numeric_limits<size_t>::max(), std::numeric_limits<uint64_t>::max()};
};

// A bus has nothing to say to callers but must accept them, since every bound device is reachable
// by its manager-assigned name. Suspend and resume are the controller's.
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
    context.reply();
    co_return;
  }

private:
  Controller &controller_;
  std::vector<base::Channel> held_;
};

// One host controller. The program drives every controller the Device Manager offers it, each with
// its own registers, pool, ports and interrupt, sharing only the executor; see Driver.
class Controller {
public:
  explicit Controller(base::Executor &executor) : executor_(executor), busCallers_(*this) {}

  // Takes every port's lock, which holds new commands until resume and waits out the one each port
  // has, then stops the ports and the controller's interrupts. The disks behind it were suspended
  // first, so normally nothing is waiting.
  base::Async<bool> suspend() {
    for (auto &port : ports_) {
      suspendHeld_.push_back(co_await port->lock.lock());
    }

    write32(registers_, kHostControl, read32(registers_, kHostControl) & ~kControlInterruptEnable);
    for (auto &port : ports_) {
      write32(port->registers, kPortInterruptEnable, 0);
      if (port->online && !idlePort(*port)) {
        base::logWarning("%s port %u did not stop for the suspend.", name_.c_str(), port->index);
      }
    }
    co_return true;
  }

  // Waking reset the controller: it is started as bind started it, over the same memory and
  // ports, and the held commands go through. A port whose device did not come back reports
  // itself offline, and its disk's commands fail.
  base::Async<bool> resume() {
    const char *reason = nullptr;
    auto started = initialize(reason);
    if (started) {
      started = pci_.programOneVector(bars_, messageAddress_, messageData_, reason);
    }
    if (started) {
      startPorts();
    } else {
      base::logError("%s did not start again after waking: %s.", name_.c_str(), reason);
      for (auto &port : ports_) {
        port->online = false;
      }
    }

    suspendHeld_.clear();
    co_return started;
  }

  base::rpc::Handled bind(rpc::DriverProvider::Service::BindContext context) {
    auto description = context.params().getDevice();
    name_ = description.getName().cStr();
    node_ = description.getNode();
    registerPages_ = base::Pageset(context.paramHandles.registers.release());
    dma_ = base::Pageset(context.paramHandles.dma.release());
    access_ = context.paramHandles.access.take();
    auto told = context.paramHandles.manager.take();

    if (!registerPages_.valid() || !dma_.valid() || !told.valid() ||
        (description.getDmaSize() != kDmaPoolSize)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    managerTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(told),
                                                            rpc::DeviceManager::kInterfaceId);
    manager_ = std::make_unique<rpc::DeviceManager::Client>(*managerTransport_);
    managerTransport_->start();

    const char *reason = nullptr;

    try {
      auto configuration = mapConfiguration(description);
      pci_.probe(configuration);
      if (!(co_await attach(reason))) {
        base::logDebug("Declining %s: %s.", name_.c_str(), reason);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }

      mapDma(description);
      if (!start(reason)) {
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
    // start() reset the controller before giving it anything.
    context.results().setReset(true);

    base::logInfo("Took %s: AHCI %x.%02x, %u port(s), up to %s Gb/s%s.", name_.c_str(),
                  version_ >> 16, (version_ >> 8) & 0xff, static_cast<unsigned>(ports_.size()),
                  generationRate(capabilitySpeed_), wide_ ? ", 64-bit addressing" : "");

    // Replied before publishing anything, as the PCI bus driver does: the manager is inside this
    // bind and cannot accept a publication until it returns.
    context.reply();

    executor_.spawn(pump());
    executor_.spawn(enumerate());
    co_return;
  }

  // Issues one command in the port's single slot and waits, copying the caller's data in and out
  // under the same lock.
  //
  // The copies belong here rather than at the caller. There is one transfer buffer per port, in use
  // from when a write's data is copied in until a read's data is copied out, so a caller copying
  // outside the lock would let a second request overwrite a payload the device was still reading or
  // filling.
  base::Async<Completion> issue(Port &port, uint8_t command, uint16_t features, uint64_t lba,
                                uint16_t count, uint8_t device, const Transfer &transfer,
                                uint64_t allowed = kCommandTimeout) {
    auto held = co_await port.lock.lock();

    Completion result;
    if (!port.online) {
      result.canceled = true;
      co_return result;
    }

    auto length = transfer.length;
    if (length && transfer.writing) {
      memcpy(port.transfer, transfer.memory, length);
    }

    auto *header =
        reinterpret_cast<CommandHeader *>(port.engine + kCommandListOffset) + kCommandSlot;
    auto *table = port.engine + kCommandTableOffset;
    memset(header, 0, sizeof(*header));
    memset(table, 0, kRegionTableOffset - kCommandTableOffset + sizeof(RegionDescriptor));

    // The frame the device reads. Its fields are the task file registers, split into two halves for
    // the 48-bit forms: the low three address bytes and low feature and count bytes go where a
    // 28-bit command puts them, followed by the high halves.
    auto *fis = table;
    fis[0] = kFisHostToDevice;
    fis[1] = kFisCommandBit;
    fis[2] = command;
    fis[3] = static_cast<uint8_t>(features);
    fis[4] = static_cast<uint8_t>(lba);
    fis[5] = static_cast<uint8_t>(lba >> 8);
    fis[6] = static_cast<uint8_t>(lba >> 16);
    fis[7] = device;
    fis[8] = static_cast<uint8_t>(lba >> 24);
    fis[9] = static_cast<uint8_t>(lba >> 32);
    fis[10] = static_cast<uint8_t>(lba >> 40);
    fis[11] = static_cast<uint8_t>(features >> 8);
    fis[12] = static_cast<uint8_t>(count);
    fis[13] = static_cast<uint8_t>(count >> 8);

    header->flags = (kFisLength / sizeof(uint32_t)) & kCommandFisLengthMask;
    if (transfer.writing) {
      header->flags |= kCommandWrite;
    }

    if (length) {
      auto *region = reinterpret_cast<RegionDescriptor *>(port.engine + kRegionTableOffset);
      region->address = static_cast<uint32_t>(port.transferAddress);
      region->addressUpper = static_cast<uint32_t>(port.transferAddress >> 32);
      region->control =
          (static_cast<uint32_t>(length - 1) & kRegionByteCountMask) | kRegionInterrupt;
      header->flags |= 1u << kCommandRegionShift;
    }

    header->transferred = 0;
    header->table = static_cast<uint32_t>(port.engineAddress + kCommandTableOffset);
    header->tableUpper = static_cast<uint32_t>((port.engineAddress + kCommandTableOffset) >> 32);

    port.completion = {};
    port.completion.active = true;
    port.completion.serial = ++serial_;

    // The engine reads everything above from memory the processor just wrote, and the register
    // write below starts it. Nothing may be reordered across that.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    write32(port.registers, kPortCommandIssue, 1u << kCommandSlot);

    executor_.spawn(timeout(port.completion, port.completion.serial, allowed));
    co_await CompletionAwaiter(port.completion);

    result = port.completion;
    port.completion.active = false;

    // A command that failed or was abandoned leaves the engine holding a slot this driver no longer
    // waits on, so the port is restarted before the next command.
    if (result.failed || result.timedOut) {
      recover(port);
      co_return result;
    }

    // The engine can only report moving more than it was given room for if something is wrong;
    // taking the smaller value keeps a bad count from causing a bad copy.
    result.transferred = std::min<uint32_t>(result.transferred, static_cast<uint32_t>(length));
    if (result.transferred && !transfer.writing) {
      memcpy(transfer.memory, port.transfer, result.transferred);
    }

    co_return result;
  }

  const std::string &name() const { return name_; }

private:
  volatile uint8_t *mapConfiguration(::Device::Reader description) {
    auto extent =
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
    auto rounded = alignUp(extent, kPageSize);
    registerMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    auto mapped =
        registerMapping_.map(registerPages_, rounded, MemoryPermissions::kReadWrite,
                             MemoryCache::kStrongUncacheable, 0, registerMapping_.start());
    return reinterpret_cast<volatile uint8_t *>(mapped) + description.getRegisterOffset();
  }

  void mapDma(::Device::Reader description) {
    dmaMapping_ = base::Vmar::reserve(kCurrentAddressSpace, kDmaPoolSize);
    pool_ = reinterpret_cast<uint8_t *>(
        dmaMapping_.map(dma_, kDmaPoolSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                        0, dmaMapping_.start()));
    poolAddress_ = description.getDmaAddress();
  }

  // The controller's registers, which are always in the sixth base address register, and the
  // message it signals interrupts with.
  base::Async<bool> attach(const char *&reason) {

    constexpr unsigned kAhciRegisterIndex = 5;
    auto needed = pci_.neededRegisters() | (1u << kAhciRegisterIndex);
    for (unsigned bar = 0; bar < 6; ++bar) {
      if (!(needed & (1u << bar))) {
        continue;
      }

      auto request = manager_->regionRequest();
      request.setIndex(1 + bar);
      auto response = co_await request.send();
      if (!response.ok()) {
        reason = "a required base address register was not assigned";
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

    registers_ = bars_[kAhciRegisterIndex];
    if (!registers_) {
      reason = "the base address register holding the AHCI registers is absent";
      co_return false;
    }

    try {
      interrupt_ = base::InterruptRef::createMessage(access_, messageAddress_, messageData_);
    } catch (const std::exception &) {
      reason = "the function could not be given a message interrupt";
      co_return false;
    }
    if (!pci_.programOneVector(bars_, messageAddress_, messageData_, reason)) {
      co_return false;
    }

    co_return true;
  }

  bool wait32(const volatile uint8_t *base, size_t offset, uint32_t mask, uint32_t wanted) {
    for (unsigned attempt = 0; attempt < kRegisterAttempts; ++attempt) {
      if ((read32(base, offset) & mask) == wanted) {
        return true;
      }
      relax();
    }
    return false;
  }

  // Firmware hands the controller over through the BIOS handoff; otherwise firmware still driving
  // it and this driver would share registers.
  bool takeOwnership(const char *&reason) {
    if (!(read32(registers_, kHostCapabilities2) & kCapability2Handoff)) {
      return true;
    }

    write32(registers_, kHostHandoff, read32(registers_, kHostHandoff) | kHandoffOsOwned);
    if (!wait32(registers_, kHostHandoff, kHandoffBiosOwned, 0)) {
      reason = "firmware did not release the controller";
      return false;
    }

    // The busy bit means firmware is still saving state; it gets up to two more seconds, and timing
    // out is not an error, since the ownership bit above is what decides.
    (void)wait32(registers_, kHostHandoff, kHandoffBusy, 0);
    return true;
  }

  // Takes the controller from firmware's hands to reset and in AHCI mode: at bind, and again on
  // waking from suspend.
  bool initialize(const char *&reason) {
    // AHCI mode first: in legacy mode the controller presents different registers, and the
    // capability and version registers below are only meaningful once this is set.
    write32(registers_, kHostControl, read32(registers_, kHostControl) | kControlAhciEnable);
    if (!takeOwnership(reason)) {
      return false;
    }

    write32(registers_, kHostControl, read32(registers_, kHostControl) | kControlReset);
    if (!wait32(registers_, kHostControl, kControlReset, 0)) {
      reason = "the controller would not reset";
      return false;
    }

    write32(registers_, kHostControl, read32(registers_, kHostControl) | kControlAhciEnable);
    return true;
  }

  // Starts every port at its engine memory, then lets the controller interrupt.
  void startPorts() {
    auto staggered = (read32(registers_, kHostCapabilities) & kCapabilityStaggeredSpinUp) != 0;
    for (auto &port : ports_) {
      memset(port->engine, 0, kPageSize);
      port->online = false;
      startPort(*port, staggered);
    }

    write32(registers_, kHostInterruptStatus, read32(registers_, kHostInterruptStatus));
    write32(registers_, kHostControl, read32(registers_, kHostControl) | kControlInterruptEnable);
  }

  bool start(const char *&reason) {
    if (!initialize(reason)) {
      return false;
    }

    version_ = read32(registers_, kHostVersion);
    auto capabilities = read32(registers_, kHostCapabilities);
    wide_ = (capabilities & kCapability64Bit) != 0;
    capabilitySpeed_ = (capabilities >> kCapabilitySpeedShift) & kCapabilitySpeedMask;
    auto slots = ((capabilities >> kCapabilitySlotsShift) & kCapabilitySlotsMask) + 1;
    auto implemented = read32(registers_, kHostPortsImplemented);

    if (!slots) {
      reason = "the controller has no command slots";
      return false;
    }

    // Without 64-bit addressing the engine uses 32-bit addresses, so a pool above 4 GB is
    // unreachable. Refusing is the only correct option, since every address would be truncated.
    if (!wide_ && ((poolAddress_ + kDmaPoolSize) > 0x100000000ull)) {
      reason = "the controller addresses 32 bits and its memory is above four gigabytes";
      return false;
    }

    // One page of engine structures and a share of the rest for data, for each port the controller
    // reports.
    unsigned count = 0;
    for (unsigned index = 0; index < kMaximumPorts; ++index) {
      count += (implemented >> index) & 1;
    }

    if (!count) {
      reason = "the controller implements no ports";
      return false;
    }

    auto engineExtent = count * kPageSize;
    auto share = ((kDmaPoolSize - engineExtent) / count) & ~(kPageSize - 1);
    auto transferExtent = share < kMaximumTransfer ? share : kMaximumTransfer;
    if ((engineExtent >= kDmaPoolSize) || (transferExtent < kMinimumTransfer)) {
      reason = "the controller's memory does not hold a useful transfer buffer per port";
      return false;
    }

    unsigned slot = 0;
    for (unsigned index = 0; index < kMaximumPorts; ++index) {
      if (!((implemented >> index) & 1)) {
        continue;
      }

      auto port = std::make_unique<Port>(executor_);
      port->index = index;
      port->registers = registers_ + kPortBase + index * kPortStride;
      port->engine = pool_ + slot * kPageSize;
      port->engineAddress = poolAddress_ + slot * kPageSize;
      port->transfer = pool_ + engineExtent + slot * transferExtent;
      port->transferAddress = poolAddress_ + engineExtent + slot * transferExtent;
      port->transferSize = transferExtent;
      ++slot;
      ports_.push_back(std::move(port));
    }

    startPorts();
    return true;
  }

  // Stops a port's engines. Both must be idle before the addresses they use can be changed.
  bool idlePort(Port &port) {
    auto command = read32(port.registers, kPortCommand);
    if (command & kPortCommandStart) {
      write32(port.registers, kPortCommand, command & ~kPortCommandStart);
    }

    if (!wait32(port.registers, kPortCommand, kPortCommandListRunning, 0)) {
      return false;
    }

    command = read32(port.registers, kPortCommand);
    if (command & kPortCommandFisEnable) {
      write32(port.registers, kPortCommand, command & ~kPortCommandFisEnable);
    }

    return wait32(port.registers, kPortCommand, kPortCommandFisRunning, 0);
  }

  void startPort(Port &port, bool staggered) {
    if (!idlePort(port)) {
      base::logWarning("%s port %u did not go idle; leaving it.", name_.c_str(), port.index);
      return;
    }

    write32(port.registers, kPortCommandList, static_cast<uint32_t>(port.engineAddress));
    write32(port.registers, kPortCommandListUpper, static_cast<uint32_t>(port.engineAddress >> 32));
    write32(port.registers, kPortFisBase,
            static_cast<uint32_t>(port.engineAddress + kReceivedFisOffset));
    write32(port.registers, kPortFisBaseUpper,
            static_cast<uint32_t>((port.engineAddress + kReceivedFisOffset) >> 32));

    // Power and spin-up first: with staggered spin-up, ports start unpowered, and a device that is
    // not spinning never reports detection. Controllers that do not implement these bits ignore
    // them.
    auto command = read32(port.registers, kPortCommand);
    command |= kPortCommandPowerOn;
    if (staggered) {
      command |= kPortCommandSpinUp;
    }

    // Frame reception must be on before the link comes up: the device's first frame writes the
    // signature register, and a controller not receiving drops it.
    write32(port.registers, kPortCommand, command | kPortCommandFisEnable);
    if (!wait32(port.registers, kPortCommand, kPortCommandFisRunning, kPortCommandFisRunning)) {
      base::logWarning("%s port %u did not start receiving frames.", name_.c_str(), port.index);
      return;
    }

    write32(port.registers, kPortSataError, read32(port.registers, kPortSataError));
    write32(port.registers, kPortInterruptStatus, read32(port.registers, kPortInterruptStatus));
    write32(port.registers, kPortInterruptEnable, kPortInterruptEnabled);

    // Checks for a device on the link, waiting only if one might be there. Detection reads 0 for an
    // empty port, which is final, so empty ports cost nothing. It reads 1 while the physical layer
    // is still negotiating, as a just-powered disk reports; the wait below is for that. QEMU never
    // shows it, but real hardware does.
    for (unsigned attempt = 0; attempt < kDetectionAttempts; ++attempt) {
      if ((read32(port.registers, kPortSataStatus) & kSataStatusDetectionMask) !=
          kSataStatusDetectionNegotiating) {
        break;
      }
      relax();
    }

    auto status = read32(port.registers, kPortSataStatus);
    if (((status & kSataStatusDetectionMask) != kSataStatusDetectionPresent) ||
        (((status >> kSataStatusPowerShift) & kSataStatusPowerMask) != kSataStatusPowerActive)) {
      return;
    }

    // The device must finish any work in progress before a command can be issued into the task file
    // registers it still holds.
    if (!wait32(port.registers, kPortTaskFile, kTaskFileBusy | kTaskFileDataRequest, 0)) {
      base::logWarning("%s port %u has a device that did not become ready.", name_.c_str(),
                       port.index);
      return;
    }

    port.signature = read32(port.registers, kPortSignature);
    port.speed = (status >> kSataStatusSpeedShift) & kSataStatusSpeedMask;
    port.atapi = port.signature == kSignatureAtapi;
    port.online = true;

    write32(port.registers, kPortCommand, read32(port.registers, kPortCommand) | kPortCommandStart);
  }

  // Restores a port to a state that accepts commands after one failed or was abandoned. The engine
  // may still own the abandoned slot, so it is stopped rather than reissued into.
  void recover(Port &port) {
    if (!idlePort(port)) {
      base::logError("%s port %u did not go idle; leaving it stopped.", name_.c_str(), port.index);
      port.online = false;
      return;
    }

    write32(port.registers, kPortSataError, read32(port.registers, kPortSataError));
    write32(port.registers, kPortInterruptStatus, read32(port.registers, kPortInterruptStatus));

    if (!wait32(port.registers, kPortTaskFile, kTaskFileBusy | kTaskFileDataRequest, 0)) {
      base::logError("%s port %u has a device that did not clear its task file.", name_.c_str(),
                     port.index);
      port.online = false;
      return;
    }

    write32(port.registers, kPortCommand,
            read32(port.registers, kPortCommand) | kPortCommandFisEnable | kPortCommandStart);
  }

  // A link generation's rate rather than its number: generation 1 is 1.5 Gb/s, so printing the
  // number would be wrong for two of the three.
  static const char *generationRate(unsigned generation) {
    switch (generation) {
    case 1:
      return "1.5";
    case 2:
      return "3.0";
    case 3:
      return "6.0";
    default:
      return "an unknown rate of";
    }
  }

  base::Task timeout(Completion &completion, uint64_t serial, uint64_t allowed) {
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::microseconds(allowed));
    (void)co_await base::Awaitable(executor_, timer.handle());
    if (completion.active && !completion.done && (completion.serial == serial)) {
      completion.timedOut = true;
      complete(completion);
    }
  }

  void complete(Completion &completion) {
    completion.done = true;
    if (completion.waiter) {
      auto waiter = completion.waiter;
      completion.waiter = {};
      executor_.ready(waiter);
    }
  }

  // Handles every port with its bit set in the controller's status, completing its command.
  //
  // One handler rather than each command waiting on the line: the interrupt belongs to the
  // controller, not a port, so a command waiting directly would wake for every other port's
  // completion too.
  base::Task pump() {
    for (;;) {
      auto status = co_await base::Awaitable(executor_, interrupt_);
      if (status != SystemCallError::kSuccess) {
        base::logWarning("Waiting for %s's interrupt failed with %ld.", name_.c_str(),
                         static_cast<long>(status));
        for (auto &port : ports_) {
          port->online = false;
          if (port->completion.active && !port->completion.done) {
            port->completion.canceled = true;
            complete(port->completion);
          }
        }
        co_return;
      }

      // The kernel object before the registers. Acknowledging discards every arrival counted so
      // far, so a message the controller sent for a port that set its status after the reads below
      // would be lost with it, and the command would wait for some other port's interrupt.
      // Acknowledged first, such a message raises one more wake. The line is a message, so there
      // is no level to lower first.
      interrupt_.acknowledge();

      // Until the controller's status reads clear. It latches while any port's status is set, and
      // a port that sets its status again before the controller's bit is cleared may or may not
      // be sent as a new message; reading again rather than relying on one covers both.
      for (auto raised = read32(registers_, kHostInterruptStatus); raised;
           raised = read32(registers_, kHostInterruptStatus)) {
        for (auto &port : ports_) {
          if (!((raised >> port->index) & 1)) {
            continue;
          }

          // The port's status first, then the controller's, in the order the specification gives:
          // clearing the controller's bit while the port still asserts would leave it set with
          // nothing to acknowledge it.
          auto reported = read32(port->registers, kPortInterruptStatus);
          write32(port->registers, kPortInterruptStatus, reported);
          finish(*port, reported);
        }

        write32(registers_, kHostInterruptStatus, raised);
      }
    }
  }

  // Applies one port's status to its current command.
  void finish(Port &port, uint32_t reported) {
    auto &completion = port.completion;
    if (!completion.active || completion.done) {
      return;
    }

    auto taskFile = read32(port.registers, kPortTaskFile);
    auto issued = read32(port.registers, kPortCommandIssue) & (1u << kCommandSlot);
    auto failed = (reported & kPortInterruptFatal) || (taskFile & kTaskFileError);

    // A command neither finished nor failed still owns its slot: the frame that arrived was an
    // intermediate step.
    if (issued && !failed) {
      return;
    }

    // The byte count the engine wrote, which is ordinary memory rather than a register; it must be
    // read only after the reads above established that the command is over.
    std::atomic_thread_fence(std::memory_order_seq_cst);

    auto *header =
        reinterpret_cast<const CommandHeader *>(port.engine + kCommandListOffset) + kCommandSlot;
    completion.transferred = header->transferred;
    completion.status = static_cast<uint8_t>(taskFile);
    completion.error = static_cast<uint8_t>(taskFile >> kTaskFileErrorShift);
    completion.failed = failed != 0;
    complete(completion);
  }

  // Publishes each port with a device to the manager, so a disk driver can take it.
  base::Task enumerate() {
    unsigned published = 0;
    for (auto &port : ports_) {
      if (!port->online) {
        continue;
      }

      if ((port->signature != kSignatureAta) && (port->signature != kSignatureAtapi)) {
        const char *kind = "device of an unrecognized kind";
        if (port->signature == kSignaturePortMultiplier) {
          kind = "port multiplier";
        } else if (port->signature == kSignatureEnclosure) {
          kind = "enclosure processor";
        }

        base::logInfo("%s port %u has an unsupported %s.", name_.c_str(), port->index, kind);
        continue;
      }

      auto pair = base::Channel::create();
      auto service = std::make_unique<PortService>(*this, *port);
      auto server =
          std::make_unique<rpc::AtaPort::Server>(executor_, std::move(pair.first), *service);
      server->onEnded(&PortService::ended, service.get());
      server->start();

      auto request = manager_->publishRequest();
      request.setParent(node_);
      auto childName = name_ + "/port" + std::to_string(port->index);
      request.setName(capnp::Text::Reader(childName.data(), childName.size()));

      // Only the command set the device implements. Individual disks are distinguished by their
      // IDENTIFY data, which the disk driver reads; this driver does not publish identifiers from
      // it.
      std::string identifier = port->atapi ? "ata:packet" : "ata:disk";
      auto names = request.initIdentifiers(1);
      names.set(0, capnp::Text::Reader(identifier.data(), identifier.size()));

      request.initRegisters(0);
      request.setInterruptNumber(0);
      request.setInterruptFlags(0);
      request.setMessageRequester(0xffffffffu);
      request.handles.transport = std::move(pair.second);

      auto response = co_await request.send();
      if (!response.ok()) {
        base::logError("Publishing %s failed with %ld.", childName.c_str(),
                       static_cast<long>(response.status()));
        continue;
      }

      port->publication = response.results().getDeviceId();
      services_.push_back(std::move(service));
      servers_.push_back(std::move(server));
      ++published;

      base::logInfo("%s port %u has a %s at %s Gb/s.", name_.c_str(), port->index,
                    port->atapi ? "packet device" : "SATA disk", generationRate(port->speed));
    }

    base::logInfo("%s published %u device(s).", name_.c_str(), published);

    auto finished = co_await manager_->enumeratedRequest().send();
    if (!finished.ok()) {
      base::logError("Reporting %s enumeration complete failed with %ld.", name_.c_str(),
                     static_cast<long>(finished.status()));
    }

    co_return;
  }

  base::Executor &executor_;
  std::string name_;
  uint32_t node_ = 0;

  pci::Function pci_;
  base::Pageset registerPages_;
  base::Vmar registerMapping_;
  std::vector<base::Pageset> barPages_;
  std::vector<base::Vmar> barMappings_;
  volatile uint8_t *bars_[6] = {};
  volatile uint8_t *registers_ = nullptr;
  // The kernel's record of the device, through which its message interrupt is allocated and which
  // holds its DMA pool.
  base::Device access_;
  base::Interrupt interrupt_;
  uint64_t messageAddress_ = 0;
  uint32_t messageData_ = 0;

  // Every port's lock, held from suspend to resume.
  std::vector<base::AsyncMutex::Guard> suspendHeld_;

  base::Pageset dma_;
  base::Vmar dmaMapping_;
  uint8_t *pool_ = nullptr;
  uint64_t poolAddress_ = 0;

  uint32_t version_ = 0;
  uint32_t capabilitySpeed_ = 0;
  bool wide_ = false;
  uint64_t serial_ = 0;

  // Stable addresses, since a port's lock and completion are referenced across suspensions and a
  // growing vector would move them.
  std::vector<std::unique_ptr<Port>> ports_;

  std::unique_ptr<base::rpc::Client> managerTransport_;
  std::unique_ptr<rpc::DeviceManager::Client> manager_;

  std::unique_ptr<rpc::DeviceProvider::Server> providerServer_;
  BusCallers busCallers_;

  std::vector<std::unique_ptr<PortService>> services_;
  std::vector<std::unique_ptr<rpc::AtaPort::Server>> servers_;

  friend class PortService;
};

base::rpc::Handled BusCallers::suspend(SuspendContext context) {
  (void)co_await controller_.suspend();
  context.reply();
  co_return;
}

base::rpc::Handled BusCallers::resume(ResumeContext context) {
  if (!co_await controller_.resume()) {
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }
  context.reply();
  co_return;
}

base::rpc::Handled PortService::info(InfoContext context) {
  if (!port_.online) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }

  context.results().setPacket(port_.atapi);
  context.results().setLinkSpeed(port_.speed);
  context.results().setMaximumTransfer(static_cast<uint32_t>(port_.transferSize));
  context.reply();
  co_return;
}

base::rpc::Handled PortService::command(CommandContext context) {
  auto length = context.params().getLength();
  auto offset = context.params().getOffset();
  auto writing = context.params().getWriting();

  if (!port_.online) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }

  if (length > port_.transferSize) {
    context.fail(SystemCallError::kOutOfBounds);
    co_return;
  }

  // The engine's byte count field is length minus one and must be even, so odd lengths are not
  // supported.
  if (length & 1) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }

  // Found before claiming the port, so a command naming no buffer of this connection fails off the
  // path that holds the port's lock. Held until the command is done, whatever the disk driver
  // releases meanwhile.
  std::shared_ptr<block::Buffer> buffer;
  Transfer transfer;
  if (length) {
    if (auto found = buffers_.find(context.params().getBuffer(), offset, length, buffer);
        found != SystemCallError::kSuccess) {
      context.fail(found);
      co_return;
    }

    transfer.memory = buffer->base() + offset;
    transfer.length = length;
    transfer.writing = writing;
  }

  // The caller may allow longer than the usual five seconds, up to kLongestTimeout, for a command
  // that waits on the medium, such as the first after a disk has spun down.
  auto allowed = uint64_t{context.params().getTimeoutMilliseconds()} * 1000;
  allowed = allowed ? std::min(allowed, kLongestTimeout) : kCommandTimeout;

  auto result = co_await controller_.issue(port_, context.params().getCommand(),
                                           context.params().getFeatures(),
                                           context.params().getLba(), context.params().getCount(),
                                           context.params().getDevice(), transfer, allowed);

  if (result.canceled) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }

  if (result.timedOut) {
    base::logError("%s port %u did not answer command %02x.", controller_.name().c_str(),
                   port_.index, context.params().getCommand());
    context.fail(SystemCallError::kTimedOut);
    co_return;
  }

  if (result.failed) {
    base::logError("%s port %u failed command %02x: status %02x, error %02x.",
                   controller_.name().c_str(), port_.index, context.params().getCommand(),
                   result.status, result.error);
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }

  context.results().setTransferred(result.transferred);
  context.reply();
  co_return;
}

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

// Called by the Loader when the Device Manager opens the name this process declares.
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
} // namespace desktop::ahci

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

  desktop::ahci::Driver driver(executor);
  desktop::ahci::ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();

  executor.run();

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
