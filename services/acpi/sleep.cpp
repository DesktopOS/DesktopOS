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
#include <base/log.h>
#include <base/process.h>
#include <base/system/system.h>
#include <vector>

namespace desktop::acpi {
namespace {
// The kernel's answer to the last suspend. AcpiOsEnterSleep can only return an ACPI status, so the
// error is kept here for suspend() to report.
SystemCallError KernelAnswer = SystemCallError::kSuccess;

// A device that wakes the machine, from its _PRW: the general purpose event that signals it, the
// block that event is in (null for the FADT's), and the deepest sleep state it can wake from.
struct WakeDevice {
  ACPI_HANDLE device;
  ACPI_HANDLE gpeBlock;
  UINT32 gpe;
  const char *what;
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

// The devices that may wake the machine: the lid, so opening it wakes a laptop that closing it
// suspended, and buttons the firmware describes as devices. A button the FADT declares as a fixed
// event wakes the machine through its enable bit, which stays set through the sleep.
std::vector<WakeDevice> wakeDevices() {
  std::vector<WakeDevice> found;
  struct Kind {
    char identifier[8];
    const char *what;
  };
  Kind kinds[] = {{"PNP0C0D", "lid"}, {"PNP0C0C", "power button"}, {"PNP0C0E", "sleep button"}};
  for (auto &kind : kinds) {
    WakeSearch search = {.what = kind.what, .found = &found};
    AcpiGetDevices(kind.identifier, takeWakeDevice, &search, nullptr);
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
        base::logWarning("The %s cannot wake the machine: %s", device.what,
                         AcpiFormatException(status));
        continue;
      }
    }

    auto status =
        AcpiSetGpeWakeMask(device.gpeBlock, device.gpe, arm ? ACPI_GPE_ENABLE : ACPI_GPE_DISABLE);
    if (ACPI_FAILURE(status)) {
      base::logWarning("Setting the %s's wake event failed: %s", device.what,
                       AcpiFormatException(status));
      continue;
    }

    allowWake(device.device, arm);
    if (arm) {
      base::logDebug("The %s can wake the machine, through event %u.", device.what, device.gpe);
    }
  }
}
} // namespace

ACPI_STATUS enterSuspend(UINT32 pm1aControl, UINT32 pm1bControl) {
  KernelAnswer = base::systemSuspend(base::systemHandle(), pm1aControl, pm1bControl);

  // AE_CTRL_TERMINATE tells ACPICA the register write is done; it then returns success without
  // writing the registers itself.
  return (KernelAnswer == SystemCallError::kSuccess) ? AE_CTRL_TERMINATE : AE_ERROR;
}

SystemCallError suspend() {
  UINT8 typeA = 0;
  UINT8 typeB = 0;
  if (ACPI_FAILURE(AcpiGetSleepTypeData(ACPI_STATE_S3, &typeA, &typeB))) {
    // No \_S3_: the firmware does not offer the state.
    return SystemCallError::kNoCall;
  }

  auto waking = wakeDevices();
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
