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

// Built on the first ask rather than at boot, because the memory manager is running long before
// there is a heap to build an object in. Never released: it is the system's, and a handle to it
// coming and going says nothing about whether the machine still has a level.
Pressure *Instance;
} // namespace

PressureRef Pressure::instance() {
  if (!Instance) {
    auto created = (new Pressure())->makeShared<Pressure>();

    // The reference the singleton itself holds, which is what keeps it alive once the last handle
    // to it is closed.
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
