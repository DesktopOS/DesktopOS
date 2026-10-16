/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Laptop lid
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <base/log.h>

namespace desktop::acpi {
namespace {
// Found before event delivery starts; afterward only the command thread evaluates _LID.
ACPI_HANDLE Lid = nullptr;
void (*Changed)() = nullptr;

// ACPICA delivers notifications on a worker thread. Report the change without running AML here.
void notified(ACPI_HANDLE, UINT32 value, void *) {
  if ((value == 0x80) && Changed) {
    Changed();
  }
}

ACPI_STATUS takeLid(ACPI_HANDLE object, UINT32, void *, void **) {
  // One laptop lid. Multiple lids would need a rule for which display each controls.
  if (!Lid) {
    Lid = object;
  }
  return AE_OK;
}
} // namespace

void watchLid(void (*changed)()) {
  Changed = changed;
  char identifier[] = "PNP0C0D";
  auto status = AcpiGetDevices(identifier, takeLid, nullptr, nullptr);
  if (ACPI_FAILURE(status)) {
    base::logWarning("Finding the lid failed: %s", AcpiFormatException(status));
  }
  if (!Lid) {
    return;
  }

  status = AcpiInstallNotifyHandler(Lid, ACPI_DEVICE_NOTIFY, notified, nullptr);
  if (ACPI_FAILURE(status)) {
    base::logWarning("Could not watch the lid: %s", AcpiFormatException(status));
  }
}

bool readLid(bool &open) {
  open = false;
  if (!Lid) {
    return false;
  }

  ACPI_OBJECT value = {};
  ACPI_BUFFER buffer = {sizeof(value), &value};
  char method[] = "_LID";
  auto status = AcpiEvaluateObjectTyped(Lid, method, nullptr, &buffer, ACPI_TYPE_INTEGER);
  if (ACPI_FAILURE(status)) {
    base::logWarning("Reading the lid failed: %s", AcpiFormatException(status));
    return false;
  }
  open = value.Integer.Value != 0;
  return true;
}
} // namespace desktop::acpi
