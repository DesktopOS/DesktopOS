/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The system management controller of a Mac
 *   Desktop Drivers
 **********************************************************/
#include "controller.h"

#include <algorithm>
#include <base/log.h>
#include <base/process.h>
#include <base/system/time.h>
#include <base/timer.h>
#include <chrono>
#include <string_view>

namespace desktop::apple_smc {
namespace {
// Its own endpoint, whose messages are a command, an identifier the answer repeats, how many bytes
// the command moves and the key it is for. The bytes are in the coprocessor's memory, except that
// the answer to a read holds a value of up to four itself.
constexpr uint32_t kEndpoint = 32;
constexpr uint8_t kReadKey = 0x10;
constexpr uint8_t kWriteKey = 0x11;
constexpr uint8_t kDescribeKey = 0x13;
constexpr uint8_t kWhereMemoryIs = 0x17;
constexpr uint8_t kNotification = 0x18;
constexpr unsigned kIdentifierShift = 12;
constexpr uint64_t kIdentifierMask = 0xf;
constexpr unsigned kSizeShift = 16;
constexpr unsigned kKeyShift = 32;

// How long it may take to answer.
constexpr std::chrono::seconds kPatience{1};

// How long the machine is given to turn off once the SMC has answered that it will, which it does
// first.
constexpr std::chrono::seconds kTurningOff{10};

// The largest value there is any use for, and how many of the words in memory that is.
constexpr size_t kLargest = 32;
constexpr size_t kWords = kLargest / sizeof(uint32_t);

// The keys that are written. One says what the machine is about to do: that it will turn off, or to
// do so now. Another has the SMC send notices. The others are pins of the SMC's own, and what is
// written to one makes it an output that is on.
constexpr uint32_t kMachineState = letters("MBSE");
constexpr uint32_t kWillTurnOff = letters("offw");
constexpr uint32_t kTurnOff = letters("off1");
constexpr uint32_t kNotices = letters("NTAP");
constexpr uint32_t kPinOn = (1u << 24) | 1;

// The pins that may be turned on, by number.
constexpr struct {
  uint16_t pin;
  uint32_t key;
  const char *what;
} kSwitches[] = {
    {0x06, letters("gP06"), "the HDMI converter"},
    {0x0d, letters("gP0d"), "the wireless card"},
    {0x17, letters("gP17"), "the HDMI port"},
};

// Its clock, which nothing sets.
constexpr uint32_t kClock = letters("CLKM");

// The nodes under its own: one names the power chip's values, by the names below. They are the
// stage the last start reached, whether the machine is to stay off, and how many starts failed or
// panicked. One names what to add to the clock for the time, and one has a node for each sensor.
constexpr char kRestarter[] = "dt:apple,smc-reboot";
constexpr char kStage[] = "boot_stage";
constexpr char kStayOff[] = "shutdown_flag";
constexpr char kFailedStarts[] = "boot_error_count";
constexpr char kPanics[] = "panic_count";
constexpr char kTimekeeper[] = "dt:apple,smc-rtc";
constexpr char kClockOffset[] = "rtc_offset";
constexpr char kMeter[] = "dt:apple,smc-hwmon";

// A time before this is one nothing has set.
constexpr uint64_t kSet = 1'577'836'800'000'000'000; // 2020-01-01

// A property that is text, which ends in a zero in the devicetree.
base::Async<std::string> text(rpc::DevicetreeNode::Client &node, const char *name) {
  auto request = node.propertyRequest();
  request.setName(name);
  auto answer = co_await request.send();
  if (!answer.ok() || !answer.results().getPresent()) {
    co_return std::string();
  }
  auto bytes = answer.results().getValue();
  std::string value(reinterpret_cast<const char *>(bytes.begin()), bytes.size());
  co_return value.substr(0, value.find('\0'));
}
} // namespace

Controller::Controller(base::Executor &executor, std::string name, base::Channel transport)
    : executor_(executor), name_(std::move(name)), lock_(executor), timer_(base::Timer::create()),
      transport_(executor, std::move(transport), rpc::DevicetreeNode::kInterfaceId),
      node_(transport_) {
  transport_.start();
}

base::Async<bool> Controller::start(rpc::DeviceManager::Client &manager, uint64_t memoryAddress,
                                    const char *&reason) {
  memory_ = co_await drivers::window(manager, 1);
  memoryAddress_ = memoryAddress;
  auto mailbox = co_await drivers::companion(node_, manager, "mboxes");
  if (!memory_.base() || !mailbox) {
    reason = "its registers are not all there";
    co_return false;
  }
  auto powered = co_await node_.powerOnRequest().send();
  if (!powered.ok()) {
    reason = "it has no power";
    co_return false;
  }

  // It logs to memory of its own, so it is given none.
  rtkit::Host host;
  host.allocate = [](size_t) { return std::nullopt; };
  host.find = [this](uint64_t address, size_t size) { return find(address, size); };
  host.log = [this](const std::string &line) {
    base::logDebug("%s: %s", name_.c_str(), line.c_str());
  };
  coprocessor_ =
      std::make_unique<rtkit::Coprocessor>(executor_, name_, std::move(*mailbox), std::move(host));
  if (!co_await coprocessor_->start()) {
    reason = coprocessor_->failure().c_str();
    co_return false;
  }
  if (!coprocessor_->open(kEndpoint, [this](uint64_t message) { take(message); })) {
    reason = "it has no endpoint for keys";
    co_return false;
  }

  std::optional<uint64_t> where;
  {
    auto held = co_await lock_.lock();
    where = co_await ask(kWhereMemoryIs, 0, 0);
  }
  auto *values = where ? find(*where, kLargest) : nullptr;
  if (!values || (*where % sizeof(uint32_t))) {
    reason = "it did not say where its memory is";
    co_return false;
  }
  values_ = reinterpret_cast<volatile uint32_t *>(values);

  restarter_ = co_await part(kRestarter);
  if (restarter_) {
    (void)co_await forgetFailures();
  }
  (void)co_await setClock();
  (void)co_await findSensors();
  if (!co_await write(kNotices, 1, 1)) {
    base::logWarning("%s will not say when a button, the lid or the charger changes.",
                     name_.c_str());
  }
  co_return true;
}

base::Async<bool> Controller::turnOff() {
  if (!co_await write(kMachineState, kWillTurnOff, sizeof(kWillTurnOff))) {
    co_return false;
  }
  (void)co_await setChip(kStage, 0);
  (void)co_await setChip(kStayOff, 1);
  if (!co_await write(kMachineState, kTurnOff, sizeof(kTurnOff))) {
    co_return false;
  }
  auto timer = base::Timer::create();
  timer.setAfter(kTurningOff);
  (void)co_await base::Awaitable(executor_, timer.handle());
  base::logError("%s did not turn the machine off.", name_.c_str());
  co_return false;
}

base::Async<bool> Controller::expectRestart() {
  auto stage = co_await setChip(kStage, 0);
  co_return co_await setChip(kStayOff, 0) && stage;
}

base::Async<std::optional<Value>> Controller::read(uint32_t key) {
  auto held = co_await lock_.lock();
  auto known = shapes_.find(key);
  if (known == shapes_.end()) {
    auto answer = co_await ask(kDescribeKey, key, 0);
    if (!answer) {
      co_return std::nullopt;
    }
    // The size of its value, then four letters for its type.
    Shape shape;
    if (!(*answer & 0xff)) {
      auto first = values_[0];
      auto second = values_[1];
      shape.size = static_cast<uint8_t>(first);
      shape.type = __builtin_bswap32((first >> 8) | (second << 24));
    }
    known = shapes_.emplace(key, shape).first;
  }
  auto shape = known->second;
  if (!shape.size || (shape.size > kLargest)) {
    co_return std::nullopt;
  }

  auto answer = co_await ask(kReadKey, key, shape.size);
  if (!answer || (*answer & 0xff)) {
    co_return std::nullopt;
  }
  auto size = std::min<size_t>(shape.size, (*answer >> kSizeShift) & 0xffff);
  uint32_t words[kWords] = {static_cast<uint32_t>(*answer >> kKeyShift)};
  if (size > sizeof(words[0])) {
    for (size_t index = 0; index * sizeof(words[0]) < size; ++index) {
      words[index] = values_[index];
    }
  }
  Value value{shape.type, std::vector<uint8_t>(size)};
  std::copy_n(reinterpret_cast<const uint8_t *>(words), size, value.bytes.begin());
  co_return value;
}

base::Async<std::optional<int64_t>> Controller::number(uint32_t key) {
  auto value = co_await read(key);
  co_return value ? whole(*value) : std::nullopt;
}

base::Async<Controller::Children> Controller::children(rpc::DevicetreeNode::Client &of) {
  Children found;
  auto answer = co_await of.childrenRequest().send();
  if (answer.ok()) {
    for (auto each : answer.results().getChildren()) {
      std::vector<std::string> identifiers;
      for (auto identifier : each.getIdentifiers()) {
        identifiers.emplace_back(identifier.cStr());
      }
      found.emplace_back(each.getName().cStr(), std::move(identifiers));
    }
  }
  co_return found;
}

base::Async<std::unique_ptr<Controller::Node>> Controller::child(rpc::DevicetreeNode::Client &of,
                                                                 std::string path) {
  auto request = of.childRequest();
  request.setName(path.c_str());
  auto opened = co_await request.send();
  co_return opened.ok() ? std::make_unique<Node>(executor_, opened.handles.node.take()) : nullptr;
}

// The node under its own that `identifier` matches, or null.
base::Async<std::unique_ptr<Controller::Node>> Controller::part(const char *identifier) {
  for (auto &[path, identifiers] : co_await children(node_)) {
    if (std::ranges::contains(identifiers, identifier)) {
      co_return co_await child(node_, path);
    }
  }
  co_return nullptr;
}

// The firmware counts starts that fail, and enough of them have it start its recovery system in
// place of this one.
base::Async<bool> Controller::forgetFailures() {
  auto failed = co_await chip(kFailedStarts);
  auto panicked = co_await chip(kPanics);
  if (failed || panicked) {
    base::logWarning("%s: the firmware counted %u failed start(s) and %u panic(s).", name_.c_str(),
                     static_cast<unsigned>(failed), static_cast<unsigned>(panicked));
  }
  auto cleared = !failed || co_await setChip(kFailedStarts, 0);
  co_return (!panicked || co_await setChip(kPanics, 0)) && cleared;
}

// Each has a node of its own, named for what it measures, which says what to call it and its key.
base::Async<bool> Controller::findSensors() {
  auto meter = co_await part(kMeter);
  if (!meter) {
    co_return false;
  }
  constexpr std::pair<std::string_view, Sensor::Kind> kKinds[] = {
      {"temperature-", Sensor::Kind::kTemperature},
      {"fan-", Sensor::Kind::kFan},
      {"power-", Sensor::Kind::kPower},
  };
  for (auto &[path, identifiers] : co_await children(meter->client)) {
    auto name = std::string_view(path).substr(path.rfind('/') + 1);
    auto kind = std::ranges::find_if(
        kKinds, [&](const auto &each) { return name.starts_with(each.first); });
    if (kind == std::end(kKinds)) {
      continue;
    }
    auto node = co_await child(meter->client, path);
    if (!node) {
      continue;
    }
    Sensor sensor{kind->second, co_await text(node->client, "label"),
                  letters(co_await text(node->client, "apple,key-id")).value_or(0),
                  letters(co_await text(node->client, "apple,fan-maximum")).value_or(0)};
    if (sensor.key && !sensor.name.empty() && co_await read(sensor.key)) {
      sensors_.push_back(std::move(sensor));
    }
  }
  co_return !sensors_.empty();
}

// Has the system's clock start from the machine's, which runs while it is off. The time is the
// SMC's clock and an offset the power chip keeps, which macOS sets.
base::Async<bool> Controller::setClock() {
  uint64_t now = 0;
  if ((base::clockGet(Clock::kRealtime, &now) != SystemCallError::kSuccess) || (now >= kSet)) {
    co_return true;
  }
  auto keeper = co_await part(kTimekeeper);
  if (!keeper) {
    co_return false;
  }
  auto request = keeper->client.chipValueRequest();
  request.setName(kClockOffset);
  auto offset = co_await request.send();
  auto clock = co_await number(kClock);
  if (!offset.ok() || !clock) {
    base::logWarning("%s does not say what time it is.", name_.c_str());
    co_return false;
  }
  auto time = timeFrom(static_cast<uint64_t>(*clock), offset.results().getValue());
  auto status =
      (time < kSet) ? SystemCallError::kInvalid : base::clockSet(base::systemHandle(), time);
  if (status == SystemCallError::kSuccess) {
    base::logInfo("Set the clock from %s.", name_.c_str());
  } else {
    base::logWarning("The clock could not be set from %s (%ld).", name_.c_str(),
                     static_cast<long>(status));
  }
  co_return status == SystemCallError::kSuccess;
}

// A value of the power chip's, or zero if it cannot be read.
base::Async<uint64_t> Controller::chip(const char *which) {
  auto request = restarter_->client.chipValueRequest();
  request.setName(which);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    base::logError("%s: the power chip's %s could not be read (%ld).", name_.c_str(), which,
                   static_cast<long>(answer.status()));
    co_return 0;
  }
  co_return answer.results().getValue();
}

