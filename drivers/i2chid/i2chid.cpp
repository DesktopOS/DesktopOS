/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   HID over I2C driver
 *   Desktop Drivers
 **********************************************************/
#include "../firmware/firmware.h"
#include "../usbhid/report.h"

#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <cstdint>
#include <cstdio>
#include <device.capnp.h>
#include <device.rpc.h>
#include <i2c.capnp.h>
#include <i2c.rpc.h>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <vector>

// HID over I2C, version 1.00 of Microsoft's specification: a HID device behind an I2C address, as
// laptop touchpads, touchscreens and some keyboards are. This is the transport only. It finds the
// device's HID descriptor, reads its report descriptor, powers and resets it and reads its input
// reports; what the reports mean belongs to whatever drives the device's collections. See
// drivers/i2c.md.
//
// The device's interrupt is not used yet: input is polled. A device with no report pending answers
// a read of its input register with a length of zero.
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
constexpr uint8_t kReportFeature = 0x03;

// The digitizer page's Input Mode feature (Windows Precision Touchpad): 0 reports as a mouse, 3 as
// a touchpad with every contact.
constexpr uint16_t kPageDigitizer = 0x0d;
constexpr uint16_t kUsageInputMode = 0x52;
constexpr int32_t kInputModeTouchpad = 3;

// How often input is polled, and how long a reset is given before reports are expected.
constexpr uint64_t kPollInterval = 8 * 1000;
constexpr uint64_t kResetSettle = 100 * 1000;

// How many failed reads in a row end polling, rather than logging one failure per interval forever.
constexpr unsigned kFailureLimit = 16;

// How many input reports are logged in full at info. Enough to move a finger, two fingers and the
// buttons once after boot and read what the device sent; the rest go to debug.
constexpr unsigned kReportsLogged = 200;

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

// Logs a long buffer a line of 32 bytes at a time, each line prefixed with its offset.
void logBytes(bool debug, const char *what, const std::vector<uint8_t> &bytes) {
  for (size_t at = 0; at < bytes.size(); at += 32) {
    auto count = bytes.size() - at < 32 ? bytes.size() - at : 32;
    auto line = hex(bytes.data() + at, count);
    if (debug) {
      base::logDebug("%s +%03zx: %s", what, at, line.c_str());
    } else {
      base::logInfo("%s +%03zx: %s", what, at, line.c_str());
    }
  }
}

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

// One device, from its I2C transport.
class HidDevice {
public:
  HidDevice(base::Executor &executor, std::string name, ChannelHandle transport)
      : executor_(executor), name_(std::move(name)), channel_(base::ChannelRef(transport)),
        transport_(executor, channel_.handle(), rpc::I2cDevice::kInterfaceId), i2c_(transport_) {
    transport_.start();
  }

