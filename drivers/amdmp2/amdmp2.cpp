/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   AMD MP2 I2C bus driver
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/firmware.h"

#include <acpi.capnp.h>
#include <acpi.rpc.h>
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
#include <base/system/time.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <exception>
#include <i2c.capnp.h>
#include <i2c.rpc.h>
#include <memory>
#include <optional>
#include <pci/pci.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <vector>

// The I2C buses of AMD's Sensor Fusion Hub on Raven, Renoir and Cezanne processors.
//
// The host never touches an I2C controller here. The buses belong to the MP2, a microcontroller
// behind a PCI function, and the host asks it for each transfer through a mailbox in that
// function's registers. Firmware describes the two halves separately: the PCI function is the
// mailbox, and each bus is an ACPI device (AMDI0011) whose _UID is its number to the MP2 and under
// which, or pointing at which, the namespace puts the devices on that bus. Both arrive here, in
// either order, and a bus starts once both its own device and the mailbox have.
//
// The mailbox protocol follows Linux's i2c-amd-mp2-pci.c and i2c-amd-mp2-plat.c; AMD has published
// no specification. See drivers/i2c.md.
namespace desktop::amd_mp2 {
namespace {

constexpr size_t kPageSize = 0x1000;

// Mailbox registers, in the function's third base address register. Commands go to one register per
// bus; the eight after them hold either the data of a transfer of up to 32 bytes or the address of
// a buffer for a longer one, and are shared by both buses, so one command is outstanding at a time.
// Completions arrive in one register per bus.
constexpr unsigned kMailboxBar = 2;
constexpr size_t kCommandBus0 = 0x10500;
constexpr size_t kCommandBus1 = 0x10504;
constexpr size_t kData = 0x10508;
constexpr size_t kDataBytes = 32;
constexpr size_t kEventBus0 = 0x10684;
constexpr size_t kEventBus1 = 0x10688;
constexpr size_t kInterruptEnable = 0x10690;
constexpr size_t kMailboxEnd = 0x10694;

// A command register's fields.
constexpr uint32_t kCommandRead = 0;
constexpr uint32_t kCommandWrite = 1;
constexpr uint32_t kCommandEnable = 2;
constexpr unsigned kCommandBusShift = 4;
constexpr unsigned kCommandAddressShift = 8;
constexpr unsigned kCommandLengthShift = 16;
constexpr unsigned kCommandSpeedShift = 28;

// Set when the data travels in the mailbox registers; clear when they hold a buffer's address.
constexpr uint32_t kCommandInMailbox = 1u << 31;

// A length is twelve bits.
constexpr uint32_t kMaximumLength = 0xfff;

// An event register's fields. Zero means no event.
constexpr uint32_t kEventResponseMask = 0x3;
constexpr uint32_t kEventSuccess = 1;
constexpr unsigned kEventStatusShift = 2;
constexpr uint32_t kEventStatusMask = 0x1f;
constexpr unsigned kEventLengthShift = 12;
constexpr uint32_t kEventLengthMask = 0xfff;
constexpr unsigned kEventAddressShift = 24;

constexpr uint32_t kStatusReadComplete = 0;
constexpr uint32_t kStatusWriteComplete = 2;
constexpr uint32_t kStatusEnableComplete = 4;

// How long the MP2 has to answer a command, as Linux allows it.
constexpr uint64_t kCommandTimeout = 250 * 1000;

// A timer parked far enough out not to fire between commands. See Mp2::watch.
constexpr uint64_t kParked = 3600ull * 1000 * 1000;

constexpr unsigned kBusCount = 2;

uint64_t now() {
  uint64_t seconds = 0;
  uint64_t nanoseconds = 0;
  (void)base::clockGet(kSystemCallClockMonotonic, &seconds, &nanoseconds);
  return seconds * 1000000 + nanoseconds / 1000;
}

// The MP2's speed codes, from the fastest clock the bus's devices accept. Linux uses 400 kHz for a
// speed it does not recognize, and so does this.
uint32_t speedCode(uint32_t hertz) {
  switch (hertz) {
  case 100000:
    return 0;
  case 1000000:
    return 2;
  case 1400000:
    return 3;
  case 3400000:
    return 4;
  default:
    return 1;
  }
}

const char *statusName(uint32_t status) {
  switch (status) {
  case 0:
    return "read complete";
  case 1:
    return "read failed";
  case 2:
    return "write complete";
  case 3:
    return "write failed";
  case 4:
    return "bus enabled";
  case 5:
    return "bus enable failed";
  case 8:
    return "invalid length";
  case 9:
    return "invalid address";
  case 10:
    return "invalid bus";
  case 11:
    return "invalid buffer address";
  case 12:
    return "invalid command";
  case 15:
    return "bus not initialized";
  default:
    return "unknown status";
  }
}
} // namespace

// The mailbox: the PCI function's registers, its interrupt, and the buffer for long transfers.
class Mp2 {
public:
  explicit Mp2(base::Executor &executor) : executor_(executor), lock_(executor) {}