base::Async<bool> Controller::setChip(const char *which, uint8_t value) {
  if (!restarter_) {
    co_return false;
  }
  auto request = restarter_->client.setChipValueRequest();
  request.setName(which);
  request.setValue(value);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    base::logError("%s: the power chip's %s could not be set (%ld).", name_.c_str(), which,
                   static_cast<long>(answer.status()));
  }
  co_return answer.ok();
}

volatile uint8_t *Controller::find(uint64_t address, size_t size) const {
  if ((address < memoryAddress_) || (address - memoryAddress_ > memory_.size()) ||
      (size > memory_.size() - (address - memoryAddress_))) {
    return nullptr;
  }
  return memory_.base() + (address - memoryAddress_);
}

// An answer to a command that is no longer waited for is dropped. The one that is an address has
// nothing else in it, and comes before there are notices.
void Controller::take(uint64_t message) {
  if (wantsAddress_) {
    answered(message);
  } else if ((message & 0xff) == kNotification) {
    auto notice = noticeIn(message);
    base::logDebug("%s: notice %#llx.", name_.c_str(), static_cast<unsigned long long>(message));
    if (told_ && (notice != Notice::kOther)) {
      told_(notice);
    }
  } else if (((message >> kIdentifierShift) & kIdentifierMask) == identifier_) {
    answered(message);
  }
}

