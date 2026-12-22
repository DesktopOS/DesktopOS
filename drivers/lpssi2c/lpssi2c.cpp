/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel LPSS I2C bus driver
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/firmware.h"

#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <algorithm>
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
#include <base/system/time.h>
#include <base/timer.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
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
#include <vector>

// The I2C controllers of Intel's Low Power Subsystem: a Synopsys DesignWare I2C master in the first
// half kilobyte of a PCI function's BAR 0, and Intel's private registers (resets, latency, and what
// the function is) after it. Linux's intel-lpss and i2c-designware drivers bring them up, and the
// sequence here follows them and OpenBSD's ISC-licensed dwiic(4); the registers are the DesignWare
// databook's. See drivers/i2c.md#intel-lpss.
//
// A transfer is a write and a read joined by a repeated start, as HID over I2C reads a register.
// The function's interrupt is a pin the namespace routes (no MSI); a controller whose interrupt
// does not arrive is polled instead.
namespace desktop::lpss_i2c {
namespace {
constexpr size_t kPageSize = 0x1000;

// The DesignWare master.
constexpr size_t kControl = 0x00;
constexpr size_t kTarget = 0x04;
constexpr size_t kStandardHigh = 0x14;
constexpr size_t kStandardLow = 0x18;
constexpr size_t kFastHigh = 0x1c;
constexpr size_t kFastLow = 0x20;
constexpr size_t kInterruptMask = 0x30;
constexpr size_t kRawInterrupts = 0x34;
constexpr size_t kReceiveThreshold = 0x38;
constexpr size_t kTransmitThreshold = 0x3c;
constexpr size_t kClearInterrupts = 0x40;
constexpr size_t kClearAbort = 0x54;
constexpr size_t kClearStop = 0x60;
constexpr size_t kData = 0x10;
constexpr size_t kEnable = 0x6c;
constexpr size_t kStatus = 0x70;
constexpr size_t kTransmitLevel = 0x74;
constexpr size_t kReceiveLevel = 0x78;
constexpr size_t kSdaHold = 0x7c;
constexpr size_t kAbortSource = 0x80;
constexpr size_t kEnableStatus = 0x9c;
constexpr size_t kParameters = 0xf4;
constexpr size_t kVersion = 0xf8;
constexpr size_t kComponentType = 0xfc;
constexpr uint32_t kDesignWareI2c = 0x44570140;

// Control: a master with repeated starts, its slave half off, at standard (100 kHz) or fast (400
// kHz) speed.
constexpr uint32_t kMaster = 1u << 0;
constexpr uint32_t kSpeedStandard = 1u << 1;
constexpr uint32_t kSpeedFast = 2u << 1;
constexpr uint32_t kRestartEnable = 1u << 5;
constexpr uint32_t kSlaveDisable = 1u << 6;

// A data command: the byte to write, or a read, and whether a stop or a repeated start goes with
// it.
constexpr uint32_t kRead = 1u << 8;
constexpr uint32_t kStop = 1u << 9;
constexpr uint32_t kRestart = 1u << 10;

// Interrupts.
constexpr uint32_t kReceiveFull = 1u << 2;
constexpr uint32_t kTransmitEmpty = 1u << 4;
constexpr uint32_t kAbort = 1u << 6;
constexpr uint32_t kStopDetected = 1u << 9;

// The abort source's bits for a device that did not answer its address, and for one that stopped
// acknowledging what was written.
constexpr uint32_t kAddressNotAcknowledged = 1u << 0;
constexpr uint32_t kDataNotAcknowledged = 1u << 3;

// From this version the controller has a configurable SDA hold time.
constexpr uint32_t kSdaHoldVersion = 0x3131312a;

// Intel's private registers, after the controller's.
constexpr size_t kPrivate = 0x200;
constexpr size_t kResets = kPrivate + 0x04;
constexpr uint32_t kOutOfReset = 0x7;
constexpr size_t kRemapAddress = kPrivate + 0x40;
constexpr size_t kCapabilities = kPrivate + 0xfc;
constexpr unsigned kTypeShift = 4;
constexpr uint32_t kTypeMask = 0xf;
constexpr uint32_t kTypeI2c = 0;
constexpr size_t kRegistersNeeded = kPrivate + 0x100;

// The controller's input clock, which PCI does not say: Linux's table gives 100 MHz for Wildcat
// Lake's (and Elkhart Lake's) controllers, the device IDs this driver's manifest lists. The I2C
// timing below is computed from it, as Linux computes it, with Intel's SDA and SCL fall times and
// SDA hold for these platforms; on the XPS 13 it gives what Linux programmed: fast mode 0x4a and
// 0x96, standard 0x19e and 0x1ea, hold 0x10004.
constexpr uint64_t kClockHertz = 100000000;
constexpr uint64_t kSdaFallNanoseconds = 171;
constexpr uint64_t kSclFallNanoseconds = 208;
constexpr uint64_t kSdaHoldNanoseconds = 42;

// I2C's minimum clock high (as the start condition's hold time) and low periods, in nanoseconds,
// for standard and fast mode.
constexpr uint64_t kStandardHighNanoseconds = 4000;
constexpr uint64_t kStandardLowNanoseconds = 4700;
constexpr uint64_t kFastHighNanoseconds = 600;
constexpr uint64_t kFastLowNanoseconds = 1300;

// A transfer's deadline, as Linux gives an adapter, and how long a wait goes before the registers
// are looked at anyway: progress found then means the interrupt did not arrive.
constexpr uint64_t kTransferTimeout = 1000 * 1000;
constexpr uint64_t kInterruptPatience = 50 * 1000;

// How often a controller without a working interrupt is looked at during a transfer: a sixteen byte
// half of the FIFO takes about 360 microseconds at 400 kHz.
constexpr uint64_t kPollInterval = 250;

// How many reads of the enable status disabling waits, a few microseconds each.
constexpr unsigned kEnablePolls = 10000;

// The PCI power management capability's control register: the power state in its low two bits,
// and the wait the specification requires after leaving D3hot, in microseconds.
constexpr uint8_t kCapabilityPowerManagement = 0x01;
constexpr size_t kCapabilityPointer = 0x34;
constexpr size_t kStatusRegister = 0x06;
constexpr uint16_t kStatusCapabilities = 1u << 4;
constexpr size_t kPowerControl = 4;
constexpr uint16_t kPowerStateMask = 3;
constexpr uint64_t kD3HotDelay = 10000;

// A timer parked far enough out not to fire between waits.
constexpr uint64_t kParked = 3600ull * 1000 * 1000;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

uint32_t cycles(uint64_t nanoseconds) {
  return static_cast<uint32_t>((kClockHertz * nanoseconds + 500000000) / 1000000000);
}

const char *abortReason(uint32_t source) {
  if (source & kAddressNotAcknowledged) {
    return "the device did not acknowledge its address";
  }
  if (source & kDataNotAcknowledged) {
    return "the device stopped acknowledging data";
  }
  return "the controller aborted";
}
} // namespace

// The controller: its registers, its interrupt, and the one transfer under way.
class Controller {
public:
  explicit Controller(base::Executor &executor)
      : executor_(executor), lock_(executor), woken_(executor) {}

