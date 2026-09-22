/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Batteries and the AC adapter
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <base/log.h>

// What the firmware says about the machine's power, decoded once.
//
// This is the device class the note on Acpi.evaluate argues for: the third element of _BST is the
// remaining capacity and _BIX is _BIF with a revision in front of it and six fields inserted into
// the middle, and a caller that had to know either is a caller this service should have spared.
//
// Neither QEMU machine this builds for has a battery or an AC adapter, so nothing below runs on
// either: what is written here is the specification's decoding, in the same position as the
// Embedded Controller. See services/acpi/acpi.md.
namespace desktop::acpi {
namespace {

// What the firmware writes for a figure it does not have. A rate of this is why `seconds` is zero
// rather than enormous.
constexpr uint32_t kUnknown = 0xffffffff;

// _STA's battery bit. The other bits say the device is there; this one says a battery is in it, and
// a bay somebody has emptied is a device that is present and a battery that is not.
constexpr uint64_t kBatteryPresent = 0x10;

// _BST's state word.
constexpr uint64_t kDischarging = 1 << 0;
constexpr uint64_t kCharging = 1 << 1;
constexpr uint64_t kCritical = 1 << 2;

// What the firmware notifies a battery or an adapter with: the readings changed, or the description
// of the battery itself did. Both mean read everything again.
constexpr UINT32 kStatusChanged = 0x80;
constexpr UINT32 kInformationChanged = 0x81;

// Where _BIF and _BIX keep the same fields. _BIX puts a revision first and adds six more between
// the low-capacity warning and the granularities, so every index past that differs by seven.
struct InformationLayout {
  unsigned powerUnit;
  unsigned designCapacity;
  unsigned lastFull;
  unsigned model;
  unsigned serial;
  unsigned minimumElements;
};

constexpr InformationLayout kBifLayout = {0, 1, 2, 9, 10, 13};
constexpr InformationLayout kBixLayout = {1, 2, 3, 16, 17, 20};

// The devices, found on the first call that wants them. Written and read only by the command
// thread, which is the one thread that runs the interpreter after event delivery starts, so there
// is nothing here two threads reach at once.
std::vector<ACPI_HANDLE> Batteries;
ACPI_HANDLE Adapter = nullptr;
bool Searched = false;

// Set before the threads exist and read by them afterwards. A plain pointer because it is written
// once, during bring-up, and never again.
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

  // A firmware may answer either, and a buffer holding text is how several of them spell a model
  // number. Anything else is left empty rather than printed as a number nobody can read.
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

// Reads a package method and hands the caller the object. The buffer is ACPICA's and the caller
// frees it; the length is the firmware's to choose, so it cannot be one on the stack.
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

// _BIX where the firmware has one and _BIF where it does not. What differs between them is where
// the fields are, which is the whole of why the layout travels with the package.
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
    // Short of what the revision it claims to be requires. Refused rather than read as far as it
    // goes: the fields after the missing one would be read at the wrong indices, which is worse
    // than no reading at all.
    ACPI_FREE(held.Pointer);
    return false;
  }

  reading.milliwattHours = integerAt(package, layout->powerUnit) == 0;
  reading.designCapacity = static_cast<uint32_t>(integerAt(package, layout->designCapacity));
  reading.lastFull = static_cast<uint32_t>(integerAt(package, layout->lastFull));
  reading.model = stringAt(package, layout->model);
  reading.serial = stringAt(package, layout->serial);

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

  ACPI_FREE(held.Pointer);
  return true;
}

// Runs on a worker thread: ACPICA hands a notification to AcpiOsExecute rather than calling it
// where the interrupt arrived, which is what keeps this off the thread holding the interpreter.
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
  // The first one. A machine with two mains inputs would need _PSR from each and a rule for
  // disagreement, and no such machine has been seen here.
  if (!Adapter) {
    Adapter = object;
  }

  return AE_OK;
}

void watchDevice(ACPI_HANDLE object) {
  auto status = AcpiInstallNotifyHandler(object, ACPI_DEVICE_NOTIFY, notified, nullptr);
  if (ACPI_FAILURE(status)) {
    // Not fatal, and not silent. The poll in the Power service is what covers a device that cannot
    // be watched, so what is lost is promptness rather than the reading.
    base::logWarning("A power device cannot be watched: %s", AcpiFormatException(status));
  }
}
} // namespace

void setPowerChangeHandler(void (*changed)()) { Changed = changed; }

namespace {
// Finds the devices, once, on the thread that is already holding the interpreter.
//
// **Not at start-up.** AcpiGetDevices evaluates _STA, which is AML, and after startEventDelivery
// the executor thread is not allowed to run the interpreter -- see the threading rule in
// services/acpi/acpi.md. Doing it here means the search and the notify handlers happen on the
// command thread, and a machine nobody has asked about its batteries never evaluates any of it.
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

    // A device with no _STA is present by definition, which is what the specification says about
    // every device object: the method exists to say otherwise.
    bool answered = false;
    auto status = evaluateNumber(object, "_STA", answered);
    reading.installed = !answered || ((status & kBatteryPresent) != 0);

    // Nothing else is worth asking about a bay with nothing in it, and asking anyway is how a
    // firmware is made to answer with a package of unknowns.
    if (reading.installed && readInformation(object, reading)) {
      readState(object, reading);

      if (reading.lastFull && (reading.lastFull != kUnknown)) {
        auto percent = (static_cast<uint64_t>(reading.remaining) * 100) / reading.lastFull;
        reading.percent = static_cast<uint8_t>(percent > 100 ? 100 : percent);
      }

      // Only at a rate the firmware gave. What is left at an unknown rate is a division nobody
      // should publish, so the field stays zero and a caller draws no time.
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

  // An adapter whose _PSR will not evaluate is one this cannot speak for. Reported as absent rather
  // than as unplugged: those are different machines and only one of them is running on a battery.
  return answered;
}
} // namespace desktop::acpi
