/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   HID over I2C driver
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/firmware.h"
#include "../gpio.h"
#include "../hid/report.h"

#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <base/async.h>
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <base/waiters.h>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <device.capnp.h>
#include <device.rpc.h>
#include <gpio.capnp.h>
#include <gpio.rpc.h>
#include <hid.capnp.h>
#include <hid.rpc.h>
#include <i2c.capnp.h>
#include <i2c.rpc.h>
#include <iterator>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// HID over I2C, version 1.00 of Microsoft's specification: a HID device behind an I2C address, as
// laptop touchpads, touchscreens and some keyboards are. This is the transport only. It finds the
// device's HID descriptor, reads its report descriptor, powers and resets it, and publishes a
// device for each of its functions, for the class driver of that function's collections, reading
// input reports into a queue for each function that its driver drains. See drivers/i2c.md.
//
// Input is read when the device asserts its interrupt, a pin of a GPIO controller, and polled where
// it has none or the controller has no driver. A device with no report pending answers a read of
// its input register with a length of zero.
namespace desktop::i2c_hid {
namespace {

// The _DSM through which ACPI gives the HID descriptor's register: function 1 of this UUID,
// revision 1, returns it as an integer.
constexpr const char *kDescriptorMethod = "3cdff6f7-4267-4555-ad05-b30a3d8938de";

// The HID descriptor (5.1.1): thirty bytes of little-endian fields.
constexpr size_t kDescriptorLength = 30;
constexpr uint16_t kVersion = 0x0100;

// Command opcodes (7.2), written to the command register with a report type and ID or a power
// state in the byte before.
constexpr uint8_t kOpcodeReset = 0x01;
constexpr uint8_t kOpcodeGetReport = 0x02;
constexpr uint8_t kOpcodeSetReport = 0x03;
constexpr uint8_t kOpcodeSetPower = 0x08;
constexpr uint8_t kPowerOn = 0x00;
constexpr uint8_t kPowerSleep = 0x01;
constexpr uint8_t kReportOutput = 0x02;
constexpr uint8_t kReportFeature = 0x03;

// Without an interrupt, how often input is polled: often while the device is reporting, so no frame
// is overwritten before it is read (the EliteBook's touchpad reports every 7.1 ms), and less often
// once it has been quiet for a while, which costs the first frame of a touch up to the idle
// interval.
constexpr uint64_t kActivePoll = 3 * 1000;
constexpr uint64_t kIdlePoll = 20 * 1000;
constexpr uint64_t kActiveFor = 500 * 1000;

// Without polling, a read every second in case an interrupt was lost, and how long to wait for the
// GPIO controller's driver to bind.
constexpr uint64_t kSafetyPoll = 1000 * 1000;
constexpr uint64_t kGpioPatience = 5000 * 1000;

// How long a reset is given before reports are expected.
constexpr uint64_t kResetSettle = 100 * 1000;

// The waits before each further read of the HID descriptor when the device does not answer the
// first. Some devices take 400 us after the bus's first clock edge to wake from deep sleep and
// refuse the first transfer meanwhile, which Linux's i2c-hid allows for with one read after 400 us.
// These go on for about a second and a half, as long as a device given a reset just before, through
// another interface such as a touchpad's PS/2 side, might take to come back.
constexpr uint64_t kDescriptorRetries[] = {500, 10 * 1000, 100 * 1000, 500 * 1000, 1000 * 1000};

// How many failed reads in a row end polling, rather than logging one failure per interval forever.
constexpr unsigned kFailureLimit = 16;

// Reports held for a class driver that is not reading.
constexpr size_t kBufferedReports = 256;
constexpr uint32_t kReadBatch = 64;

uint64_t now() {
  uint64_t nanoseconds = 0;
  (void)base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds / 1000;
}

uint16_t little16(const std::vector<uint8_t> &bytes, size_t at) {
  return static_cast<uint16_t>(bytes[at] | (bytes[at + 1] << 8));
}

void appendLittle16(std::vector<uint8_t> &bytes, uint16_t value) {
  bytes.push_back(static_cast<uint8_t>(value));
  bytes.push_back(static_cast<uint8_t>(value >> 8));
}

std::string hex(const uint8_t *bytes, size_t length) {
  std::string text;
  char digits[4];
  for (size_t i = 0; i < length; ++i) {
    snprintf(digits, sizeof(digits), i ? " %02x" : "%02x", bytes[i]);
    text += digits;
  }
  return text;
}

// Why a transfer failed, from the codes I2cDevice.transfer answers with.
std::string failure(SystemCallError status) {
  switch (status) {
  case SystemCallError::kUnexpected:
    return "the device did not acknowledge";
  case SystemCallError::kTimedOut:
    return "the controller did not finish";
  case SystemCallError::kInvalid:
    return "the controller cannot transfer that length";
  default:
    return "the transfer failed with " + std::to_string(static_cast<long>(status));
  }
}

// An input report and when its read finished; see HidReport in drivers/hid.capnp.
struct Report {
  std::vector<uint8_t> data;
  uint64_t time = 0;
};

// The fields of the HID descriptor this driver uses.
struct Descriptor {
  uint16_t reportDescriptorLength = 0;
  uint16_t reportDescriptorRegister = 0;
  uint16_t inputRegister = 0;
  uint16_t maximumInputLength = 0;
  uint16_t commandRegister = 0;
  uint16_t dataRegister = 0;
  uint16_t vendor = 0;
  uint16_t product = 0;
  uint16_t version = 0;
};
} // namespace

class HidService;

// One device, from its I2C transport.
class HidDevice {
public:
  HidDevice(base::Executor &executor, std::string name, base::Channel transport)
      : executor_(executor), name_(std::move(name)),
        transport_(executor, std::move(transport), rpc::I2cDevice::kInterfaceId), i2c_(transport_),
        lock_(executor), ready_(executor) {
    transport_.start();
  }