  // Maps BAR 0, takes the function out of reset and sets up the master. False, with `reason`, for
  // a function this cannot drive.
  base::Async<bool> attach(rpc::DriverProvider::Service::BindContext &context,
                           base::rpc::Client &told, base::Interrupt interrupt,
                           const char *&reason) {
    auto description = context.params().getDevice();
    configurationPages_ = base::Pageset(context.paramHandles.registers.release());
    if (!configurationPages_.valid()) {
      reason = "it arrived without its configuration space";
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
    configuration_ = configuration;
    if (co_await powerUp(configuration)) {
      base::logInfo("%s was in D3hot; it is in D0 now.", description.getName().cStr());
    }
    // Memory decoding on, which the controller's registers need; bus mastering goes with it,
    // unused.
    pci_.probe(configuration);

    rpc::DeviceManager::Client manager(told);
    auto request = manager.regionRequest();
    request.setIndex(1);
    auto response = co_await request.send();
    if (!response.ok()) {
      reason = "BAR 0 was not assigned";
      co_return false;
    }

    auto offset = static_cast<size_t>(response.results().getOffset());
    auto size = static_cast<size_t>(response.results().getSize());
    if (size < kRegistersNeeded) {
      reason = "BAR 0 is too small";
      co_return false;
    }
    auto span = ((offset + size) + kPageSize - 1) & ~(kPageSize - 1);
    pages_ = base::Pageset(response.handles.pages.release());
    mapping_ = base::Vmar::reserve(kCurrentAddressSpace, span);
    registers_ = reinterpret_cast<volatile uint8_t *>(
                     mapping_.map(pages_, span, MemoryPermissions::kReadWrite,
                                  MemoryCache::kStrongUncacheable, 0, mapping_.start())) +
                 offset;

    // The BAR's bus address, which the remap register takes.
    auto regions = description.getRegisters();
    if (regions.size() > 1) {
      busAddress_ =
          regions[1].getBusAddress() ? regions[1].getBusAddress() : regions[1].getAddress();
    }

    auto type = (read(kCapabilities) >> kTypeShift) & kTypeMask;
    if (type != kTypeI2c) {
      reason = "the function is not an I2C controller";
      co_return false;
    }

    reset();
    if (read(kComponentType) != kDesignWareI2c) {
      reason = "its controller is not a DesignWare I2C master";
      co_return false;
    }

    auto parameters = read(kParameters);
    transmitDepth_ = ((parameters >> 16) & 0xff) + 1;
    receiveDepth_ = ((parameters >> 8) & 0xff) + 1;

    interrupt_ = std::move(interrupt);
    polling_ = !interrupt_.valid();
    timer_ = base::Timer::create();
    timer_.setAfter(std::chrono::microseconds(kParked));
    if (!polling_) {
      executor_.spawn(pump());
    }
    executor_.spawn(watch());
    co_return true;
  }

  // Sets the bus up for `fast` (400 kHz) or standard speed. Each transfer uses it.
  void configure(bool fast) {
    fast_ = fast;
    setUp();
  }

  uint32_t version() const { return read(kVersion); }
  unsigned depth() const { return transmitDepth_; }
  bool polling() const { return polling_; }

  base::Async<bool> suspend() {
    if (!suspendHeld_) {
      suspendHeld_.emplace(co_await lock_.lock());
      (void)disable();
    }
    co_return true;
  }

  // The function's registers may have been lost with its power: the reset and the master's
  // settings are written again.
  base::Async<bool> resume() {
    if (suspendHeld_) {
      (void)co_await powerUp(configuration_);
      reset();
      setUp();
      suspendHeld_.reset();
    }
    co_return true;
  }

  // One transaction with the device at `address`: `write`, then `readCount` bytes read after a
  // repeated start, then a stop.
  base::Async<SystemCallError> transfer(uint16_t address, const std::vector<uint8_t> &write,
                                        uint32_t readCount, std::vector<uint8_t> &read) {
    if ((write.empty() && !readCount) || (address > 0x7f)) {
      co_return SystemCallError::kInvalid;
    }

    auto held = co_await lock_.lock();
    if (!disable()) {
      base::logWarning("The I2C controller would not stop; resetting it.");
      reset();
      setUp();
      if (!disable()) {
        co_return SystemCallError::kTimedOut;
      }
    }

    writeRegister(kTarget, address);
    writeRegister(kInterruptMask, 0);
    (void)this->read(kClearInterrupts);
    writeRegister(kEnable, 1);

    pending_ = {};
    for (size_t i = 0; i < write.size(); ++i) {
      pending_.commands.push_back(write[i]);
    }
    for (uint32_t i = 0; i < readCount; ++i) {
      pending_.commands.push_back(kRead | ((i == 0) && !write.empty() ? kRestart : 0));
    }
    pending_.commands.back() |= kStop;
    pending_.wanted = readCount;
    pending_.read.reserve(readCount);

    auto deadline = now() + kTransferTimeout;
    auto status = SystemCallError::kSuccess;
    auto waited = false;
    for (;;) {
      auto before = pending_.sent + pending_.read.size() + (pending_.stopped ? 1 : 0);
      auto finished = progress(status);
      auto moved = pending_.sent + pending_.read.size() + (pending_.stopped ? 1 : 0) != before;
      if (waited && moved && !polling_) {
        // The registers moved over a whole wait without an interrupt: the line is not reaching
        // this driver.
        base::logWarning("The I2C controller's interrupt did not arrive in %llu ms; polling it "
                         "instead.",
                         static_cast<unsigned long long>(kInterruptPatience / 1000));
        polling_ = true;
      }
      if (finished) {
        break;
      }

      auto at = now();
      if (at >= deadline) {
        base::logWarning("An I2C transfer with 0x%02x timed out: %zu of %zu commands sent, %zu of "
                         "%u bytes read, status %x.",
                         address, pending_.sent, pending_.commands.size(), pending_.read.size(),
                         readCount, this->read(kStatus));
        status = SystemCallError::kTimedOut;
        break;
      }

      auto until = polling_ ? std::min(at + kPollInterval, deadline)
                            : std::min(at + kInterruptPatience, deadline);
      auto interrupted = co_await wait(until);
      waited = !interrupted && !polling_ && (now() + 1000 >= at + kInterruptPatience);
    }

    writeRegister(kInterruptMask, 0);
    if (status == SystemCallError::kSuccess) {
      read = std::move(pending_.read);
    }
    co_return status;
  }

private:
  struct Pending {
    std::vector<uint32_t> commands;
    size_t sent = 0;
    size_t readsSent = 0;
    uint32_t wanted = 0;
    std::vector<uint8_t> read;
    bool stopped = false;
  };

  // Brings a function firmware left in D3hot to D0, as Linux's PCI core does enabling it; true if
  // it had to. Its BAR reads all ones in D3hot.
  base::Async<bool> powerUp(volatile uint8_t *configuration) {
    auto read16 = [&](size_t at) {
      return *reinterpret_cast<volatile uint16_t *>(configuration + at);
    };
    if (!(read16(kStatusRegister) & kStatusCapabilities)) {
      co_return false;
    }
    auto at = static_cast<size_t>(configuration[kCapabilityPointer] & ~3u);
    for (unsigned steps = 0; at && (steps < 48); ++steps) {
      if (configuration[at] == kCapabilityPowerManagement) {
        auto *control = reinterpret_cast<volatile uint16_t *>(configuration + at + kPowerControl);
        if (!(*control & kPowerStateMask)) {
          co_return false;
        }
        *control = static_cast<uint16_t>(*control & ~kPowerStateMask);
        auto timer = base::Timer::create();
        timer.setAfter(std::chrono::microseconds(kD3HotDelay));
        (void)co_await base::Awaitable(executor_, timer.handle());
        co_return true;
      }
      at = configuration[at + 1] & ~3u;
    }
    co_return false;
  }

  uint32_t read(size_t offset) const {
    return *reinterpret_cast<volatile uint32_t *>(registers_ + offset);
  }

  void writeRegister(size_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(registers_ + offset) = value;
  }

  // intel-lpss's order: into reset and out, then the BAR's address for the private registers.
  void reset() {
    writeRegister(kResets, 0);
    writeRegister(kResets, kOutOfReset);
    writeRegister(kRemapAddress, static_cast<uint32_t>(busAddress_));
    writeRegister(kRemapAddress + 4, static_cast<uint32_t>(busAddress_ >> 32));
  }

  // The master's settings, with it disabled. Its count of clocks high is three short of the period
  // it waits and its count low one short, by the databook's rule Linux uses.
  void setUp() {
    (void)disable();
    writeRegister(kStandardHigh, cycles(kStandardHighNanoseconds + kSdaFallNanoseconds) - 3);
    writeRegister(kStandardLow, cycles(kStandardLowNanoseconds + kSclFallNanoseconds) - 1);
    writeRegister(kFastHigh, cycles(kFastHighNanoseconds + kSdaFallNanoseconds) - 3);
    writeRegister(kFastLow, cycles(kFastLowNanoseconds + kSclFallNanoseconds) - 1);

    // A transmit hold, and a receive hold of one cycle, which Linux adds against losing arbitration
    // to a device that pulls SDA low soon after SCL falls.
    if (read(kVersion) >= kSdaHoldVersion) {
      writeRegister(kSdaHold, (1u << 16) | cycles(kSdaHoldNanoseconds));
    }

    writeRegister(kTransmitThreshold, transmitDepth_ / 2);
    writeRegister(kReceiveThreshold, 0);
    writeRegister(kControl,
                  kMaster | kRestartEnable | kSlaveDisable | (fast_ ? kSpeedFast : kSpeedStandard));
    writeRegister(kInterruptMask, 0);
    (void)read(kClearInterrupts);
  }

  bool disable() {
    for (unsigned polls = 0; polls < kEnablePolls; ++polls) {
      writeRegister(kEnable, 0);
      if (!(read(kEnableStatus) & 1)) {
        return true;
      }
    }
    return false;
  }

  // Moves the transfer along: takes what was read, queues more commands while the FIFOs have room,
  // and notes an abort or the stop. True once it has ended, with `status` saying how.
  bool progress(SystemCallError &status) {
    auto raw = read(kRawInterrupts);
    if (raw & kAbort) {
      auto source = read(kAbortSource);
      (void)read(kClearAbort);
      base::logDebug("An I2C transfer aborted: %s (source %x).", abortReason(source), source);
      status = SystemCallError::kUnexpected;
      return true;
    }

    for (auto level = read(kReceiveLevel); level; --level) {
      auto byte = static_cast<uint8_t>(read(kData));
      if (pending_.read.size() < pending_.wanted) {
        pending_.read.push_back(byte);
      }
    }

    // Reads queued are bounded by what the receive FIFO holds, so none is lost to an overrun.
    auto queued = read(kTransmitLevel);
    while ((pending_.sent < pending_.commands.size()) && (queued < transmitDepth_)) {
      auto command = pending_.commands[pending_.sent];
      if ((command & kRead) && (pending_.readsSent - pending_.read.size() >= receiveDepth_)) {
        break;
      }
      writeRegister(kData, command);
      ++pending_.sent;
      pending_.readsSent += (command & kRead) ? 1 : 0;
      ++queued;
    }

    if (raw & kStopDetected) {
      (void)read(kClearStop);
      pending_.stopped = true;
    }

    if (pending_.stopped && (pending_.sent == pending_.commands.size()) &&
        (pending_.read.size() == pending_.wanted)) {
      status = SystemCallError::kSuccess;
      return true;
    }

    // A stop before everything was sent is a transfer the controller ended.
    if (pending_.stopped && (pending_.sent < pending_.commands.size())) {
      status = SystemCallError::kUnexpected;
      return true;
    }

    // What the next interrupt should be for.
    auto outstanding = static_cast<unsigned>(pending_.readsSent - pending_.read.size());
    if (outstanding) {
      writeRegister(kReceiveThreshold, std::min(outstanding, receiveDepth_ / 2) - 1);
    }
    writeRegister(kInterruptMask, armed());
    return false;
  }

  uint32_t armed() const {
    auto mask = kAbort | kStopDetected;
    if (pending_.sent < pending_.commands.size()) {
      mask |= kTransmitEmpty;
    }
    if (pending_.read.size() < pending_.wanted) {
      mask |= kReceiveFull;
    }
    return mask;
  }

  // Waits for the interrupt or `until`; true if the interrupt came.
  base::Async<bool> wait(uint64_t until) {
    interrupted_ = false;
    timer_.setAfter(std::chrono::microseconds(until > now() ? until - now() : 1));
    waiting_ = true;
    while (waiting_) {
      co_await woken_;
    }
    co_return interrupted_;
  }

  // Each interrupt is taken by masking the controller's sources, which lowers the line, before the
  // line is acknowledged; progress arms them again with the registers read. See "Acknowledging" in
  // drivers/README.md.
  base::Task pump() {
    for (;;) {
      auto raised = co_await base::Awaitable(executor_, interrupt_.handle());
      if (raised != SystemCallError::kSuccess) {
        base::logError("The I2C controller's interrupt failed with %ld.",
                       static_cast<long>(raised));
        polling_ = true;
        co_return;
      }

      writeRegister(kInterruptMask, 0);
      interrupt_.acknowledge();
      interrupted_ = true;
      waiting_ = false;
      woken_.notify();
    }
  }

  // The timer ends a wait at its deadline. A fired timer stays signaled, so it is parked after.
  base::Task watch() {
    for (;;) {
      auto fired = co_await base::Awaitable(executor_, timer_.handle());
      if (fired != SystemCallError::kSuccess) {
        co_return;
      }
      timer_.setAfter(std::chrono::microseconds(kParked));
      waiting_ = false;
      woken_.notify();
    }
  }

  base::Executor &executor_;
  base::AsyncMutex lock_;
  base::Waiters woken_;
  pci::Function pci_;
  base::Pageset configurationPages_;
  base::Vmar configurationMapping_;
  volatile uint8_t *configuration_ = nullptr;
  base::Pageset pages_;
  base::Vmar mapping_;
  volatile uint8_t *registers_ = nullptr;
  uint64_t busAddress_ = 0;
  unsigned transmitDepth_ = 0;
  unsigned receiveDepth_ = 0;
  bool fast_ = true;
  base::Interrupt interrupt_;
  bool polling_ = false;
  base::Timer timer_;
  bool waiting_ = false;
  bool interrupted_ = false;
  Pending pending_;
  std::optional<base::AsyncMutex::Guard> suspendHeld_;
};

// A device's interrupt, as the namespace connects it to a GPIO controller's pin.
struct GpioPin {
  std::string controller;
  uint16_t pin = 0;
  bool level = false;
  bool activeLow = false;
};

// One device on the bus, as its class driver reaches it.
class DeviceService : public rpc::I2cDevice::Service {
public:
  DeviceService(Controller &controller, uint16_t address, std::optional<GpioPin> pin)
      : controller_(controller), address_(address), pin_(std::move(pin)) {}

