/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Embedded Controller
 *   Desktop ACPI Service
 **********************************************************/
#include "acpi_int.h"
#include "acpica.h"
#include <base/ioport.h>
#include <base/log.h>
#include <pthread.h>

// The one device ACPICA does not drive itself.
//
// An Embedded Controller is a microcontroller on the far side of two I/O ports, and AML reaches it
// through an operation region in the EmbeddedControl address space. ACPICA knows how to parse such
// a region and nothing about how to satisfy one, so the transaction below is the operating system's
// to provide -- which is why this is inside the service rather than a driver of its own: a driver
// bound to acpi:PNP0C09 would be on the wrong side of the interpreter that needs it.
//
// Laptops have one and it is how their battery, lid, thermal zones and hotkeys are read. Neither
// QEMU machine this builds for has one, so nothing here runs on either: what is written below is
// the specification's transaction and is unexercised. See services/acpi/acpi.md.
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

// How long to wait for the controller to answer, in microseconds.
//
// The specification allows a transaction a long time and says nothing useful about the common case.
// A controller that has not answered in a second is one that is not going to: giving up leaves the
// method that asked with an error, where waiting forever would take the thread that asked with it.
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

// One transaction at a time. The handler below is reached from whichever thread is running the
// interpreter -- the command thread for an RPC, a worker for a queued query -- and two interleaved
// transactions would each read the other's byte.
pthread_mutex_t Lock = PTHREAD_MUTEX_INITIALIZER;

uint8_t status() { return base::readPort8(Ec.command); }

// Waits for a status bit to reach `wanted`. False on timeout, which is a controller that has
// stopped answering rather than one that is busy.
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

// What AML reaches through an EmbeddedControl operation region. One byte at a time, whatever width
// the region declared: the controller has an eight-bit address space and nothing wider to offer.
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

// The controller saying it has something to report. Asking what it is takes a transaction, and
// acting on the answer runs a control method that will very likely want another one -- so the query
// is read under the lock and the method is run after it is dropped.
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
    // and cleared between the interrupt and the question.
    return;
  }

  // _Q00 through _QFF, one per thing the controller can report. Which is which is the firmware's
  // to say, and what each does is its own AML.
  char method[] = "_Q00";
  const char digits[] = "0123456789ABCDEF";
  method[2] = digits[(query >> 4) & 0xf];
  method[3] = digits[query & 0xf];

  auto status = AcpiEvaluateObject(Ec.object, method, nullptr, nullptr);
  if (ACPI_FAILURE(status) && (status != AE_NOT_FOUND)) {
    base::logError("The Embedded Controller's %s failed: %s", method, AcpiFormatException(status));
  }
}

UINT32 handleGpe(ACPI_HANDLE, UINT32, void *) {
  // Queued rather than run: this is the general purpose event handler, and a transaction here would
  // hold the event path for as long as the controller took to answer.
  queueDeferred(runQuery, nullptr);

  return ACPI_REENABLE_GPE;
}

// The two port ranges out of the controller's _CRS, in the order the specification gives them: data
// first and command second. A controller describing anything else is one this does not understand.
bool readPorts(const Device &device) {
  if (device.ports.size() < 2) {
    base::logError("%s describes %llu port range(s) rather than two.", device.name.c_str(),
                   static_cast<unsigned long long>(device.ports.size()));

    return false;
  }

  Ec.data = static_cast<uint16_t>(device.ports[0].base);
  Ec.command = static_cast<uint16_t>(device.ports[1].base);

  return true;
}

// Which general purpose event the controller raises. An integer is the bit in the root block, which
// is what every controller here would use; a package names a block device and a bit within it, and
// nothing this runs on has more than one block.
void readGpe() {
  ACPI_OBJECT answer = {};
  ACPI_BUFFER buffer = {sizeof(answer), &answer};
  auto status =
      AcpiEvaluateObjectTyped(Ec.object, ACPI_STRING("_GPE"), nullptr, &buffer, ACPI_TYPE_INTEGER);
  if (ACPI_FAILURE(status)) {
    base::logError("The Embedded Controller does not say which event it raises: %s",
                   AcpiFormatException(status));

    return;
  }

  Ec.gpe = static_cast<uint32_t>(answer.Integer.Value);
  Ec.hasGpe = true;
}

ACPI_STATUS takeController(ACPI_HANDLE object, UINT32, void *, void **) {
  if (Present) {
    // More than one is legal and rare, and which of them a region belongs to is decided by where
    // the region is in the namespace rather than by anything here. Until something has two, the
    // first is the one.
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
    base::logError("The Embedded Controller's regions cannot be served: %s",
                   AcpiFormatException(status));

    return AE_OK;
  }

  Present = true;

  if (Ec.hasGpe) {
    status = AcpiInstallGpeHandler(nullptr, Ec.gpe, ACPI_GPE_EDGE_TRIGGERED, handleGpe, nullptr);
    if (ACPI_FAILURE(status)) {
      base::logError("The Embedded Controller's event cannot be taken: %s",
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
  // By hardware identifier rather than by walking everything, because this runs before
  // AcpiInitializeObjects and there is exactly one kind of object it wants.
  char id[] = "PNP0C09";
  AcpiGetDevices(id, takeController, nullptr, nullptr);
}
} // namespace desktop::acpi
