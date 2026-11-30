/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel HID event device
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <base/log.h>
#include <vector>

namespace desktop::acpi {
namespace {
// The devices Linux's intel-hid driver binds: Intel's HID event filter, through which firmware on
// many Intel laptops reports the power button and some keys instead of a fixed event or a PNP0C0C
// device. Not const, since AcpiGetDevices takes a mutable string.
char Identifiers[][9] = {"INT33D5",  "INTC1051", "INTC1054", "INTC1070", "INTC1076", "INTC1077",
                         "INTC1078", "INTC107B", "INTC10CB", "INTC10CC", "INTC10F1"};

// The button array's power button pressed and released, and a HID event, whose code HDEM gives.
constexpr UINT32 kPowerPressed = 0xce;
constexpr UINT32 kPowerReleased = 0xcf;
constexpr UINT32 kHidEvent = 0xc0;

void (*PowerPressed)() = nullptr;

// Found before event delivery starts; afterward only read.
std::vector<ACPI_HANDLE> Devices;

// ACPICA delivers notifications on a worker thread, which may run the interpreter.
void notified(ACPI_HANDLE object, UINT32 value, void *) {
  if (value == kPowerPressed) {
    if (PowerPressed) {
      PowerPressed();
    }
    return;
  }

  if (value == kPowerReleased) {
    return;
  }

  if (value == kHidEvent) {
    ACPI_OBJECT code = {};
    ACPI_BUFFER buffer = {sizeof(code), &code};
    char method[] = "HDEM";
    if (ACPI_SUCCESS(
            AcpiEvaluateObjectTyped(object, method, nullptr, &buffer, ACPI_TYPE_INTEGER))) {
      base::logDebug("Intel HID event %#llx, which nothing handles.",
                     static_cast<unsigned long long>(code.Integer.Value));
    }
    return;
  }

  base::logDebug("Intel HID notification %#x, which nothing handles.", value);
}

ACPI_STATUS watchDevice(ACPI_HANDLE object, UINT32, void *identifier, void **) {
  auto status = AcpiInstallNotifyHandler(object, ACPI_DEVICE_NOTIFY, notified, nullptr);
  if (ACPI_FAILURE(status)) {
    base::logWarning("Could not watch the Intel HID event device %s: %s",
                     static_cast<const char *>(identifier), AcpiFormatException(status));
    return AE_OK;
  }

  // Tells the firmware a driver is listening, as Linux's intel-hid does (HDSM 1), where the device
  // has the method.
  ACPI_HANDLE ready = nullptr;
  char method[] = "HDSM";
  if (ACPI_SUCCESS(AcpiGetHandle(object, method, &ready))) {
    ACPI_OBJECT argument = {};
    argument.Type = ACPI_TYPE_INTEGER;
    argument.Integer.Value = 1;
    ACPI_OBJECT_LIST list = {1, &argument};
    AcpiEvaluateObject(ready, nullptr, &list, nullptr);
  }

  base::logInfo("Watching the Intel HID event device %s for the power button.",
                static_cast<const char *>(identifier));
  Devices.push_back(object);
  return AE_OK;
}
} // namespace

void watchHidEvents(void (*powerPressed)()) {
  PowerPressed = powerPressed;
  for (auto *identifier : Identifiers) {
    auto status = AcpiGetDevices(identifier, watchDevice, identifier, nullptr);
    if (ACPI_FAILURE(status)) {
      base::logWarning("Finding Intel HID event devices failed: %s", AcpiFormatException(status));
    }
  }
}
} // namespace desktop::acpi
