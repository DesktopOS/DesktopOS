/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Suspending to RAM or to idle
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <algorithm>
#include <atomic>
#include <base/commandline.h>
#include <base/log.h>
#include <base/process.h>
#include <base/suspendprobe.h>
#include <base/system/system.h>
#include <bit>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <time.h>
#include <vector>

namespace desktop::acpi {
namespace {
// The kernel's answer to the last suspend. AcpiOsEnterSleep can only return an ACPI status, so the
// error is kept here for suspend() to report.
SystemCallError KernelAnswer = SystemCallError::kSuccess;

// A device that wakes the machine, from its _PRW: the general purpose event that signals it and
// the block that event is in (null for the FADT's).
struct WakeDevice {
  ACPI_HANDLE device;
  ACPI_HANDLE gpeBlock;
  UINT32 gpe;
  std::string what;
};

// Reads a device's _PRW: its event, and in `deepest` the deepest sleep state it can wake the
// machine from. False if it has none or it is malformed.
bool readWakeEvent(ACPI_HANDLE device, WakeDevice &wake, UINT64 &deepest) {
  ACPI_BUFFER buffer = {ACPI_ALLOCATE_BUFFER, nullptr};
  char method[] = "_PRW";
  auto status = AcpiEvaluateObjectTyped(device, method, nullptr, &buffer, ACPI_TYPE_PACKAGE);
  if (ACPI_FAILURE(status)) {
    return false;
  }

  auto &package = *static_cast<ACPI_OBJECT *>(buffer.Pointer);
  auto valid = package.Package.Count >= 2;
  if (valid) {
    const auto &event = package.Package.Elements[0];
    const auto &state = package.Package.Elements[1];

    // The event is a number in the FADT's blocks, or a package naming a GPE block device and a
    // number in it.
    if (event.Type == ACPI_TYPE_INTEGER) {
      wake.gpeBlock = nullptr;
      wake.gpe = static_cast<UINT32>(event.Integer.Value);
    } else if ((event.Type == ACPI_TYPE_PACKAGE) && (event.Package.Count == 2) &&
               (event.Package.Elements[0].Type == ACPI_TYPE_LOCAL_REFERENCE) &&
               (event.Package.Elements[1].Type == ACPI_TYPE_INTEGER)) {
      wake.gpeBlock = event.Package.Elements[0].Reference.Handle;
      wake.gpe = static_cast<UINT32>(event.Package.Elements[1].Integer.Value);
    } else {
      valid = false;
    }

    valid = valid && (state.Type == ACPI_TYPE_INTEGER);
    if (valid) {
      deepest = state.Integer.Value;
    }
  }

  ACPI_FREE(buffer.Pointer);
  wake.device = device;
  return valid;
}

// Reads a device's _PRW. False if it has none, or cannot wake the machine from `state`: S3, or S0
// for suspending to idle, from which every _PRW can.
bool readWake(ACPI_HANDLE device, WakeDevice &wake, UINT8 state) {
  UINT64 deepest = 0;
  return readWakeEvent(device, wake, deepest) && (deepest >= state);
}

// The events of the buttons and the lid, which wake the machine and also report while it runs, so
// they stay enabled at runtime, as Linux keeps them.
struct RuntimeWakeEvent {
  ACPI_HANDLE gpeBlock;
  UINT32 gpe;
};
std::vector<RuntimeWakeEvent> RuntimeWakeEvents;

ACPI_STATUS collectDevice(ACPI_HANDLE device, UINT32, void *context, void **) {
  static_cast<std::vector<ACPI_HANDLE> *>(context)->push_back(device);
  return AE_OK;
}

ACPI_STATUS setUpWakeDevice(ACPI_HANDLE device, UINT32, void *context, void **) {
  WakeDevice wake = {};
  UINT64 deepest = 0;
  if (!readWakeEvent(device, wake, deepest)) {
    return AE_OK;
  }

  auto status = AcpiSetupGpeForWake(device, wake.gpeBlock, wake.gpe);
  if (ACPI_FAILURE(status) && (status != AE_ALREADY_EXISTS)) {
    char path[256] = {};
    ACPI_BUFFER buffer = {sizeof(path), path};
    AcpiGetName(device, ACPI_FULL_PATHNAME, &buffer);
    base::logWarning("Setting up %s's wake event %#x failed: %s", path, wake.gpe,
                     AcpiFormatException(status));
    return AE_OK;
  }

  const auto &buttons = *static_cast<const std::vector<ACPI_HANDLE> *>(context);
  if (std::find(buttons.begin(), buttons.end(), device) != buttons.end()) {
    RuntimeWakeEvents.push_back({.gpeBlock = wake.gpeBlock, .gpe = wake.gpe});
  }
  return AE_OK;
}

// Tells the device it may wake the machine, or no longer may: _DSW, or the older _PSW where there
// is no _DSW. Neither is required.
void allowWake(ACPI_HANDLE device, bool allow, UINT8 state) {
  ACPI_OBJECT arguments[3] = {};
  for (auto &argument : arguments) {
    argument.Integer.Type = ACPI_TYPE_INTEGER;
  }

  // Enable, the sleep state being entered, and the device state it will be in: D3, as Linux passes.
  arguments[0].Integer.Value = allow ? 1 : 0;
  arguments[1].Integer.Value = state;
  arguments[2].Integer.Value = ACPI_STATE_D3;
  ACPI_OBJECT_LIST list = {.Count = 3, .Pointer = arguments};

  char deviceSleepWake[] = "_DSW";
  auto status = AcpiEvaluateObject(device, deviceSleepWake, &list, nullptr);
  if (status == AE_NOT_FOUND) {
    list.Count = 1;
    char powerStateWake[] = "_PSW";
    status = AcpiEvaluateObject(device, powerStateWake, &list, nullptr);
  }

  if (ACPI_FAILURE(status) && (status != AE_NOT_FOUND)) {
    base::logWarning("Setting a wake device's wake enable failed: %s", AcpiFormatException(status));
  }
}

struct WakeSearch {
  const char *what;
  UINT8 state;
  std::vector<WakeDevice> *found;
};

ACPI_STATUS takeWakeDevice(ACPI_HANDLE device, UINT32, void *context, void **) {
  auto &search = *static_cast<WakeSearch *>(context);
  WakeDevice wake = {.what = search.what};
  if (readWake(device, wake, search.state)) {
    search.found->push_back(wake);
  }
  return AE_OK;
}

// The device that wakes the machine from `state` for a PCI function signaling a PME: the function's
// own node if its _PRW can, otherwise the nearest bridge above it, ending at the host bridge, whose
// can, as Linux looks for one. A PCI Express function's PME reaches the platform through its root
// port, so firmware often describes the event on the port.
bool pciWakeDevice(const PciFunction &function, WakeDevice &wake, UINT8 state) {
  auto nodes = pciNodes(function);

  auto name = [](void *node) -> std::string {
    char path[256] = {};
    ACPI_BUFFER buffer = {sizeof(path), path};
    return ACPI_SUCCESS(AcpiGetName(static_cast<ACPI_HANDLE>(node), ACPI_FULL_PATHNAME, &buffer))
               ? path
               : "a PCI device";
  };

  for (auto at = nodes.rbegin(); at != nodes.rend(); ++at) {
    if (readWake(static_cast<ACPI_HANDLE>(*at), wake, state)) {
      wake.what = name(*at);
      return true;
    }
  }

  // For the warning: how far the namespace went.
  wake.what = nodes.empty() ? std::string("no host bridge") : name(nodes.back());
  return false;
}

// The devices that may wake the machine from `state`: the lid, so opening it wakes a laptop that
// closing it suspended, buttons the firmware describes as devices, and the devices whose events PCI
// functions armed to signal a wake reach. A button the FADT declares as a fixed event wakes the
// machine through its enable bit, which stays set through the sleep.
std::vector<WakeDevice> wakeDevices(const std::vector<PciFunction> &wakers, UINT8 state) {
  std::vector<WakeDevice> found;
  struct Kind {
    char identifier[8];
    const char *what;
  };
  Kind kinds[] = {
      {"PNP0C0D", "the lid"}, {"PNP0C0C", "the power button"}, {"PNP0C0E", "the sleep button"}};
  for (auto &kind : kinds) {
    WakeSearch search = {.what = kind.what, .state = state, .found = &found};
    AcpiGetDevices(kind.identifier, takeWakeDevice, &search, nullptr);
  }

  for (const auto &waker : wakers) {
    WakeDevice wake = {};
    if (!pciWakeDevice(waker, wake, state)) {
      base::logWarning("PCI function %04x:%02x:%02x.%u cannot wake the machine: neither it nor a "
                       "bridge above it has a _PRW that wakes from S%u (the namespace reached %s).",
                       waker.segment, waker.requester >> 8, (waker.requester >> 3) & 0x1f,
                       waker.requester & 7, state, wake.what.c_str());
      continue;
    }

    auto same = [&](const WakeDevice &other) { return other.device == wake.device; };
    if (std::find_if(found.begin(), found.end(), same) == found.end()) {
      found.push_back(std::move(wake));
    }
  }
  return found;
}

// Arms or disarms each wake device's event. ACPICA disables every event when it sleeps and enables
// only those with their wake mask set, and on waking enables again those with a runtime reference.
// setUpWakeEvents set up every present device's event at startup; this repeats it for one that was
// absent then, and ACPICA answers AE_ALREADY_EXISTS for one it already notifies.
void armWake(const std::vector<WakeDevice> &devices, bool arm, UINT8 state) {
  for (const auto &device : devices) {
    if (arm) {
      auto status = AcpiSetupGpeForWake(device.device, device.gpeBlock, device.gpe);
      if (ACPI_FAILURE(status) && (status != AE_ALREADY_EXISTS)) {
        base::logWarning("Cannot arm %s to wake the machine: %s", device.what.c_str(),
                         AcpiFormatException(status));
        continue;
      }
    }

    auto status =
        AcpiSetGpeWakeMask(device.gpeBlock, device.gpe, arm ? ACPI_GPE_ENABLE : ACPI_GPE_DISABLE);
    if (ACPI_FAILURE(status)) {
      base::logWarning("Setting the wake event of %s failed: %s", device.what.c_str(),
                       AcpiFormatException(status));
      continue;
    }

    allowWake(device.device, arm, state);
    if (arm) {
      base::logInfo("Armed %s to wake the machine, through event %#x.", device.what.c_str(),
                    device.gpe);
    }
  }
}

// Says what may have woken the machine: the wake sources the fixed PM1 status register records,
// and the events in the FADT's blocks still signaled, naming the device each armed one is for. Run
// before _WAK, which on the HP clears the PCI Express wake status, and before the runtime events
// are enabled again and handled. An event a device keeps signaling until its driver clears it, as
// a PME does, shows even if something else woke the machine.
void reportWake(const std::vector<WakeDevice> &armed) {
  struct Fixed {
    UINT32 bit;
    const char *what;
  };
  const Fixed fixed[] = {{ACPI_BITREG_POWER_BUTTON_STATUS, "the power button"},
                         {ACPI_BITREG_SLEEP_BUTTON_STATUS, "the sleep button"},
                         {ACPI_BITREG_RT_CLOCK_STATUS, "the clock's alarm"},
                         {ACPI_BITREG_PCIEXP_WAKE_STATUS, "PCI Express wake"}};
  std::string sources;
  for (const auto &one : fixed) {
    UINT32 value = 0;
    if (ACPI_SUCCESS(AcpiReadBitRegister(one.bit, &value)) && value) {
      sources += (sources.empty() ? "" : ", ") + std::string(one.what);
    }
  }

  std::string events;
  for (UINT32 gpe = 0; gpe < 256; ++gpe) {
    ACPI_EVENT_STATUS status = 0;
    if (ACPI_FAILURE(AcpiGetGpeStatus(nullptr, gpe, &status)) ||
        !(status & ACPI_EVENT_FLAG_STATUS_SET)) {
      continue;
    }
    char number[16];
    snprintf(number, sizeof(number), "%#x", gpe);
    events += (events.empty() ? "" : ", ") + std::string(number);
    for (const auto &device : armed) {
      if (!device.gpeBlock && (device.gpe == gpe)) {
        events += " (" + device.what + ")";
        break;
      }
    }
  }

  base::logInfo("Woke with %s set in the status register, and %s%s signaled.",
                sources.empty() ? "nothing" : sources.c_str(),
                events.empty() ? "no event" : "events ", events.c_str());
}
} // namespace

void setUpWakeEvents() {
  std::vector<ACPI_HANDLE> buttons;
  char identifiers[][8] = {"PNP0C0C", "PNP0C0D", "PNP0C0E"};
  for (auto *identifier : identifiers) {
    AcpiGetDevices(identifier, collectDevice, &buttons, nullptr);
  }

  // Every present device, by passing no identifier.
  auto status = AcpiGetDevices(nullptr, setUpWakeDevice, &buttons, nullptr);
  if (ACPI_FAILURE(status)) {
    base::logWarning("Finding the devices that wake the machine failed: %s",
                     AcpiFormatException(status));
  }
}

ACPI_STATUS enableRuntimeEvents() {
  auto status = AcpiUpdateAllGpes();
  if (ACPI_FAILURE(status)) {
    return status;
  }

  for (const auto &event : RuntimeWakeEvents) {
    status = AcpiEnableGpe(event.gpeBlock, event.gpe);
    if (ACPI_FAILURE(status)) {
      base::logWarning("Enabling the button or lid event %#x failed: %s", event.gpe,
                       AcpiFormatException(status));
    }
  }
  return AE_OK;
}

ACPI_STATUS enterSuspend(UINT32 pm1aControl, UINT32 pm1bControl) {
  KernelAnswer = base::systemSuspend(base::systemHandle(), pm1aControl, pm1bControl);

  // AE_CTRL_TERMINATE tells ACPICA the register write is done; it then returns success without
  // writing the registers itself.
  return (KernelAnswer == SystemCallError::kSuccess) ? AE_CTRL_TERMINATE : AE_ERROR;
}

namespace {
// Suspends to RAM. See suspend.
SystemCallError suspendToRam(const std::vector<PciFunction> &wakers) {
  UINT8 typeA = 0;
  UINT8 typeB = 0;
  if (ACPI_FAILURE(AcpiGetSleepTypeData(ACPI_STATE_S3, &typeA, &typeB))) {
    // No \_S3_: the firmware does not offer the state.
    return SystemCallError::kNoCall;
  }

  auto waking = wakeDevices(wakers, ACPI_STATE_S3);
  armWake(waking, true, ACPI_STATE_S3);

  KernelAnswer = SystemCallError::kUnexpected;
  // Runs _PTS, telling the firmware the machine is about to sleep.
  auto status = AcpiEnterSleepStatePrep(ACPI_STATE_S3);
  if (ACPI_SUCCESS(status)) {
    // Disables every event but the wake ones, writes the sleep type, and calls AcpiOsEnterSleep,
    // which hands the final write to the kernel and returns once the machine is awake.
    status = AcpiEnterSleepState(ACPI_STATE_S3);
    if (ACPI_FAILURE(status)) {
      base::logError("Suspending failed: %s", AcpiFormatException(status));
    } else {
      reportWake(waking);
    }
  } else {
    base::logError("Preparing to suspend failed: %s", AcpiFormatException(status));
  }

  // Whether or not the machine slept, the firmware was told it would: _WAK runs and the runtime
  // events come back.
  AcpiLeaveSleepStatePrep(ACPI_STATE_S3);

  // Firmware is meant to come back with ACPI enabled. Some does not, and every event would be lost.
  AcpiWriteBitRegister(ACPI_BITREG_SCI_ENABLE, 1);
  AcpiLeaveSleepState(ACPI_STATE_S3);

  armWake(waking, false, ACPI_STATE_S3);
  return ACPI_SUCCESS(status) ? SystemCallError::kSuccess : KernelAnswer;
}

// What happened while a suspend to idle was briefly awake, counted by the handlers that report it.
std::atomic<uint64_t> WakeRequests{0};
std::atomic<uint64_t> LidChanges{0};

// The low power S0 idle device (LPS0: Intel's INT33A1, or PNP0D80) and the functions of its _DSM
// it supports, by Intel's UUID and Microsoft's. Firmware takes these calls as the machine entering
// and leaving its sleep, which it may need to let the platform reach its lowest power (S0ix).
struct Lps0 {
  ACPI_HANDLE device = nullptr;
  uint64_t intel = 0;
  uint64_t microsoft = 0;
};

// c4eb40a0-6cd2-11e2-bcfd-0800200c9a66 and 11e00d56-ce64-47ce-837b-1f898f9aa461, in ToUUID's byte
// order.
constexpr uint8_t kIntelLps0[16] = {0xa0, 0x40, 0xeb, 0xc4, 0xd2, 0x6c, 0xe2, 0x11,
                                    0xbc, 0xfd, 0x08, 0x00, 0x20, 0x0c, 0x9a, 0x66};
constexpr uint8_t kMicrosoftLps0[16] = {0x56, 0x0d, 0xe0, 0x11, 0x64, 0xce, 0xce, 0x47,
                                        0x83, 0x7b, 0x1f, 0x89, 0x8f, 0x9a, 0xa4, 0x61};

// The functions both sets number alike, and Microsoft's modern standby entry and exit.
constexpr UINT64 kLps0DisplayOff = 3;
constexpr UINT64 kLps0DisplayOn = 4;
constexpr UINT64 kLps0Entry = 5;
constexpr UINT64 kLps0Exit = 6;
constexpr UINT64 kLps0ModernEntry = 7;
constexpr UINT64 kLps0ModernExit = 8;

// Evaluates the device's _DSM function with revision 0 and no arguments, as Linux does. The answer
// is the caller's to free.
ACPI_STATUS callDsm(ACPI_HANDLE device, const uint8_t *uuid, UINT64 function, ACPI_BUFFER &answer) {
  ACPI_OBJECT arguments[4] = {};
  arguments[0].Buffer.Type = ACPI_TYPE_BUFFER;
  arguments[0].Buffer.Length = 16;
  arguments[0].Buffer.Pointer = const_cast<uint8_t *>(uuid);
  arguments[1].Integer.Type = ACPI_TYPE_INTEGER;
  arguments[1].Integer.Value = 0;
  arguments[2].Integer.Type = ACPI_TYPE_INTEGER;
  arguments[2].Integer.Value = function;
  arguments[3].Package.Type = ACPI_TYPE_PACKAGE;
  ACPI_OBJECT_LIST list = {.Count = 4, .Pointer = arguments};
  char method[] = "_DSM";
  answer = {ACPI_ALLOCATE_BUFFER, nullptr};
  return AcpiEvaluateObject(device, method, &list, &answer);
}

// The functions a _DSM supports, from its function 0: a bit per function, little-endian. None
// unless bit 0, which says the rest mean anything, is set.
uint64_t supportedFunctions(ACPI_HANDLE device, const uint8_t *uuid) {
  ACPI_BUFFER answer = {};
  if (ACPI_FAILURE(callDsm(device, uuid, 0, answer)) || !answer.Pointer) {
    return 0;
  }
  uint64_t mask = 0;
  const auto &object = *static_cast<const ACPI_OBJECT *>(answer.Pointer);
  if (object.Type == ACPI_TYPE_BUFFER) {
    memcpy(&mask, object.Buffer.Pointer, std::min<size_t>(object.Buffer.Length, sizeof(mask)));
  } else if (object.Type == ACPI_TYPE_INTEGER) {
    mask = object.Integer.Value;
  }
  ACPI_FREE(answer.Pointer);
  return (mask & 1) ? mask : 0;
}

ACPI_STATUS takeFirst(ACPI_HANDLE device, UINT32, void *context, void **) {
  *static_cast<ACPI_HANDLE *>(context) = device;
  return AE_CTRL_TERMINATE;
}

Lps0 findLps0() {
  Lps0 lps0;
  char identifiers[][8] = {"INT33A1", "PNP0D80"};
  for (auto *identifier : identifiers) {
    AcpiGetDevices(identifier, takeFirst, &lps0.device, nullptr);
    if (lps0.device) {
      break;
    }
  }
  if (lps0.device) {
    lps0.intel = supportedFunctions(lps0.device, kIntelLps0);
    lps0.microsoft = supportedFunctions(lps0.device, kMicrosoftLps0);
  }
  return lps0;
}

void callLps0(const Lps0 &lps0, bool microsoft, UINT64 function) {
  auto supported = microsoft ? lps0.microsoft : lps0.intel;
  if (!(supported & (uint64_t{1} << function))) {
    return;
  }
  ACPI_BUFFER answer = {};
  auto status = callDsm(lps0.device, microsoft ? kMicrosoftLps0 : kIntelLps0, function, answer);
  if (answer.Pointer) {
    ACPI_FREE(answer.Pointer);
  }
  if (ACPI_FAILURE(status)) {
    base::logWarning("The LPS0 device's %s function %" PRIu64 " failed: %s",
                     microsoft ? "Microsoft" : "Intel", static_cast<uint64_t>(function),
                     AcpiFormatException(status));
  }
}

// Waits out the probe's period after a step, if the boot command line asks, and logs how the
// package rested.
void measure(base::SuspendProbe &probe, const std::string &step) {
  if (!probe.wanted()) {
    return;
  }
  probe.begin();
  timespec pause = {static_cast<time_t>(probe.period().count()), 0};
  nanosleep(&pause, nullptr);
  probe.report(step);
}

// The calls around the sleep, in Linux's order: the display off, then entry; then exit, then the
// display on.
void enterLps0(const Lps0 &lps0, base::SuspendProbe &probe) {
  struct Call {
    bool microsoft;
    UINT64 function;
  };
  constexpr Call kCalls[] = {{false, kLps0DisplayOff},
                             {true, kLps0DisplayOff},
                             {true, kLps0ModernEntry},
                             {true, kLps0Entry},
                             {false, kLps0Entry}};
  for (const auto &call : kCalls) {
    if (!((call.microsoft ? lps0.microsoft : lps0.intel) & (uint64_t{1} << call.function))) {
      continue;
    }
    callLps0(lps0, call.microsoft, call.function);
    measure(probe, std::string("after the LPS0 device's ") +
                       (call.microsoft ? "Microsoft" : "Intel") + " function " +
                       std::to_string(call.function));
  }
}

void leaveLps0(const Lps0 &lps0) {
  callLps0(lps0, false, kLps0Exit);
  callLps0(lps0, true, kLps0Exit);
  callLps0(lps0, true, kLps0ModernExit);
  callLps0(lps0, true, kLps0DisplayOn);
  callLps0(lps0, false, kLps0DisplayOn);
}

// The residency counters the LPIT describes in memory, such as the PMC's SLP_S0 counter, which
// says how long the platform spent in S0ix. A counter that is a model-specific register, the
// package's deepest state, is the kernel's to read; systemSuspendToIdle reports every package
// state.
struct ResidencyCounter {
  uint16_t state;
  ACPI_GENERIC_ADDRESS address;
  uint64_t frequency;
  UINT64 before;
};

std::vector<ResidencyCounter> residencyCounters() {
  std::vector<ResidencyCounter> counters;
  ACPI_TABLE_HEADER *table = nullptr;
  char signature[] = "LPIT";
  if (ACPI_FAILURE(AcpiGetTable(signature, 1, &table))) {
    return counters;
  }

  auto *at = reinterpret_cast<const uint8_t *>(table) + sizeof(ACPI_TABLE_LPIT);
  auto *end = reinterpret_cast<const uint8_t *>(table) + table->Length;
  while (at + sizeof(ACPI_LPIT_HEADER) <= end) {
    ACPI_LPIT_HEADER header;
    memcpy(&header, at, sizeof(header));
    if ((header.Length < sizeof(header)) || (at + header.Length > end)) {
      break;
    }
    if ((header.Type == ACPI_LPIT_TYPE_NATIVE_CSTATE) &&
        (header.Length >= sizeof(ACPI_LPIT_NATIVE))) {
      ACPI_LPIT_NATIVE native;
      memcpy(&native, at, sizeof(native));
      auto usable = !(native.Header.Flags & (ACPI_LPIT_STATE_DISABLED | ACPI_LPIT_NO_COUNTER)) &&
                    (native.ResidencyCounter.SpaceId == ACPI_ADR_SPACE_SYSTEM_MEMORY) &&
                    native.CounterFrequency;
      if (usable) {
        counters.push_back({.state = native.Header.UniqueId,
                            .address = native.ResidencyCounter,
                            .frequency = native.CounterFrequency,
                            .before = 0});
      }
    }
    at += header.Length;
  }
  AcpiPutTable(table);
  return counters;
}

// Waits up to `microseconds` for the interrupt thread to have handled an interrupt after `seen`.
bool waitForInterrupt(uint64_t seen, uint64_t microseconds) {
  for (uint64_t waited = 0; waited < microseconds; waited += 1000) {
    if (servedInterrupts() > seen) {
      return true;
    }
    timespec pause = {0, 1000000};
    nanosleep(&pause, nullptr);
  }
  return servedInterrupts() > seen;
}

// A firmware event while a suspend to idle was briefly awake asks for the machine to stay awake if
// it was a button, a device's wake notification, or the lid opening; anything else, such as a
// battery's report, lets it sleep again.
bool firmwareWantsWake(uint64_t wakeRequests, uint64_t lidChanges, std::string &reason) {
  if (WakeRequests.load() != wakeRequests) {
    reason = "a button or a device's wake";
    return true;
  }
  bool open = false;
  if ((LidChanges.load() != lidChanges) && readLid(open) && open) {
    reason = "the lid opening";
    return true;
  }
  return false;
}

// Counts the devices' wake notifications (0x02), which an armed device's event raises.
void notifiedWake(ACPI_HANDLE, UINT32 value, void *) {
  if (value == ACPI_NOTIFY_DEVICE_WAKE) {
    WakeRequests.fetch_add(1);
  }
}

// The firmware's events since they were last described: general purpose events by number, and the
// Embedded Controller's queries. Written by the threads that handle them.
std::atomic<uint64_t> Events[4];
std::atomic<uint64_t> Queries[4];

void note(std::atomic<uint64_t> (&set)[4], uint32_t number) {
  if (number < 256) {
    set[number / 64].fetch_or(uint64_t{1} << (number % 64));
  }
}

// Names the events since the last call, and forgets them.
std::string takeEvents() {
  std::string text;
  auto take = [&](std::atomic<uint64_t>(&set)[4], bool query) {
    for (uint32_t word = 0; word < 4; ++word) {
      auto bits = set[word].exchange(0);
      for (; bits; bits &= bits - 1) {
        auto number = word * 64 + static_cast<uint32_t>(std::countr_zero(bits));
        char part[32];
        if (query) {
          snprintf(part, sizeof(part), "query _Q%02X", number);
        } else {
          snprintf(part, sizeof(part), "event %#x", number);
        }
        text += (text.empty() ? "" : ", ") + std::string(part);
      }
    }
  };
  take(Events, false);
  take(Queries, true);
  return text.empty() ? "none" : text;
}

// How deeply the machine slept over the waits of one suspend to idle.
class Depth {
public:
  void add(const SystemIdleWake &wake) {
    for (uint32_t i = 0; i < wake.packageStateCount; ++i) {
      package_[wake.packageStates[i].state] += wake.packageStates[i].microseconds;
    }
    coresCounted_ = coresCounted_ && (wake.shallowestProcessor != kNoProcessor);
    cores_ += wake.shallowestMicroseconds;
    if (wake.sleptMicroseconds >= longest_) {
      longest_ = wake.sleptMicroseconds;
      shallowest_ = wake.shallowestProcessor;
    }
  }