  base::rpc::Handled describe(DescribeContext context) override {
    context.results().setAddress(address_);
    auto interrupt = context.results().initInterrupt();
    interrupt.setPresent(pin_.has_value());
    if (pin_) {
      interrupt.setController(pin_->controller.c_str());
      interrupt.setPin(pin_->pin);
      interrupt.setLevel(pin_->level);
      interrupt.setActiveLow(pin_->activeLow);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled transfer(TransferContext context) override {
    auto written = context.params().getWrite();
    std::vector<uint8_t> write(written.begin(), written.end());
    std::vector<uint8_t> read;
    auto status =
        co_await controller_.transfer(address_, write, context.params().getReadCount(), read);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setRead(capnp::Data::Reader(read.data(), read.size()));
    context.reply();
    co_return;
  }

private:
  Controller &controller_;
  uint16_t address_;
  std::optional<GpioPin> pin_;
};

// A bus has nothing to open.
class BusCallers : public rpc::DeviceProvider::Service {
public:
  explicit BusCallers(Controller &controller) : controller_(controller) {}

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
    (void)co_await controller_.suspend();
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    (void)co_await controller_.resume();
    context.reply();
    co_return;
  }

private:
  Controller &controller_;
  std::vector<base::Channel> held_;
};

class LpssI2c : public rpc::DriverProvider::Service {
public:
  explicit LpssI2c(base::Executor &executor) : executor_(executor), firmwareLock_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    auto bus = std::make_unique<Bus>(executor_);
    bus->name = name;
    bus->node = description.getNode();
    base::Device access(context.paramHandles.access.take());
    if (access.valid()) {
      bus->requester = access.info().device.requester;
    }