  bool ready() const { return ready_; }

  // Maps the mailbox and its interrupt. False, with `reason`, for a function this cannot drive.
  base::Async<bool> attach(rpc::DriverProvider::Service::BindContext &context,
                           base::rpc::Client &told, const char *&reason) {
    auto description = context.params().getDevice();
    configurationPages_ = base::Pageset(base::PagesetRef(
        context.paramHandles.registers.release(),
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize())));
    dma_ = base::Pageset(base::PagesetRef(context.paramHandles.dma.release(),
                                          static_cast<size_t>(description.getDmaSize())));

    if (!configurationPages_.valid() || !told.channel().isValid() || !dma_.valid() ||
        (description.getDmaSize() < kMaximumLength + 1)) {
      reason = "the function arrived without its configuration space, manager or buffer";
      co_return false;
    }

    auto extent =
        static_cast<size_t>(description.getRegisterOffset() + description.getRegisterSize());
    auto rounded = (extent + kPageSize - 1) & ~(kPageSize - 1);
    configurationMapping_ = base::Vmar::reserve(kCurrentAddressSpace, rounded);
    auto configuration = reinterpret_cast<volatile uint8_t *>(configurationMapping_.map(
                             configurationPages_, rounded, MemoryPermissions::kReadWrite,
                             MemoryCache::kStrongUncacheable, 0, configurationMapping_.start())) +
                         description.getRegisterOffset();
    pci_.probe(configuration);

    rpc::DeviceManager::Client manager(told);

    auto needed = pci_.neededRegisters() | (1u << kMailboxBar);
    for (unsigned bar = 0; bar < 6; ++bar) {
      if (!(needed & (1u << bar))) {
        continue;
      }

      auto request = manager.regionRequest();
      request.setIndex(1 + bar);
      auto response = co_await request.send();
      if (!response.ok()) {
        reason = "a required base address register was not assigned";
        co_return false;
      }

      auto offset = static_cast<size_t>(response.results().getOffset());
      auto size = static_cast<size_t>(response.results().getSize());
      auto span = ((offset + size) + kPageSize - 1) & ~(kPageSize - 1);
      barPages_.emplace_back(base::PagesetRef(response.handles.pages.release(), span));
      barMappings_.push_back(base::Vmar::reserve(kCurrentAddressSpace, span));
      auto mapped =
          barMappings_.back().map(barPages_.back(), span, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, barMappings_.back().start());
      bars_[bar] = reinterpret_cast<volatile uint8_t *>(mapped) + offset;
      if (bar == kMailboxBar) {
        mailboxSize_ = size;
      }
    }

    mailbox_ = bars_[kMailboxBar];
    if (!mailbox_ || (mailboxSize_ < kMailboxEnd)) {
      reason = "the mailbox's base address register is absent or too small";
      co_return false;
    }

    // As Linux does before requesting its vector. The MP2 raises its message regardless, so this
    // register seems to be the firmware's own; it is written because the one working driver does.
    write(kInterruptEnable, 0);

    auto request = manager.messageInterruptRequest();
    auto response = co_await request.send();
    if (!response.ok()) {
      reason = "the function could not be given a message interrupt";
      co_return false;
    }

    interrupt_ = response.handles.interrupt.take();
    messageAddress_ = response.results().getAddress();
    messageData_ = response.results().getData();
    if (!pci_.programOneVector(bars_, messageAddress_, messageData_, reason)) {
      co_return false;
    }

    bufferMapping_ = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
    buffer_ = reinterpret_cast<uint8_t *>(
        bufferMapping_.map(dma_, kPageSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack,
                           0, bufferMapping_.start()));
    bufferAddress_ = description.getDmaAddress();