  const std::string &name() const { return name_; }
  const Descriptor &descriptor() const { return descriptor_; }
  const std::vector<uint8_t> &reportDescriptor() const { return reportDescriptor_; }
  const hid::ReportMap &reports() const { return reports_; }

  base::Waiters &ready() { return ready_; }

  // The functions the device is published as, set before it is, and the reports waiting for each.
  const std::vector<hid::Function> &functions() const { return functions_; }
  void setFunctions(std::vector<hid::Function> functions) {
    functions_ = std::move(functions);
    queued_.resize(functions_.size());
  }
  std::deque<Report> &queued(size_t function) { return queued_[function]; }
  bool online() const { return online_; }

  // Brings the device up. False if it is not a HID over I2C device this can drive.
  base::Async<bool> start() {
    auto registerAddress = co_await descriptorRegister();
    if (!registerAddress) {
      co_return false;
    }

    if (!(co_await readDescriptor(*registerAddress)) || !(co_await readReportDescriptor())) {
      co_return false;
    }

    if (!(co_await command({kPowerOn, kOpcodeSetPower})) ||
        !(co_await command({0, kOpcodeReset}))) {
      base::logError("%s did not accept power-on and reset.", name_.c_str());
      co_return false;
    }

    (void)co_await sleep(kResetSettle);

    // The reset's answer is an empty report, read like any other.
    (void)co_await transfer({}, descriptor_.maximumInputLength);
    online_ = true;
    co_return true;
  }

  // Puts the device to sleep, as HID over I2C defines for the host suspending (7.2.8), and stops
  // reading it until resume. Its controller holds transfers from here, so this is the last.
  base::Async<bool> suspend() {
    if (suspended_) {
      co_return true;
    }
    suspended_ = true;
    auto held = co_await lock_.lock();
    if (online_ && !(co_await command({kPowerSleep, kOpcodeSetPower}))) {
      base::logWarning("%s did not accept sleep.", name_.c_str());
    }
    co_return true;
  }

