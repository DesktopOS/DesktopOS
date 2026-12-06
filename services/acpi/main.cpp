/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   ACPI service
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <acpi.capnp.h>
#include <acpi.rpc.h>
#include <atomic>
#include <base/channel.h>
#include <base/delivery.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/interrupt.h>
#include <base/ioport.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/system.h>
#include <base/vmar.h>
#include <coroutine>
#include <cstring>
#include <device.capnp.h>
#include <device.rpc.h>
#include <memory>
#include <pthread.h>
#include <sensors.capnp.h>
#include <sensors.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr size_t kPageSize = 4096;

// Runs work on the ACPI thread and resumes the caller on the executor when it finishes. The work's
// state is in the caller's frame, which stays suspended while the work runs.
class OnAcpiThread {
public:
  OnAcpiThread(desktop::base::Executor &executor, void (*run)(void *), void *state)
      : done_(executor), run_(run), state_(state) {}

  bool await_ready() const { return false; }

  bool await_suspend(std::coroutine_handle<> handle) {
    desktop::acpi::submitCall(done_.sender(), run_, state_);
    return done_.await_suspend(handle);
  }

  void await_resume() { (void)done_.await_resume(); }

private:
  desktop::base::Delivery<bool> done_;
  void (*run_)(void *);
  void *state_;
};

// Limits on what evaluate returns. The firmware chooses the lengths and a message must fit in a
// channel, so a larger value is refused rather than truncated, since a partial buffer read as
// complete is worse than an error.
constexpr size_t kMaxBuffer = 0x10000;
constexpr size_t kMaxElements = 512;
constexpr unsigned kMaxDepth = 8;

// Encodes one ACPI_OBJECT into the message, recursively. False if it is too large or too deeply
// nested, which fails the whole call.
bool encodeValue(const ACPI_OBJECT &object, ::Value::Builder value, unsigned depth) {
  switch (object.Type) {
  case ACPI_TYPE_INTEGER:
    value.setInteger(object.Integer.Value);
    return true;

  case ACPI_TYPE_STRING:
    if (object.String.Length > kMaxBuffer) {
      return false;
    }

    value.setString(capnp::Text::Reader(object.String.Pointer, object.String.Length));
    return true;

  case ACPI_TYPE_BUFFER:
    if (object.Buffer.Length > kMaxBuffer) {
      return false;
    }

    value.setBuffer(capnp::Data::Reader(object.Buffer.Pointer, object.Buffer.Length));
    return true;

  case ACPI_TYPE_PACKAGE: {
    if ((depth >= kMaxDepth) || (object.Package.Count > kMaxElements)) {
      return false;
    }

    auto elements = value.initPackage(object.Package.Count);
    for (UINT32 i = 0; i < object.Package.Count; ++i) {
      if (!encodeValue(object.Package.Elements[i], elements[i], depth + 1)) {
        return false;
      }
    }

    return true;
  }

  default:
    // A reference, processor or power resource: something that names an object rather than holding
    // a value. Reported by type, so one unusual element does not fail its whole package.
    value.setOther(object.Type);
    return true;
  }
}

// Logs an ACPICA failure. ACPICA's message strings are compiled in here, unlike in the kernel,
// where ACPI_NO_ERROR_MESSAGES removes them.
bool failed(const char *what, ACPI_STATUS status) {
  if (ACPI_SUCCESS(status)) {
    return false;
  }

  desktop::base::logError("%s: %s", what, AcpiFormatException(status));
  return true;
}

// The event count and the most recent event. Written by the interrupt thread inside ACPICA's
// dispatch and read by the executor, so both are atomic; the pair is not, so the event is stored
// before the count and the count is read first.
std::atomic<uint64_t> EventCount;
std::atomic<::Event> LastEvent{::Event::NONE};

// How many times the machine has woken from a suspend. Only the ACPI thread uses it: counted there
// as the suspend returns, and read there by `lid`, so a reading taken after the wake carries it.
uint64_t Wakes = 0;

// How to wake each coroutine waiting in watch().
std::vector<desktop::base::Delivery<bool>::Sender> Watchers;
pthread_mutex_t WatcherLock = PTHREAD_MUTEX_INITIALIZER;

// Wakes everything parked in watch(). Called from the interrupt thread.
void reportEventToWatchers() {
  pthread_mutex_lock(&WatcherLock);
  auto waiting = std::move(Watchers);
  Watchers.clear();
  pthread_mutex_unlock(&WatcherLock);

  for (auto &watcher : waiting) {
    watcher(true);
  }
}

// Waits until the event count passes what the caller has already seen.
class UntilEvent {
public:
  UntilEvent(desktop::base::Executor &executor, uint64_t seen) : woken_(executor), seen_(seen) {}

  bool await_ready() const { return EventCount.load(std::memory_order_acquire) > seen_; }

  bool await_suspend(std::coroutine_handle<> handle) {
    pthread_mutex_lock(&WatcherLock);

    // Checked again under the lock: an event between await_ready and here would otherwise leave a
    // coroutine waiting for a wake that already happened.
    if (EventCount.load(std::memory_order_acquire) > seen_) {
      pthread_mutex_unlock(&WatcherLock);

      return false;
    }

    Watchers.push_back(woken_.sender());
    pthread_mutex_unlock(&WatcherLock);

    return woken_.await_suspend(handle);
  }