    // Stale events from firmware or an earlier driver would be taken for answers to commands this
    // driver sends. Only the event registers are cleared: writing a command register sends a
    // command, and zero is a read of nothing from address zero, whose answer arrives later.
    write(kEventBus0, 0);
    write(kEventBus1, 0);

    auto timer = base::Timer::create();
    timer_ = std::move(timer);
    timer_.set(kSystemCallTimerRelative, kParked);

    auto signal = base::Channel::create();
    wakeRead_ = std::move(signal.first);
    wakeWrite_ = std::move(signal.second);

    executor_.spawn(pump());
    executor_.spawn(watch());
    ready_ = true;
    co_return true;
  }

  // Asks the MP2 to bring up a bus at a speed.
  base::Async<bool> enable(unsigned bus, uint32_t speed) {
    auto held = co_await lock_.lock();
    if (std::find(enabled_.begin(), enabled_.end(), std::pair{bus, speed}) == enabled_.end()) {
      enabled_.emplace_back(bus, speed);
    }
    co_return co_await enableHeld(bus, speed);
  }

  // Holds every transfer until resume, which also waits out the one under way. The function and
  // its buses are several devices, so this is asked once for each.
  base::Async<bool> suspend() {
    if (suspendHeld_) {
      co_return true;
    }
    suspendHeld_.emplace(co_await lock_.lock());
    co_return true;
  }

  // Waking cleared the MSI-X table, in a register window PciBus does not restore, and the buses
  // the MP2 had up. Both are set up again as bind did before the held transfers go through.
  base::Async<bool> resume() {
    if (!suspendHeld_) {
      co_return true;
    }

    const char *reason = nullptr;
    auto started = pci_.programOneVector(bars_, messageAddress_, messageData_, reason);
    if (started) {
      write(kInterruptEnable, 0);
      write(kEventBus0, 0);
      write(kEventBus1, 0);
      for (auto [bus, speed] : enabled_) {
        (void)co_await enableHeld(bus, speed);
      }
    } else {
      base::logError("The MP2's interrupt could not be programmed after waking: %s.", reason);
    }

    suspendHeld_.reset();
    co_return started;
  }

  // One write or one read to a device. `data` is what to write, or receives what was read.
  base::Async<SystemCallError> transfer(unsigned bus, uint32_t speed, uint16_t address, bool read,
                                        std::vector<uint8_t> &data, size_t length) {
    if (!length || (length > kMaximumLength)) {
      co_return SystemCallError::kInvalid;
    }

    auto held = co_await lock_.lock();

    auto command = (read ? kCommandRead : kCommandWrite) | (bus << kCommandBusShift) |
                   (uint32_t{address} << kCommandAddressShift) |
                   (static_cast<uint32_t>(length) << kCommandLengthShift) |
                   (speed << kCommandSpeedShift);
    auto inMailbox = length <= kDataBytes;
    if (inMailbox) {
      command |= kCommandInMailbox;
      if (!read) {
        storeMailbox(data.data(), length);
      }
    } else {
      if (!read) {
        memcpy(buffer_, data.data(), length);
      }
      write(kData, static_cast<uint32_t>(bufferAddress_));
      write(kData + 4, static_cast<uint32_t>(bufferAddress_ >> 32));
    }

    auto event = co_await issue(bus, command);
    if (!event) {
      co_return SystemCallError::kTimedOut;
    }

    auto expected = read ? kStatusReadComplete : kStatusWriteComplete;
    auto answered = (event >> kEventLengthShift) & kEventLengthMask;
    if (!succeeded(event, expected) || (answered != length) ||
        ((event >> kEventAddressShift) != address)) {
      base::logDebug("I2C %s of %zu bytes at 0x%02x on bus %u: %s.", read ? "read" : "write",
                     length, address, bus, describe(event).c_str());
      co_return SystemCallError::kUnexpected;
    }

    if (read) {
      data.resize(length);
      if (inMailbox) {
        loadMailbox(data.data(), length);
      } else {
        memcpy(data.data(), buffer_, length);
      }
    }

    co_return SystemCallError::kSuccess;
  }

private:
  uint32_t readRegister(size_t offset) const {
    return *reinterpret_cast<volatile uint32_t *>(mailbox_ + offset);
  }

  void write(size_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(mailbox_ + offset) = value;
  }

  // The data registers are written and read a word at a time, as memcpy_toio does on x86.
  void storeMailbox(const uint8_t *bytes, size_t length) {
    for (size_t at = 0; at < length; at += 4) {
      uint32_t word = 0;
      memcpy(&word, bytes + at, (length - at) < 4 ? (length - at) : 4);
      write(kData + at, word);
    }
  }