  // The device may have lost power: it is powered on and reset as start() did, and its reset's
  // empty report read, before input is read again. Its class driver then sets up what it asked for.
  base::Async<bool> resume() {
    if (!suspended_) {
      co_return true;
    }
    auto started = !online_;
    if (online_) {
      auto held = co_await lock_.lock();
      started =
          (co_await command({kPowerOn, kOpcodeSetPower})) && (co_await command({0, kOpcodeReset}));
      if (started) {
        (void)co_await sleep(kResetSettle);
        (void)co_await transfer({}, descriptor_.maximumInputLength);
      } else {
        base::logError("%s did not accept power-on and reset after waking.", name_.c_str());
      }
    }
    suspended_ = false;
    co_return started;
  }

  // Reads input as the device asks: on its interrupt, through the GPIO controller firmware connects
  // it to, or by polling when it has none or the controller has no driver.
  base::Task follow() {
    if (co_await claimInterrupt()) {
      base::logInfo("%s reports through GPIO pin %u.", name_.c_str(), interrupt_.pin);
      executor_.spawn(safetyPoll());
      co_await listen();
    } else {
      base::logInfo("%s has no interrupt to wait on; polling it.", name_.c_str());
      co_await poll();
    }
  }

  // GET_REPORT for a feature (7.2.2): the answer is in the data register, its length first, then
  // the ID when the descriptor declares IDs. Returns the body.
  base::Async<std::optional<std::vector<uint8_t>>> getFeature(uint8_t id) {
    std::vector<uint8_t> bytes;
    appendLittle16(bytes, descriptor_.commandRegister);
    auto opcode = reportOpcode(kReportFeature, id, kOpcodeGetReport);
    bytes.insert(bytes.end(), opcode.begin(), opcode.end());
    appendLittle16(bytes, descriptor_.dataRegister);

    auto header = 2u + (id ? 1u : 0u);
    auto length = header + reports_.featureLength(id);

    auto held = co_await lock_.lock();
    auto answer = co_await transfer(std::move(bytes), static_cast<uint32_t>(length));
    if (!answer || (answer->size() < header)) {
      co_return std::nullopt;
    }

    co_return std::vector<uint8_t>(answer->begin() + header, answer->end());
  }

  // SET_REPORT for a feature or an output report (7.2.3): the command, then the data register, then
  // the report with its length first. An output report goes this way rather than to the output
  // register, which a device need not have.
  base::Async<bool> setFeature(uint8_t id, const std::vector<uint8_t> &body) {
    co_return co_await setReport(kReportFeature, id, body);
  }

  base::Async<bool> setOutput(uint8_t id, const std::vector<uint8_t> &body) {
    co_return co_await setReport(kReportOutput, id, body);
  }

  base::Async<bool> setReport(uint8_t type, uint8_t id, const std::vector<uint8_t> &body) {
    std::vector<uint8_t> arguments;
    appendLittle16(arguments, descriptor_.dataRegister);
    appendLittle16(arguments, static_cast<uint16_t>(2 + (id ? 1 : 0) + body.size()));
    if (id) {
      arguments.push_back(id);
    }
    arguments.insert(arguments.end(), body.begin(), body.end());

    auto held = co_await lock_.lock();
    co_return co_await command(reportOpcode(type, id, kOpcodeSetReport), arguments);
  }

private:
  struct Interrupt {
    bool present = false;
    std::string controller;
    uint16_t pin = 0;
    bool level = false;
    bool activeLow = false;
  };

  enum class Input { kReport, kEmpty, kFailed };

