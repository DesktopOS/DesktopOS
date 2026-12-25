/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   ACPI service (internal)
 *   Desktop ACPI Service
 **********************************************************/
#pragma once
#include <base/delivery.h>
#include <base/interrupt.h>
#include <base/system/systemcall.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::sensors {
struct Reading;
}

namespace desktop::acpi {

// DeviceInterrupt::flags, defined here rather than included from <desktop/device_table.h>, since
// this service publishes devices and does not read the kernel's table.
inline constexpr uint32_t kInterruptLevel = 1u << 0;
inline constexpr uint32_t kInterruptActiveLow = 1u << 1;

// One namespace device, in the form DeviceManager.publish takes.
struct Device {
  struct Register {
    uint64_t address;
    uint64_t size;
  };

  struct Interrupt {
    uint32_t number;
    uint32_t flags;
    bool present;
  };

  struct Port {
    uint32_t base;
    uint32_t count;
  };

  // An I2cSerialBus connection. The device is reached through the controller at `controller`, an
  // absolute namespace path, rather than through registers of its own.
  struct I2c {
    std::string controller;
    uint16_t address;
    uint32_t speed;
    bool tenBit;
    bool present;
  };

  // A GpioInt connection: the device's interrupt is a pin of the GPIO controller at `controller`.
  // `flags` uses kInterruptLevel and kInterruptActiveLow.
  struct GpioInterrupt {
    std::string controller;
    uint16_t pin;
    uint32_t flags;
    bool present;
  };

  std::string name;
  std::vector<std::string> identifiers;
  std::vector<Register> registers;
  Interrupt interrupt = {};
  std::vector<Port> ports;
  I2c i2c = {};
  GpioInterrupt gpioInterrupt = {};
  uint16_t pciSegment = 0;
  uint8_t pciStartBus = 0;
};

// The address AcpiOsGetRootPointer returns. The Device Manager maps the page the kernel reported
// and passes it with the device, so the physical address is recorded here before ACPICA starts.
// Zero before then, which would be a bug: nothing binds this service on a machine with no root
// pointer.
void setRootPointer(uint64_t address);

// Describes one namespace object like namespaceDevices() does. `handle` is an ACPI_HANDLE, typed
// void * so callers need no ACPICA headers. An object without an identifier is returned without
// one, meaning it is not a device.
Device describeDevice(void *handle);

// Evaluates the integer `name` on a namespace object, such as _SEG; zero if it is absent or not an
// integer, which is the default ACPI gives _SEG, _BBN and _ADR.
uint64_t evaluateInteger(void *object, const char *name);

// One battery, decoded from _BIF or _BIX and _BST. The fields and units are documented in
// services/power/power.capnp, the form in which callers receive it.
struct BatteryReading {
  std::string path;
  std::string model;
  std::string serial;
  uint32_t remaining = 0;
  uint32_t lastFull = 0;
  uint32_t designCapacity = 0;
  uint32_t rate = 0;
  uint32_t seconds = 0;
  uint32_t voltage = 0;
  uint32_t cycles = 0;

