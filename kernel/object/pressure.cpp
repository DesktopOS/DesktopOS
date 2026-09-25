/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory pressure object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/pressure.h>

namespace desktop::kernel {
namespace {

// Created on first request rather than at boot, since the memory manager runs long before there is
// a heap. Never released: it belongs to the system, and handles coming and going do not change
// whether the machine has a pressure level.
Pressure *Instance;
} // namespace

PressureRef Pressure::instance() {
  if (!Instance) {
    auto created = (new Pressure())->makeShared<Pressure>();

    // The singleton's own reference, which keeps it alive after the last handle is closed.
    created->reference();
    Instance = created.get();
  }

  return PressureRef(Instance);
}

void Pressure::moved() {
  if (Instance) {
    Instance->signal();
  }
}
} // namespace desktop::kernel