  // Reads the input register once and queues what it held. A report's first two bytes are its
  // length, including themselves; zero means nothing was pending. Too many failures in a row take
  // the device offline rather than retrying forever.
  base::Async<Input> readInput() {
    std::optional<std::vector<uint8_t>> bytes;
    {
      // Asleep, the device answers nothing, and the failures would be counted against it.
      auto held = co_await lock_.lock();
      if (suspended_) {
        co_return Input::kEmpty;
      }
      bytes = co_await transfer({}, descriptor_.maximumInputLength);
    }
    auto arrived = now();

    if (!bytes || (bytes->size() < 2)) {
      if (++failures_ == kFailureLimit) {
        base::logError("%s stopped answering; no longer reading it.", name_.c_str());
        online_ = false;
        signal();
      }
      co_return Input::kFailed;
    }
    failures_ = 0;

    auto length = little16(*bytes, 0);
    if (length <= 2) {
      co_return Input::kEmpty;
    }

    if (length > bytes->size()) {
      base::logDebug("%s sent a report of %u bytes, longer than its maximum.", name_.c_str(),
                     length);
      co_return Input::kEmpty;
    }

    auto function = hid::functionOf(functions_, reports_, bytes->data() + 2, length - 2);
    if (function == functions_.size()) {
      co_return Input::kReport;
    }
    auto &queued = queued_[function];
    if (queued.size() == kBufferedReports) {
      queued.pop_front();
    }
    queued.push_back({std::vector<uint8_t>(bytes->begin() + 2, bytes->begin() + length), arrived});
    signal();
    co_return Input::kReport;
  }

  // Claims the device's interrupt pin from the GPIO controller the firmware connects it to. False
  // without one, which leaves polling.
  base::Async<bool> claimInterrupt() {
    auto described = co_await i2c_.describeRequest().send();
    if (!described.ok() || !described.results().getInterrupt().getPresent()) {
      co_return false;
    }

    auto connection = described.results().getInterrupt();
    interrupt_ = {.present = true,
                  .controller = connection.getController().cStr(),
                  .pin = connection.getPin(),
                  .level = connection.getLevel(),
                  .activeLow = connection.getActiveLow()};

    auto gpioChannel = co_await drivers::openByFirmwareName(executor_, "gpio",
                                                            interrupt_.controller, kGpioPatience);
    if (!gpioChannel.valid()) {
      base::logInfo("%s's interrupt is on %s, which has no driver or could not be opened.",
                    name_.c_str(), interrupt_.controller.c_str());
      co_return false;
    }

    gpioTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(gpioChannel),
                                                         rpc::Gpio::kInterfaceId);
    gpio_ = std::make_unique<rpc::Gpio::Client>(*gpioTransport_);
    gpioTransport_->start();

    auto request = gpio_->claimRequest();
    request.setPin(interrupt_.pin);
    request.setLevel(interrupt_.level);
    request.setActiveLow(interrupt_.activeLow);
    auto claimed = co_await request.send();
    if (!claimed.ok()) {
      base::logWarning("%s could not claim GPIO pin %u: %ld.", name_.c_str(), interrupt_.pin,
                       static_cast<long>(claimed.status()));
      co_return false;
    }

    event_ = claimed.handles.event.take();
    co_return true;
  }

  // HID over I2C asserts the interrupt while a report is waiting, so each firing is one read, after
  // which the pin is acknowledged; a device with another report keeps it asserted, and it fires
  // again (7.4).
  base::Async<bool> listen() {
    while (online_) {
      base::Awaitable fired(executor_, event_.handle(), drivers::kGpioFired | kSignalPeerClosed);
      auto status = co_await fired;
      if (status != SystemCallError::kSuccess) {
        base::logError("%s's interrupt failed with %ld.", name_.c_str(), static_cast<long>(status));
        co_return false;
      }
      if (fired.observed() & kSignalPeerClosed) {
        base::logError("%s's GPIO controller has gone.", name_.c_str());
        co_return false;
      }

      // Cleared before the pin is acknowledged, the only thing that lets it fire again.
      event_.signal(drivers::kGpioFired, 0);

      (void)co_await readInput();

      auto request = gpio_->acknowledgeRequest();
      request.setPin(interrupt_.pin);
      auto acknowledged = co_await request.send();
      if (!acknowledged.ok()) {
        base::logError("%s could not acknowledge GPIO pin %u: %ld.", name_.c_str(), interrupt_.pin,
                       static_cast<long>(acknowledged.status()));
        co_return false;
      }
    }
    co_return true;
  }

