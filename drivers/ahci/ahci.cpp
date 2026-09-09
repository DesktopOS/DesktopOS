/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AHCI SATA host controller
 *   Desktop Drivers
 **********************************************************/
#include "ahci.h"
#include <pci/pci.h>

#include <algorithm>
#include <ata.capnp.h>
#include <ata.rpc.h>
#include <atomic>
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
// The pool the manifest asks for, and how it is divided. A port needs one page of engine
// structures -- command list, received frames and the one command table -- and a run of memory to
// move data through, because a caller's pageset is pages from wherever the allocator had one and
// the engine reads by physical address.
constexpr size_t kDmaPoolSize = 4 * 1024 * 1024;

// How much one command moves, at most and at least. A port gets an equal share of what the engine
// structures leave, capped at the first: a controller with a few ports would otherwise divide four
// megabytes into buffers far larger than a caller ever asks to fill, and one with thirty-two of
// them would not fit a fixed share at all. Below the second there is no point continuing -- a
// filesystem read is several pages and would be split into a command each.
constexpr size_t kMaximumTransfer = 128 * 1024;
constexpr size_t kMinimumTransfer = 32 * 1024;

// One scatter/gather entry per command, which is only enough because the memory it points at is
// contiguous and no larger than an entry can describe.
static_assert(kMaximumTransfer <= kRegionMaximum);

// How long a command is given before the device is treated as having stopped answering. The same
// five seconds xHCI gives a control transfer, and for the same reason.
constexpr uint64_t kCommandTimeout = 5ull * 1000 * 1000;

// How long the specification's register waits are allowed to take. A reset is quoted at a second;
// the rest settle far faster, and the loop below is a spin rather than a sleep.
constexpr unsigned kRegisterAttempts = 2000000;

// And how long a link that is still negotiating is given. Shorter, because this one is per port and
// is waited out at boot: a controller with nothing on most of its ports must not spend a register
// wait on each of them.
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

// What a command's completion carries back, and what the coroutine that issued it waits on.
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

// The caller's buffer, mapped for as long as one command takes. The device never sees it; this is
// the far end of the copy through the pool.
class Window {
public:
  Window(base::PagesetRef pages, size_t extent, bool writable) {
    extent = alignUp(extent, kPageSize);
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, extent);
    memory_ = reinterpret_cast<uint8_t *>(mapping_.map(
        pages, extent, writable ? MemoryPermissions::kReadWrite : MemoryPermissions::kRead,
        MemoryCache::kWriteBack, 0, mapping_.start()));
  }

  uint8_t *memory() const { return memory_; }

private:
  base::Vmar mapping_;
  uint8_t *memory_ = nullptr;
};

// One port of the controller, with the memory its engine reads and the state of the command in it.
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

  // One command at a time, which is what a non-queued command means: it owns the task file
  // registers until the device hands them back.
  base::AsyncMutex lock;
  Completion completion;

  uint64_t publication = 0;
  base::Channel transport;
};

// One command's data, as the caller's mapped memory rather than the port's. Empty for a command
// that moves none.
struct Transfer {
  uint8_t *memory = nullptr;
  size_t length = 0;
  bool writing = false;
};
} // namespace

class Controller;

// The transport one disk driver is given, which is one port of this controller.
class PortService : public rpc::AtaPort::Service {
public:
  PortService(Controller &controller, Port &port) : controller_(controller), port_(port) {}

  base::rpc::Handled info(InfoContext context) override;
  base::rpc::Handled command(CommandContext context) override;

private:
  Controller &controller_;
  Port &port_;
};

// A bus has nothing of its own to say to a caller and still has to take one, every bound device
// being reachable by the name the manager gave it.
class BusCallers : public rpc::DeviceProvider::Service {
public:
  base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(base::ChannelRef(context.paramHandles.client));
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    held_.clear();
    context.reply();
    co_return;
  }

private:
  std::vector<base::Channel> held_;
};

