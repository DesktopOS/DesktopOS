/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Batteries and the AC adapter
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <base/log.h>

// The firmware's power information, decoded in one place.
//
// This is the device-class method the note on Acpi.evaluate calls for: callers should not need to
// know that _BST's third element is the remaining capacity, or that _BIX is _BIF with a revision
// prepended and six fields inserted in the middle.
namespace desktop::acpi {
namespace {

// The firmware's value for an unknown figure. An unknown rate is why `seconds` is zero rather than
// huge.
constexpr uint32_t kUnknown = 0xffffffff;

// _STA's battery-present bit. The other bits say the device exists; this says a battery is in it,
// so an empty bay is a present device without a battery.
constexpr uint64_t kBatteryPresent = 0x10;

// _BST's state word.
constexpr uint64_t kDischarging = 1 << 0;
constexpr uint64_t kCharging = 1 << 1;
constexpr uint64_t kCritical = 1 << 2;

// Notifications for a battery or adapter: the readings changed, or the battery's description did.
// Both mean rereading everything.
constexpr UINT32 kStatusChanged = 0x80;
constexpr UINT32 kInformationChanged = 0x81;

// Field positions shared by _BIF and _BIX. _BIX adds a revision first and six fields between the
// low-capacity warning and the granularities, so every later index differs by seven.
struct InformationLayout {
  unsigned powerUnit;
  unsigned designCapacity;
  unsigned lastFull;
  unsigned model;
  unsigned serial;
  unsigned minimumElements;
};

// How often the battery has been charged and discharged, one of the six _BIX adds.
constexpr unsigned kBixCycles = 8;

constexpr InformationLayout kBifLayout = {0, 1, 2, 9, 10, 13};
constexpr InformationLayout kBixLayout = {1, 2, 3, 16, 17, 20};

// The devices, found on first use. Only the command thread reads or writes this, and it is the only
// thread running the interpreter after event delivery starts, so there is no concurrent access.
std::vector<ACPI_HANDLE> Batteries;
ACPI_HANDLE Adapter = nullptr;
bool Searched = false;

// Set before the threads exist and read by them afterward. A plain pointer, since it is written
// once during bring-up.
void (*Changed)() = nullptr;

uint64_t integerAt(const ACPI_OBJECT &package, unsigned index) {
  if (index >= package.Package.Count) {
    return 0;
  }

  const auto &element = package.Package.Elements[index];
  return (element.Type == ACPI_TYPE_INTEGER) ? element.Integer.Value : 0;
}

std::string stringAt(const ACPI_OBJECT &package, unsigned index) {
  if (index >= package.Package.Count) {
    return {};
  }

  // Firmware may return either, and several encode a model number as a buffer of text. Anything
  // else is left empty rather than shown as an unreadable number.
  const auto &element = package.Package.Elements[index];
  if (element.Type == ACPI_TYPE_STRING) {
    return element.String.Pointer ? std::string(element.String.Pointer) : std::string();
  }

  if ((element.Type == ACPI_TYPE_BUFFER) && element.Buffer.Pointer) {
    return std::string(
        reinterpret_cast<const char *>(element.Buffer.Pointer),
        strnlen(reinterpret_cast<const char *>(element.Buffer.Pointer), element.Buffer.Length));
  }

  return {};
}

// Evaluates a package method and returns the object. The buffer is ACPICA's and the caller frees
// it; the firmware chooses the length, so it cannot be a stack buffer.
bool evaluatePackage(ACPI_HANDLE object, const char *name, ACPI_BUFFER &into) {
  into = {ACPI_ALLOCATE_BUFFER, nullptr};
  if (ACPI_FAILURE(AcpiEvaluateObject(object, const_cast<char *>(name), nullptr, &into))) {
    return false;
  }

  auto *answer = static_cast<ACPI_OBJECT *>(into.Pointer);
  if (!answer || (answer->Type != ACPI_TYPE_PACKAGE)) {
    ACPI_FREE(into.Pointer);
    into.Pointer = nullptr;
    return false;
  }

  return true;
}

uint64_t evaluateNumber(ACPI_HANDLE object, const char *name, bool &answered) {
  ACPI_OBJECT value = {};
  ACPI_BUFFER buffer = {sizeof(value), &value};
  auto status = AcpiEvaluateObjectTyped(object, const_cast<char *>(name), nullptr, &buffer,
                                        ACPI_TYPE_INTEGER);
  answered = ACPI_SUCCESS(status);
  return answered ? value.Integer.Value : 0;
}

// _BIX where the firmware provides it, otherwise _BIF. They differ in field positions, which is why
// the layout is returned with the package.
bool readInformation(ACPI_HANDLE object, BatteryReading &reading) {
  ACPI_BUFFER held = {};
  const InformationLayout *layout = nullptr;

  if (evaluatePackage(object, "_BIX", held)) {
    layout = &kBixLayout;
  } else if (evaluatePackage(object, "_BIF", held)) {
    layout = &kBifLayout;
  } else {
    return false;
  }

  const auto &package = *static_cast<const ACPI_OBJECT *>(held.Pointer);
  if (package.Package.Count < layout->minimumElements) {
    // Shorter than its claimed revision requires. Rejected rather than partially read, since later
    // fields would be read from the wrong indices, which is worse than no reading.
    ACPI_FREE(held.Pointer);
    return false;
  }

  reading.milliwattHours = integerAt(package, layout->powerUnit) == 0;
  reading.designCapacity = static_cast<uint32_t>(integerAt(package, layout->designCapacity));
  reading.lastFull = static_cast<uint32_t>(integerAt(package, layout->lastFull));
  reading.model = stringAt(package, layout->model);
  reading.serial = stringAt(package, layout->serial);
  if (layout == &kBixLayout) {
    auto cycles = static_cast<uint32_t>(integerAt(package, kBixCycles));
    reading.cycles = (cycles == kUnknown) ? 0 : cycles;
  }

  ACPI_FREE(held.Pointer);
  return true;
}

bool readState(ACPI_HANDLE object, BatteryReading &reading) {
  ACPI_BUFFER held = {};
  if (!evaluatePackage(object, "_BST", held)) {
    return false;
  }

  const auto &package = *static_cast<const ACPI_OBJECT *>(held.Pointer);
  if (package.Package.Count < 4) {
    ACPI_FREE(held.Pointer);
    return false;
  }

  auto state = integerAt(package, 0);
  reading.discharging = (state & kDischarging) != 0;
  reading.charging = (state & kCharging) != 0;
  reading.critical = (state & kCritical) != 0;

  auto rate = static_cast<uint32_t>(integerAt(package, 1));
  reading.rate = (rate == kUnknown) ? 0 : rate;

  auto remaining = static_cast<uint32_t>(integerAt(package, 2));
  reading.remaining = (remaining == kUnknown) ? 0 : remaining;

  auto voltage = static_cast<uint32_t>(integerAt(package, 3));
  reading.voltage = (voltage == kUnknown) ? 0 : voltage;

  ACPI_FREE(held.Pointer);
  return true;
}

// Runs on a worker thread: ACPICA passes notifications to AcpiOsExecute rather than calling them in
// the interrupt handler, keeping this off the thread holding the interpreter.
void notified(ACPI_HANDLE, UINT32 value, void *) {
  if ((value != kStatusChanged) && (value != kInformationChanged)) {
    return;
  }

  if (Changed) {
    Changed();
  }
}

ACPI_STATUS takeBattery(ACPI_HANDLE object, UINT32, void *, void **) {
  Batteries.push_back(object);
  return AE_OK;
}

ACPI_STATUS takeAdapter(ACPI_HANDLE object, UINT32, void *, void **) {
  // The first adapter only. A machine with two mains inputs would need _PSR from each and a rule
  // for disagreement; none has been seen.
  if (!Adapter) {
    Adapter = object;
  }

  return AE_OK;
}

void watchDevice(ACPI_HANDLE object) {
  auto status = AcpiInstallNotifyHandler(object, ACPI_DEVICE_NOTIFY, notified, nullptr);
  if (ACPI_FAILURE(status)) {
    // Not fatal, but reported. The Power service's poll covers devices that cannot be watched, so
    // only promptness is lost.
    base::logWarning("Could not watch a power device: %s", AcpiFormatException(status));
  }
}
} // namespace

void setPowerChangeHandler(void (*changed)()) { Changed = changed; }

namespace {
// Finds the devices once, on the thread already holding the interpreter.
//
// Not at startup: AcpiGetDevices evaluates _STA, which is AML, and after startEventDelivery the
// executor thread may not run the interpreter (see the threading rule in services/acpi/acpi.md).
// Searching here keeps the search and notify handlers on the command thread, and a machine never
// asked about batteries evaluates none of it.
void discover() {
  if (Searched) {
    return;
  }

  Searched = true;

  char battery[] = "PNP0C0A";
  AcpiGetDevices(battery, takeBattery, nullptr, nullptr);

  char adapter[] = "ACPI0003";
  AcpiGetDevices(adapter, takeAdapter, nullptr, nullptr);

  for (auto object : Batteries) {
    watchDevice(object);
  }

  if (Adapter) {
    watchDevice(Adapter);
  }

  base::logInfo("The namespace describes %llu battery(s) and %s AC adapter.",
                static_cast<unsigned long long>(Batteries.size()), Adapter ? "an" : "no");
}
} // namespace

void readBatteries(std::vector<BatteryReading> &into) {
  discover();

  for (auto object : Batteries) {
    BatteryReading reading;

    char path[128] = {};
    ACPI_BUFFER name = {sizeof(path), path};
    if (ACPI_SUCCESS(AcpiGetName(object, ACPI_FULL_PATHNAME, &name))) {
      reading.path = path;
    }

    // A device with no _STA is present, per the specification; the method exists to report
    // otherwise.
    bool answered = false;
    auto status = evaluateNumber(object, "_STA", answered);
    reading.installed = !answered || ((status & kBatteryPresent) != 0);

    // Nothing else is worth querying for an empty bay, and doing so makes firmware return a package
    // of unknowns.
    if (reading.installed && readInformation(object, reading)) {
      readState(object, reading);

      if (reading.lastFull && (reading.lastFull != kUnknown)) {
        auto percent = (static_cast<uint64_t>(reading.remaining) * 100) / reading.lastFull;
        reading.percent = static_cast<uint8_t>(percent > 100 ? 100 : percent);
      }

      // Only with a rate the firmware reported. Time remaining at an unknown rate is meaningless,
      // so the field stays zero and callers show no time.
      if (reading.rate) {
        auto charge =
            reading.charging
                ? (reading.lastFull > reading.remaining ? reading.lastFull - reading.remaining : 0)
                : reading.remaining;
        reading.seconds =
            static_cast<uint32_t>((static_cast<uint64_t>(charge) * 3600) / reading.rate);
      }
    }

    into.push_back(std::move(reading));
  }
}

bool readAcAdapter(bool &online) {
  discover();

  online = false;
  if (!Adapter) {
    return false;
  }

  bool answered = false;
  online = evaluateNumber(Adapter, "_PSR", answered) != 0;

  // An adapter whose _PSR fails to evaluate is reported as absent rather than unplugged, since only
  // an unplugged machine is running on battery.
  return answered;
}
} // namespace desktop::acpi