  // A read now and then while following the interrupt, so a report whose interrupt was lost is not
  // stranded. It costs one transfer a second.
  base::Task safetyPoll() {
    auto timer = base::Timer::create();
    while (online_) {
      timer.setAfter(std::chrono::microseconds(kSafetyPoll));
      (void)co_await base::Awaitable(executor_, timer.handle());
      while (online_ && (co_await readInput() == Input::kReport)) {
      }
    }
  }

  // Polls the input register: often while the device is reporting and less often while it is not.
  base::Async<bool> poll() {
    uint64_t lastReport = 0;
    auto timer = base::Timer::create();
    while (online_) {
      auto active = now() - lastReport < kActiveFor;
      timer.setAfter(std::chrono::microseconds(active ? kActivePoll : kIdlePoll));
      (void)co_await base::Awaitable(executor_, timer.handle());
      if (co_await readInput() == Input::kReport) {
        lastReport = now();
      }
    }
    co_return true;
  }

  void signal() { ready_.notify(); }

  struct Answer {
    SystemCallError status = SystemCallError::kSuccess;
    std::vector<uint8_t> read;
  };

  // A write followed by a read, and what was read if it succeeded.
  base::Async<Answer> exchange(std::vector<uint8_t> write, uint32_t readCount) {
    auto request = i2c_.transferRequest();
    request.setWrite(capnp::Data::Reader(write.data(), write.size()));
    request.setReadCount(readCount);
    auto response = co_await request.send();
    if (!response.ok()) {
      base::logDebug("%s: an I2C transfer of %zu out and %u in failed: %s.", name_.c_str(),
                     write.size(), readCount, failure(response.status()).c_str());
      co_return Answer{.status = response.status()};
    }

    auto read = response.results().getRead();
    co_return Answer{.read = std::vector<uint8_t>(read.begin(), read.end())};
  }

  // A write followed by a read, or nullopt if the transfer failed.
  base::Async<std::optional<std::vector<uint8_t>>> transfer(std::vector<uint8_t> write,
                                                            uint32_t readCount) {
    auto answer = co_await exchange(std::move(write), readCount);
    if (answer.status != SystemCallError::kSuccess) {
      co_return std::nullopt;
    }
    co_return std::move(answer.read);
  }

  // Writes a command: the command register, then the opcode bytes, then any arguments.
  base::Async<bool> command(std::vector<uint8_t> opcode, std::vector<uint8_t> arguments = {}) {
    std::vector<uint8_t> bytes;
    appendLittle16(bytes, descriptor_.commandRegister);
    bytes.insert(bytes.end(), opcode.begin(), opcode.end());
    bytes.insert(bytes.end(), arguments.begin(), arguments.end());
    co_return (co_await transfer(std::move(bytes), 0)).has_value();
  }

  // The opcode bytes for a report command: the type and ID, with an ID of fifteen or more moved to
  // a third byte.
  static std::vector<uint8_t> reportOpcode(uint8_t type, uint8_t id, uint8_t opcode) {
    if (id < 0x0f) {
      return {static_cast<uint8_t>((type << 4) | id), opcode};
    }
    return {static_cast<uint8_t>((type << 4) | 0x0f), opcode, id};
  }

  // Async has no void form, so this answers whether the wait finished.
  base::Async<bool> sleep(uint64_t microseconds) {
    auto timer = base::Timer::create();
    timer.setAfter(std::chrono::microseconds(microseconds));
    co_return co_await base::Awaitable(executor_, timer.handle()) == SystemCallError::kSuccess;
  }