class Controller : public rpc::DriverProvider::Service {
public:
  explicit Controller(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    if (registers_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto description = context.params().getDevice();
    name_ = description.getName().cStr();
    node_ = description.getNode();
    registerPages_ = base::Pageset(base::PagesetRef(
        context.paramHandles.registers,
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize())));
    dma_ = base::Pageset(
        base::PagesetRef(context.paramHandles.dma, static_cast<size_t>(description.getDmaSize())));
    told_ = base::Channel(base::ChannelRef(context.paramHandles.manager));

    if (!registerPages_.valid() || !dma_.valid() || !told_.valid() ||
        (description.getDmaSize() != kDmaPoolSize)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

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

    managerTransport_ = std::make_unique<base::rpc::Client>(executor_, told_.handle(),
                                                            rpc::DeviceManager::kInterfaceId);
    manager_ = std::make_unique<rpc::DeviceManager::Client>(*managerTransport_);
    managerTransport_->start();

    auto pair = base::Channel::create();
    provider_ = std::move(pair.first);
    providerServer_ =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, provider_.handle(), busCallers_);
    providerServer_->start();
    context.handles.provider = pair.second.release();

    base::logInfo("Took %s: AHCI %x.%02x, %u port(s), up to %s Gb/s%s.", name_.c_str(),
                  version_ >> 16, (version_ >> 8) & 0xff, static_cast<unsigned>(ports_.size()),
                  generationRate(capabilitySpeed_), wide_ ? ", 64-bit addressing" : "");

    // Answered before anything is published, for the reason the PCI bus driver gives: the manager
    // is inside this bind and cannot take a publication until it returns.
    context.reply();

    executor_.spawn(pump());
    executor_.spawn(enumerate());
    co_return;
  }