  void await_resume() { (void)woken_.await_resume(); }

private:
  desktop::base::Delivery<bool> woken_;
  uint64_t seen_;
};

// Tells the kernel the machine is about to stop through the firmware, so it stops its hardware
// watchdog, which could otherwise reset a machine that powered off. See kernel/watchdog.md.
void stopping() {
  auto error = desktop::base::systemPower(desktop::base::systemHandle(),
                                          desktop::SystemPowerAction::kStopping);
  if (error != desktop::SystemCallError::kSuccess) {
    desktop::base::logWarning("Telling the kernel the machine is stopping failed with %ld.",
                              static_cast<long>(error));
  }
}

// Firmware operations callers can request. One instance per caller.
// A PCI function's description, for Acpi.pciFunction and PciHostBridge.function.
struct PciQuery {
  desktop::acpi::PciFunction function;
  uint8_t pin = 0;
  desktop::acpi::PciDescription description;
};

void runPciQuery(void *state) {
  auto &work = *static_cast<PciQuery *>(state);
  work.description = desktop::acpi::describePciFunction(work.function, work.pin);
}

template <typename Results> void answerPciQuery(const PciQuery &work, Results results) {
  results.setPath(work.description.path.c_str());
  results.setRouted(work.description.routed);
  results.setInterrupt(work.description.interrupt);
  results.setLevel((work.description.flags & desktop::acpi::kInterruptLevel) != 0);
  results.setActiveLow((work.description.flags & desktop::acpi::kInterruptActiveLow) != 0);
  results.setLink(work.description.link.c_str());
}

// A host bridge's channel, answering for the functions in its segment only.
class HostBridge : public desktop::rpc::PciHostBridge::Service {
public:
  HostBridge(desktop::base::Executor &executor, uint16_t segment)
      : executor_(executor), segment_(segment) {}

