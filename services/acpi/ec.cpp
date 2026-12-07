/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Embedded Controller
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <base/ioport.h>
#include <base/log.h>
#include <pthread.h>

// The only device ACPICA does not drive itself.
//
// An Embedded Controller is a microcontroller behind two I/O ports, and AML reaches it through an
// operation region in the EmbeddedControl address space. ACPICA parses such regions but cannot
// satisfy them, so the operating system provides the transaction below. It lives inside this
// service rather than in a separate driver because a driver bound to acpi:PNP0C09 would be on the
// wrong side of the interpreter that needs it.
//
// Laptops use one to expose their battery, lid, thermal zones and hotkeys.
namespace desktop::acpi {
namespace {

// Status register bits, read from the command port.
constexpr uint8_t kOutputFull = 1 << 0;
constexpr uint8_t kInputFull = 1 << 1;
constexpr uint8_t kQueryPending = 1 << 5;

// Commands, written to the command port.
constexpr uint8_t kRead = 0x80;
constexpr uint8_t kWrite = 0x81;
constexpr uint8_t kQuery = 0x84;

// How long to wait for the controller, in microseconds.
//
// The specification allows transactions a long time and says nothing useful about the common case.
// A controller that has not answered in a second will not: giving up returns an error to the
// calling method, while waiting forever would hang its thread.
constexpr uint64_t kTimeout = 1000000;
constexpr uint32_t kPollInterval = 10;

struct Controller {
  uint16_t data;
  uint16_t command;
  ACPI_HANDLE object;
  uint32_t gpe;
  bool hasGpe;
};

Controller Ec;
bool Present;

// One transaction at a time. The handler below runs on whichever thread is running the interpreter
// (the command thread for RPC, a worker for a queued query), and interleaved transactions would
// read each other's bytes.
pthread_mutex_t Lock = PTHREAD_MUTEX_INITIALIZER;

uint8_t status() { return base::readPort8(Ec.command); }

// Waits for a status bit to reach `wanted`. False on timeout, meaning the controller has stopped
// responding rather than being busy.
bool settle(uint8_t bit, bool wanted) {
  for (uint64_t waited = 0; waited < kTimeout; waited += kPollInterval) {
    if (static_cast<bool>(status() & bit) == wanted) {
      return true;
    }

    AcpiOsStall(kPollInterval);
  }

  base::logError("The Embedded Controller did not answer: status %hhx.", status());

  return false;
}

bool readRegister(uint8_t address, uint8_t &value) {
  if (!settle(kInputFull, false)) {
    return false;
  }

  base::writePort8(Ec.command, kRead);
  if (!settle(kInputFull, false)) {
    return false;
  }

  base::writePort8(Ec.data, address);
  if (!settle(kOutputFull, true)) {
    return false;
  }

  value = base::readPort8(Ec.data);

  return true;
}

bool writeRegister(uint8_t address, uint8_t value) {
  if (!settle(kInputFull, false)) {
    return false;
  }

  base::writePort8(Ec.command, kWrite);
  if (!settle(kInputFull, false)) {
    return false;
  }

  base::writePort8(Ec.data, address);
  if (!settle(kInputFull, false)) {
    return false;
  }

  base::writePort8(Ec.data, value);

  return settle(kInputFull, false);
}

// The handler for EmbeddedControl operation regions. One byte at a time regardless of the region's
// declared width, since the controller has an 8-bit address space.
ACPI_STATUS accessRegion(UINT32 function, ACPI_PHYSICAL_ADDRESS address, UINT32 bitWidth,
                         UINT64 *value, void *, void *) {
  if ((address > 0xff) || !value) {
    return AE_BAD_PARAMETER;
  }

  auto bytes = bitWidth / 8;
  if (!bytes || (bitWidth % 8) || (address + bytes > 0x100)) {
    return AE_BAD_PARAMETER;
  }

  auto status = AE_OK;

  pthread_mutex_lock(&Lock);
  if (function == ACPI_READ) {
    *value = 0;
    for (UINT32 i = 0; i < bytes; ++i) {
      uint8_t byte = 0;
      if (!readRegister(static_cast<uint8_t>(address + i), byte)) {
        status = AE_TIME;
        break;
      }

      *value |= UINT64{byte} << (i * 8);
    }
  } else if (function == ACPI_WRITE) {
    for (UINT32 i = 0; i < bytes; ++i) {
      if (!writeRegister(static_cast<uint8_t>(address + i),
                         static_cast<uint8_t>(*value >> (i * 8)))) {
        status = AE_TIME;
        break;
      }
    }
  } else {
    status = AE_BAD_PARAMETER;
  }
  pthread_mutex_unlock(&Lock);

  return status;
}

// The controller has an event to report. Reading it takes a transaction, and handling it runs a
// control method that will likely need another, so the query is read under the lock and the method
// runs after the lock is dropped.
void runQuery(void *) {
  uint8_t query = 0;

  pthread_mutex_lock(&Lock);
  auto asked = (status() & kQueryPending) != 0;
  if (asked) {
    base::writePort8(Ec.command, kQuery);
    asked = settle(kOutputFull, true);
    if (asked) {
      query = base::readPort8(Ec.data);
    }
  }
  pthread_mutex_unlock(&Lock);

  if (!asked || !query) {
    // Zero means the controller had nothing after all, which is not an error: the bit can be set
    // and cleared between the interrupt and the query.
    return;
  }

  noteQuery(query);

  // _Q00 through _QFF, one per event the controller can report. The firmware defines what each
  // means and does.
  char method[] = "_Q00";
  const char digits[] = "0123456789ABCDEF";
  method[2] = digits[(query >> 4) & 0xf];
  method[3] = digits[query & 0xf];
  base::logDebug("The Embedded Controller reported %s.", method);

  auto status = AcpiEvaluateObject(Ec.object, method, nullptr, nullptr);
  if (ACPI_FAILURE(status) && (status != AE_NOT_FOUND)) {
    base::logError("The Embedded Controller's %s failed: %s", method, AcpiFormatException(status));
  }
}

UINT32 handleGpe(ACPI_HANDLE, UINT32, void *) {
  // The controller raises this event when its output buffer fills and when its input buffer
  // empties, which is every step of every transaction, as well as when it has a query. Transactions
  // here poll the status register instead, so only a query needs handling. Reading the status
  // register has no side effects, so it is safe while another thread is mid-transaction.
  if (!(status() & kQueryPending)) {
    return ACPI_REENABLE_GPE;
  }

  // Queued rather than run here: this is the general purpose event handler, and a transaction would
  // hold the event path for as long as the controller takes.
  queueDeferred(runQuery, nullptr);

  return ACPI_REENABLE_GPE;
}

// The two port ranges from the controller's _CRS, in the specification's order: data, then command.
// Any other layout is not understood.
bool readPorts(const Device &device) {
  if (device.ports.size() < 2) {
    base::logError("%s describes %llu port range(s), not two.", device.name.c_str(),
                   static_cast<unsigned long long>(device.ports.size()));

    return false;
  }

  Ec.data = static_cast<uint16_t>(device.ports[0].base);
  Ec.command = static_cast<uint16_t>(device.ports[1].base);

  return true;
}

// The general purpose event the controller raises. An integer is a bit in the root block, as every
// controller here would use; a package names a block device and a bit within it, which is not
// supported since no machine this runs on has more than one block.
void readGpe() {
  ACPI_OBJECT answer = {};
  ACPI_BUFFER buffer = {sizeof(answer), &answer};
  auto status =
      AcpiEvaluateObjectTyped(Ec.object, ACPI_STRING("_GPE"), nullptr, &buffer, ACPI_TYPE_INTEGER);
  if (ACPI_FAILURE(status)) {
    base::logError("The Embedded Controller has no usable _GPE: %s", AcpiFormatException(status));

    return;
  }

  Ec.gpe = static_cast<uint32_t>(answer.Integer.Value);
  Ec.hasGpe = true;
}

ACPI_STATUS takeController(ACPI_HANDLE object, UINT32, void *, void **) {
  if (Present) {
    // More than one is legal but rare, and which one serves a region depends on the region's
    // position in the namespace. Only the first is used until a machine with two appears.
    base::logInfo("A second Embedded Controller was found and is not used.");

    return AE_OK;
  }

  auto device = describeDevice(object);
  if (!readPorts(device)) {
    return AE_OK;
  }

  Ec.object = object;
  readGpe();

  auto status =
      AcpiInstallAddressSpaceHandler(object, ACPI_ADR_SPACE_EC, accessRegion, nullptr, nullptr);
  if (ACPI_FAILURE(status)) {
    base::logError("Installing the Embedded Controller region handler failed: %s",
                   AcpiFormatException(status));

    return AE_OK;
  }

  Present = true;

  if (Ec.hasGpe) {
    status = AcpiInstallGpeHandler(nullptr, Ec.gpe, ACPI_GPE_EDGE_TRIGGERED, handleGpe, nullptr);
    if (ACPI_FAILURE(status)) {
      base::logError("Installing the Embedded Controller event handler failed: %s",
                     AcpiFormatException(status));
    } else {
      AcpiEnableGpe(nullptr, Ec.gpe);
    }
  }

  base::logInfo("%s is the Embedded Controller: data %hx, command %hx, event %u.",
                device.name.c_str(), Ec.data, Ec.command, Ec.gpe);

  return AE_OK;
}
} // namespace

void installEmbeddedController() {
  // By hardware ID rather than walking everything, since this runs before AcpiInitializeObjects and
  // only one kind of object is wanted.
  char id[] = "PNP0C09";
  AcpiGetDevices(id, takeController, nullptr, nullptr);
}
} // namespace desktop::acpi
