/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Suspending to RAM
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <algorithm>
#include <base/log.h>
#include <base/process.h>
#include <base/system/system.h>
#include <cstdio>
#include <string>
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

// Reads a device's _PRW. False if it has none, or cannot wake the machine from S3.
bool readWake(ACPI_HANDLE device, WakeDevice &wake) {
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
    const auto &deepest = package.Package.Elements[1];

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

    valid =
        valid && (deepest.Type == ACPI_TYPE_INTEGER) && (deepest.Integer.Value >= ACPI_STATE_S3);
  }

  ACPI_FREE(buffer.Pointer);
  wake.device = device;
  return valid;
}

// Tells the device it may wake the machine, or no longer may: _DSW, or the older _PSW where there
// is no _DSW. Neither is required.
void allowWake(ACPI_HANDLE device, bool allow) {
  ACPI_OBJECT arguments[3] = {};
  for (auto &argument : arguments) {
    argument.Integer.Type = ACPI_TYPE_INTEGER;
  }

  // Enable, the sleep state being entered, and the device state it will be in: D3, as Linux passes.
  arguments[0].Integer.Value = allow ? 1 : 0;
  arguments[1].Integer.Value = ACPI_STATE_S3;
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
  std::vector<WakeDevice> *found;
};

ACPI_STATUS takeWakeDevice(ACPI_HANDLE device, UINT32, void *context, void **) {
  auto &search = *static_cast<WakeSearch *>(context);
  WakeDevice wake = {.what = search.what};
  if (readWake(device, wake)) {
    search.found->push_back(wake);
  }
  return AE_OK;
}

ACPI_STATUS takeHandle(ACPI_HANDLE device, UINT32, void *context, void **) {
  auto &found = *static_cast<std::vector<ACPI_HANDLE> *>(context);
  if (std::find(found.begin(), found.end(), device) == found.end()) {
    found.push_back(device);
  }
  return AE_OK;
}

uint64_t readConfiguration(uint16_t segment, unsigned bus, unsigned device, unsigned function,
                           UINT32 offset, UINT32 width) {
  ACPI_PCI_ID id = {.Segment = segment,
                    .Bus = static_cast<UINT16>(bus),
                    .Device = static_cast<UINT16>(device),
                    .Function = static_cast<UINT16>(function)};
  UINT64 value = 0;
  return ACPI_SUCCESS(AcpiOsReadPciConfiguration(&id, offset, &value, width)) ? value : ~UINT64{0};
}

// Follows the PCI function `requester` names down from the namespace node `parent`, which is the
// device or bridge whose secondary bus is `bus`, appending each node on the way: a bridge whose
// buses include the function's, and finally the function's own, whose _ADR names its device and
// function (0xffff for every function of the device). Bridges' bus numbers come from their
// configuration space, as firmware programmed them. True if the function's own node was found;
// otherwise `path` ends at the deepest bridge the namespace describes.
bool findPciNode(ACPI_HANDLE parent, uint16_t segment, unsigned bus, uint16_t requester,
                 std::vector<ACPI_HANDLE> &path) {
  unsigned targetBus = requester >> 8;
  unsigned targetDevice = (requester >> 3) & 0x1f;
  unsigned targetFunction = requester & 7;

  ACPI_HANDLE child = nullptr;
  while (ACPI_SUCCESS(AcpiGetNextObject(ACPI_TYPE_DEVICE, parent, child, &child))) {
    ACPI_OBJECT value = {};
    ACPI_BUFFER buffer = {sizeof(value), &value};
    char method[] = METHOD_NAME__ADR;
    if (ACPI_FAILURE(AcpiEvaluateObjectTyped(child, method, nullptr, &buffer, ACPI_TYPE_INTEGER))) {
      continue;
    }

    auto device = static_cast<unsigned>((value.Integer.Value >> 16) & 0xffff);
    auto function = static_cast<unsigned>(value.Integer.Value & 0xffff);
    auto everyFunction = function == 0xffff;
    if ((device > 31) || ((function > 7) && !everyFunction)) {
      continue;
    }

    if ((bus == targetBus) && (device == targetDevice) &&
        ((function == targetFunction) || everyFunction)) {
      path.push_back(child);
      return true;
    }

    // A type 1 header is a bridge: its secondary and subordinate bus numbers bound what is behind.
    if (everyFunction || (readConfiguration(segment, bus, device, function, 0, 16) == 0xffff) ||
        ((readConfiguration(segment, bus, device, function, 0x0e, 8) & 0x7f) != 1)) {
      continue;
    }

    auto secondary =
        static_cast<unsigned>(readConfiguration(segment, bus, device, function, 0x19, 8));
    auto subordinate =
        static_cast<unsigned>(readConfiguration(segment, bus, device, function, 0x1a, 8));
    if ((secondary > bus) && (secondary <= targetBus) && (targetBus <= subordinate)) {
      path.push_back(child);
      return findPciNode(child, segment, secondary, requester, path);
    }
  }

  return false;
}

