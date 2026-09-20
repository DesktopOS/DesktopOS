/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   ACPI service
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <base/error.h>
#include <base/executor.h>
#include <base/ioport.h>
#include <base/log.h>
#include <base/process.h>

namespace desktop::acpi {
namespace {
// What ACPICA answered, as something to put in a message. Its own strings are compiled in here --
// unlike in the kernel, where ACPI_NO_ERROR_MESSAGES takes them out.
[[noreturn]] void fail(const char *what, ACPI_STATUS status) {
  base::logError("%s: %s", what, AcpiFormatException(status));

  throw InvalidOperationException();
}
} // namespace

void loadTables() {
  auto status = AcpiInitializeSubsystem();
  if (ACPI_FAILURE(status)) {
    fail("ACPICA will not start", status);
  }

  status = AcpiInitializeTables(nullptr, 0, true);
  if (ACPI_FAILURE(status)) {
    fail("The ACPI tables cannot be read", status);
  }

  status = AcpiLoadTables();
  if (ACPI_FAILURE(status)) {
    fail("The ACPI tables cannot be loaded", status);
  }
}
} // namespace desktop::acpi

int main(int, char *[], char *[]) {
  // The whole of the I/O space, in one grant.
  //
  // Not the ranges this machine's devices decode, which is what a driver asks for: AML reaches an
  // I/O port through an OperationRegion that is not known about until the method holding it runs,
  // and ACPICA has no callback that says which ports a method is about to touch. There is no set of
  // ranges to ask for ahead of time, so there is nothing narrower to ask for. See drivers/README.md
  // on what the right already costs to hold.
  desktop::base::grantIoPorts(desktop::base::systemHandle(), 0, 0x10000);

  desktop::acpi::loadTables();
  desktop::base::logInfo("The ACPI tables are loaded.");

  desktop::base::Executor executor;
  executor.run();

  return 0;
}