    auto told = context.paramHandles.manager.take();
    if (!told.valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    bus->managerTransport = std::make_unique<base::rpc::Client>(executor_, std::move(told),
                                                                rpc::DeviceManager::kInterfaceId);
    bus->manager = std::make_unique<rpc::DeviceManager::Client>(*bus->managerTransport);
    bus->managerTransport->start();

    base::Interrupt interrupt = context.paramHandles.interrupt.take();
    auto line = description.getInterruptNumber();
    const char *reason = nullptr;
    auto attached = false;
    try {
      attached = co_await bus->controller.attach(context, *bus->managerTransport,
                                                 std::move(interrupt), reason);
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

    base::logInfo("Took %s: Intel LPSS I2C controller, DesignWare version %08x, FIFOs of %u, %s.",
                  name.c_str(), bus->controller.version(), bus->controller.depth(),
                  bus->controller.polling() ? "polled, with no interrupt"
                                            : ("interrupt " + std::to_string(line)).c_str());

    auto pair = base::Channel::create();
    bus->provider = std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first),
                                                                  bus->callers);
    bus->provider->start();
    context.handles.provider = std::move(pair.second);
    context.results().setReset(true);
    context.reply();

    buses_.push_back(std::move(bus));
    executor_.spawn(enumerate(*buses_.back()));
    co_return;
  }

private:
  struct Bus {
    explicit Bus(base::Executor &executor) : controller(executor), callers(controller) {}