  void loadMailbox(uint8_t *bytes, size_t length) const {
    for (size_t at = 0; at < length; at += 4) {
      auto word = readRegister(kData + at);
      memcpy(bytes + at, &word, (length - at) < 4 ? (length - at) : 4);
    }
  }

  static bool succeeded(uint32_t event, uint32_t status) {
    return ((event & kEventResponseMask) == kEventSuccess) &&
           (((event >> kEventStatusShift) & kEventStatusMask) == status);
  }

  static std::string describe(uint32_t event) {
    if (!event) {
      return "no answer";
    }

    char text[96];
    snprintf(text, sizeof(text), "%s, response %u, event 0x%08x",
             statusName((event >> kEventStatusShift) & kEventStatusMask),
             event & kEventResponseMask, event);
    return text;
  }

  // Sends a command and waits for its event, or for the timeout; zero means no answer. The caller
  // holds the lock.
  base::Async<uint32_t> issue(unsigned bus, uint32_t command) {
    pending_ = {.bus = bus, .event = 0, .deadline = now() + kCommandTimeout, .active = true};
    timer_.set(kSystemCallTimerRelative, kCommandTimeout);
    write(bus ? kCommandBus1 : kCommandBus0, command);

    while (pending_.active) {
      auto status = co_await base::Awaitable(executor_, wakeRead_.handle());
      if (status != SystemCallError::kSuccess) {
        pending_.active = false;
        break;
      }

      for (;;) {
        size_t bytes = 0;
        size_t handles = 0;
        if (base::channelRead(wakeRead_.handle(), nullptr, &bytes, nullptr, &handles) !=
            SystemCallError::kSuccess) {
          break;
        }
      }
    }

    co_return pending_.event;
  }

  void wake() { (void)base::channelWrite(wakeWrite_.handle(), nullptr, 0, nullptr, 0); }

  // Takes whatever events the MP2 has posted, clearing each. True if there were any.
  bool collect() {
    auto found = false;
    for (unsigned bus = 0; bus < kBusCount; ++bus) {
      auto at = bus ? kEventBus1 : kEventBus0;
      auto event = readRegister(at);
      if (!event) {
        continue;
      }

      // Linux's order, and its register: the enable register, not the status one, is what it
      // clears after taking an event.
      write(at, 0);
      write(kInterruptEnable, 0);
      found = true;

      if (pending_.active && (pending_.bus == bus)) {
        pending_.event = event;
        pending_.active = false;
        wake();
      } else {
        base::logDebug("The MP2 posted an event for I2C bus %u with nothing outstanding: %s.", bus,
                       describe(event).c_str());
      }
    }

    if (!found && readRegister(kInterruptEnable)) {
      write(kInterruptEnable, 0);
    }

    return found;
  }

  // The event register is both the source and the work, so it is cleared and taken together, then
  // read once more after acknowledging; see "Acknowledging" in drivers/README.md.
  base::Task pump() {
    for (;;) {
      auto raised = co_await base::Awaitable(executor_, interrupt_.handle());
      if (raised != SystemCallError::kSuccess) {
        base::logError("The MP2's interrupt failed with %ld.", static_cast<long>(raised));
        co_return;
      }

      collect();
      interrupt_.acknowledge();
      while (collect()) {
      }
    }
  }

  // The timeout. Each command arms the timer for its own deadline, replacing the last, so a firing
  // with a command outstanding is that command's deadline. The registers are read once more before
  // giving up, which also covers a message that never arrived. After each firing the timer is
  // parked, since a fired timer stays signaled and waiting on it again would return at once.
  base::Task watch() {
    for (;;) {
      auto fired = co_await base::Awaitable(executor_, timer_.handle());
      if (fired != SystemCallError::kSuccess) {
        co_return;
      }

      if (pending_.active && (now() >= pending_.deadline)) {
        collect();
        if (pending_.active) {
          base::logWarning("The MP2 did not answer a command on I2C bus %u.", pending_.bus);
          pending_.active = false;
          pending_.event = 0;
          wake();
        } else {
          base::logDebug("The MP2 answered on I2C bus %u without an interrupt.", pending_.bus);
        }
      }

      timer_.set(kSystemCallTimerRelative, kParked);
    }
  }