  // 255 means the firmware did not report the last full charge, which is not an empty battery and
  // must not be drawn as one.
  uint8_t percent = 255;
  bool installed = false;
  bool milliwattHours = true;
  bool discharging = false;
  bool charging = false;
  bool critical = false;
};

// Sets the function called when a battery or AC adapter changes. `changed` runs on a worker thread,
// since ACPICA passes notifications to AcpiOsExecute rather than running them in the interrupt
// handler.
//
// Only records the handler; it does not find the devices, since that requires evaluating _STA, and
// after startEventDelivery the executor thread may not run the interpreter. The search happens
// inside the two readers below, which run on the command thread, at the first call, so a machine
// never asked about batteries evaluates none of it.
void setPowerChangeHandler(void (*changed)());

// Watches every display output with _BCM, and the video bus above it, for the ACPI video
// extension's brightness notifications, calling `pressed` on a worker thread for each brightness
// key, and tells each bus through _DOS that the system, not firmware, sets the brightness.
//
// Evaluates _DOS, so it must run while the executor thread still holds the interpreter, before
// startEventDelivery. QEMU's machines have no _BCM, so there it finds nothing.
void watchBrightnessKeys(void (*pressed)(bool up));

// Finds the first PNP0C0D lid and watches its state-change notifications. Runs AML during the
// search, so call before startEventDelivery. The callback runs on a worker thread.
void watchLid(void (*changed)());

// Watches every wireless button: a device, such as HP's HPQ6001, that notifies 0x80 when the key
// that turns the radios off and on is pressed. `pressed` runs on a worker thread. Finding them runs
// AML, so call before startEventDelivery.
void watchWirelessButton(void (*pressed)());

// On the command thread: whether there is a wireless button, and how many presses it has reported.
bool readWirelessButton(uint64_t &presses);

// Finds every Intel HID event device (INTC10F1 and the IDs before it) and calls `powerPressed` when
// one reports the power button pressed (notification 0xce), as such firmware does instead of a
// fixed event. `powerPressed` runs on a worker thread. Finding them runs AML, so call before
// startEventDelivery.
void watchHidEvents(void (*powerPressed)());

// Finds Dell's WMI device and calls `microphoneMute`, on a worker thread, when it reports the
// microphone mute key. The search is queued to a worker thread, since the XPS 13's _WDG sleeps for
// half a second, so call after startEventDelivery.
void watchDellKeys(void (*microphoneMute)());

// Reads _LID on the command thread. False with no lid or an unreadable state; open then means
// nothing, and callers retain their previous state.
bool readLid(bool &open);

// Declares to each processor's firmware, by _OSC or _PDC, the capabilities Linux declares, which
// decide what its _CST and _PSS return. Runs the interpreter, so the thread rule below applies; it
// runs before both.
void declareProcessorCapabilities();

// Reads every processor's _CST and gives the kernel the states it can use, through
// systemIdleStates. Runs the interpreter, so it must run while the executor thread still holds it,
// before startEventDelivery. QEMU's machines have no _CST, so there it gives none.
void setProcessorIdleStates();

// Reads every processor's _PCT, _PSS and _PPC and gives the kernel the states, through
// systemPerformanceStates, then watches each processor for _PPC changing (notification 0x80) and
// applies the new limit from the worker thread the notification arrives on. Same thread rule as
// above.
void setProcessorPerformanceStates();

// Current battery readings, and whether the machine is on mains power. Both run the interpreter, so
// both must run on the command thread, never the executor.
//
// readAcAdapter returns false with no adapter device or when _PSR fails to evaluate; neither means
// the machine is on battery.
void readBatteries(std::vector<BatteryReading> &into);
bool readAcAdapter(bool &online);

// Every temperature and fan speed the firmware reports, found on the first call. Runs the
// interpreter, so it must run on the command thread once events are being delivered.
std::vector<sensors::Reading> readSensors();

// Finds the Embedded Controller and installs the handler for the regions AML uses to reach it.
//
// Must run after AcpiEnableSubsystem and before AcpiInitializeObjects, since an _INI method may
// access the controller. The QEMU machines have no controller. See acpi.md.
void installEmbeddedController();

// Every namespace device with an identifier. Must run after AcpiInitializeObjects, since _STA has
// not run until then and an earlier walk would report devices the firmware says are absent.
std::vector<Device> namespaceDevices();

// The devices whose I2cSerialBus connection names the controller at `controller`, an absolute path
// as describeDevice gives one. Runs the interpreter, so it must run on the command thread once
// event delivery has started.
std::vector<Device> i2cDevices(const std::string &controller);

struct ConfigurationWindow {
  uint64_t address = 0;
  uint64_t size = 0;