void Controller::answered(uint64_t message) {
  if (asking_ && !answer_) {
    answer_ = message;
    timer_.setAfter(std::chrono::nanoseconds(0));
  }
}

// Sends a command and waits for its answer. The caller holds the lock.
base::Async<std::optional<uint64_t>> Controller::ask(uint8_t command, uint32_t key, uint16_t size) {
  answer_.reset();
  identifier_ = (identifier_ + 1) & kIdentifierMask;
  wantsAddress_ = command == kWhereMemoryIs;
  asking_ = true;
  timer_.setAfter(kPatience);
  coprocessor_->send(kEndpoint, command | (identifier_ << kIdentifierShift) |
                                    (uint64_t{size} << kSizeShift) | (uint64_t{key} << kKeyShift));
  (void)co_await base::Awaitable(executor_, timer_.handle());
  asking_ = false;
  wantsAddress_ = false;
  co_return answer_;
}

base::Async<SystemCallError> Controller::turnOn(uint16_t pin) {
  for (const auto &each : kSwitches) {
    if (each.pin == pin) {
      if (!co_await write(each.key, kPinOn, sizeof(kPinOn))) {
        co_return SystemCallError::kNotReady;
      }
      base::logInfo("Turned on %s.", each.what);
      co_return SystemCallError::kSuccess;
    }
  }
  co_return SystemCallError::kAccessDenied;
}

// Writes one of the keys above.
base::Async<bool> Controller::write(uint32_t key, uint32_t value, uint8_t size) {
  auto held = co_await lock_.lock();
  values_[0] = value;
  auto answer = co_await ask(kWriteKey, key, size);
  if (!answer) {
    base::logError("%s did not answer.", name_.c_str());
    co_return false;
  }
  if (auto error = *answer & 0xff) {
    base::logError("%s refused to set %c%c%c%c: %#llx.", name_.c_str(),
                   static_cast<char>(key >> 24), static_cast<char>(key >> 16),
                   static_cast<char>(key >> 8), static_cast<char>(key),
                   static_cast<unsigned long long>(error));
    co_return false;
  }
  co_return true;
}
} // namespace desktop::apple_smc