  base::Async<std::optional<uint16_t>> descriptorRegister() {
    auto firmware = co_await drivers::openFirmware(executor_);
    if (!firmware.valid()) {
      base::logError("%s: the HID descriptor's register is in ACPI, which is not reachable.",
                     name_.c_str());
      co_return std::nullopt;
    }

    base::rpc::Client transport(executor_, std::move(firmware), rpc::Acpi::kInterfaceId);
    rpc::Acpi::Client acpi(transport);
    transport.start();

    auto request = acpi.deviceSpecificRequest();
    request.setDevice(name_.c_str());
    request.setUuid(kDescriptorMethod);
    request.setRevision(1);
    request.setFunction(1);
    auto answer = co_await request.send();
    transport.stop();

    if (!answer.ok() || !answer.results().getResult().isInteger()) {
      base::logError("%s has no _DSM giving its HID descriptor's register.", name_.c_str());
      co_return std::nullopt;
    }

    co_return static_cast<uint16_t>(answer.results().getResult().getInteger());
  }

  // The first transfer to the device, so the one that finds it asleep; see kDescriptorRetries.
  base::Async<bool> readDescriptor(uint16_t at) {
    std::vector<uint8_t> address;
    appendLittle16(address, at);
    auto answer = co_await exchange(address, kDescriptorLength);
    std::string first;
    for (size_t retry = 0;
         (answer.status != SystemCallError::kSuccess) && (retry < std::size(kDescriptorRetries));
         ++retry) {
      if (first.empty()) {
        first = failure(answer.status);
      }
      (void)co_await sleep(kDescriptorRetries[retry]);
      answer = co_await exchange(address, kDescriptorLength);
    }

    if (answer.status != SystemCallError::kSuccess) {
      base::logError("%s did not return its HID descriptor from register 0x%04x: %s.",
                     name_.c_str(), at, failure(answer.status).c_str());
      co_return false;
    }
    if (!first.empty()) {
      base::logWarning("%s returned its HID descriptor only when asked again (%s at first).",
                       name_.c_str(), first.c_str());
    }

    auto bytes = std::move(answer.read);
    if (bytes.size() != kDescriptorLength) {
      base::logError("%s returned %zu bytes of its HID descriptor from register 0x%04x.",
                     name_.c_str(), bytes.size(), at);
      co_return false;
    }

    if ((little16(bytes, 0) != kDescriptorLength) || (little16(bytes, 2) != kVersion)) {
      base::logError("%s's HID descriptor is not version 1.00: %s.", name_.c_str(),
                     hex(bytes.data(), bytes.size()).c_str());
      co_return false;
    }

    descriptor_.reportDescriptorLength = little16(bytes, 4);
    descriptor_.reportDescriptorRegister = little16(bytes, 6);
    descriptor_.inputRegister = little16(bytes, 8);
    descriptor_.maximumInputLength = little16(bytes, 10);
    descriptor_.commandRegister = little16(bytes, 16);
    descriptor_.dataRegister = little16(bytes, 18);
    descriptor_.vendor = little16(bytes, 20);
    descriptor_.product = little16(bytes, 22);
    descriptor_.version = little16(bytes, 24);

    if ((descriptor_.maximumInputLength < 2) || !descriptor_.reportDescriptorLength) {
      base::logError("%s's HID descriptor gives no input or no report descriptor.", name_.c_str());
      co_return false;
    }

    co_return true;
  }

  base::Async<bool> readReportDescriptor() {
    std::vector<uint8_t> address;
    appendLittle16(address, descriptor_.reportDescriptorRegister);
    auto bytes = co_await transfer(std::move(address), descriptor_.reportDescriptorLength);
    if (!bytes || (bytes->size() != descriptor_.reportDescriptorLength)) {
      base::logError("%s did not return its report descriptor.", name_.c_str());
      co_return false;
    }

    // A record of what the device describes, for writing or checking a class driver for it.
    for (size_t at = 0; at < bytes->size(); at += 32) {
      auto count = bytes->size() - at < 32 ? bytes->size() - at : 32;
      base::logDebug("%s report descriptor +%03zx: %s", name_.c_str(), at,
                     hex(bytes->data() + at, count).c_str());
    }

    if (!reports_.parse(bytes->data(), bytes->size())) {
      base::logError("%s's report descriptor does not parse.", name_.c_str());
      co_return false;
    }

    reportDescriptor_ = std::move(*bytes);
    co_return true;
  }