// The device that wakes the machine for a PCI function signaling a PME: the function's own node if
// its _PRW can wake from S3, otherwise the nearest bridge above it, ending at the host bridge,
// whose can, as Linux looks for one. A PCI Express function's PME reaches the platform through its
// root port, so firmware often describes the event on the port.
bool pciWakeDevice(const PciFunction &function, WakeDevice &wake) {
  std::vector<ACPI_HANDLE> roots;
  char hostBridge[] = "PNP0A08";
  char pciBridge[] = "PNP0A03";
  AcpiGetDevices(hostBridge, takeHandle, &roots, nullptr);
  AcpiGetDevices(pciBridge, takeHandle, &roots, nullptr);

  std::vector<ACPI_HANDLE> best;
  for (auto *root : roots) {
    if (evaluateInteger(root, METHOD_NAME__SEG) != function.segment) {
      continue;
    }

    auto first = evaluateInteger(root, METHOD_NAME__BBN);
    if (first > (function.requester >> 8)) {
      continue;
    }

    std::vector<ACPI_HANDLE> path = {root};
    auto found =
        findPciNode(root, function.segment, static_cast<unsigned>(first), function.requester, path);
    if (found || (path.size() > best.size())) {
      best = std::move(path);
    }
    if (found) {
      break;
    }
  }

  auto name = [](ACPI_HANDLE node) -> std::string {
    char path[256] = {};
    ACPI_BUFFER buffer = {sizeof(path), path};
    return ACPI_SUCCESS(AcpiGetName(node, ACPI_FULL_PATHNAME, &buffer)) ? path : "a PCI device";
  };

  for (auto at = best.rbegin(); at != best.rend(); ++at) {
    if (readWake(*at, wake)) {
      wake.what = name(*at);
      return true;
    }
  }

  // For the warning: how far the namespace went.
  wake.what = best.empty() ? std::string("no host bridge") : name(best.back());
  return false;
}

// The devices that may wake the machine: the lid, so opening it wakes a laptop that closing it
// suspended, buttons the firmware describes as devices, and the devices whose events PCI functions
// armed to signal a wake reach. A button the FADT declares as a fixed event wakes the machine
// through its enable bit, which stays set through the sleep.
std::vector<WakeDevice> wakeDevices(const std::vector<PciFunction> &wakers) {
  std::vector<WakeDevice> found;
  struct Kind {
    char identifier[8];
    const char *what;
  };
  Kind kinds[] = {
      {"PNP0C0D", "the lid"}, {"PNP0C0C", "the power button"}, {"PNP0C0E", "the sleep button"}};
  for (auto &kind : kinds) {
    WakeSearch search = {.what = kind.what, .found = &found};
    AcpiGetDevices(kind.identifier, takeWakeDevice, &search, nullptr);
  }

  for (const auto &waker : wakers) {
    WakeDevice wake = {};
    if (!pciWakeDevice(waker, wake)) {
      base::logWarning("PCI function %04x:%02x:%02x.%u cannot wake the machine: neither it nor a "
                       "bridge above it has a _PRW that wakes from S3 (the namespace reached %s).",
                       waker.segment, waker.requester >> 8, (waker.requester >> 3) & 0x1f,
                       waker.requester & 7, wake.what.c_str());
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
// only those with their wake mask set; its runtime enable, which AcpiUpdateAllGpes gave the event
// at startup, is kept and returns on waking.
void armWake(const std::vector<WakeDevice> &devices, bool arm) {
  for (const auto &device : devices) {
    if (arm) {
      auto status = AcpiSetupGpeForWake(device.device, device.gpeBlock, device.gpe);
      if (ACPI_FAILURE(status)) {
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

    allowWake(device.device, arm);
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

ACPI_STATUS enterSuspend(UINT32 pm1aControl, UINT32 pm1bControl) {
  KernelAnswer = base::systemSuspend(base::systemHandle(), pm1aControl, pm1bControl);

  // AE_CTRL_TERMINATE tells ACPICA the register write is done; it then returns success without
  // writing the registers itself.
  return (KernelAnswer == SystemCallError::kSuccess) ? AE_CTRL_TERMINATE : AE_ERROR;
}

SystemCallError suspend(const std::vector<PciFunction> &wakers) {
  // Firmware that sets the FADT's Low Power S0 Idle flag sleeps by suspending to idle, and may keep
  // a \_S3_ it does not support: the Dell XPS 13 DX13260's DSDT hard-codes \_S3_ on, and Linux's
  // S3 there never woke, from the clock or a key. So such a machine offers no S3.
  if (AcpiGbl_FADT.Flags & ACPI_FADT_LOW_POWER_S0) {
    return SystemCallError::kNoCall;
  }

  UINT8 typeA = 0;
  UINT8 typeB = 0;
  if (ACPI_FAILURE(AcpiGetSleepTypeData(ACPI_STATE_S3, &typeA, &typeB))) {
    // No \_S3_: the firmware does not offer the state.
    return SystemCallError::kNoCall;
  }

  auto waking = wakeDevices(wakers);
  armWake(waking, true);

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

  armWake(waking, false);
  return ACPI_SUCCESS(status) ? SystemCallError::kSuccess : KernelAnswer;
}
} // namespace desktop::acpi
