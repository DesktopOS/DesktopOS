/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Thread local storage runtime
 *   Desktop Base Library
 **********************************************************/
#include <base/memory.h>
#include <base/system/debug.h>
#include <base/system/process.h>
#include <base/tls.h>
#include <mlibc/tcb.hpp>
#include <mlibc/thread.hpp>
#include <string.h>
#include <tcb.h>

extern "C" uintptr_t __stack_chk_guard;

namespace {
using desktop::base::Module;
using desktop::base::Modules;

const Modules *Initial;

// Appended under the object registry lock, read with acquire publication by TLS resolution.
// Nodes and templates remain valid for the process lifetime, including after dlclose.
struct DynamicModule {
  Module module;
  const DynamicModule *next;
};
const DynamicModule *Dynamic;

uintptr_t alignUp(uintptr_t value, uintptr_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

[[noreturn]] void fail() {
  constexpr char message[] = "TLS storage could not be resolved or allocated.\n";
  size_t written = 0;
  desktop::base::debugWrite(message, sizeof(message) - 1, &written);
  desktop::base::processExit(-1);
}

uintptr_t allocate(size_t size) {
  uintptr_t address = 0;
  if (desktop::base::allocate(0, size, desktop::MemoryPermissions::kReadWrite, &address) !=
      desktop::SystemCallError::kSuccess) {
    return 0;
  }
  return address;
}

// Kept immediately before each separately allocated TLS block, so teardown can recover the
// page allocation even when alignment required leading padding.
struct Allocation {
  uintptr_t address;
  size_t size;
};

using Keys = frg::array<Tcb::LocalKey, PTHREAD_KEYS_MAX>;

// Ends each control block's allocation, after the local keys: what freeing it needs, and the space
// the thread library keeps its release record in (library/base/mlibc/thread.cpp).
struct Tail {
  Allocation allocation;
  alignas(16) unsigned char record[desktop::base::kTcbRecordSize];
};

Tail *tailOf(Tcb *tcb) {
  return reinterpret_cast<Tail *>(
      alignUp(reinterpret_cast<uintptr_t>(tcb->localKeys + 1), alignof(Tail)));
}

// Releases a thread's vector and the blocks dlopen allocated it. The startup blocks are in the
// control block's own allocation.
void releaseStorage(Tcb *tcb) {
  if (!tcb->dtvPointers) {
    return;
  }
  for (size_t index = Initial->tlsSlots; index < tcb->dtvSize; ++index) {
    if (auto block = tcb->dtvPointers[index]) {
      Allocation allocation;
      memcpy(&allocation, static_cast<char *>(block) - sizeof(Allocation), sizeof(allocation));
      desktop::base::release(allocation.address, allocation.size);
    }
  }
  desktop::base::release(reinterpret_cast<uintptr_t>(tcb->dtvPointers),
                         tcb->dtvSize * sizeof(void *));
  tcb->dtvPointers = nullptr;
  tcb->dtvSize = 0;
}
} // namespace

extern "C" {
void __desktop_initializeTls(const Modules *modules) { Initial = modules; }

void __desktop_registerTls(const Module *module) {
  if (!module->tlsSize) {
    return;
  }
  auto address = allocate(sizeof(DynamicModule));
  if (!address) {
    fail();
  }
  auto node = new (reinterpret_cast<void *>(address))
      DynamicModule{*module, __atomic_load_n(&Dynamic, __ATOMIC_ACQUIRE)};
  __atomic_store_n(&Dynamic, node, __ATOMIC_RELEASE);
}

void *__desktop_allocateTcb() {
  auto initial = Initial ? Initial->tlsInitialSize : 0;
  if (desktop::base::kTlsAboveThreadPointer && initial < 16) {
    initial = 16; // The two ABI-reserved words at the AArch64 thread pointer.
  }
  auto slots = Initial ? Initial->tlsSlots : 1;
  auto alignment = Initial && Initial->tlsAlign > alignof(Tcb) ? Initial->tlsAlign : alignof(Tcb);

  auto extent = initial + alignment + sizeof(Tcb) + sizeof(Keys) + alignof(Keys) + sizeof(Tail) +
                alignof(Tail);
  auto allocation = allocate(extent);
  if (!allocation) {
    return nullptr;
  }
  // The vector has its own page allocation, so growth can release it without moving the TCB,
  // local keys, or any startup TLS block whose address may already have escaped.
  auto vector = allocate(slots * sizeof(void *));
  if (!vector) {
    desktop::base::release(allocation, extent);
    return nullptr;
  }

  auto pointer = alignUp(
      allocation + (desktop::base::kTlsAboveThreadPointer ? sizeof(Tcb) : initial), alignment);
  auto tcb = new (desktop::base::blockAtThreadPointer(reinterpret_cast<void *>(pointer))) Tcb;
  tcb->selfPointer = tcb;
  tcb->stackCanary = __stack_chk_guard;
  tcb->cancelBits = 1;
  tcb->isJoinable = 1;
  auto after = desktop::base::kTlsAboveThreadPointer
                   ? pointer + initial
                   : reinterpret_cast<uintptr_t>(tcb) + sizeof(Tcb);
  tcb->localKeys = reinterpret_cast<Keys *>(alignUp(after, alignof(Keys)));
  tailOf(tcb)->allocation = {allocation, extent};
  tcb->dtvSize = slots;
  tcb->dtvPointers = reinterpret_cast<void **>(vector);

  for (uint64_t i = 0; Initial && i < Initial->count; ++i) {
    const auto &module = Initial->modules[i];
    if (!module.tlsSize) {
      continue;
    }
    auto block = reinterpret_cast<char *>(pointer) + module.tlsOffset;
    tcb->dtvPointers[module.tlsIndex] = block;
    if (module.tlsImageSize) {
      memcpy(block, reinterpret_cast<const void *>(module.tlsImage), module.tlsImageSize);
    }
  }
  return tcb;
}

void *__desktop_tlsData(uint64_t index) {
  auto tcb = mlibc::get_current_tcb();
  return index < tcb->dtvSize ? tcb->dtvPointers[index] : nullptr;
}

void *__desktop_tlsAddress(uint64_t index, uint64_t offset) {
  auto tcb = mlibc::get_current_tcb();
  if (index < tcb->dtvSize && tcb->dtvPointers[index]) {
    return static_cast<char *>(tcb->dtvPointers[index]) + offset;
  }

  const Module *module = nullptr;
  auto node = __atomic_load_n(&Dynamic, __ATOMIC_ACQUIRE);
  for (; node; node = node->next) {
    if (node->module.tlsIndex == index) {
      module = &node->module;
      break;
    }
  }
  if (!module) {
    fail();
  }

  // Only this thread accesses its vector. Kernel allocation cannot recurse through errno or
  // allocator TLS, and publication of a module never writes another thread's vector.
  if (index >= tcb->dtvSize) {
    auto slots = index + 1;
    auto vector = allocate(slots * sizeof(void *));
    if (!vector) {
      fail();
    }
    memcpy(reinterpret_cast<void *>(vector), tcb->dtvPointers, tcb->dtvSize * sizeof(void *));
    desktop::base::release(reinterpret_cast<uintptr_t>(tcb->dtvPointers),
                           tcb->dtvSize * sizeof(void *));
    tcb->dtvPointers = reinterpret_cast<void **>(vector);
    tcb->dtvSize = slots;
  }

  auto size = module->tlsSize + module->tlsAlign + sizeof(Allocation);
  auto address = allocate(size);
  if (!address) {
    fail();
  }
  auto first = address + sizeof(Allocation);
  auto block = first + ((module->tlsBias - first) & (module->tlsAlign - 1));
  Allocation allocation{address, size};
  // The first template byte can be unaligned, so its preceding ownership record can be too.
  memcpy(reinterpret_cast<void *>(block - sizeof(Allocation)), &allocation, sizeof(allocation));
  if (module->tlsImageSize) {
    memcpy(reinterpret_cast<void *>(block), reinterpret_cast<const void *>(module->tlsImage),
           module->tlsImageSize);
  }
  tcb->dtvPointers[index] = reinterpret_cast<void *>(block);
  return reinterpret_cast<void *>(block + offset);
}

void __desktop_releaseTls() {
  // Statically linked bootstrap programs use mlibc's own TLS allocation.
  if (Initial) {
    releaseStorage(mlibc::get_current_tcb());
  }
}

void *__desktop_tcbRecord(void *tcb) {
  return Initial ? tailOf(static_cast<Tcb *>(tcb))->record : nullptr;
}

void __desktop_releaseTcb(void *block) {
  if (!Initial) {
    return;
  }
  auto tcb = static_cast<Tcb *>(block);
  releaseStorage(tcb);
  auto allocation = tailOf(tcb)->allocation;
  desktop::base::release(allocation.address, allocation.size);
}
}