  struct Pending {
    unsigned bus = 0;
    uint32_t event = 0;
    uint64_t deadline = 0;
    bool active = false;
  };

  base::Executor &executor_;
  base::AsyncMutex lock_;
  bool ready_ = false;
  uint64_t messageAddress_ = 0;
  uint32_t messageData_ = 0;

  // Each bus enabled and its speed, to enable again after a suspend, and the transfer lock held
  // from suspend to resume.
  std::vector<std::pair<unsigned, uint32_t>> enabled_;
  std::optional<base::AsyncMutex::Guard> suspendHeld_;

  // enable() with the transfer lock already held.
  base::Async<bool> enableHeld(unsigned bus, uint32_t speed) {
    auto command = kCommandEnable | (bus << kCommandBusShift) | (speed << kCommandSpeedShift);
    auto event = co_await issue(bus, command);
    if (!succeeded(event, kStatusEnableComplete)) {
      base::logError("The MP2 did not enable I2C bus %u: %s.", bus, describe(event).c_str());
      co_return false;
    }

    co_return true;
  }

  pci::Function pci_;
  base::Pageset configurationPages_;
  base::Vmar configurationMapping_;
  std::vector<base::Pageset> barPages_;
  std::vector<base::Vmar> barMappings_;
  volatile uint8_t *bars_[6] = {};
  volatile uint8_t *mailbox_ = nullptr;
  size_t mailboxSize_ = 0;

  base::Pageset dma_;
  base::Vmar bufferMapping_;
  uint8_t *buffer_ = nullptr;
  uint64_t bufferAddress_ = 0;

  base::Interrupt interrupt_;
  base::Timer timer_;
  base::Channel wakeRead_;
  base::Channel wakeWrite_;
  Pending pending_;
};

// A device's interrupt, as the namespace connects it to a GPIO controller's pin.
struct Interrupt {
  bool present = false;
  std::string controller;
  uint16_t pin = 0;
  bool level = false;
  bool activeLow = false;
};

// One device on a bus, as its class driver reaches it.
class DeviceService : public rpc::I2cDevice::Service {
public:
  DeviceService(Mp2 &mp2, unsigned bus, uint32_t speed, uint16_t address, Interrupt interrupt)
      : mp2_(mp2), bus_(bus), speed_(speed), address_(address), interrupt_(std::move(interrupt)) {}

