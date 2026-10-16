/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Brightness keys
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <algorithm>
#include <base/log.h>
#include <deque>
#include <string_view>

// The ACPI video extension's brightness notifications (ACPI specification, appendix B). Firmware
// reports a brightness key by notifying the display output device that has _BCM; the display
// adapter above it, the video bus, is where _DOS says who changes the brightness. See
// services/acpi/acpi.md.
namespace desktop::acpi {
namespace {

// Notifications on an output device: cycle, brighter, dimmer, zero and off.
constexpr UINT32 kBrightnessCycle = 0x85;
constexpr UINT32 kBrightnessUp = 0x86;
constexpr UINT32 kBrightnessDown = 0x87;

// _DOS's argument: bits 0-1 zero, so firmware switches no outputs itself, and bit 2 set, so
// firmware changes no brightness itself but notifies instead. Linux's acpi_video passes the same on
// firmware that answers _OSI for Windows 8 or later.
constexpr UINT64 kOsBrightness = 1 << 2;

// Set before the threads exist and read by them afterward.
void (*Pressed)(bool up) = nullptr;

// The devices watched, named for the log. A deque, since a handler's context points into it.
std::deque<std::string> Watched;

std::string pathOf(ACPI_HANDLE object) {
  char path[128] = {};
  ACPI_BUFFER name = {sizeof(path), path};
  if (ACPI_FAILURE(AcpiGetName(object, ACPI_FULL_PATHNAME, &name))) {
    return "?";
  }
  return path;
}

// Runs on a worker thread, as battery notifications do. Everything that reaches a watched device is
// logged: the video bus also hears output switching (0x80-0x84), and on AMD machines the adapter
// hears ATIF's 0xD0, which asks the GPU driver to act on a brightness the firmware chose.
void notified(ACPI_HANDLE, UINT32 value, void *context) {
  const auto &path = *static_cast<const std::string *>(context);
  base::logInfo("ACPI video notification %02x on %s.", value, path.c_str());
  if (!Pressed) {
    return;
  }
  if ((value == kBrightnessUp) || (value == kBrightnessCycle)) {
    Pressed(true);
  } else if (value == kBrightnessDown) {
    Pressed(false);
  }
}

void watch(ACPI_HANDLE object) {
  const auto &path = Watched.emplace_back(pathOf(object));
  auto status = AcpiInstallNotifyHandler(object, ACPI_DEVICE_NOTIFY, notified,
                                         const_cast<std::string *>(&path));
  if (ACPI_FAILURE(status)) {
    base::logWarning("Could not watch %s for brightness keys: %s", path.c_str(),
                     AcpiFormatException(status));
    Watched.pop_back();
  }
}

// Collects each _BCM method's device: the outputs whose brightness firmware can report keys for.
ACPI_STATUS takeOutput(ACPI_HANDLE method, UINT32, void *context, void **) {
  char name[5] = {};
  ACPI_BUFFER buffer = {sizeof(name), name};
  ACPI_HANDLE output = nullptr;
  if (ACPI_SUCCESS(AcpiGetName(method, ACPI_SINGLE_NAME, &buffer)) &&
      (std::string_view(name) == "_BCM") && ACPI_SUCCESS(AcpiGetParent(method, &output))) {
    static_cast<std::vector<ACPI_HANDLE> *>(context)->push_back(output);
  }
  return AE_OK;
}
} // namespace

void watchBrightnessKeys(void (*pressed)(bool up)) {
  Pressed = pressed;

  std::vector<ACPI_HANDLE> outputs;
  AcpiWalkNamespace(ACPI_TYPE_METHOD, ACPI_ROOT_OBJECT, ACPI_UINT32_MAX, takeOutput, nullptr,
                    &outputs, nullptr);

  std::vector<ACPI_HANDLE> buses;
  for (auto output : outputs) {
    watch(output);
    ACPI_HANDLE bus = nullptr;
    if (ACPI_FAILURE(AcpiGetParent(output, &bus)) ||
        (std::find(buses.begin(), buses.end(), bus) != buses.end())) {
      continue;
    }
    buses.push_back(bus);
    watch(bus);

    ACPI_OBJECT argument = {};
    argument.Type = ACPI_TYPE_INTEGER;
    argument.Integer.Value = kOsBrightness;
    ACPI_OBJECT_LIST arguments = {1, &argument};
    char method[] = "_DOS";
    auto status = AcpiEvaluateObject(bus, method, &arguments, nullptr);
    if (ACPI_FAILURE(status) && (status != AE_NOT_FOUND)) {
      base::logWarning("Telling %s the system sets the brightness failed: %s", pathOf(bus).c_str(),
                       AcpiFormatException(status));
    }
  }

  if (!outputs.empty()) {
    base::logInfo("Watching %llu display output(s) with _BCM for brightness keys.",
                  static_cast<unsigned long long>(outputs.size()));
  }
}
} // namespace desktop::acpi