  desktop::base::rpc::Handled function(FunctionContext context) override {
    PciQuery work = {
        .function = {.segment = segment_, .requester = context.params().getRequester()},
        .pin = context.params().getPin()};
    co_await OnAcpiThread(executor_, runPciQuery, &work);
    answerPciQuery(work, context.results());
    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  uint16_t segment_;
};

class Firmware : public desktop::rpc::Acpi::Service {
public:
  explicit Firmware(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::rpc::Handled evaluate(EvaluateContext context) override {
    Evaluation work = {.path = context.params().getPath().cStr()};

    co_await OnAcpiThread(executor_, runEvaluate, &work);

    if (ACPI_FAILURE(work.status)) {
      desktop::base::logDebug("%s does not evaluate: %s", work.path.c_str(),
                              AcpiFormatException(work.status));
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    // Encoded here rather than on the evaluating thread, since the message belongs to this
    // executor, and ACPICA's buffer is plain memory that outlives the call.
    auto encoded = encodeValue(*static_cast<const ACPI_OBJECT *>(work.answer.Pointer),
                               context.results().getResult(), 0);
    ACPI_FREE(work.answer.Pointer);

    if (!encoded) {
      desktop::base::logDebug("%s returned a value too large to send.", work.path.c_str());
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled powerOff(PowerOffContext context) override {
    desktop::base::logInfo("Turning the machine off.");

    // Written before the machine stops, so a kept log ends with it.
    desktop::base::logSync();
    stopping();

    Sleep work = {.state = ACPI_STATE_S5};
    co_await OnAcpiThread(executor_, runSleep, &work);

    // Only reached on failure; a successful power-off does not return.
    desktop::base::logError("Power-off failed: %s", AcpiFormatException(work.status));
    co_return;
  }

  desktop::base::rpc::Handled reset(ResetContext context) override {
    desktop::base::logInfo("Restarting the machine.");

    // Written before the reset, so the next boot's copy of this one's log ends with it. See
    // kernel/boot.md#the-kept-log.
    desktop::base::logSync();
    stopping();

    Sleep work = {.state = 0};
    co_await OnAcpiThread(executor_, runReset, &work);

    desktop::base::logError("Restart failed: %s", AcpiFormatException(work.status));
    co_return;
  }

  desktop::base::rpc::Handled suspend(SuspendContext context) override {
    // Not followed by logSync, unlike powerOff and reset: every device is suspended by now,
    // including the disk a kept log is on, so storing the line waits for the wake this call is
    // what brings. It is stored after waking.
    desktop::base::logInfo("Suspending the machine.");

    Suspend work;
    for (auto waker : context.params().getWakers()) {
      work.wakers.push_back({.segment = waker.getSegment(), .requester = waker.getRequester()});
    }
    for (auto line : context.params().getWakeLines()) {
      work.wakeLines.push_back(line);
    }
    co_await OnAcpiThread(executor_, runSuspend, &work);
    if (work.error != desktop::SystemCallError::kSuccess) {
      desktop::base::logError("Suspending failed with %ld.", static_cast<long>(work.error));
      context.fail(work.error);
      co_return;
    }

    LastEvent.store(::Event::RESUMED, std::memory_order_release);
    EventCount.fetch_add(1, std::memory_order_acq_rel);
    reportEventToWatchers();

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled sleepState(SleepStateContext context) override {
    desktop::acpi::SleepState state = {};
    co_await OnAcpiThread(executor_, runSleepState, &state);
    context.results().setOffered(state.offered);
    context.results().setIdle(state.idle);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled batteries(BatteriesContext context) override {
    Power work;
    co_await OnAcpiThread(executor_, runBatteries, &work);

    // Encoded here rather than on the reading thread, as in evaluate: the message belongs to this
    // executor.
    auto listed = context.results().initBatteries(static_cast<unsigned>(work.batteries.size()));
    for (unsigned index = 0; index < work.batteries.size(); ++index) {
      const auto &reading = work.batteries[index];
      auto entry = listed[index];

      entry.setPath(reading.path.c_str());
      entry.setInstalled(reading.installed);
      entry.setDischarging(reading.discharging);
      entry.setCharging(reading.charging);
      entry.setCritical(reading.critical);
      entry.setRemaining(reading.remaining);
      entry.setLastFull(reading.lastFull);
      entry.setDesignCapacity(reading.designCapacity);
      entry.setMilliwattHours(reading.milliwattHours);
      entry.setPercent(reading.percent);
      entry.setRate(reading.rate);
      entry.setSeconds(reading.seconds);
      entry.setVoltage(reading.voltage);
      entry.setCycles(reading.cycles);
      entry.setModel(reading.model.c_str());
      entry.setSerial(reading.serial.c_str());
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled acAdapter(AcAdapterContext context) override {
    Power work;
    co_await OnAcpiThread(executor_, runAcAdapter, &work);

    context.results().setPresent(work.acPresent);
    context.results().setOnline(work.acOnline);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled lid(LidContext context) override {
    Lid work;
    co_await OnAcpiThread(executor_, runLid, &work);

    context.results().setPresent(work.present);
    context.results().setOpen(work.open);
    context.results().setWakes(work.wakes);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled wirelessButton(WirelessButtonContext context) override {
    WirelessButton work;
    co_await OnAcpiThread(executor_, runWirelessButton, &work);

    context.results().setPresent(work.present);
    context.results().setPresses(work.presses);
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled i2cDevices(I2cDevicesContext context) override {
    Connections work = {.controller = context.params().getController().cStr()};
    co_await OnAcpiThread(executor_, runI2cDevices, &work);

    auto listed = context.results().initDevices(static_cast<unsigned>(work.devices.size()));
    for (unsigned index = 0; index < work.devices.size(); ++index) {
      const auto &device = work.devices[index];
      auto entry = listed[index];

      entry.setName(device.name.c_str());
      auto identifiers = entry.initIdentifiers(static_cast<unsigned>(device.identifiers.size()));
      for (unsigned i = 0; i < device.identifiers.size(); ++i) {
        identifiers.set(i, device.identifiers[i].c_str());
      }

      entry.setAddress(device.i2c.address);
      entry.setTenBitAddress(device.i2c.tenBit);
      entry.setSpeed(device.i2c.speed);

      auto interrupt = entry.initInterrupt();
      interrupt.setPresent(device.gpioInterrupt.present);
      if (device.gpioInterrupt.present) {
        interrupt.setController(device.gpioInterrupt.controller.c_str());
        interrupt.setPin(device.gpioInterrupt.pin);
        interrupt.setLevel((device.gpioInterrupt.flags & desktop::acpi::kInterruptLevel) != 0);
        interrupt.setActiveLow((device.gpioInterrupt.flags & desktop::acpi::kInterruptActiveLow) !=
                               0);
      }
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled pciFunction(PciFunctionContext context) override {
    auto function = context.params().getFunction();
    PciQuery work = {
        .function = {.segment = function.getSegment(), .requester = function.getRequester()},
        .pin = context.params().getPin()};
    co_await OnAcpiThread(executor_, runPciQuery, &work);
    answerPciQuery(work, context.results());
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled deviceSpecific(DeviceSpecificContext context) override {
    Evaluation work = {.path = context.params().getDevice().cStr()};
    if (!parseUuid(context.params().getUuid().cStr(), work.uuid)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    work.revision = context.params().getRevision();
    work.function = context.params().getFunction();
    co_await OnAcpiThread(executor_, runDeviceSpecific, &work);

    if (ACPI_FAILURE(work.status)) {
      desktop::base::logDebug("%s._DSM does not evaluate: %s", work.path.c_str(),
                              AcpiFormatException(work.status));
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    auto encoded = encodeValue(*static_cast<const ACPI_OBJECT *>(work.answer.Pointer),
                               context.results().getResult(), 0);
    ACPI_FREE(work.answer.Pointer);

    if (!encoded) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled table(TableContext context) override {
    Table work = {.signature = context.params().getSignature().cStr(),
                  .instance = context.params().getInstance()};
    if ((work.signature.size() != ACPI_NAMESEG_SIZE) || !work.instance) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    co_await OnAcpiThread(executor_, runTable, &work);
    if (work.bytes.empty()) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    auto size = work.bytes.size();
    auto rounded = (size + kPageSize - 1) & ~(kPageSize - 1);
    auto pages = desktop::base::PagesetRef::create(rounded);
    pages.alloc(0, rounded);
    {
      auto mapping = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, rounded);
      auto *at = reinterpret_cast<uint8_t *>(
          mapping.map(pages, rounded, desktop::MemoryPermissions::kReadWrite,
                      desktop::MemoryCache::kWriteBack, 0, mapping.start()));
      memcpy(at, work.bytes.data(), size);
    }
    context.handles.pages = std::move(pages);
    context.results().setSize(size);
    context.reply();
  }

  desktop::base::rpc::Handled variable(VariableContext context) override {
    uint8_t vendor[16];
    if (!parseUuid(context.params().getVendor().cStr(), vendor)) {
      context.fail(desktop::SystemCallError::kInvalid);
      co_return;
    }

    const auto *found =
        desktop::acpi::findFirmwareVariable(context.params().getName().cStr(), vendor);
    if (!found) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    context.results().setValue(capnp::Data::Reader(found->value.data(), found->value.size()));
    context.results().setAttributes(found->attributes);
    context.reply();
  }

  desktop::base::rpc::Handled watch(WatchContext context) override {
    co_await UntilEvent(executor_, context.params().getSeen());

    // The event before the count, reversing the interrupt thread's write order: reading the count
    // last could pick up a count for an event not yet read.
    auto event = LastEvent.load(std::memory_order_acquire);
    context.results().setCount(EventCount.load(std::memory_order_acquire));
    context.results().setEvent(event);
    context.reply();
    co_return;
  }

private:
  struct Evaluation {
    std::string path;

    // ACPICA allocates this and the caller frees it after reading. The firmware chooses the length,
    // so it cannot be a stack buffer.
    ACPI_BUFFER answer = {ACPI_ALLOCATE_BUFFER, nullptr};
    ACPI_STATUS status = AE_OK;

    // A _DSM's arguments, unused by evaluate.
    uint8_t uuid[16] = {};
    uint64_t revision = 0;
    uint64_t function = 0;
  };

  struct Table {
    std::string signature;
    uint32_t instance = 0;
    // A copy, so the table need not stay mapped for the executor.
    std::vector<uint8_t> bytes;
  };

  struct Connections {
    std::string controller;
    std::vector<desktop::acpi::Device> devices;
  };

  // The textual UUID in the byte order ToUUID gives: the first three groups little-endian, the last
  // two as written.
  static bool parseUuid(const char *text, uint8_t (&bytes)[16]) {
    // Where each byte's two digits start in "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx".
    static constexpr uint8_t kOffsets[16] = {6,  4,  2,  0,  11, 9,  16, 14,
                                             19, 21, 24, 26, 28, 30, 32, 34};
    if (strlen(text) != 36) {
      return false;
    }

    auto digit = [](char c) -> int {
      if ((c >= '0') && (c <= '9')) {
        return c - '0';
      }
      if ((c >= 'a') && (c <= 'f')) {
        return c - 'a' + 10;
      }
      if ((c >= 'A') && (c <= 'F')) {
        return c - 'A' + 10;
      }
      return -1;
    };

    for (unsigned i = 0; i < 16; ++i) {
      auto high = digit(text[kOffsets[i]]);
      auto low = digit(text[kOffsets[i] + 1]);
      if ((high < 0) || (low < 0)) {
        return false;
      }
      bytes[i] = static_cast<uint8_t>((high << 4) | low);
    }

    return (text[8] == '-') && (text[13] == '-') && (text[18] == '-') && (text[23] == '-');
  }

  struct Sleep {
    UINT8 state;
    ACPI_STATUS status = AE_OK;
  };

  struct Suspend {
    std::vector<desktop::acpi::PciFunction> wakers;
    std::vector<uint32_t> wakeLines;
    desktop::SystemCallError error = desktop::SystemCallError::kUnexpected;
  };

  struct Power {
    std::vector<desktop::acpi::BatteryReading> batteries;
    bool acPresent = false;
    bool acOnline = false;
  };

  struct Lid {
    bool present = false;
    bool open = false;
    uint64_t wakes = 0;
  };

  struct WirelessButton {
    bool present = false;
    uint64_t presses = 0;
  };

  // Everything below runs on the ACPI thread. None of it touches the executor or its state; results
  // are read after the submitting await resumes.
  static void runEvaluate(void *state) {
    auto &work = *static_cast<Evaluation *>(state);

    work.status =
        AcpiEvaluateObject(nullptr, ACPI_STRING(work.path.c_str()), nullptr, &work.answer);

    // An object that produced nothing (a method with no return value) succeeds with nothing to
    // return, which this call cannot express.
    if (ACPI_SUCCESS(work.status) && !work.answer.Pointer) {
      work.status = AE_NULL_OBJECT;
    }
  }

  static void runTable(void *state) {
    auto &work = *static_cast<Table *>(state);
    ACPI_TABLE_HEADER *found = nullptr;
    if (ACPI_FAILURE(AcpiGetTable(ACPI_STRING(work.signature.c_str()), work.instance, &found)) ||
        !found) {
      return;
    }
    auto *bytes = reinterpret_cast<const uint8_t *>(found);
    work.bytes.assign(bytes, bytes + found->Length);
    AcpiPutTable(found);
  }

  static void runI2cDevices(void *state) {
    auto &work = *static_cast<Connections *>(state);
    work.devices = desktop::acpi::i2cDevices(work.controller);
  }

  static void runDeviceSpecific(void *state) {
    auto &work = *static_cast<Evaluation *>(state);

    ACPI_OBJECT arguments[4] = {};
    arguments[0].Buffer.Type = ACPI_TYPE_BUFFER;
    arguments[0].Buffer.Length = sizeof(work.uuid);
    arguments[0].Buffer.Pointer = work.uuid;
    arguments[1].Integer.Type = ACPI_TYPE_INTEGER;
    arguments[1].Integer.Value = work.revision;
    arguments[2].Integer.Type = ACPI_TYPE_INTEGER;
    arguments[2].Integer.Value = work.function;
    arguments[3].Package.Type = ACPI_TYPE_PACKAGE;
    ACPI_OBJECT_LIST list = {.Count = 4, .Pointer = arguments};

    auto path = work.path + "._DSM";
    work.status = AcpiEvaluateObject(nullptr, ACPI_STRING(path.c_str()), &list, &work.answer);
    if (ACPI_SUCCESS(work.status) && !work.answer.Pointer) {
      work.status = AE_NULL_OBJECT;
    }
  }

  static void runSleep(void *state) {
    auto &work = *static_cast<Sleep *>(state);

    work.status = AcpiEnterSleepStatePrep(work.state);
    if (ACPI_FAILURE(work.status)) {
      return;
    }

    // Interrupts stay enabled, unlike in a kernel. A program cannot disable them, and there is no
    // benefit: the register write stops the machine.
    work.status = AcpiEnterSleepState(work.state);
  }

  static void runSuspend(void *state) {
    auto &work = *static_cast<Suspend *>(state);
    work.error = desktop::acpi::suspend(work.wakers, work.wakeLines);
    if (work.error == desktop::SystemCallError::kSuccess) {
      ++Wakes;
    }
  }

  static void runSleepState(void *state) {
    *static_cast<desktop::acpi::SleepState *>(state) = desktop::acpi::sleepState();
  }

  static void runReset(void *state) {
    auto &work = *static_cast<Sleep *>(state);
    work.status = AcpiReset();
  }

  static void runBatteries(void *state) {
    desktop::acpi::readBatteries(static_cast<Power *>(state)->batteries);
  }

  static void runAcAdapter(void *state) {
    auto &work = *static_cast<Power *>(state);
    work.acPresent = desktop::acpi::readAcAdapter(work.acOnline);
  }

  static void runLid(void *state) {
    auto &work = *static_cast<Lid *>(state);
    work.present = desktop::acpi::readLid(work.open);
    work.wakes = Wakes;
  }

  static void runWirelessButton(void *state) {
    auto &work = *static_cast<WirelessButton *>(state);
    work.present = desktop::acpi::readWirelessButton(work.presses);
  }

  desktop::base::Executor &executor_;
};

// The temperatures and fan speeds the firmware reports.
class BoardSensors : public desktop::rpc::Sensors::Service {
public:
  explicit BoardSensors(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::rpc::Handled read(ReadContext context) override {
    std::vector<desktop::acpi::SensorReading> work;
    co_await OnAcpiThread(executor_, run, &work);

    context.results().setDevice("System board");
    auto readings = context.results().initReadings(static_cast<unsigned>(work.size()));
    for (unsigned index = 0; index < work.size(); ++index) {
      const auto &from = work[index];
      auto into = readings[index];
      into.setName(from.name.c_str());
      into.setKind(from.fan ? ::SensorKind::FAN : ::SensorKind::TEMPERATURE);
      into.setValue(from.value);
      into.setHasHigh(from.high.has_value());
      into.setHigh(from.high.value_or(0));
      into.setHasCritical(from.critical.has_value());
      into.setCritical(from.critical.value_or(0));
    }

    context.reply();
    co_return;
  }

private:
  // On the ACPI thread.
  static void run(void *state) {
    *static_cast<std::vector<desktop::acpi::SensorReading> *>(state) = desktop::acpi::readSensors();
  }

  desktop::base::Executor &executor_;
};

// Callers reach the interfaces above through the DeviceRegistry, as for every bound device: Acpi by
// opening `firmware/0`, and Sensors by opening the name the service's `sensors` class was given.
// The service's own name belongs to the Device Manager, where it implements DriverProvider.
class Callers : public desktop::rpc::DeviceProvider::Service {
public:
  explicit Callers(desktop::base::Executor &executor) : executor_(executor), sensors_(executor) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto client = context.paramHandles.client.take();
    if (std::string_view(context.params().getClass().cStr()) == "sensors") {
      // Callers that have gone, with no call still being answered.
      std::erase_if(sensorServers_,
                    [](const auto &server) { return server->finished() && server->idle(); });
      sensorServers_.push_back(
          std::make_unique<desktop::rpc::Sensors::Server>(executor_, std::move(client), sensors_));
      sensorServers_.back()->start();
      context.reply();
      co_return;
    }

    auto firmware = std::make_unique<Firmware>(executor_);
    auto server =
        std::make_unique<desktop::rpc::Acpi::Server>(executor_, std::move(client), *firmware);
    server->start();

    held_.push_back({std::move(firmware), std::move(server)});
    context.reply();
    co_return;
  }

  // The firmware is not a device that loses state: Acpi.suspend, which the manager calls between
  // these two, is where the namespace's part of a suspend happens.
  desktop::base::rpc::Handled suspend(SuspendContext context) override {
    context.reply();
    co_return;
  }

  desktop::base::rpc::Handled resume(ResumeContext context) override {
    context.reply();
    co_return;
  }

private:
  struct Held {
    std::unique_ptr<Firmware> firmware;
    std::unique_ptr<desktop::rpc::Acpi::Server> server;
  };

  desktop::base::Executor &executor_;
  std::vector<Held> held_;

  BoardSensors sensors_;
  std::vector<std::unique_ptr<desktop::rpc::Sensors::Server>> sensorServers_;
};

// The service, bound to the firmware:acpi node the kernel publishes.
class AcpiBus : public desktop::rpc::DriverProvider::Service {
public:
  explicit AcpiBus(desktop::base::Executor &executor) : executor_(executor), callers_(executor) {}

  desktop::base::rpc::Handled bind(BindContext context) override {
    auto description = context.params().getDevice();
    desktop::base::Channel told = context.paramHandles.manager.take();

    // The mapping the manager created over the root pointer's page is closed unused. ACPICA maps
    // physical addresses through AcpiOsMapMemory and will map this page along with every other, so
    // only the register's address is needed. The handle is adopted so declining closes it.
    desktop::base::Pageset rootPointerPage{context.paramHandles.registers.release()};
    desktop::base::Pageset dma = context.paramHandles.dma.take();
    desktop::base::Channel transport = context.paramHandles.transport.take();

    auto rootPointer = description.getRegisterAddress();
    if (!rootPointer || !told.valid()) {
      desktop::base::logError("Declining the ACPI device: no root pointer, or no publisher.");
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    sci_ = context.paramHandles.interrupt.take();
    desktop::acpi::setRootPointer(rootPointer);

    // The firmware variables the PC's loader passed on, when it found any, are the second window.
    auto windows = description.getRegisters();
    if (windows.size() > 1) {
      desktop::acpi::readFirmwareVariables(windows[1].getAddress(), windows[1].getSize());
    }

    if (!start()) {
      context.fail(desktop::SystemCallError::kNotFound);
      co_return;
    }

    manager_ = std::make_unique<desktop::base::rpc::Client>(
        executor_, std::move(told), desktop::rpc::DeviceManager::kInterfaceId);
    devices_ = std::make_unique<desktop::rpc::DeviceManager::Client>(*manager_);
    manager_->start();
    node_ = description.getNode();

    // A bus has nothing to open but must still accept callers, since every bound device is
    // reachable by its manager-assigned name.
    auto pair = desktop::base::Channel::create();
    providerServer_ = std::make_unique<desktop::rpc::DeviceProvider::Server>(
        executor_, std::move(pair.first), callers_);
    providerServer_->start();
    context.handles.provider = std::move(pair.second);

    context.results().initPresents(1).set(0, "sensors");

    // Replied before enumerating, as every bus does: the manager is inside this bind call and
    // cannot accept published devices until it returns.
    context.reply();

    executor_.spawn(enumerate());
    co_return;
  }

private:
  // Brings ACPICA from the root pointer to a namespace with initialized objects.
  //
  // The order matches the kernel's. \_PIC(1) tells the firmware the APIC interrupt model is in use,
  // which is true only once the IO APICs are programmed; the kernel did that before user space
  // started, so this cannot be too early. The namespace walk must follow AcpiInitializeObjects,
  // since _STA has not run until then and an earlier walk would report devices the firmware says
  // are absent.
  bool start() {
    if (failed("ACPICA initialization failed", AcpiInitializeSubsystem()) ||
        failed("The ACPI tables cannot be read", AcpiInitializeTables(nullptr, 0, true)) ||
        failed("The ACPI tables cannot be loaded", AcpiLoadTables()) ||
        failed("ACPI cannot be enabled", AcpiEnableSubsystem(ACPI_FULL_INITIALIZATION))) {
      return false;
    }

    // Between the two, since an _INI method may access the embedded controller, and one running
    // before its region handler is installed reads nothing.
    desktop::acpi::installEmbeddedController();

    if (failed("The ACPI namespace cannot be initialized",
               AcpiInitializeObjects(ACPI_FULL_INITIALIZATION))) {
      return false;
    }

    ACPI_OBJECT argument = {};
    argument.Integer.Type = ACPI_TYPE_INTEGER;
    argument.Integer.Value = 1;
    ACPI_OBJECT_LIST arguments = {.Count = 1, .Pointer = &argument};

    // Absent on firmware with no interrupt model to select, which is not a failure.
    auto status = AcpiEvaluateObject(nullptr, ACPI_STRING("\\_PIC"), &arguments, nullptr);
    if ((status != AE_NOT_FOUND) && failed("Selecting the APIC interrupt model", status)) {
      return false;
    }

    desktop::acpi::runDeferredWork();
    return true;
  }

  desktop::base::Task enumerate() {
    size_t published = 0;

    for (const auto &device : desktop::acpi::namespaceDevices()) {
      // A device on an I2C bus has no registers of its own, only an address on its controller's
      // bus, so a driver needs a transport from that controller's driver. That driver publishes it,
      // after asking i2cDevices; see drivers/i2c.md.
      if (device.i2c.present) {
        continue;
      }

      auto request = devices_->publishRequest();
      request.setParent(node_);
      request.setName(capnp::Text::Reader(device.name.data(), device.name.size()));

      auto identifiers = request.initIdentifiers(static_cast<unsigned>(device.identifiers.size()));
      for (unsigned i = 0; i < device.identifiers.size(); ++i) {
        identifiers.set(
            i, capnp::Text::Reader(device.identifiers[i].data(), device.identifiers[i].size()));
      }

      auto registers = request.initRegisters(static_cast<unsigned>(device.registers.size()));
      for (unsigned i = 0; i < device.registers.size(); ++i) {
        registers[i].setAddress(device.registers[i].address);
        registers[i].setSize(device.registers[i].size);
        registers[i].setBusAddress(device.registers[i].address);
      }

      auto ports = request.initPorts(static_cast<unsigned>(device.ports.size()));
      for (unsigned i = 0; i < device.ports.size(); ++i) {
        ports[i].setBase(device.ports[i].base);
        ports[i].setCount(device.ports[i].count);
      }

      request.setInterruptNumber(device.interrupt.present ? device.interrupt.number : 0);
      request.setInterruptFlags(device.interrupt.flags);
      request.setPciSegment(device.pciSegment);
      request.setPciStartBus(device.pciStartBus);

      // Not a PCI function. The published bridge is where PCI begins; PciBus publishes what is
      // behind it and reports their requesters.
      request.setMessageRequester(0xffffffff);

      // A host bridge comes with the namespace's answers about its functions.
      if ((device.identifiers.front() == "acpi:PNP0A08") ||
          (device.identifiers.front() == "acpi:PNP0A03")) {
        auto pair = desktop::base::Channel::create();
        bridges_.push_back(std::make_unique<HostBridge>(executor_, device.pciSegment));
        bridgeServers_.push_back(std::make_unique<desktop::rpc::PciHostBridge::Server>(
            executor_, std::move(pair.first), *bridges_.back()));
        bridgeServers_.back()->start();
        request.handles.transport = std::move(pair.second);
      }

      auto response = co_await request.send();
      if (!response.ok()) {
        desktop::base::logError("Publishing %s failed with %ld.", device.name.c_str(),
                                static_cast<long>(response.status()));
        continue;
      }

      ++published;
    }

    desktop::base::logInfo("The ACPI namespace describes %llu device(s).",
                           static_cast<unsigned long long>(published));

    // The manager is waiting for this. It already passed the device that produced the entries
    // above, so until this call it cannot know whether more are coming; on QEMU, the PCI host
    // bridge every disk sits behind is one of them.
    auto finished = co_await devices_->enumeratedRequest().send();
    if (!finished.ok()) {
      desktop::base::logError("Reporting ACPI enumeration complete failed with %ld.",
                              static_cast<long>(finished.status()));
    }

    // Only now does the service become multithreaded. Everything above ran ACPICA on this thread;
    // from here firmware events arrive on another thread, and their queued work runs on two more.
    deliverEvents();
    co_return;
  }

  // General purpose events, through which firmware reports buttons, lids, thermal trips and device
  // arrivals. Enabled after the namespace walk, since a _PRW method maps events to devices, and
  // evaluating one before its device exists would use an incomplete namespace.
  void deliverEvents() {
    // Before the threads start, since _PRW runs AML, and before the events are enabled, since it
    // decides which are.
    desktop::acpi::setUpWakeEvents();

    // Before the threads start, since telling the firmware who sets the brightness runs AML.
    desktop::acpi::watchBrightnessKeys(reportBrightnessKey);
    desktop::acpi::watchLid(reportLidChange);
    desktop::acpi::watchWirelessButton(reportWirelessButton);
    desktop::acpi::watchHidEvents(reportHidPowerButton);
    desktop::acpi::declareProcessorCapabilities();
    desktop::acpi::setProcessorIdleStates();
    desktop::acpi::setProcessorPerformanceStates();

    desktop::acpi::startEventDelivery(sci_);

    // Only the handler, which evaluates nothing. Finding battery devices requires evaluating _STA,
    // and from here the executor thread may not run the interpreter, so the search happens on the
    // command thread at the first call that needs it. See services/acpi/acpi.md.
    desktop::acpi::setPowerChangeHandler(reportPowerChange);

    auto status = desktop::acpi::enableRuntimeEvents();
    if (ACPI_FAILURE(status)) {
      desktop::base::logError("Enabling ACPI events failed: %s", AcpiFormatException(status));

      return;
    }

    // Logged rather than consumed. Callers act on events through watch(); this shows that an event
    // reached ACPICA: the interrupt is delivered, the handler runs on its own thread without
    // deadlocking against the interpreter, and its queued work runs.
    //
    // At debug, since an Embedded Controller raises its event for every step of every transaction,
    // not only when it has something to report: each byte AML reads through it is several events.
    AcpiInstallGlobalEventHandler(reportEvent, nullptr);

    // The buttons, which some firmware declares as fixed events. Fixed events are not enabled by
    // AcpiUpdateAllGpes, and ACPICA disables one that arrives with no handler, so each is requested
    // by name.
    //
    // Firmware that describes its buttons as namespace devices (PNP0C0C and PNP0C0E) instead raises
    // a general purpose event and notifies them; those arrive through the handler above.
    static const Button kPower = {"power", ::Event::POWER_BUTTON};
    static const Button kSleep = {"sleep", ::Event::SLEEP_BUTTON};
    if (!(AcpiGbl_FADT.Flags & ACPI_FADT_POWER_BUTTON)) {
      enableButton(ACPI_EVENT_POWER_BUTTON, kPower);
    }
    if (!(AcpiGbl_FADT.Flags & ACPI_FADT_SLEEP_BUTTON)) {
      enableButton(ACPI_EVENT_SLEEP_BUTTON, kSleep);
    }
  }

  struct Button {
    const char *name;
    ::Event event;
  };

  void enableButton(UINT32 event, const Button &which) {
    auto status = AcpiInstallFixedEventHandler(event, reportButton, const_cast<Button *>(&which));
    if (status == AE_NOT_EXIST) {
      // The firmware does not provide this button as a fixed event, which is normal.
      return;
    }

    if (ACPI_FAILURE(status)) {
      desktop::base::logError("Installing the %s button handler failed: %s", which.name,
                              AcpiFormatException(status));

      return;
    }
  }

  // Runs on the interrupt thread inside ACPICA's dispatch. Reports the event as handled, since
  // otherwise ACPICA disables it as unclaimed.
  static UINT32 reportButton(void *context) {
    auto which = static_cast<const Button *>(context);
    desktop::base::logInfo("ACPI event: the %s button was pressed.", which->name);
    desktop::acpi::noteWakeRequest();

    // The event before the count, since a watcher reads the count first and would otherwise see an
    // event whose identity was not yet written.
    LastEvent.store(which->event, std::memory_order_release);
    EventCount.fetch_add(1, std::memory_order_acq_rel);
    reportEventToWatchers();

    return ACPI_INTERRUPT_HANDLED;
  }

  // Runs on a worker thread, since ACPICA queues notifications through AcpiOsExecute rather than
  // running them in the interrupt handler. Only reports that power state changed, not which
  // battery, since callers reread all of them.
  static void reportPowerChange() {
    LastEvent.store(::Event::BATTERY_CHANGED, std::memory_order_release);
    EventCount.fetch_add(1, std::memory_order_acq_rel);
    reportEventToWatchers();
  }

  // Runs on a worker thread, like reportPowerChange. Callers reread the lid with Acpi.lid.
  static void reportLidChange() {
    desktop::acpi::noteLidChange();
    LastEvent.store(::Event::LID_CHANGED, std::memory_order_release);
    EventCount.fetch_add(1, std::memory_order_acq_rel);
    reportEventToWatchers();
  }

  // Runs on a worker thread, like reportPowerChange.
  static void reportWirelessButton() {
    desktop::base::logInfo("ACPI event: the wireless button was pressed.");
    LastEvent.store(::Event::WIRELESS_BUTTON, std::memory_order_release);
    EventCount.fetch_add(1, std::memory_order_acq_rel);
    reportEventToWatchers();
  }

  // Runs on a worker thread, like reportPowerChange: the power button, as an Intel HID event device
  // reports it.
  static void reportHidPowerButton() {
    desktop::base::logInfo("ACPI event: the power button was pressed.");
    desktop::acpi::noteWakeRequest();
    LastEvent.store(::Event::POWER_BUTTON, std::memory_order_release);
    EventCount.fetch_add(1, std::memory_order_acq_rel);
    reportEventToWatchers();
  }

  // Runs on a worker thread, like reportPowerChange.
  static void reportBrightnessKey(bool up) {
    LastEvent.store(up ? ::Event::BRIGHTNESS_UP : ::Event::BRIGHTNESS_DOWN,
                    std::memory_order_release);
    EventCount.fetch_add(1, std::memory_order_acq_rel);
    reportEventToWatchers();
  }

  // Logs every fixed and general purpose event. ACPICA calls this after classifying an interrupt;
  // it is the only global event consumer.
  static void reportEvent(UINT32 type, ACPI_HANDLE, UINT32 number, void *) {
    desktop::acpi::countEvent(type == ACPI_EVENT_TYPE_GPE, number);
    desktop::base::logDebug("ACPI event: %s %u.",
                            type == ACPI_EVENT_TYPE_GPE ? "general purpose" : "fixed", number);
  }

  desktop::base::Executor &executor_;
  desktop::base::Interrupt sci_;
  std::unique_ptr<desktop::base::rpc::Client> manager_;
  std::unique_ptr<desktop::rpc::DeviceManager::Client> devices_;
  std::vector<std::unique_ptr<HostBridge>> bridges_;
  std::vector<std::unique_ptr<desktop::rpc::PciHostBridge::Server>> bridgeServers_;
  std::unique_ptr<desktop::rpc::DeviceProvider::Server> providerServer_;
  Callers callers_;
  uint32_t node_ = 0;
};

// Called by the Loader when the Device Manager opens the name this process declares.
class ProviderImplementation : public desktop::rpc::Provider::Service {
public:
  ProviderImplementation(desktop::base::Executor &executor, AcpiBus &service)
      : executor_(executor), service_(service) {}

  desktop::base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<desktop::rpc::DriverProvider::Server>(
        executor_, context.paramHandles.client.take(), service_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  desktop::base::Executor &executor_;
  AcpiBus &service_;
  std::vector<std::unique_ptr<desktop::rpc::DriverProvider::Server>> callers_;
};
} // namespace

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  // Grants the whole I/O port space.
  //
  // Not only the ranges this machine's devices decode, as a driver would request: AML reaches ports
  // through OperationRegions not known until the method containing them runs, and ACPICA has no
  // callback announcing which ports a method will access, so there is no narrower set to request in
  // advance. See drivers/README.md on the cost of holding this right.
  desktop::base::grantIoPorts(desktop::base::systemHandle(), 0, 0x10000);

  desktop::base::Executor executor;
  AcpiBus service(executor);
  ProviderImplementation answering(executor, service);
  desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
  server.start();
  executor.run();

  return 0;
}