  base::rpc::Handled describe(DescribeContext context) override {
    context.results().setAddress(address_);
    auto interrupt = context.results().initInterrupt();
    interrupt.setPresent(interrupt_.present);
    if (interrupt_.present) {
      interrupt.setController(interrupt_.controller.c_str());
      interrupt.setPin(interrupt_.pin);
      interrupt.setLevel(interrupt_.level);
      interrupt.setActiveLow(interrupt_.activeLow);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled transfer(TransferContext context) override {
    auto written = context.params().getWrite();
    auto readCount = context.params().getReadCount();
    if (!written.size() && !readCount) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    std::vector<uint8_t> data(written.begin(), written.end());
    if (!data.empty()) {
      auto status = co_await mp2_.transfer(bus_, speed_, address_, false, data, data.size());
      if (status != SystemCallError::kSuccess) {
        context.fail(status);
        co_return;
      }
    }

    data.clear();
    if (readCount) {
      auto status = co_await mp2_.transfer(bus_, speed_, address_, true, data, readCount);
      if (status != SystemCallError::kSuccess) {
        context.fail(status);
        co_return;
      }
    }

    context.results().setRead(capnp::Data::Reader(data.data(), data.size()));
    context.reply();
    co_return;
  }

private:
  Mp2 &mp2_;
  unsigned bus_;
  uint32_t speed_;
  uint16_t address_;
  Interrupt interrupt_;
};

// A bus or the mailbox has nothing to open, as with every bus.
class BusCallers : public rpc::DeviceProvider::Service {
public:
  explicit BusCallers(Mp2 &mp2) : mp2_(mp2) {}

  base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    context.reply();
    co_return;
  }

  base::rpc::Handled suspend(SuspendContext context) override {
    (void)co_await mp2_.suspend();
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    if (!co_await mp2_.resume()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

private:
  Mp2 &mp2_;
  std::vector<base::Channel> held_;
};

class AmdMp2 : public rpc::DriverProvider::Service {
public:
  explicit AmdMp2(base::Executor &executor)
      : executor_(executor), mp2_(executor), callers_(mp2_), firmwareLock_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();

    auto function = false;
    for (auto identifier : description.getIdentifiers()) {
      if (std::string_view(identifier.cStr()).starts_with("pci:")) {
        function = true;
      }
    }

    if (function) {
      if (mp2_.ready()) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }

      auto told = std::make_unique<base::rpc::Client>(
          executor_, context.paramHandles.manager.take(), rpc::DeviceManager::kInterfaceId);
      told->start();
      const char *reason = nullptr;
      auto attached = false;
      try {
        attached = co_await mp2_.attach(context, *told, reason);
      } catch (const std::exception &thrown) {
        base::logError("Could not attach %s: %s.", name.c_str(), thrown.what());
        context.fail(SystemCallError::kNotFound);
        co_return;
      }

      if (!attached) {
        base::logError("Declining %s: %s.", name.c_str(), reason);
        context.fail(SystemCallError::kNotFound);
        co_return;
      }

      base::logInfo("Took %s: the MP2 I2C mailbox.", name.c_str());
      reply(context);

      // Every bus driver bind owes the manager one `enumerated`, and the mailbox has no children of
      // its own: they are each bus's.
      executor_.spawn(finish(std::move(told)));

      for (auto &bus : buses_) {
        executor_.spawn(start(*bus));
      }
      co_return;
    }

    auto bus = std::make_unique<Bus>();
    bus->node = description.getNode();
    bus->name = name;
    auto told = context.paramHandles.manager.take();
    if (!told.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    bus->managerTransport = std::make_unique<base::rpc::Client>(executor_, std::move(told),
                                                                rpc::DeviceManager::kInterfaceId);
    bus->manager = std::make_unique<rpc::DeviceManager::Client>(*bus->managerTransport);
    bus->managerTransport->start();

    reply(context);
    buses_.push_back(std::move(bus));
    executor_.spawn(describe(*buses_.back()));
    co_return;
  }

private:
  struct Bus {
    uint32_t node = 0;
    std::string name;
    std::unique_ptr<base::rpc::Client> managerTransport;
    std::unique_ptr<rpc::DeviceManager::Client> manager;
    unsigned number = 0;
    uint32_t speed = 0;
    bool described = false;
    bool started = false;

    struct Child {
      std::string name;
      std::vector<std::string> identifiers;
      uint16_t address = 0;
      Interrupt interrupt;
    };
    std::vector<Child> children;
  };

  void reply(BindContext &context) {
    auto pair = base::Channel::create();
    auto provider =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first), callers_);
    provider->start();
    providers_.push_back(std::move(provider));
    context.handles.provider = std::move(pair.second);
    context.reply();
  }

  // Kept afterwards, since closing the channel would end the conversation with the manager.
  base::Task finish(std::unique_ptr<base::rpc::Client> told) {
    rpc::DeviceManager::Client manager(*told);
    co_await manager.enumeratedRequest().send();
    told->stop();
    managers_.push_back(std::move(told));
  }

  // The bus's number and devices, from the namespace. Reported enumerated at once rather than once
  // its devices are published, since the mailbox may never arrive and the manager's pass would wait
  // for it; a device published later starts a pass of its own.
  base::Task describe(Bus &bus) {
    co_await bus.manager->enumeratedRequest().send();

    // Opened once, by whichever bus is described first; the others wait for it here.
    auto held = co_await firmwareLock_.lock();
    if (!firmware_) {
      auto channel = co_await drivers::openFirmware(executor_);
      if (channel.valid()) {
        firmwareTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(channel),
                                                                 rpc::Acpi::kInterfaceId);
        firmware_ = std::make_unique<rpc::Acpi::Client>(*firmwareTransport_);
        firmwareTransport_->start();
      }
    }

    if (!firmware_) {
      base::logError("%s cannot be described without the ACPI service.", bus.name.c_str());
      co_return;
    }
    auto &acpi = *firmware_;

    auto uid = acpi.evaluateRequest();
    auto path = bus.name + "._UID";
    uid.setPath(path.c_str());
    auto number = co_await uid.send();
    if (!number.ok() || !number.results().getResult().isInteger() ||
        (number.results().getResult().getInteger() >= kBusCount)) {
      base::logError("%s has no _UID naming an MP2 bus.", bus.name.c_str());
      co_return;
    }
    bus.number = static_cast<unsigned>(number.results().getResult().getInteger());