    std::string name;
    uint32_t node = 0;
    uint32_t requester = kNoRequester;
    Controller controller;
    BusCallers callers;
    std::unique_ptr<base::rpc::Client> managerTransport;
    std::unique_ptr<rpc::DeviceManager::Client> manager;
    std::unique_ptr<rpc::DeviceProvider::Server> provider;
    std::vector<std::unique_ptr<DeviceService>> services;
    std::vector<std::unique_ptr<rpc::I2cDevice::Server>> servers;
  };

  // The controller's place in the namespace, its _PS0 as Linux runs it entering D0, and the
  // devices whose I2cSerialBus names it, published for their class drivers. Enumeration is
  // reported complete either way, since the manager's pass waits for it.
  base::Task enumerate(Bus &bus) {
    co_await publish(bus);
    co_await bus.manager->enumeratedRequest().send();
  }

  base::Async<bool> publish(Bus &bus) {
    {
      // Opened once, by whichever controller is described first; the others wait for it here, since
      // a client replaced while calls wait on it is freed under them.
      auto held = co_await firmwareLock_.lock();
      if (!firmware_) {
        auto channel = co_await drivers::openFirmware(executor_);
        if (!channel.valid()) {
          base::logError("%s's devices cannot be found without the ACPI service.",
                         bus.name.c_str());
          co_return false;
        }
        firmwareTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(channel),
                                                                 rpc::Acpi::kInterfaceId);
        firmware_ = std::make_unique<rpc::Acpi::Client>(*firmwareTransport_);
        firmwareTransport_->start();
      }
    }
    auto &acpi = *firmware_;

