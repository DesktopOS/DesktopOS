/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory pressure object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/memory.h>
#include <kernel/pressure.h>

namespace desktop::kernel {
namespace {

// Created on first request rather than at boot, since the memory manager runs long before there is
// a heap. Never released: it belongs to the system, and handles coming and going do not change
// whether the machine has a pressure level.
Pressure *Instance;
} // namespace

Pressure::Pressure(MemoryPressure level) : Object(Wait::kNone, kSignalPressure, signalFor(level)) {}

uint32_t Pressure::signalFor(MemoryPressure level) {
  switch (level) {
  case MemoryPressure::kWarning:
    return kSignalPressureWarning;
  case MemoryPressure::kCritical:
    return kSignalPressureCritical;
  case MemoryPressure::kNormal:
  default:
    return kSignalPressureNormal;
  }
}

PressureRef Pressure::instance() {
  if (!Instance) {
    auto created = (new Pressure(memoryPressure()))->makeShared<Pressure>();

    // The singleton's own reference, which keeps it alive after the last handle is closed.
    created->reference();
    Instance = created.get();

    // A change reported while this was being created found no object to tell, so read the level
    // again now that there is one.
    moved();
  }

  return PressureRef(Instance);
}

void Pressure::moved() {
  if (!Instance) {
    return;
  }

  Notifications pending;

  {
    // The level is read under the object's lock, so two changes reported at once cannot leave the
    // older level set: whichever takes the lock second reads the newer level.
    Spinlock::Region lock(Instance->lock_);
    Instance->changeSignalsLocked(kSignalPressure, signalFor(memoryPressure()), pending);
  }

  pending.flush();
}
} // namespace desktop::kernel
