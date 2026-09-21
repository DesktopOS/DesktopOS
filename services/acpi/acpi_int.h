/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPI service (internal)
 *   Desktop ACPI Service
 **********************************************************/
#pragma once
#include <base/interrupt.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace desktop::acpi {

// DeviceInterrupt::flags, spelled here rather than reached through <desktop/device_table.h>: this
// service publishes devices and does not read the kernel's table.
inline constexpr uint32_t kInterruptLevel = 1u << 0;
inline constexpr uint32_t kInterruptActiveLow = 1u << 1;

// One device out of the namespace, in the terms DeviceManager.publish takes.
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

  std::string name;
  std::vector<std::string> identifiers;
  std::vector<Register> registers;
  Interrupt interrupt = {};
  std::vector<Port> ports;
  uint16_t pciSegment = 0;
  uint8_t pciStartBus = 0;
};

// Where AcpiOsGetRootPointer answers from. The service does not go looking for the root pointer:
// the Device Manager mints a mapping of the page the kernel said it was on and hands it over with
// the device, so the physical address arrives with the binding and is recorded here before ACPICA
// is started. Zero until then, which is a bug rather than a machine without ACPI -- nothing binds
// this service on a machine that publishes no root pointer.
void setRootPointer(uint64_t address);

// One namespace object, described the way namespaceDevices() describes them. `handle` is an
// ACPI_HANDLE; spelled void * so that a caller does not need ACPICA's headers to hold one. A device
// with no identifier comes back with none, which is what says the object was not one.
Device describeDevice(void *handle);

// Finds the Embedded Controller and makes the regions AML reaches it through work.
//
// Belongs after AcpiEnableSubsystem and before AcpiInitializeObjects: an _INI method may read the
// controller, and one that runs before this does reads nothing. Nothing this builds for has a
// controller, so nothing here runs -- see acpi.md.
void installEmbeddedController();

// Every device the namespace describes that carries an identifier. Belongs after
// AcpiInitializeObjects: _STA has not run until then, and a walk before it reports devices the
// firmware would have said were not there.
std::vector<Device> namespaceDevices();

struct ConfigurationWindow {
  uint64_t address = 0;
  uint64_t size = 0;

  explicit operator bool() const { return size != 0; }
};

// Where a PCI bus's configuration space is, physically, from the MCFG, and how much of the table's
// window remains from that bus onward. Empty for a segment and bus no window covers, which is AML
// naming configuration space this machine does not map.
//
// Read on the first call, so the tables have to be loaded before it.
ConfigurationWindow configurationWindow(uint16_t segment, uint8_t bus);

// Applies the MADT's interrupt source overrides to an ISA interrupt number, which is what an IRQ
// resource descriptor carries. `number` and `flags` are updated where the firmware moved the line
// or said it idles the other way, and left alone where it did not.
//
// Read on the first call, so the tables have to be loaded before it.
void interruptOverride(uint32_t source, uint32_t &number, uint32_t &flags);

// AcpiOsExecute's queue, and what drains it.
//
// ACPICA hands over global event and notify work expecting it to happen later; what it does not
// expect is for it to happen inside the call, where the caller holds the interpreter and the
// callback wants it. So nothing runs where it was queued.
void queueDeferred(void (*function)(void *), void *context);

// Runs what is queued, on this thread. The bring-up path: the service is still single threaded and
// there is nobody else to run it.
void runDeferredWork();

// AcpiOsWaitEventsComplete. Runs the queue inline before the workers exist and waits for it to be
// empty and nothing in flight once they do.
void waitForDeferredWork();

// The handler ACPICA installs for the system control interrupt, and the line it named. Kept until
// there is a thread to deliver to it.
void recordInterruptHandler(uint32_t number, uint32_t (*handler)(void *), void *context);
bool forgetInterruptHandler(uint32_t (*handler)(void *));

// Runs `run(state)` on the ACPI thread and then sends a kUser packet carrying `key` to `port`.
//
// This is what keeps the interpreter off the executor. An RPC handler suspends, its coroutine
// handle is the key, and the stray handler resumes it when the packet arrives -- so the call runs
// on a thread that may block and the reply is written on the thread that writes every other reply.
void submitCall(PortHandle port, uintptr_t key, void (*run)(void *), void *state);

// Starts the command thread, the worker threads and, if ACPICA asked for an interrupt, the thread
// that waits on it.
// Called once the service is otherwise idle: the bring-up runs ACPICA on one thread and this is
// where that stops being true.
void startEventDelivery(base::Interrupt &line);
} // namespace desktop::acpi