  // One command, issued in the port's single slot and waited for, with the caller's data copied in
  // and out inside the same lock.
  //
  // The copies belong here rather than at either end of a call to this. There is one transfer
  // buffer per port, and it is in use from the moment a write's bytes are laid into it until a
  // read's have been taken out again -- so a caller that copied on its own side of this would hold
  // the port's buffer across a stretch of time the port's lock did not cover, and a second request
  // arriving in that stretch would write its payload over one the device was still reading, or
  // still filling.
  base::Async<Completion> issue(Port &port, uint8_t command, uint16_t features, uint64_t lba,
                                uint16_t count, uint8_t device, const Transfer &transfer) {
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

    // The frame the device reads. Its fields are the task file registers, split across two halves
    // for the 48-bit forms: the low three address bytes and the low feature and count bytes are
    // written where a 28-bit command writes them, and the high halves follow.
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

    // The engine reads all of the above out of memory the processor has just written, and the
    // register write below is what tells it to. Nothing may be reordered across that.
    std::atomic_thread_fence(std::memory_order_seq_cst);
    write32(port.registers, kPortCommandIssue, 1u << kCommandSlot);

    executor_.spawn(timeout(port.completion, port.completion.serial));
    co_await CompletionAwaiter(port.completion);

    result = port.completion;
    port.completion.active = false;

    // A command that ended in an error or was abandoned leaves the engine holding a slot this
    // driver has stopped waiting for, so the port is restarted before the next one is issued.
    if (result.failed || result.timedOut) {
      recover(port);
      co_return result;
    }

    // The engine can report having moved more than it was given room for only if something is
    // wrong; taking the smaller of the two is what keeps a bad count from being a bad copy.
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

  // The controller's own registers, which are in the sixth base address register and nowhere else,
  // and the message it raises its interrupt with.
  base::Async<bool> attach(const char *&reason) {
    base::rpc::Client transport(executor_, told_.handle(), rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(transport);
    transport.start();

    constexpr unsigned kAhciRegisterIndex = 5;
    auto needed = pci_.neededRegisters() | (1u << kAhciRegisterIndex);
    for (unsigned bar = 0; bar < 6; ++bar) {
      if (!(needed & (1u << bar))) {
        continue;
      }

      auto request = manager.regionRequest();
      request.setIndex(1 + bar);
      auto response = co_await request.send();
      if (!response.ok()) {
        reason = "a required base address register was not assigned";
        transport.stop();
        co_return false;
      }

      auto offset = static_cast<size_t>(response.results().getOffset());
      auto extent = offset + static_cast<size_t>(response.results().getSize());
      auto rounded = alignUp(extent, kPageSize);
      barPages_.emplace_back(base::PagesetRef(response.handles.pages, rounded));
      barMappings_.push_back(base::Vmar::reserve(kCurrentAddressSpace, rounded));
      auto mapped =
          barMappings_.back().map(barPages_.back(), rounded, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, barMappings_.back().start());
      bars_[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
    }

    registers_ = bars_[kAhciRegisterIndex];
    if (!registers_) {
      reason = "the base address register holding the AHCI registers is absent";
      transport.stop();
      co_return false;
    }

    auto request = manager.messageInterruptRequest();
    auto response = co_await request.send();
    if (!response.ok()) {
      reason = "the function could not be given a message interrupt";
      transport.stop();
      co_return false;
    }

    interrupt_ = base::Interrupt(base::InterruptRef(response.handles.interrupt));
    if (!pci_.programOneVector(bars_, response.results().getAddress(), response.results().getData(),
                               reason)) {
      transport.stop();
      co_return false;
    }

    transport.stop();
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

  // Firmware hands the controller over rather than being taken from: a machine whose firmware is
  // still driving this one would otherwise be two drivers on one set of registers.
  bool takeOwnership(const char *&reason) {
    if (!(read32(registers_, kHostCapabilities2) & kCapability2Handoff)) {
      return true;
    }

    write32(registers_, kHostHandoff, read32(registers_, kHostHandoff) | kHandoffOsOwned);
    if (!wait32(registers_, kHostHandoff, kHandoffBiosOwned, 0)) {
      reason = "firmware did not release the controller";
      return false;
    }

    // The busy bit says firmware is still copying state out; it is allowed a further two seconds
    // and its absence is not an error, the ownership bit above being what actually decides.
    (void)wait32(registers_, kHostHandoff, kHandoffBusy, 0);
    return true;
  }

  bool start(const char *&reason) {
    // AHCI mode first: a controller in its legacy mode answers a different set of registers, and
    // the capability and version registers below are only meaningful once this is set.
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

    version_ = read32(registers_, kHostVersion);
    auto capabilities = read32(registers_, kHostCapabilities);
    wide_ = (capabilities & kCapability64Bit) != 0;
    capabilitySpeed_ = (capabilities >> kCapabilitySpeedShift) & kCapabilitySpeedMask;
    auto slots = ((capabilities >> kCapabilitySlotsShift) & kCapabilitySlotsMask) + 1;
    auto staggered = (capabilities & kCapabilityStaggeredSpinUp) != 0;
    auto implemented = read32(registers_, kHostPortsImplemented);

    if (!slots) {
      reason = "the controller has no command slots";
      return false;
    }

    // Without 64-bit addressing the engine reads a 32-bit address, so a pool above four gigabytes
    // is memory this controller cannot be pointed at. Refusing is the only honest answer: every
    // address in it would be truncated.
    if (!wide_ && ((poolAddress_ + kDmaPoolSize) > 0x100000000ull)) {
      reason = "the controller addresses 32 bits and its memory is above four gigabytes";
      return false;
    }

    // A page of engine structures and a share of what is left to move data through, per port that
    // the controller says exists.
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

      memset(port->engine, 0, kPageSize);
      startPort(*port, staggered);
      ports_.push_back(std::move(port));
    }

    write32(registers_, kHostInterruptStatus, read32(registers_, kHostInterruptStatus));
    write32(registers_, kHostControl, read32(registers_, kHostControl) | kControlInterruptEnable);
    return true;
  }

  // Stops a port's engines. Both have to be idle before the addresses they read can be changed.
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
      base::logWarning("%s port %u would not go idle and is left alone.", name_.c_str(),
                       port.index);
      return;
    }

    write32(port.registers, kPortCommandList, static_cast<uint32_t>(port.engineAddress));
    write32(port.registers, kPortCommandListUpper, static_cast<uint32_t>(port.engineAddress >> 32));
    write32(port.registers, kPortFisBase,
            static_cast<uint32_t>(port.engineAddress + kReceivedFisOffset));
    write32(port.registers, kPortFisBaseUpper,
            static_cast<uint32_t>((port.engineAddress + kReceivedFisOffset) >> 32));

    // Power and spin-up first, because a staggered controller leaves its ports unpowered and a
    // device that is not spinning never reports a detection. Both bits are ignored by a controller
    // that does not implement them.
    auto command = read32(port.registers, kPortCommand);
    command |= kPortCommandPowerOn;
    if (staggered) {
      command |= kPortCommandSpinUp;
    }

    // Receiving frames has to be on before the link comes up: the device's first frame is what
    // writes the signature register, and a controller that is not receiving drops it.
    write32(port.registers, kPortCommand, command | kPortCommandFisEnable);
    if (!wait32(port.registers, kPortCommand, kPortCommandFisRunning, kPortCommandFisRunning)) {
      base::logWarning("%s port %u would not start receiving frames.", name_.c_str(), port.index);
      return;
    }

    write32(port.registers, kPortSataError, read32(port.registers, kPortSataError));
    write32(port.registers, kPortInterruptStatus, read32(port.registers, kPortInterruptStatus));
    write32(port.registers, kPortInterruptEnable, kPortInterruptEnabled);

    // Whether anything is on the link, waiting only where something might be. Detection reads 0 for
    // a port with nothing attached, and that answer is final -- so an empty port costs nothing
    // here. It reads 1 while the physical layer is still negotiating, which is what a disk that has
    // only just been powered reports and what the wait below is for; QEMU never shows it, and a
    // machine with a real disk in it does.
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

    // The device has to have finished whatever it was doing before a command can be issued into
    // the task file registers it is still holding.
    if (!wait32(port.registers, kPortTaskFile, kTaskFileBusy | kTaskFileDataRequest, 0)) {
      base::logWarning("%s port %u is occupied by a device that will not go ready.", name_.c_str(),
                       port.index);
      return;
    }

    port.signature = read32(port.registers, kPortSignature);
    port.speed = (status >> kSataStatusSpeedShift) & kSataStatusSpeedMask;
    port.atapi = port.signature == kSignatureAtapi;
    port.online = true;

    write32(port.registers, kPortCommand, read32(port.registers, kPortCommand) | kPortCommandStart);
  }

  // Puts a port back in a state that will take a command, after one ended in an error or was
  // abandoned. The engine may still own the abandoned slot, so it is stopped rather than reissued
  // into.
  void recover(Port &port) {
    if (!idlePort(port)) {
      base::logError("%s port %u will not go idle and is being left stopped.", name_.c_str(),
                     port.index);
      port.online = false;
      return;
    }

    write32(port.registers, kPortSataError, read32(port.registers, kPortSataError));
    write32(port.registers, kPortInterruptStatus, read32(port.registers, kPortInterruptStatus));

    if (!wait32(port.registers, kPortTaskFile, kTaskFileBusy | kTaskFileDataRequest, 0)) {
      base::logError("%s port %u holds a device that will not clear its task file.", name_.c_str(),
                     port.index);
      port.online = false;
      return;
    }

    write32(port.registers, kPortCommand,
            read32(port.registers, kPortCommand) | kPortCommandFisEnable | kPortCommandStart);
  }

  // What a link generation runs at, as the rate rather than the number: generation 1 is 1.5 Gb/s
  // and not 1, so a log line that printed the generation would be quietly wrong about two of the
  // three.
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

  base::Task timeout(Completion &completion, uint64_t serial) {
    auto timer = base::Timer::create();
    timer.set(kSystemCallTimerRelative, kCommandTimeout);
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

  // Every port whose bit is set in the controller's own status, and what its command did.
  //
  // One of these rather than each command awaiting the line itself: the interrupt is the
  // controller's and not a port's, so a command that waited on it directly would wake for every
  // other port's completion as well.
  base::Task pump() {
    for (;;) {
      auto status = co_await base::Awaitable(executor_, interrupt_);
      if (status != SystemCallError::kSuccess) {
        base::logWarning("%s's interrupt stopped answering with %ld.", name_.c_str(),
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

      auto raised = read32(registers_, kHostInterruptStatus);
      for (auto &port : ports_) {
        if (!((raised >> port->index) & 1)) {
          continue;
        }

        // The port's own status first and the controller's second, which is the order the
        // specification gives: clearing the controller's bit while the port still asserts would
        // leave the line raised with nothing to acknowledge it.
        auto reported = read32(port->registers, kPortInterruptStatus);
        write32(port->registers, kPortInterruptStatus, reported);
        finish(*port, reported);
      }

      write32(registers_, kHostInterruptStatus, raised);
      interrupt_.acknowledge();
    }
  }

  // What one port's report means for the command in it.
  void finish(Port &port, uint32_t reported) {
    auto &completion = port.completion;
    if (!completion.active || completion.done) {
      return;
    }

    auto taskFile = read32(port.registers, kPortTaskFile);
    auto issued = read32(port.registers, kPortCommandIssue) & (1u << kCommandSlot);
    auto failed = (reported & kPortInterruptFatal) || (taskFile & kTaskFileError);

    // A command that is neither finished nor failed is one whose slot the engine still owns: the
    // frame that arrived was a step of it and not its end.
    if (issued && !failed) {
      return;
    }

    // The byte count the engine wrote, which is ordinary memory rather than a register: the reads
    // above are what established that the command is over, and this must not be taken from before
    // them.
    std::atomic_thread_fence(std::memory_order_seq_cst);

    auto *header =
        reinterpret_cast<const CommandHeader *>(port.engine + kCommandListOffset) + kCommandSlot;
    completion.transferred = header->transferred;
    completion.status = static_cast<uint8_t>(taskFile);
    completion.error = static_cast<uint8_t>(taskFile >> kTaskFileErrorShift);
    completion.failed = failed != 0;
    complete(completion);
  }

  // Each port with a device on it, said to the manager so that a disk driver can be given one.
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

        base::logInfo("%s port %u holds a %s, which nothing here drives.", name_.c_str(),
                      port->index, kind);
        continue;
      }

      auto pair = base::Channel::create();
      auto service = std::make_unique<PortService>(*this, *port);
      auto server =
          std::make_unique<rpc::AtaPort::Server>(executor_, pair.first.handle(), *service);
      server->start();

      auto request = manager_->publishRequest();
      request.setParent(node_);
      auto childName = name_ + "/port" + std::to_string(port->index);
      request.setName(capnp::Text::Reader(childName.data(), childName.size()));

      // The command set the device answers, and nothing finer. A disk is a disk whatever is
      // printed on it: what distinguishes one from another is in its IDENTIFY answer, which is the
      // disk driver's to read and not this driver's to publish an identifier from.
      std::string identifier = port->atapi ? "ata:packet" : "ata:disk";
      auto names = request.initIdentifiers(1);
      names.set(0, capnp::Text::Reader(identifier.data(), identifier.size()));

      request.initRegisters(0);
      request.setInterruptNumber(0);
      request.setInterruptFlags(0);
      request.setMessageRequester(0xffffffffu);
      request.handles.transport = pair.second.release();

      auto response = co_await request.send();
      if (!response.ok()) {
        base::logError("Publishing %s failed with %ld.", childName.c_str(),
                       static_cast<long>(response.status()));
        continue;
      }

      port->publication = response.results().getDeviceId();
      port->transport = std::move(pair.first);
      services_.push_back(std::move(service));
      servers_.push_back(std::move(server));
      ++published;

      base::logInfo("%s port %u has a %s at %s Gb/s.", name_.c_str(), port->index,
                    port->atapi ? "packet device" : "SATA disk", generationRate(port->speed));
    }

    base::logInfo("%s published %u device(s).", name_.c_str(), published);

    auto finished = co_await manager_->enumeratedRequest().send();
    if (!finished.ok()) {
      base::logError("Saying %s is enumerated failed with %ld.", name_.c_str(),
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
  base::Interrupt interrupt_;

  base::Pageset dma_;
  base::Vmar dmaMapping_;
  uint8_t *pool_ = nullptr;
  uint64_t poolAddress_ = 0;

  uint32_t version_ = 0;
  uint32_t capabilitySpeed_ = 0;
  bool wide_ = false;
  uint64_t serial_ = 0;

  // Stable addresses, because a port's lock and completion are referred to across suspensions and
  // a vector that grew would move them out from under one.
  std::vector<std::unique_ptr<Port>> ports_;

  base::Channel told_;
  std::unique_ptr<base::rpc::Client> managerTransport_;
  std::unique_ptr<rpc::DeviceManager::Client> manager_;

  base::Channel provider_;
  std::unique_ptr<rpc::DeviceProvider::Server> providerServer_;
  BusCallers busCallers_;

  std::vector<std::unique_ptr<PortService>> services_;
  std::vector<std::unique_ptr<rpc::AtaPort::Server>> servers_;

  friend class PortService;
};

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
  base::Pageset buffer(base::PagesetRef(context.paramHandles.buffer, 0));

  if (!port_.online) {
    context.fail(SystemCallError::kCanceled);
    co_return;
  }

  if (length > port_.transferSize) {
    context.fail(SystemCallError::kOutOfBounds);
    co_return;
  }

  // The engine's byte count is one less than the length and has to be even, so an odd length is
  // not a transfer this can ask for.
  if (length && (!buffer.valid() || (length & 1))) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }

  if (offset > std::numeric_limits<uint64_t>::max() - length) {
    context.fail(SystemCallError::kOutOfBounds);
    co_return;
  }

  try {
    // Mapped here and copied there: reaching the caller's pages can fail, and doing it before the
    // port is claimed keeps a failure off the one path that has to hold the port's lock.
    std::unique_ptr<Window> window;
    Transfer transfer;
    if (length) {
      window = std::make_unique<Window>(buffer, static_cast<size_t>(offset) + length, !writing);
      transfer.memory = window->memory() + offset;
      transfer.length = length;
      transfer.writing = writing;
    }

    auto result = co_await controller_.issue(port_, context.params().getCommand(),
                                             context.params().getFeatures(),
                                             context.params().getLba(), context.params().getCount(),
                                             context.params().getDevice(), transfer);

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
  } catch (const std::exception &) {
    context.fail(SystemCallError::kAccess);
  }

  co_return;
}

// What the Loader says to this process when the Device Manager opened the name it declared.
class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Controller &driver)
      : executor_(executor), driver_(driver) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client, driver_);
    server->start();
    callers_.push_back(std::move(server));
    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Controller &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::ahci

int main(int, char *[], char *[]) {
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

  desktop::ahci::Controller driver(executor);
  desktop::ahci::ProviderImplementation answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();

  executor.run();

  desktop::base::logError("The loop ended, which it should not have.");
  return 1;
}