    auto query = acpi.pciFunctionRequest();
    auto function = query.initFunction();
    function.setSegment(static_cast<uint16_t>(bus.requester >> 16));
    function.setRequester(static_cast<uint16_t>(bus.requester & 0xffff));
    query.setPin(0);
    auto found = co_await query.send();
    if (!found.ok() || !found.results().getPath().size()) {
      base::logError("%s is not in the ACPI namespace, so what is on its bus is unknown.",
                     bus.name.c_str());
      co_return false;
    }
    std::string path = found.results().getPath().cStr();

    // Firmware's half of entering D0. On the XPS 13 it tells the embedded controller the
    // touchpad's controller is on. A controller without one has nothing to run.
    auto powered = acpi.evaluateRequest();
    auto method = path + "._PS0";
    powered.setPath(method.c_str());
    (void)co_await powered.send();

    auto listing = acpi.i2cDevicesRequest();
    listing.setController(path.c_str());
    auto listed = co_await listing.send();
    if (!listed.ok()) {
      base::logError("Listing the devices on %s failed with %ld.", path.c_str(),
                     static_cast<long>(listed.status()));
      co_return false;
    }

    // The bus runs at the slowest of its devices' fastest clocks, in fast mode where every device
    // takes 400 kHz. Fast mode plus is not set up, so a faster device runs at 400 kHz.
    uint32_t slowest = 0;
    for (auto device : listed.results().getDevices()) {
      if (device.getSpeed() && (!slowest || (device.getSpeed() < slowest))) {
        slowest = device.getSpeed();
      }
    }
    auto fast = !slowest || (slowest >= 400000);
    bus.controller.configure(fast);