  base::Task run() {
    auto registerAddress = co_await descriptorRegister();
    if (!registerAddress) {
      co_return;
    }

    if (!(co_await readDescriptor(*registerAddress)) || !(co_await readReportDescriptor())) {
      co_return;
    }

    if (!(co_await command({kPowerOn, kOpcodeSetPower})) ||
        !(co_await command({0, kOpcodeReset}))) {
      base::logError("%s did not accept power-on and reset.", name_.c_str());
      co_return;
    }

    (void)co_await sleep(kResetSettle);

    // The reset's answer is an empty report, read like any other.
    (void)co_await transfer({}, descriptor_.maximumInputLength);

    (void)co_await readFeatures();
    (void)co_await selectTouchpadMode();
    (void)co_await poll();
  }

private:
  // A write followed by a read, or nullopt if the transfer failed.
  base::Async<std::optional<std::vector<uint8_t>>> transfer(std::vector<uint8_t> write,
                                                            uint32_t readCount) {
    auto request = i2c_.transferRequest();
    request.setWrite(capnp::Data::Reader(write.data(), write.size()));
    request.setReadCount(readCount);
    auto response = co_await request.send();
    if (!response.ok()) {
      base::logDebug("%s: an I2C transfer of %zu out and %u in failed with %ld.", name_.c_str(),
                     write.size(), readCount, static_cast<long>(response.status()));
      co_return std::nullopt;
    }

    auto read = response.results().getRead();
    co_return std::vector<uint8_t>(read.begin(), read.end());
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

  // Async has no void form, so these answer whether they finished; the callers do not need to know.
  base::Async<bool> sleep(uint64_t microseconds) {
    auto timer = base::Timer::create();
    timer.set(kSystemCallTimerRelative, microseconds);
    co_return co_await base::Awaitable(executor_, timer.handle()) == SystemCallError::kSuccess;
  }

  base::Async<std::optional<uint16_t>> descriptorRegister() {
    auto firmware = co_await drivers::openFirmware(executor_);
    if (!firmware.valid()) {
      base::logError("%s: the HID descriptor's register is in ACPI, which is not reachable.",
                     name_.c_str());
      co_return std::nullopt;
    }

    base::rpc::Client transport(executor_, firmware.handle(), rpc::Acpi::kInterfaceId);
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

  base::Async<bool> readDescriptor(uint16_t at) {
    std::vector<uint8_t> address;
    appendLittle16(address, at);
    auto bytes = co_await transfer(std::move(address), kDescriptorLength);
    if (!bytes || (bytes->size() != kDescriptorLength)) {
      base::logError("%s did not return its HID descriptor from register 0x%04x.", name_.c_str(),
                     at);
      co_return false;
    }

    logBytes(false, "HID descriptor", *bytes);
    if ((little16(*bytes, 0) != kDescriptorLength) || (little16(*bytes, 2) != kVersion)) {
      base::logError("%s's HID descriptor is not version 1.00.", name_.c_str());
      co_return false;
    }

    descriptor_.reportDescriptorLength = little16(*bytes, 4);
    descriptor_.reportDescriptorRegister = little16(*bytes, 6);
    descriptor_.inputRegister = little16(*bytes, 8);
    descriptor_.maximumInputLength = little16(*bytes, 10);
    descriptor_.commandRegister = little16(*bytes, 16);
    descriptor_.dataRegister = little16(*bytes, 18);
    descriptor_.vendor = little16(*bytes, 20);
    descriptor_.product = little16(*bytes, 22);
    descriptor_.version = little16(*bytes, 24);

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

    logBytes(true, "Report descriptor", *bytes);
    if (!reports_.parse(bytes->data(), bytes->size())) {
      base::logError("%s's report descriptor does not parse.", name_.c_str());
      co_return false;
    }

    std::string applications;
    for (const auto &application : reports_.applications()) {
      char text[16];
      snprintf(text, sizeof(text), " %02x:%02x", application.usagePage, application.usage);
      applications += text;
    }

    base::logInfo("Took %s: HID over I2C, %04x:%04x version %04x, collections%s, input %u bytes.",
                  name_.c_str(), descriptor_.vendor, descriptor_.product, descriptor_.version,
                  applications.c_str(), descriptor_.maximumInputLength);
    co_return true;
  }

  // Reads every feature report the descriptor declares and logs it, as a record of what the device
  // says about itself: a touchpad's contact count and button type are among these.
  base::Async<bool> readFeatures() {
    std::vector<uint8_t> seen;
    for (const auto &field : reports_.features()) {
      auto id = field.reportId;
      if (std::find(seen.begin(), seen.end(), id) != seen.end()) {
        continue;
      }
      seen.push_back(id);

      auto report = co_await getFeature(id);
      if (!report) {
        base::logInfo("%s: feature report %u does not read.", name_.c_str(), id);
        continue;
      }

      logBytes(false, ("Feature report " + std::to_string(id)).c_str(), *report);
    }

    co_return true;
  }

  // GET_REPORT for a feature (7.2.2): the answer is in the data register, its length first.
  base::Async<std::optional<std::vector<uint8_t>>> getFeature(uint8_t id) {
    std::vector<uint8_t> bytes;
    appendLittle16(bytes, descriptor_.commandRegister);
    auto opcode = reportOpcode(kReportFeature, id, kOpcodeGetReport);
    bytes.insert(bytes.end(), opcode.begin(), opcode.end());
    appendLittle16(bytes, descriptor_.dataRegister);

    auto length = 2 + (id ? 1 : 0) + reports_.featureLength(id);
    co_return co_await transfer(std::move(bytes), static_cast<uint32_t>(length));
  }

  // SET_REPORT for a feature (7.2.3): the command, then the data register, then the report with its
  // length first.
  base::Async<bool> setFeature(uint8_t id, const std::vector<uint8_t> &body) {
    std::vector<uint8_t> arguments;
    appendLittle16(arguments, descriptor_.dataRegister);
    appendLittle16(arguments, static_cast<uint16_t>(2 + (id ? 1 : 0) + body.size()));
    if (id) {
      arguments.push_back(id);
    }
    arguments.insert(arguments.end(), body.begin(), body.end());
    co_return co_await command(reportOpcode(kReportFeature, id, kOpcodeSetReport), arguments);
  }

  // Asks a Precision Touchpad to report contacts rather than act as a mouse. A device without the
  // Input Mode feature is left as it is.
  base::Async<bool> selectTouchpadMode() {
    for (const auto &field : reports_.features()) {
      if ((field.usagePage != kPageDigitizer) || (field.usage != kUsageInputMode) ||
          !field.variable) {
        continue;
      }

      std::vector<uint8_t> body(reports_.featureLength(field.reportId), 0);
      for (unsigned bit = 0; bit < field.size && bit < 32; ++bit) {
        auto at = field.offset + bit;
        if ((kInputModeTouchpad >> bit) & 1) {
          body[at / 8] = static_cast<uint8_t>(body[at / 8] | (1u << (at % 8)));
        }
      }

      if (co_await setFeature(field.reportId, body)) {
        base::logInfo("%s reports as a touchpad (feature report %u).", name_.c_str(),
                      field.reportId);
      } else {
        base::logError("%s did not accept the touchpad input mode.", name_.c_str());
      }
      co_return true;
    }

    co_return false;
  }

  // Reads the input register at a fixed interval. A report's first two bytes are its length,
  // including themselves; zero means nothing was pending.
  base::Async<bool> poll() {
    unsigned failures = 0;
    unsigned logged = 0;
    auto timer = base::Timer::create();

    for (;;) {
      timer.set(kSystemCallTimerRelative, kPollInterval);
      (void)co_await base::Awaitable(executor_, timer.handle());

      auto bytes = co_await transfer({}, descriptor_.maximumInputLength);
      if (!bytes || (bytes->size() < 2)) {
        if (++failures == kFailureLimit) {
          base::logError("%s stopped answering; no longer reading it.", name_.c_str());
          co_return false;
        }
        continue;
      }
      failures = 0;

      auto length = little16(*bytes, 0);
      if (length <= 2) {
        continue;
      }

      if (length > bytes->size()) {
        base::logDebug("%s sent a report of %u bytes, longer than its maximum.", name_.c_str(),
                       length);
        continue;
      }

      auto text = hex(bytes->data() + 2, length - 2);
      if (logged < kReportsLogged) {
        ++logged;
        base::logInfo("%s input: %s", name_.c_str(), text.c_str());
      } else {
        base::logDebug("%s input: %s", name_.c_str(), text.c_str());
      }
    }
  }

  base::Executor &executor_;
  std::string name_;
  base::Channel channel_;
  base::rpc::Client transport_;
  rpc::I2cDevice::Client i2c_;
  Descriptor descriptor_;
  usb_hid::ReportMap reports_;
};

// Nothing opens the device yet, as with a bus: its collections will be published as devices of
// their own.
class Callers : public rpc::DeviceProvider::Service {
public:
  base::rpc::Handled connect(ConnectContext context) override {
    held_.emplace_back(base::ChannelRef(context.paramHandles.client));
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    context.reply();
    co_return;
  }

private:
  std::vector<base::Channel> held_;
};

class I2cHid : public rpc::DriverProvider::Service {
public:
  explicit I2cHid(base::Executor &executor) : executor_(executor) {}

  base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    std::string name = description.getName().cStr();
    auto told = std::make_unique<base::Channel>(base::ChannelRef(context.paramHandles.manager));

    // A device reached through registers rather than an I2C controller's transport is not one this
    // can drive.
    if (!context.paramHandles.transport.isValid() || !told->valid()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto pair = base::Channel::create();
    auto provider =
        std::make_unique<rpc::DeviceProvider::Server>(executor_, pair.first.handle(), callers_);
    provider->start();
    providers_.push_back(std::move(provider));
    channels_.push_back(std::move(pair.first));
    context.handles.provider = pair.second.release();
    context.reply();

    devices_.push_back(
        std::make_unique<HidDevice>(executor_, name, context.paramHandles.transport));
    executor_.spawn(devices_.back()->run());
    executor_.spawn(finish(std::move(told)));
    co_return;
  }

private:
  // The `enumerated` every bus bind owes. Nothing is published yet.
  base::Task finish(std::unique_ptr<base::Channel> told) {
    base::rpc::Client transport(executor_, told->handle(), rpc::DeviceManager::kInterfaceId);
    rpc::DeviceManager::Client manager(transport);
    transport.start();
    co_await manager.enumeratedRequest().send();
    transport.stop();
    managers_.push_back(std::move(told));
  }

  base::Executor &executor_;
  Callers callers_;
  std::vector<std::unique_ptr<HidDevice>> devices_;
  std::vector<base::Channel> channels_;
  std::vector<std::unique_ptr<base::Channel>> managers_;
  std::vector<std::unique_ptr<rpc::DeviceProvider::Server>> providers_;
};

class Provider : public rpc::Provider::Service {
public:
  Provider(base::Executor &executor, I2cHid &driver) : executor_(executor), driver_(driver) {}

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
  desktop::rpc::Provider::Server server(executor, provider, answering);
  server.start();
  executor.run();
  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
