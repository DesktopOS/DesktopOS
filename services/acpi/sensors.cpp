/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Temperatures and fans
 *   Desktop ACPI Service
 **********************************************************/
#include "../../drivers/sensors/sensors.h"
#include "acpi_int.h"
#include "acpica.h"
#include <algorithm>
#include <atomic>
#include <base/log.h>
#include <base/system/time.h>
#include <cstring>
#include <functional>

// What the firmware measures: every object with a _TMP, and the fans' speeds, by the standard's way
// where the firmware has it and by the maker's where it does not. See services/acpi/acpi.md.
namespace desktop::acpi {
namespace {

// Notifications on a thermal zone: its temperature crossed a threshold, and its trip points moved.
constexpr UINT32 kTemperatureChanged = 0x80;
constexpr UINT32 kTripPointsChanged = 0x81;

// How long fan speeds are kept. Dell's come from system management mode, which stops every
// processor while it answers.
constexpr uint64_t kFanPeriod = 2'000'000'000;

struct Temperature {
  ACPI_HANDLE object = nullptr;
  std::string name;
  std::optional<int64_t> high;
  std::optional<int64_t> critical;
};

struct Fan {
  std::string name;
  std::optional<int64_t> top;
  std::function<std::optional<int64_t>()> read;
};

// Found on first use. Only the command thread uses these, as it does the batteries.
bool Searched = false;
std::vector<Temperature> Temperatures;
std::vector<Fan> Fans;
std::vector<sensors::Reading> FanReadings;
uint64_t FansReadAt = 0;

// Set by the notify handler, on a worker thread.
std::atomic<bool> TripPointsMoved{false};

uint64_t now() {
  uint64_t nanoseconds = 0;
  base::clockGet(Clock::kMonotonic, &nanoseconds);
  return nanoseconds;
}

// Tenths of a kelvin as thousandths of a degree Celsius. Firmware adds 2732 to what its sensor
// said, so that is taken away again. Nothing for a figure that is no temperature: zero, a trip
// point the firmware turned off by putting it out of reach, and zero degrees, which is what the HP
// EliteBook 745 G6's zones say before its controller has read their sensors.
std::optional<int64_t> celsius(uint64_t kelvin) {
  constexpr uint64_t kFreezing = 2732;
  constexpr uint64_t kHottest = kFreezing + 2000;
  if ((kelvin <= kFreezing) || (kelvin > kHottest)) {
    return std::nullopt;
  }
  return static_cast<int64_t>(kelvin - kFreezing) * 100;
}

void readTripPoints(Temperature &temperature) {
  auto *object = temperature.object;
  temperature.critical = celsius(evaluateInteger(object, "_CRT"));
  temperature.high = celsius(evaluateInteger(object, "_PSV"));
  if (!temperature.high) {
    temperature.high = celsius(evaluateInteger(object, "_HOT"));
  }

  // A lower limit at or above the critical one is a lower limit nobody set.
  if (temperature.high && temperature.critical && (*temperature.high >= *temperature.critical)) {
    temperature.high.reset();
  }
}

// On a worker thread. Some firmware moves the window its controller watches from inside _TMP, as
// the HP's CPUZ and BATZ do, so a zone that says its temperature changed has to be asked for it, or
// the window stays where it was and says nothing more.
void notified(ACPI_HANDLE object, UINT32 value, void *) {
  if (value == kTemperatureChanged) {
    evaluateInteger(object, "_TMP");
  } else if (value == kTripPointsChanged) {
    TripPointsMoved = true;
  }
}

std::string nameOf(ACPI_HANDLE object, UINT32 form) {
  char name[128] = {};
  ACPI_BUFFER buffer = {sizeof(name), name};
  return ACPI_SUCCESS(AcpiGetName(object, form, &buffer)) ? name : "";
}

// What _STR says the object is, without the word the reading's kind already says, or nothing where
// there is no _STR or it is not plain text.
std::string described(ACPI_HANDLE object) {
  ACPI_BUFFER answer = {ACPI_ALLOCATE_BUFFER, nullptr};
  char method[] = "_STR";
  if (ACPI_FAILURE(AcpiEvaluateObjectTyped(object, method, nullptr, &answer, ACPI_TYPE_BUFFER))) {
    return {};
  }

  // UTF-16, little-endian.
  const auto &buffer = static_cast<const ACPI_OBJECT *>(answer.Pointer)->Buffer;
  std::string text;
  for (UINT32 at = 0; at + 1 < buffer.Length; at += 2) {
    auto unit = static_cast<unsigned>(buffer.Pointer[at] | (buffer.Pointer[at + 1] << 8));
    if (!unit) {
      break;
    }
    if ((unit < 0x20) || (unit >= 0x7f)) {
      text.clear();
      break;
    }
    text += static_cast<char>(unit);
  }
  ACPI_FREE(answer.Pointer);

  for (const char *word : {" temperature", " Temperature"}) {
    if (text.ends_with(word)) {
      text.resize(text.size() - strlen(word));
    }
  }
  return text;
}

ACPI_STATUS takeNamed(ACPI_HANDLE object, UINT32, void *context, void **) {
  auto &found = *static_cast<std::vector<ACPI_HANDLE> *>(context);
  ACPI_HANDLE parent = nullptr;
  if ((nameOf(object, ACPI_SINGLE_NAME) == "_TMP") &&
      ACPI_SUCCESS(AcpiGetParent(object, &parent))) {
    found.push_back(parent);
  }
  return AE_OK;
}

// Whether the object's _STA, if it has one, says it is there and working.
bool present(ACPI_HANDLE object) {
  ACPI_HANDLE status = nullptr;
  char method[] = "_STA";
  if (ACPI_FAILURE(AcpiGetHandle(object, method, &status))) {
    return true;
  }
  constexpr uint64_t kPresent = 1 << 0;
  return (evaluateInteger(object, "_STA") & kPresent) != 0;
}

void findTemperatures() {
  std::vector<ACPI_HANDLE> found;
  for (ACPI_OBJECT_TYPE type : {ACPI_TYPE_METHOD, ACPI_TYPE_INTEGER}) {
    AcpiWalkNamespace(type, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX, takeNamed, nullptr, &found, nullptr);
  }

  for (auto object : found) {
    if (!present(object)) {
      continue;
    }

    Temperature temperature = {
        .object = object, .name = described(object), .high = {}, .critical = {}};
    if (temperature.name.empty()) {
      temperature.name = nameOf(object, ACPI_SINGLE_NAME);
    }
    if (std::any_of(Temperatures.begin(), Temperatures.end(),
                    [&](const Temperature &other) { return other.name == temperature.name; })) {
      temperature.name = nameOf(object, ACPI_FULL_PATHNAME);
    }
    readTripPoints(temperature);
    Temperatures.push_back(std::move(temperature));

    ACPI_OBJECT_TYPE type = ACPI_TYPE_ANY;
    if (ACPI_SUCCESS(AcpiGetType(object, &type)) && (type == ACPI_TYPE_THERMAL)) {
      auto status = AcpiInstallNotifyHandler(object, ACPI_DEVICE_NOTIFY, notified, nullptr);
      if (ACPI_FAILURE(status)) {
        base::logWarning("Could not watch a thermal zone: %s", AcpiFormatException(status));
      }
    }
  }
}

// The standard's fans: _FST is a revision, how hard the fan is driven, and its speed.
std::optional<int64_t> standardSpeed(ACPI_HANDLE fan) {
  constexpr unsigned kSpeed = 2;
  constexpr uint32_t kUnknown = 0xffffffff;

  ACPI_BUFFER answer = {ACPI_ALLOCATE_BUFFER, nullptr};
  char method[] = "_FST";
  if (ACPI_FAILURE(AcpiEvaluateObjectTyped(fan, method, nullptr, &answer, ACPI_TYPE_PACKAGE))) {
    return std::nullopt;
  }

  std::optional<int64_t> speed;
  const auto &package = static_cast<const ACPI_OBJECT *>(answer.Pointer)->Package;
  if ((package.Count > kSpeed) && (package.Elements[kSpeed].Type == ACPI_TYPE_INTEGER) &&
      (static_cast<uint32_t>(package.Elements[kSpeed].Integer.Value) != kUnknown)) {
    speed = static_cast<int64_t>(package.Elements[kSpeed].Integer.Value);
  }
  ACPI_FREE(answer.Pointer);
  return speed;
}

ACPI_STATUS takeStandardFan(ACPI_HANDLE object, UINT32, void *, void **) {
  ACPI_HANDLE status = nullptr;
  char method[] = "_FST";
  if (ACPI_SUCCESS(AcpiGetHandle(object, method, &status))) {
    Fans.push_back({.name = "Fan", .top = {}, .read = [object] { return standardSpeed(object); }});
  }
  return AE_OK;
}

// HP's, on the EliteBook 745 G6: the fan's speed and the one its controller is aiming for, which
// two methods beside the thermal zones work out from the controller's registers.
void findHpFan() {
  for (const auto &[path, name] :
       {std::pair{"\\_TZ.GFRM", "Fan"}, std::pair{"\\_TZ.GTRM", "Fan target"}}) {
    ACPI_HANDLE method = nullptr;
    ACPI_DEVICE_INFO *information = nullptr;
    if (ACPI_FAILURE(AcpiGetHandle(nullptr, ACPI_STRING(path), &method)) ||
        ACPI_FAILURE(AcpiGetObjectInfo(method, &information))) {
      continue;
    }
    auto takesNothing = (information->Type == ACPI_TYPE_METHOD) && !information->ParamCount;
    ACPI_FREE(information);
    if (takesNothing) {
      Fans.push_back({.name = name, .top = {}, .read = [path] {
                        return std::optional(static_cast<int64_t>(evaluateInteger(nullptr, path)));
                      }});
    }
  }
}

// Dell's, on the XPS 13 DX13260: a WMI method that passes four registers to the firmware's system
// management mode and gives back what it left in them. Linux's dell_smm_hwmon uses the same method
// and the same functions.
constexpr uint32_t kDellFanSpeed = 0x02a3;
constexpr uint32_t kDellFanNominalSpeed = 0x04a3;

// The index of the fan's fastest setting, and the most fans asked about.
constexpr uint32_t kDellFastest = 2;
constexpr uint32_t kDellMaxFans = 4;

// Speeds are in units of 30 RPM on older machines and of one on newer. A fastest speed above this
// is already in RPM.
constexpr int64_t kDellUnit = 30;
constexpr int64_t kDellMostUnits = 1000;

// F1DDEE52-063C-4784-A11E-8A06684B9B01 as _WDG holds it, followed by the method it names: WMDM.
constexpr uint8_t kDellMethod[] = {0x52, 0xee, 0xdd, 0xf1, 0x3c, 0x06, 0x84, 0x47, 0xa1,
                                   0x1e, 0x8a, 0x06, 0x68, 0x4b, 0x9b, 0x01, 'D',  'M'};
constexpr size_t kGuidBlockSize = 20;

std::optional<uint32_t> dellCall(ACPI_HANDLE device, uint32_t function, uint32_t argument) {
  struct Register {
    uint32_t size = sizeof(uint32_t);
    uint32_t value = 0;
  };
  Register registers[4] = {{.value = function}, {.value = argument}, {}, {}};

  constexpr UINT64 kExecute = 1;
  ACPI_OBJECT arguments[3] = {};
  arguments[0].Integer = {.Type = ACPI_TYPE_INTEGER, .Value = 0};
  arguments[1].Integer = {.Type = ACPI_TYPE_INTEGER, .Value = kExecute};
  arguments[2].Buffer = {.Type = ACPI_TYPE_BUFFER,
                         .Length = sizeof(registers),
                         .Pointer = reinterpret_cast<UINT8 *>(registers)};
  ACPI_OBJECT_LIST list = {3, arguments};

  ACPI_BUFFER answer = {ACPI_ALLOCATE_BUFFER, nullptr};
  char method[] = "WMDM";
  if (ACPI_FAILURE(AcpiEvaluateObjectTyped(device, method, &list, &answer, ACPI_TYPE_BUFFER))) {
    return std::nullopt;
  }

  Register first = {};
  const auto &buffer = static_cast<const ACPI_OBJECT *>(answer.Pointer)->Buffer;
  auto whole = buffer.Length >= sizeof(first);
  if (whole) {
    memcpy(&first, buffer.Pointer, sizeof(first));
  }
  ACPI_FREE(answer.Pointer);

  // A function the firmware does not have leaves the register alone or sets its low half to ones.
  if (!whole || (first.size != sizeof(uint32_t)) || (first.value == function) ||
      ((first.value & 0xffff) == 0xffff)) {
    return std::nullopt;
  }
  return first.value;
}

ACPI_STATUS takeDellDevice(ACPI_HANDLE object, UINT32, void *context, void **) {
  // Asked first, since the machine's _WDG sleeps for half a second.
  ACPI_HANDLE method = nullptr;
  char name[] = "WMDM";
  if (ACPI_FAILURE(AcpiGetHandle(object, name, &method))) {
    return AE_OK;
  }

  ACPI_BUFFER answer = {ACPI_ALLOCATE_BUFFER, nullptr};
  char blocks[] = "_WDG";
  if (ACPI_FAILURE(AcpiEvaluateObjectTyped(object, blocks, nullptr, &answer, ACPI_TYPE_BUFFER))) {
    return AE_OK;
  }
  const auto &buffer = static_cast<const ACPI_OBJECT *>(answer.Pointer)->Buffer;
  for (size_t at = 0; at + kGuidBlockSize <= buffer.Length; at += kGuidBlockSize) {
    if (memcmp(buffer.Pointer + at, kDellMethod, sizeof(kDellMethod)) == 0) {
      *static_cast<ACPI_HANDLE *>(context) = object;
    }
  }
  ACPI_FREE(answer.Pointer);
  return AE_OK;
}

void findDellFans() {
  ACPI_HANDLE device = nullptr;
  char wmi[] = "PNP0C14";
  AcpiGetDevices(wmi, takeDellDevice, &device, nullptr);
  if (!device) {
    return;
  }

  auto began = now();
  for (uint32_t fan = 0; fan < kDellMaxFans; ++fan) {
    auto fastest = dellCall(device, kDellFanNominalSpeed, fan | (kDellFastest << 8));
    if (!fastest || !(*fastest & 0xffff)) {
      continue;
    }
    int64_t nominal = *fastest & 0xffff;
    auto unit = (nominal > kDellMostUnits) ? int64_t{1} : kDellUnit;
    Fans.push_back({.name = "Fan",
                    .top = nominal * unit,
                    .read = [device, fan, unit]() -> std::optional<int64_t> {
                      auto speed = dellCall(device, kDellFanSpeed, fan);
                      return speed ? std::optional(int64_t{*speed & 0xffff} * unit) : std::nullopt;
                    }});
  }
  base::logInfo("Dell's firmware answered %u fan question(s) in %llu us.", kDellMaxFans,
                static_cast<unsigned long long>((now() - began) / 1000));
}

void discover() {
  if (Searched) {
    return;
  }
  Searched = true;

  findTemperatures();

  char fan[] = "PNP0C0B";
  AcpiGetDevices(fan, takeStandardFan, nullptr, nullptr);
  if (Fans.empty()) {
    findHpFan();
  }
  if (Fans.empty()) {
    findDellFans();
  }

  // Several fans by the same name are told apart by number.
  auto unnumbered =
      std::count_if(Fans.begin(), Fans.end(), [](const Fan &each) { return each.name == "Fan"; });
  if (unnumbered > 1) {
    unsigned number = 0;
    for (auto &each : Fans) {
      if (each.name == "Fan") {
        each.name += " " + std::to_string(++number);
      }
    }
  }

  base::logInfo("The firmware measures %llu temperature(s) and %llu fan speed(s).",
                static_cast<unsigned long long>(Temperatures.size()),
                static_cast<unsigned long long>(Fans.size()));
}
} // namespace

std::vector<sensors::Reading> readSensors() {
  discover();

  auto moved = TripPointsMoved.exchange(false);
  std::vector<sensors::Reading> readings;
  for (auto &temperature : Temperatures) {
    if (moved) {
      readTripPoints(temperature);
    }
    if (auto value = celsius(evaluateInteger(temperature.object, "_TMP"))) {
      readings.push_back({.name = temperature.name,
                          .kind = ::SensorKind::TEMPERATURE,
                          .value = *value,
                          .text = {},
                          .high = temperature.high,
                          .critical = temperature.critical});
    }
  }

  auto time = now();
  if (!FansReadAt || (time - FansReadAt >= kFanPeriod)) {
    FansReadAt = time;
    FanReadings.clear();
    for (const auto &fan : Fans) {
      if (auto speed = fan.read()) {
        FanReadings.push_back({.name = fan.name,
                               .kind = ::SensorKind::FAN,
                               .value = *speed,
                               .text = {},
                               .high = fan.top,
                               .critical = {}});
      }
    }
  }
  readings.insert(readings.end(), FanReadings.begin(), FanReadings.end());
  return readings;
}
} // namespace desktop::acpi
