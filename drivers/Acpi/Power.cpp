/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Acpi driver
 *   Desktop Core Driver
 **********************************************************/
#include "AcpiDesktop.h"

namespace desktop::drivers {

Power::Power() : Object("/System/Devices/Acpi/Power", InternalFlags::kPersistent) {
  initializationComplete();
}

void Power::setAttribute(const std::string &name, const void *buffer, size_t length,
                         AttributeFlags flags) {
  auto attr = parseAttributeName(name);
  if (attr.first != AttributeNamespace::kDevice) {
    Object::setAttribute(name, buffer, length, flags);
  }

  if (attr.second == "Shutdown") {
    DbgPrintf("Shutting down");
    asm volatile("cli");
    AcpiEnterSleepStatePrep(5);
    AcpiEnterSleepState(5);
  } else {
    throw NotFoundException();
  }
}
} // namespace desktop::drivers
