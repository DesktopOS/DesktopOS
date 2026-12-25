/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Dell's WMI keys
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <base/log.h>
#include <cstring>
#include <span>
#include <string>

// The keys a Dell laptop's firmware reports as events of its WMI device rather than from the
// keyboard: it notifies the device with the event's number, and _WED gives what happened. See
// services/acpi/acpi.md#dells-microphone-mute-key.
namespace desktop::acpi {
namespace {
// _WDG lists what a WMI device has, 20 bytes to an entry: its GUID, for an event the notification
// that reports it, a count, and flags.
struct Entry {
  uint8_t guid[16];
  uint8_t notification;
  uint8_t reserved;
  uint8_t instances;
  uint8_t flags;
};
static_assert(sizeof(Entry) == 20);
constexpr uint8_t kEvent = 1 << 3;

// 9DBB5994-A997-11DA-B012-B622A1EF5492, as _WDG holds it: Dell's one event, for keys and more.
constexpr uint8_t kDellEvent[16] = {0x94, 0x59, 0xbb, 0x9d, 0x97, 0xa9, 0xda, 0x11,
                                    0xb0, 0x12, 0xb6, 0x22, 0xa1, 0xef, 0x54, 0x92};

// What _WED gives is 16-bit words, one record after another: how many words follow, the record's
// type, and its codes. A key pressed is a record of either type, the second with a code for each
// of several keys.
constexpr uint16_t kKey = 0x0000, kKeys = 0x0010;
constexpr uint16_t kMicrophoneMute = 0x0150;

void (*Pressed)() = nullptr;

std::string pathOf(ACPI_HANDLE object) {
  char path[128] = {};
  ACPI_BUFFER name = {sizeof(path), path};
  return ACPI_SUCCESS(AcpiGetName(object, ACPI_FULL_PATHNAME, &name)) ? path : "?";
}

void take(uint16_t type, uint16_t code) {
  if ((type == kKey || type == kKeys) && code == kMicrophoneMute) {
    Pressed();
    return;
  }
  base::logDebug("Dell WMI event %#x of type %#x, which nothing handles.", code, type);
}

void takeRecords(std::span<const uint8_t> bytes) {
  auto word = [bytes](size_t index) {
    return static_cast<uint16_t>(bytes[2 * index] | bytes[2 * index + 1] << 8);
  };
  auto words = bytes.size() / 2;
  for (size_t at = 0; at < words && word(at);) {
    auto end = at + 1 + word(at);
    if (end > words) {
      base::logDebug("A Dell WMI event is cut short.");
      return;
    }
    if (end > at + 2) {
      auto type = word(at + 1);
      auto last = type == kKeys ? end : at + 3;
      for (auto each = at + 2; each < last; ++each) {
        take(type, word(each));
      }
    }
    at = end;
  }
}

// ACPICA delivers notifications on a worker thread, which may run the interpreter.
void notified(ACPI_HANDLE object, UINT32 value, void *context) {
  if (value != reinterpret_cast<uintptr_t>(context)) {
    return;
  }
  ACPI_OBJECT number = {};
  number.Integer = {.Type = ACPI_TYPE_INTEGER, .Value = value};
  ACPI_OBJECT_LIST list = {1, &number};
  ACPI_BUFFER answer = {ACPI_ALLOCATE_BUFFER, nullptr};
  char method[] = "_WED";
  auto status = AcpiEvaluateObjectTyped(object, method, &list, &answer, ACPI_TYPE_BUFFER);
  if (ACPI_FAILURE(status)) {
    base::logWarning("Reading a Dell WMI event failed: %s", AcpiFormatException(status));
    return;
  }
  const auto &buffer = static_cast<const ACPI_OBJECT *>(answer.Pointer)->Buffer;
  takeRecords({buffer.Pointer, buffer.Length});
  ACPI_FREE(answer.Pointer);
}

ACPI_STATUS watchDevice(ACPI_HANDLE object, UINT32, void *, void **) {
  ACPI_BUFFER answer = {ACPI_ALLOCATE_BUFFER, nullptr};
  char blocks[] = "_WDG";
  if (ACPI_FAILURE(AcpiEvaluateObjectTyped(object, blocks, nullptr, &answer, ACPI_TYPE_BUFFER))) {
    return AE_OK;
  }
  const auto &buffer = static_cast<const ACPI_OBJECT *>(answer.Pointer)->Buffer;
  for (size_t at = 0; at + sizeof(Entry) <= buffer.Length; at += sizeof(Entry)) {
    Entry entry;
    memcpy(&entry, buffer.Pointer + at, sizeof(entry));
    if (!(entry.flags & kEvent) || memcmp(entry.guid, kDellEvent, sizeof(kDellEvent)) != 0) {
      continue;
    }
    auto status = AcpiInstallNotifyHandler(
        object, ACPI_DEVICE_NOTIFY, notified,
        reinterpret_cast<void *>(static_cast<uintptr_t>(entry.notification)));
    if (ACPI_FAILURE(status)) {
      base::logWarning("Could not watch %s for Dell's keys: %s", pathOf(object).c_str(),
                       AcpiFormatException(status));
      break;
    }

    // Tells the firmware a driver is listening, as Linux's WMI core does, where the device has the
    // method.
    char method[] = "WE00";
    constexpr char kDigits[] = "0123456789ABCDEF";
    method[2] = kDigits[entry.notification >> 4];
    method[3] = kDigits[entry.notification & 15];
    ACPI_OBJECT on = {};
    on.Integer = {.Type = ACPI_TYPE_INTEGER, .Value = 1};
    ACPI_OBJECT_LIST list = {1, &on};
    AcpiEvaluateObject(object, method, &list, nullptr);

    base::logInfo("Watching %s for Dell's microphone mute key.", pathOf(object).c_str());
    break;
  }
  ACPI_FREE(answer.Pointer);
  return AE_OK;
}

void find(void *) {
  char wmi[] = "PNP0C14";
  auto status = AcpiGetDevices(wmi, watchDevice, nullptr, nullptr);
  if (ACPI_FAILURE(status)) {
    base::logWarning("Finding Dell's keys failed: %s", AcpiFormatException(status));
  }
}
} // namespace

void watchDellKeys(void (*microphoneMute)()) {
  Pressed = microphoneMute;
  queueDeferred(find, nullptr);
}
} // namespace desktop::acpi
