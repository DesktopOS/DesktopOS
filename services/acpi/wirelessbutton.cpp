/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Wireless radio button
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <atomic>
#include <base/log.h>
#include <vector>

namespace desktop::acpi {
namespace {
// The devices Linux's wireless-hotkey driver binds: HP's, and two other vendors' with the same
// contract. Each notifies 0x80 when the key that turns the radios off and on is pressed, and
// changes nothing itself.
// Not const, since AcpiGetDevices takes a mutable string.
char Identifiers[][9] = {"HPQ6001", "WSTADEF", "AMDI0051"};

void (*Pressed)() = nullptr;

// Found before event delivery starts; afterward only read.
std::vector<ACPI_HANDLE> Buttons;

// Presses since the service started, counted before they are reported.
std::atomic<uint64_t> Presses = 0;

// ACPICA delivers notifications on a worker thread.
void notified(ACPI_HANDLE, UINT32 value, void *) {
  if (value == 0x80) {
    Presses.fetch_add(1, std::memory_order_acq_rel);
    if (Pressed) {
      Pressed();
    }
  }
}

ACPI_STATUS watchButton(ACPI_HANDLE object, UINT32, void *identifier, void **) {
  // Any number: a machine with two would have each press either.
  auto status = AcpiInstallNotifyHandler(object, ACPI_DEVICE_NOTIFY, notified, nullptr);
  if (ACPI_FAILURE(status)) {
    base::logWarning("Could not watch the wireless button %s: %s",
                     static_cast<const char *>(identifier), AcpiFormatException(status));
  } else {
    base::logInfo("Watching the wireless button %s.", static_cast<const char *>(identifier));
    Buttons.push_back(object);
  }
  return AE_OK;
}
} // namespace

void watchWirelessButton(void (*pressed)()) {
  Pressed = pressed;
  for (auto *identifier : Identifiers) {
    auto status = AcpiGetDevices(identifier, watchButton, identifier, nullptr);
    if (ACPI_FAILURE(status)) {
      base::logWarning("Finding wireless buttons failed: %s", AcpiFormatException(status));
    }
  }
}

bool readWirelessButton(uint64_t &presses) {
  presses = Presses.load(std::memory_order_acquire);
  return !Buttons.empty();
}

bool setWirelessLight(bool on) {
  auto lit = false;
  for (auto *button : Buttons) {
    ACPI_OBJECT argument = {};
    argument.Type = ACPI_TYPE_INTEGER;
    argument.Integer.Value = on ? 1 : 0;
    ACPI_OBJECT_LIST arguments = {1, &argument};
    char method[] = "WLED";
    auto status = AcpiEvaluateObject(button, method, &arguments, nullptr);
    if (ACPI_SUCCESS(status)) {
      lit = true;
    } else if (status != AE_NOT_FOUND) {
      base::logWarning("Setting the wireless light failed: %s", AcpiFormatException(status));
    }
  }
  return lit;
}
} // namespace desktop::acpi