  explicit operator bool() const { return size != 0; }
};

// A PCI bus's physical configuration space address from the MCFG, and how much of the window
// remains from that bus onward. Empty if no window covers the segment and bus, meaning AML named
// configuration space this machine does not map.
//
// Read on first call, so the tables must be loaded first.
ConfigurationWindow configurationWindow(uint16_t segment, uint8_t bus);

// Applies the MADT's interrupt source overrides to an ISA interrupt number, as IRQ resource
// descriptors carry. `number` and `flags` are updated where the firmware remapped the line or
// changed its polarity or trigger mode, and left unchanged otherwise.
//
// Read on first call, so the tables must be loaded first.
void interruptOverride(uint32_t source, uint32_t &number, uint32_t &flags);

// AcpiOsExecute's queue and its drain.
//
// ACPICA queues global event and notify work expecting it to run later, not inside the call, where
// the caller holds the interpreter the callback needs. So nothing runs where it is queued.
void queueDeferred(void (*function)(void *), void *context);

// Runs queued work on this thread. Used during bring-up, while the service is single-threaded.
void runDeferredWork();

// AcpiOsWaitEventsComplete. Runs the queue inline before the workers exist; afterward, waits until
// the queue is empty and nothing is in flight.
void waitForDeferredWork();

// Records ACPICA's system control interrupt handler and line, kept until a thread exists to deliver
// to it.
void recordInterruptHandler(uint32_t number, uint32_t (*handler)(void *), void *context);
bool forgetInterruptHandler(uint32_t (*handler)(void *));

// Runs `run(state)` on the ACPI thread, then delivers through `done`.
//
// This keeps the interpreter off the executor. An RPC handler awaits the delivery, so the call runs
// on a thread that may block and the reply is written on the executor like every other reply.
void submitCall(base::Delivery<bool>::Sender done, void (*run)(void *), void *state);

// Counts an event ACPICA dispatched, a general purpose one by number or a fixed one by
// ACPI_EVENT_*, for the interrupt thread's storm report. Called from the global event handler,
// which runs on the interrupt thread.
void countEvent(bool general, uint32_t number);

// How many interrupts the interrupt thread has handled, acknowledged and counted since the service
// started.
uint64_t servedInterrupts();

// Starts the command thread, the worker threads and, if ACPICA requested an interrupt, the thread
// that waits on it. Called once the service is idle, ending single-threaded bring-up.
void startEventDelivery(base::Interrupt &line);

// A PCI function by host bridge segment and requester ID (bus, device, function), as acpi.capnp's
// PciAddress.
struct PciFunction {
  uint16_t segment;
  uint16_t requester;
};

// A PCI function as the namespace describes it; see pci.cpp.
struct PciDescription {
  // The absolute path of the function's own node, empty where the namespace does not describe it.
  std::string path;

  // Whether the pin asked about reaches an interrupt, and which: a global system interrupt, with
  // kInterruptLevel and kInterruptActiveLow.
  bool routed = false;
  uint32_t interrupt = 0;
  uint32_t flags = 0;