    auto count = 0u;
    for (auto device : listed.results().getDevices()) {
      if (device.getTenBitAddress()) {
        base::logWarning("%s has a ten-bit address, which this driver does not address.",
                         device.getName().cStr());
        continue;
      }

      std::optional<GpioPin> pin;
      auto interrupt = device.getInterrupt();
      if (interrupt.getPresent()) {
        pin = GpioPin{.controller = interrupt.getController().cStr(),
                      .pin = interrupt.getPin(),
                      .level = interrupt.getLevel(),
                      .activeLow = interrupt.getActiveLow()};
      }

      auto pair = base::Channel::create();
      bus.services.push_back(
          std::make_unique<DeviceService>(bus.controller, device.getAddress(), std::move(pin)));
      auto server = std::make_unique<rpc::I2cDevice::Server>(executor_, std::move(pair.first),
                                                             *bus.services.back());
      server->start();
      bus.servers.push_back(std::move(server));

      auto request = bus.manager->publishRequest();
      request.setParent(bus.node);
      request.setName(device.getName());
      request.setIdentifiers(device.getIdentifiers());
      request.initRegisters(0);
      request.setInterruptNumber(0);
      request.setInterruptFlags(0);
      request.setMessageRequester(kNoRequester);
      request.handles.transport = std::move(pair.second);
      auto response = co_await request.send();
      if (!response.ok()) {
        base::logError("Publishing %s failed with %ld.", device.getName().cStr(),
                       static_cast<long>(response.status()));
        continue;
      }

      ++count;
      base::logInfo("%s is at 0x%02x on %s, at %u kHz.", device.getName().cStr(),
                    device.getAddress(), path.c_str(), fast ? 400u : 100u);
    }

    base::logInfo("%s is %s, with %u device(s).", bus.name.c_str(), path.c_str(), count);
    co_return true;
  }

  base::Executor &executor_;
  base::AsyncMutex firmwareLock_;
  std::unique_ptr<base::rpc::Client> firmwareTransport_;
  std::unique_ptr<rpc::Acpi::Client> firmware_;
  std::vector<std::unique_ptr<Bus>> buses_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, LpssI2c &driver) : executor_(executor), driver_(driver) {}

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
  LpssI2c &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::lpss_i2c

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Not started: no executor.");
    return 1;
  }

  desktop::lpss_i2c::LpssI2c driver(executor);
  desktop::lpss_i2c::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