  // The package's share of `slept` in each of its states, and the least any core was powered down,
  // which tells a core that kept the package up from a device that did. Empty if neither is
  // counted.
  std::string describe(uint64_t slept) const {
    std::string text;
    char part[96];
    for (const auto &[state, microseconds] : package_) {
      snprintf(part, sizeof(part), "%sC%u %" PRIu64 "%%", text.empty() ? "the package in " : ", ",
               state, slept ? microseconds * 100 / slept : 0);
      text += part;
    }
    if (coresCounted_ && longest_) {
      snprintf(part, sizeof(part), "%severy core down at least %" PRIu64 "%%, processor %u's least",
               text.empty() ? "" : "; ", slept ? cores_ * 100 / slept : 0, shallowest_);
      text += part;
    }
    return text;
  }

private:
  std::map<uint32_t, uint64_t> package_;
  uint64_t cores_ = 0;
  uint64_t longest_ = 0;
  uint32_t shallowest_ = kNoProcessor;
  bool coresCounted_ = true;
};

// What the processor's energy counters have counted so far. No domains where it has none.
SystemEnergyInfo energyUsed() {
  SystemEnergyInfo info = {};
  // The cores' own figures are not used, but the call takes no empty list.
  SystemCoreEnergy core = {};
  size_t count = 1;
  uint64_t up = 0;
  auto error = base::systemEnergyInfo(&info, &core, &count, &up);
  if (error == SystemCallError::kSuccess) {
    return info;
  }
  if (error != SystemCallError::kNoCall) {
    base::logWarning("Reading the energy counters failed with %ld.", static_cast<long>(error));
  }
  return {};
}

// The average draw of the package over the `slept` microseconds between two readings. Empty if it
// is not counted.
std::string describeDraw(const SystemEnergyInfo &before, const SystemEnergyInfo &after,
                         uint64_t slept) {
  if (!slept || !(before.domains & after.domains & kEnergyPackage)) {
    return {};
  }
  char text[64];
  snprintf(text, sizeof(text), "the package drawing %" PRIu64 " mW",
           (after.package - before.package) * 1000 / slept);
  return text;
}

// What the batteries gave up between two readings, and the machine's average draw over the `slept`
// microseconds between them, as far as their gauges show it. Empty if one was charging, or did not
// say how much it holds, or if none gave up anything.
std::string describeBatteries(const std::vector<BatteryReading> &before,
                              const std::vector<BatteryReading> &after, uint64_t slept) {
  uint64_t used = 0;
  for (const auto &earlier : before) {
    auto later = std::find_if(after.begin(), after.end(),
                              [&](const auto &battery) { return battery.path == earlier.path; });
    if (!earlier.installed) {
      continue;
    }
    if ((later == after.end()) || !later->installed || earlier.charging || later->charging ||
        !later->remaining || (later->remaining > earlier.remaining)) {
      return {};
    }
    uint64_t units = earlier.remaining - later->remaining;
    used += earlier.milliwattHours ? units : units * later->voltage / 1000;
  }
  if (!slept || !used) {
    return {};
  }
  char text[96];
  snprintf(text, sizeof(text), "the battery giving up %" PRIu64 " mWh, %" PRIu64 " mW", used,
           used * 3600000000 / slept);
  return text;
}

// Suspends to idle. See suspend.
SystemCallError suspendToIdle(const std::vector<PciFunction> &wakers,
                              const std::vector<uint32_t> &wakeLines) {
  // The SCI wakes the machine too, whenever the firmware has an event; this decides after each
  // whether it is one to stay awake for.
  std::vector<uint32_t> lines = wakeLines;
  lines.push_back(AcpiGbl_FADT.SciInterrupt);

  // Every _PRW can wake from S0. Armed devices' events are enabled as well as their wake masks
  // set, since nothing here enters a sleep state for ACPICA to switch the events over; the events
  // the machine runs with stay enabled, and end the sleep briefly when they fire.
  auto waking = wakeDevices(wakers, ACPI_STATE_S0);
  armWake(waking, true, ACPI_STATE_S0);
  for (const auto &device : waking) {
    AcpiEnableGpe(device.gpeBlock, device.gpe);
  }
  AcpiInstallNotifyHandler(ACPI_ROOT_OBJECT, ACPI_DEVICE_NOTIFY, notifiedWake, nullptr);
  base::SuspendProbe probe;
  measure(probe, "after arming the firmware's wake events");

  // Before the firmware is told that the machine sleeps, since this has the Embedded Controller
  // work.
  std::vector<BatteryReading> batteries;
  readBatteries(batteries);

  auto lps0 = findLps0();
  auto counters = residencyCounters();
  for (auto &counter : counters) {
    AcpiRead(&counter.before, &counter.address);
  }
  PlatformSleep platform(counters.empty() ? 0 : counters.front().address.Address);
  platform.begin();
  measure(probe, "after ignoring the latency limits");
  enterLps0(lps0, probe);
  platform.sleeping();

  // What the firmware reported while the machine was awake is no part of the sleep.
  (void)takeEvents();

  Depth depth;
  auto energy = energyUsed();
  uint64_t slept = 0;
  unsigned wakes = 0;
  std::string reason;
  auto error = SystemCallError::kSuccess;
  for (;;) {
    auto served = servedInterrupts();
    auto wakeRequests = WakeRequests.load();
    auto lidChanges = LidChanges.load();

    SystemIdleWake wake = {};
    error = base::systemSuspendToIdle(base::systemHandle(), lines.data(), lines.size(), &wake);
    if (error != SystemCallError::kSuccess) {
      base::logError("Suspending to idle failed with %ld.", static_cast<long>(error));
      break;
    }
    slept += wake.sleptMicroseconds;
    depth.add(wake);
    ++wakes;

    if (wake.line != AcpiGbl_FADT.SciInterrupt) {
      char what[64];
      if (wake.line == kNoWakeLine) {
        snprintf(what, sizeof(what), "a device's message interrupt (vector %#x)", wake.vector);
      } else {
        snprintf(what, sizeof(what), "a device on line %u", wake.line);
      }
      reason = what;
      break;
    }

    // The firmware's event: let the interrupt thread handle it, and the queries and notifications
    // it starts run, before deciding.
    waitForInterrupt(served, 1000000);
    AcpiOsWaitEventsComplete();
    auto events = takeEvents();
    if (firmwareWantsWake(wakeRequests, lidChanges, reason)) {
      break;
    }
    base::logInfo("The firmware ended the sleep after %" PRIu64 " s (%s); sleeping again.",
                  slept / 1000000, events.c_str());
  }

  platform.woke();
  leaveLps0(lps0);
  platform.end(slept);
  AcpiRemoveNotifyHandler(ACPI_ROOT_OBJECT, ACPI_DEVICE_NOTIFY, notifiedWake);
  for (const auto &device : waking) {
    AcpiDisableGpe(device.gpeBlock, device.gpe);
  }
  armWake(waking, false, ACPI_STATE_S0);

  if (error != SystemCallError::kSuccess) {
    return error;
  }

  // What the platform reached, which S0ix needs every device on the constraint list down.
  auto residency = depth.describe(slept);
  for (const auto &counter : counters) {
    UINT64 after = 0;
    if (!slept ||
        ACPI_FAILURE(AcpiRead(&after, const_cast<ACPI_GENERIC_ADDRESS *>(&counter.address)))) {
      continue;
    }
    uint64_t ticks = (after >= counter.before) ? after - counter.before : 0;
    char line[64];
    snprintf(line, sizeof(line), "%sLPIT state %u %" PRIu64 "%%", residency.empty() ? "" : "; ",
             counter.state, ticks * 1000000 / counter.frequency * 100 / slept);
    residency += line;
  }

  // The batteries first: their reading takes the Embedded Controller some milliseconds, and the
  // energy counters can be read too soon after waking to have counted the sleep.
  std::vector<BatteryReading> batteriesAfter;
  readBatteries(batteriesAfter);
  for (const auto &draw : {describeDraw(energy, energyUsed(), slept),
                           describeBatteries(batteries, batteriesAfter, slept)}) {
    if (!draw.empty()) {
      residency += (residency.empty() ? "" : "; ") + draw;
    }
  }
  base::logInfo("Slept %" PRIu64 " s to idle, woken %u time(s), the last by %s; %s.",
                slept / 1000000, wakes, reason.c_str(),
                residency.empty() ? "no residency measured" : residency.c_str());
  return SystemCallError::kSuccess;
}
} // namespace

SleepState sleepState() {
  // Firmware that sets the FADT's Low Power S0 Idle flag sleeps by suspending to idle, and may keep
  // a \_S3_ it does not support: the Dell XPS 13 DX13260's DSDT hard-codes \_S3_ on, and Linux's
  // S3 there never woke, from the clock or a key. So such a machine is never suspended to RAM.
  if ((AcpiGbl_FADT.Flags & ACPI_FADT_LOW_POWER_S0) ||
      (base::commandLineOption("sleep") == "idle")) {
    return {.offered = true, .idle = true};
  }

  UINT8 typeA = 0;
  UINT8 typeB = 0;
  return {.offered = ACPI_SUCCESS(AcpiGetSleepTypeData(ACPI_STATE_S3, &typeA, &typeB)),
          .idle = false};
}

SystemCallError suspend(const std::vector<PciFunction> &wakers,
                        const std::vector<uint32_t> &wakeLines) {
  auto state = sleepState();
  if (!state.offered) {
    return SystemCallError::kNoCall;
  }
  return state.idle ? suspendToIdle(wakers, wakeLines) : suspendToRam(wakers);
}

void noteWakeRequest() { WakeRequests.fetch_add(1); }

void noteLidChange() { LidChanges.fetch_add(1); }

void noteEvent(uint32_t number) { note(Events, number); }

void noteQuery(uint8_t query) { note(Queries, query); }
} // namespace desktop::acpi