  base::Executor &executor_;
  std::string name_;
  base::rpc::Client transport_;
  rpc::I2cDevice::Client i2c_;

  // One transfer at a time, so a feature request and a poll do not interleave their halves.
  base::AsyncMutex lock_;

  Descriptor descriptor_;
  std::vector<uint8_t> reportDescriptor_;
  hid::ReportMap reports_;
  bool online_ = false;
  bool suspended_ = false;
  unsigned failures_ = 0;

  Interrupt interrupt_;
  std::unique_ptr<base::rpc::Client> gpioTransport_;
  std::unique_ptr<rpc::Gpio::Client> gpio_;
  base::Event event_;

  std::vector<hid::Function> functions_;
  std::vector<std::deque<Report>> queued_;

  // Reads waiting for a report, woken when one is queued and when the device goes.
  base::Waiters ready_;
};

// One published function, as its class driver reaches it. Every function reads and writes any
// feature report, since a feature in one collection can govern another's input.
class HidService : public rpc::HidDevice::Service {
public:
  HidService(HidDevice &device, size_t function) : device_(device), function_(function) {}

  base::rpc::Handled describe(DescribeContext context) override {
    const auto &descriptor = device_.descriptor();
    context.results().setVendor(descriptor.vendor);
    context.results().setProduct(descriptor.product);
    context.results().setVersion(descriptor.version);
    const auto &bytes = device_.reportDescriptor();
    context.results().setReportDescriptor(capnp::Data::Reader(bytes.data(), bytes.size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto wanted = context.params().getCount();
    if (wanted > kReadBatch) {
      wanted = kReadBatch;
    }

    auto &queued = device_.queued(function_);
    while (wanted && queued.empty()) {
      if (!device_.online()) {
        context.fail(SystemCallError::kCanceled);
        co_return;
      }

      co_await device_.ready();
    }

    auto count = wanted < queued.size() ? wanted : queued.size();
    auto reports = context.results().initReports(static_cast<unsigned>(count));
    for (unsigned i = 0; i < count; ++i) {
      const auto &report = queued.front();
      reports[i].setData(capnp::Data::Reader(report.data.data(), report.data.size()));
      reports[i].setTime(report.time);
      queued.pop_front();
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled getFeature(GetFeatureContext context) override {
    auto report = co_await device_.getFeature(context.params().getReportId());
    if (!report) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.results().setReport(capnp::Data::Reader(report->data(), report->size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled setFeature(SetFeatureContext context) override {
    auto body = context.params().getReport();
    std::vector<uint8_t> bytes(body.begin(), body.end());
    if (!(co_await device_.setFeature(context.params().getReportId(), bytes))) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled setOutput(SetOutputContext context) override {
    auto body = context.params().getReport();
    std::vector<uint8_t> bytes(body.begin(), body.end());
    if (!(co_await device_.setOutput(context.params().getReportId(), bytes))) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.reply();
    co_return;
  }

private:
  HidDevice &device_;
  size_t function_;
};

// Opening the transport's own device provides nothing, as with every bus: its HID devices are
// published as children.
class Callers : public rpc::DeviceProvider::Service {
public:
  explicit Callers(std::vector<std::unique_ptr<HidDevice>> &devices) : devices_(devices) {}

  base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(context.paramHandles.client.take());
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    context.reply();
    co_return;
  }

  // Every device this driver took shares these, so the first suspend puts them all to sleep and
  // the first resume wakes them; the rest find nothing left to do.
  base::rpc::Handled suspend(SuspendContext context) override {
    for (auto &device : devices_) {
      (void)co_await device->suspend();
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled resume(ResumeContext context) override {
    auto started = true;
    for (auto &device : devices_) {
      started = (co_await device->resume()) && started;
    }
    if (!started) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.reply();
    co_return;
  }

private:
  std::vector<std::unique_ptr<HidDevice>> &devices_;
  std::vector<base::Channel> held_;
};

class I2cHid : public rpc::DriverProvider::Service {
public:
  explicit I2cHid(base::Executor &executor) : executor_(executor), callers_(devices_) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    auto told = std::make_unique<base::Channel>(context.paramHandles.manager.take());

    // A device reached through registers rather than an I2C controller's transport is not one this
    // can drive.
    if (!context.paramHandles.transport.valid() || !told->valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto pair = base::Channel::create();
    auto provider =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, std::move(pair.first), callers_);
    provider->start();
    providers_.push_back(std::move(provider));
    context.handles.provider = std::move(pair.second);
    context.reply();

    devices_.push_back(
        std::make_unique<HidDevice>(executor_, name, context.paramHandles.transport.take()));
    executor_.spawn(run(*devices_.back(), description.getNode(), std::move(told)));
    co_return;
  }

private:
  // Reports `enumerated` at once, as every bus bind owes one and starting the device involves the
  // ACPI service and several transfers; publishing afterwards starts a binding pass of its own.
  // Then brings the device up and publishes it.
  base::Task run(HidDevice &device, uint32_t node, std::unique_ptr<base::Channel> told) {
    base::rpc::Client transport(executor_, std::move(*told), rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(transport);
    transport.start();
    co_await manager.enumeratedRequest().send();

    if (!(co_await device.start())) {
      *told = transport.take();
      managers_.push_back(std::move(told));
      co_return;
    }

    const auto &descriptor = device.descriptor();
    device.setFunctions(
        hid::deviceFunctions(descriptor.vendor, descriptor.product, device.reports()));
    std::string collections;
    for (const auto &function : device.functions()) {
      for (size_t i = 1; i < function.identifiers.size(); ++i) {
        collections += " " + function.identifiers[i].substr(15);
      }
    }
    base::logInfo("Took %s: HID over I2C, %04x:%04x version %04x, collections%s.",
                  device.name().c_str(), descriptor.vendor, descriptor.product, descriptor.version,
                  collections.c_str());

    for (size_t index = 0; index < device.functions().size(); ++index) {
      const auto &function = device.functions()[index];
      auto pair = base::Channel::create();
      services_.push_back(std::make_unique<HidService>(device, index));
      auto server = std::make_unique<rpc::HidDevice::Server>(executor_, std::move(pair.first),
                                                             *services_.back());
      server->start();
      servers_.push_back(std::move(server));

      auto request = manager.publishRequest();
      request.setParent(node);
      auto childName = device.name() + "/hid";
      if (!function.suffix.empty()) {
        childName += "/" + function.suffix;
      }
      request.setName(childName.c_str());
      const auto &identifiers = function.identifiers;
      auto names = request.initIdentifiers(static_cast<unsigned>(identifiers.size()));
      for (unsigned i = 0; i < identifiers.size(); ++i) {
        names.set(i, identifiers[i].c_str());
      }
      request.initRegisters(0);
      request.setInterruptNumber(0);
      request.setInterruptFlags(0);
      request.setMessageRequester(0xffffffffu);
      request.handles.transport = std::move(pair.second);

      auto response = co_await request.send();
      if (!response.ok()) {
        base::logError("Publishing %s failed with %ld.", childName.c_str(),
                       static_cast<long>(response.status()));
      }
    }

    *told = transport.take();
    managers_.push_back(std::move(told));
    executor_.spawn(device.follow());
  }

  base::Executor &executor_;
  std::vector<std::unique_ptr<HidDevice>> devices_;
  Callers callers_;
  std::vector<std::unique_ptr<HidService>> services_;
  std::vector<std::unique_ptr<rpc::HidDevice::Server>> servers_;
  std::vector<std::unique_ptr<base::Channel>> managers_;
  std::vector<std::unique_ptr<rpc::DeviceProvider::Server>> providers_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, I2cHid &driver) : executor_(executor), driver_(driver) {}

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
  I2cHid &driver_;
  std::vector<std::unique_ptr<rpc::DriverProvider::Server>> callers_;
};
} // namespace desktop::i2c_hid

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

  desktop::i2c_hid::I2cHid driver(executor);
  desktop::i2c_hid::Provider answering(executor, driver);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