    auto listing = acpi.i2cDevicesRequest();
    listing.setController(bus.name.c_str());
    auto listed = co_await listing.send();
    if (!listed.ok()) {
      base::logError("Listing the devices on %s failed with %ld.", bus.name.c_str(),
                     static_cast<long>(listed.status()));
      co_return;
    }

    // The bus runs at the fastest clock every device on it accepts.
    uint32_t slowest = 0;
    for (auto device : listed.results().getDevices()) {
      if (device.getTenBitAddress()) {
        base::logWarning("%s has a ten-bit address, which the MP2 cannot reach.",
                         device.getName().cStr());
        continue;
      }

      Bus::Child child;
      child.name = device.getName().cStr();
      for (auto identifier : device.getIdentifiers()) {
        child.identifiers.emplace_back(identifier.cStr());
      }
      child.address = device.getAddress();
      auto interrupt = device.getInterrupt();
      if (interrupt.getPresent()) {
        child.interrupt = {.present = true,
                           .controller = interrupt.getController().cStr(),
                           .pin = interrupt.getPin(),
                           .level = interrupt.getLevel(),
                           .activeLow = interrupt.getActiveLow()};
      }
      bus.children.push_back(std::move(child));

      if (device.getSpeed() && (!slowest || (device.getSpeed() < slowest))) {
        slowest = device.getSpeed();
      }
    }

    bus.speed = speedCode(slowest);
    bus.described = true;
    if (mp2_.ready()) {
      executor_.spawn(start(bus));
    }
  }

  // Enables the bus and publishes its devices, once both the mailbox and the bus's description are
  // here. Reached from whichever of the two arrives second, so `started` keeps it to once.
  base::Task start(Bus &bus) {
    if (!bus.described || bus.started || !mp2_.ready()) {
      co_return;
    }
    bus.started = true;

    // Published even if the enable is refused, as Linux registers the adapter after logging the
    // failure: a bus the firmware already enabled works regardless, and a transfer on one that does
    // not fails with a reason of its own.
    (void)co_await mp2_.enable(bus.number, bus.speed);

    base::logInfo("Took %s: MP2 I2C bus %u, %zu device(s).", bus.name.c_str(), bus.number,
                  bus.children.size());

    for (const auto &child : bus.children) {
      auto pair = base::Channel::create();
      services_.push_back(std::make_unique<DeviceService>(mp2_, bus.number, bus.speed,
                                                          child.address, child.interrupt));
      auto server = std::make_unique<rpc::I2cDevice::Server>(executor_, std::move(pair.first),
                                                             *services_.back());
      server->start();
      servers_.push_back(std::move(server));

      auto request = bus.manager->publishRequest();
      request.setParent(bus.node);
      request.setName(child.name.c_str());
      auto names = request.initIdentifiers(static_cast<unsigned>(child.identifiers.size()));
      for (unsigned i = 0; i < child.identifiers.size(); ++i) {
        names.set(i, child.identifiers[i].c_str());
      }
      request.initRegisters(0);
      request.setInterruptNumber(0);
      request.setInterruptFlags(0);
      request.setMessageRequester(0xffffffffu);
      request.handles.transport = std::move(pair.second);

      auto response = co_await request.send();
      if (!response.ok()) {
        base::logError("Publishing %s failed with %ld.", child.name.c_str(),
                       static_cast<long>(response.status()));
        continue;
      }

      base::logInfo("%s is at 0x%02x on MP2 I2C bus %u.", child.name.c_str(), child.address,
                    bus.number);
    }
  }

  base::Executor &executor_;
  Mp2 mp2_;
  BusCallers callers_;
  base::AsyncMutex firmwareLock_;
  std::unique_ptr<base::rpc::Client> firmwareTransport_;
  std::unique_ptr<rpc::Acpi::Client> firmware_;
  std::vector<std::unique_ptr<Bus>> buses_;
  std::vector<std::unique_ptr<base::rpc::Client>> managers_;
  std::vector<std::unique_ptr<rpc::DeviceProvider::Server>> providers_;
  std::vector<std::unique_ptr<DeviceService>> services_;
  std::vector<std::unique_ptr<rpc::I2cDevice::Server>> servers_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, AmdMp2 &driver) : executor_(executor), driver_(driver) {}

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
  AmdMp2 &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::amd_mp2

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

  desktop::amd_mp2::AmdMp2 driver(executor);
  desktop::amd_mp2::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