  // The PCI interrupt link device the route went through, if it went through one.
  std::string link;
};

// Finds the function's node by _ADR under the bridges above it, and routes `pin` (1 for INTA to 4
// for INTD, zero for none) through the _PRT of the nearest bridge that describes it, swizzling it
// through those that do not. Runs on the command thread.
PciDescription describePciFunction(const PciFunction &function, uint8_t pin);

// The namespace nodes on the way to a PCI function: its host bridge, each bridge below that the
// namespace describes, and the function's own node if the namespace describes it and every bridge
// on the way. Empty if no host bridge reaches the function. Each is an ACPI_HANDLE.
std::vector<void *> pciNodes(const PciFunction &function);

// Sets up every present device's _PRW event as a wake event, so enableRuntimeEvents leaves it off
// while the machine runs: it signals that a device asks to wake, such as a PCI function's PME,
// which no driver here clears, so a level-triggered one left enabled would fire again as soon as
// it was handled. The buttons' and lid's events are the exception and stay enabled. Runs AML, so
// call before startEventDelivery. See sleep.cpp and acpi.md.
void setUpWakeEvents();

// Enables the general purpose events that report while the machine runs: those with an _Lxx or
// _Exx method that setUpWakeEvents did not set up for waking, and the buttons' and lid's. Runs no
// AML.
uint32_t enableRuntimeEvents();

// How the machine sleeps: whether it can, and whether by suspending to idle rather than to RAM.
// The FADT's Low Power S0 Idle flag says to idle, and so does `sleep=idle` on the boot command
// line, for trying it where S3 works; otherwise RAM, if the firmware has \_S3_. See sleep.cpp.
struct SleepState {
  bool offered;
  bool idle;
};
SleepState sleepState();

// Suspends the machine as sleepState says and returns once it is awake again, with what the kernel
// answered: kSuccess, or why it did not sleep. kNoCall if it cannot sleep. `wakers` are PCI
// functions armed to signal a wake, whose events are armed with the lid's, and `wakeLines` the
// wired lines of the devices that asked to wake the machine, which a suspend to idle leaves
// unmasked. Runs on the command thread, which holds the interpreter. See sleep.cpp.
SystemCallError suspend(const std::vector<PciFunction> &wakers,
                        const std::vector<uint32_t> &wakeLines);

// Intel's power management controller around a suspend to idle: while asleep it ignores the latency
// limits the devices reported, so that none keeps the processor package out of its deepest state,
// as Linux does, and afterwards the log says what kept the platform out of S0ix. Does nothing on a
// chipset whose registers are not known. See pmc.cpp and acpi.md#the-power-management-controller.
class PlatformSleep {
public:
  // `sleepCounter` is the physical address of the LPIT's SLP_S0 counter, which the controller's
  // registers are found from, or zero without one.
  explicit PlatformSleep(uint64_t sleepCounter);

  // Before the first wait, once every device has suspended, and after the last, with how long the
  // machine slept.
  void begin();
  void end(uint64_t sleptMicroseconds);

  // Just before the first wait and just after the last: log which of the chipset's blocks are
  // powered, and which of them changed.
  void sleeping();
  void woke();

private:
  std::vector<std::string> powered() const;

  uint64_t base_ = 0;
  uint32_t ignored_ = 0;
  std::vector<uint32_t> before_;
  std::vector<std::string> powered_;
};

// Tell a suspend to idle under way what happened while it was briefly awake: the power or sleep
// button was pressed, and the lid changed. Called by the handlers that report them; nothing
// otherwise.
void noteWakeRequest();
void noteLidChange();

// Likewise a general purpose event that fired and a query the Embedded Controller answered, for the
// log.
void noteEvent(uint32_t number);
void noteQuery(uint8_t query);

// AcpiOsEnterSleep's half for S3: gives the kernel the PM1 control values.
uint32_t enterSuspend(uint32_t pm1aControl, uint32_t pm1bControl);

// One firmware variable the loader passed on. See variables.cpp and acpi.md#firmware-variables.
struct FirmwareVariable {
  std::string name;

  // The vendor GUID as the firmware stores it, the first three fields little-endian: the byte order
  // a textual UUID parses into for _DSM.
  uint8_t vendor[16];
  uint32_t attributes;
  std::vector<uint8_t> value;
};

// Copies the variables from the physical pages the kernel gave as the device's second register
// window. Called once, while binding, before any caller connects. False if they could not be read.
bool readFirmwareVariables(uint64_t address, uint64_t size);

// The variable with this name and vendor, or null.
const FirmwareVariable *findFirmwareVariable(std::string_view name, const uint8_t (&vendor)[16]);
size_t firmwareVariableCount();
} // namespace desktop::acpi
