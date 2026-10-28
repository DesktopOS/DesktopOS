/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Kernel slab allocator
 *   Desktop Kernel Core Component
 **********************************************************/
#include <kernel/debug.h>
#include <kernel/heap.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>

#include <errno.h>
#include <new>
#include <stdint.h>
#include <string.h>

namespace desktop::kernel {
namespace {

constexpr size_t kSlabSize = size_t{64} * 1024;
constexpr size_t kSmallAllocationLimit = size_t{16} * 1024;
constexpr size_t kMinimumAlignment = 16;
constexpr uintptr_t kAllocatedMagic = 0x4b48454150414c4c;
constexpr uintptr_t kFreeMagic = 0x4b48454150465245;

// Slab::state of a slab being retired, from which no allocation can be taken.
constexpr uint64_t kRetiring = uint64_t{1} << 63;

#ifdef DBG
constexpr size_t kRedzoneSize = 16;
#else
constexpr size_t kRedzoneSize = 0;
#endif

constexpr size_t kClassSizes[kHeapClassCount] = {
    16,  32,   48,   64,   96,   128,  192,  256,  384,   512,
    768, 1024, 1536, 2048, 3072, 4096, 6144, 8192, 12288, 16384,
};

struct Slab;

struct alignas(kMinimumAlignment) AllocationHeader {
  uintptr_t magic;
  Slab *slab;
  void *mapping;
  size_t usable;
};

struct FreeEntry {
  FreeEntry *next;
};

struct alignas(kMinimumAlignment) Slab {
  uintptr_t magic;
  Slab *next;
  FreeEntry *freeList;

  // Allocations taken from the slab and not yet given back, or kRetiring. Each one keeps the slab
  // mapped: whoever holds one may touch the slab until releaseSlabAllocation gives it back, and not
  // after.
  uint64_t state;
  uint32_t classIndex;
  uint32_t capacity;
};

struct HeapClass {
  uintptr_t lock;
  Slab *slabs;
  size_t slabCount;
  uint64_t allocations;
  uint64_t frees;
};

HeapClass Classes[kHeapClassCount];

// Bytes requested of allocations too large for a class, which each have a pool reservation of
// their own. Relaxed, like the class counters.
uint64_t DirectBytes;

constexpr size_t alignUp(size_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}

Irql lockClass(HeapClass &heapClass) {
  auto previous = InterruptProtection::raise(Irql::kDispatch);
  uintptr_t unlocked = 0;
  while (!__atomic_compare_exchange_n(&heapClass.lock, &unlocked, 1, true, __ATOMIC_ACQUIRE,
                                      __ATOMIC_RELAXED)) {
    unlocked = 0;
    cpuRelax();
  }
  return previous;
}

void unlockClass(HeapClass &heapClass, Irql previous) {
  __atomic_store_n(&heapClass.lock, 0, __ATOMIC_RELEASE);
  InterruptProtection::lower(previous);
}

size_t classFor(size_t size) {
  for (size_t i = 0; i < kHeapClassCount; ++i) {
    if (size <= kClassSizes[i]) {
      return i;
    }
  }
  return kHeapClassCount;
}

AllocationHeader *headerFor(void *pointer) {
  return reinterpret_cast<AllocationHeader *>(pointer) - 1;
}

void poisonAllocation(void *pointer, size_t usable) {
#ifdef DBG
  memset(pointer, 0xcd, usable);
  memset(static_cast<unsigned char *>(pointer) + usable, 0xfa, kRedzoneSize);
#else
  (void)pointer;
  (void)usable;
#endif
}

void validateRedzone(void *pointer, size_t usable) {
#ifdef DBG
  auto redzone = static_cast<unsigned char *>(pointer) + usable;
  for (size_t i = 0; i < kRedzoneSize; ++i) {
    if (redzone[i] != 0xfa) {
      panic("Kernel heap allocation overflowed its redzone");
    }
  }
#else
  (void)pointer;
  (void)usable;
#endif
}

bool acquireSlabAllocation(Slab *slab) {
  auto state = __atomic_load_n(&slab->state, __ATOMIC_RELAXED);
  while (!(state & kRetiring)) {
    if (__atomic_compare_exchange_n(&slab->state, &state, state + 1, true, __ATOMIC_ACQUIRE,
                                    __ATOMIC_RELAXED)) {
      return true;
    }
  }
  return false;
}

Slab *createSlab(size_t classIndex) {
  void *mapping;
  try {
    mapping = allocatePool(kSlabSize, MemoryPermissions::kReadWrite, KernelUse::kHeap);
  } catch (OutOfMemoryException &) {
    return nullptr;
  }

  if (reinterpret_cast<uintptr_t>(mapping) & (kSlabSize - 1)) {
    panic("Kernel pool returned a misaligned slab extent");
  }

  auto slab = new (mapping) Slab{};
  slab->magic = kAllocatedMagic;
  slab->classIndex = static_cast<uint32_t>(classIndex);

  auto slotSize = sizeof(AllocationHeader) + kClassSizes[classIndex] + kRedzoneSize;
  slotSize = alignUp(slotSize, kMinimumAlignment);
  auto offset = alignUp(sizeof(Slab), kMinimumAlignment);
  slab->capacity = static_cast<uint32_t>((kSlabSize - offset) / slotSize);

  for (uint32_t i = 0; i < slab->capacity; ++i) {
    auto header = reinterpret_cast<AllocationHeader *>(static_cast<unsigned char *>(mapping) +
                                                       offset + i * slotSize);
    auto pointer = header + 1;
    header->magic = kFreeMagic;
    header->slab = slab;
    header->mapping = nullptr;
    header->usable = kClassSizes[classIndex];
    auto entry = reinterpret_cast<FreeEntry *>(pointer);
    entry->next = slab->freeList;
    slab->freeList = entry;
  }

  return slab;
}

void attachSlab(Slab *slab) {
  auto &heapClass = Classes[slab->classIndex];
  auto previous = lockClass(heapClass);
  slab->next = heapClass.slabs;
  heapClass.slabs = slab;
  ++heapClass.slabCount;
  unlockClass(heapClass, previous);
}

void finishAllocation(void *pointer, size_t classIndex) {
  auto header = headerFor(pointer);
  if ((header->magic != kFreeMagic) || (header->slab->classIndex != classIndex)) {
    panic("Kernel heap free list is corrupt");
  }
  header->magic = kAllocatedMagic;
  poisonAllocation(pointer, header->usable);
  __atomic_add_fetch(&Classes[classIndex].allocations, 1, __ATOMIC_RELAXED);
}

void *takeCentral(size_t classIndex) {
  auto &heapClass = Classes[classIndex];
  auto previous = lockClass(heapClass);

  for (auto slab = heapClass.slabs; slab; slab = slab->next) {
    if (!slab->freeList || (__atomic_load_n(&slab->state, __ATOMIC_RELAXED) & kRetiring)) {
      continue;
    }

    auto entry = slab->freeList;
    slab->freeList = entry->next;
    if (!acquireSlabAllocation(slab)) {
      continue;
    }

    unlockClass(heapClass, previous);
    finishAllocation(entry, classIndex);
    return entry;
  }

  unlockClass(heapClass, previous);
  return nullptr;
}

bool refillMagazine(size_t classIndex, HeapMagazine &magazine) {
  auto &heapClass = Classes[classIndex];
  auto previous = lockClass(heapClass);

  for (auto slab = heapClass.slabs; slab && (magazine.count < kHeapMagazineBatch);
       slab = slab->next) {
    if (__atomic_load_n(&slab->state, __ATOMIC_RELAXED) & kRetiring) {
      continue;
    }
    while (slab->freeList && (magazine.count < kHeapMagazineBatch)) {
      auto entry = slab->freeList;
      slab->freeList = entry->next;
      magazine.entries[magazine.count++] = entry;
    }
  }

  unlockClass(heapClass, previous);
  return magazine.count != 0;
}

void drainMagazineLocked(size_t classIndex, HeapMagazine &magazine, size_t count) {
  auto &heapClass = Classes[classIndex];
  auto previous = lockClass(heapClass);
  while (count-- && magazine.count) {
    auto pointer = magazine.entries[--magazine.count];
    auto header = headerFor(pointer);
    auto slab = header->slab;
    auto entry = static_cast<FreeEntry *>(pointer);
    entry->next = slab->freeList;
    slab->freeList = entry;
  }
  unlockClass(heapClass, previous);
}

void drainHeapMagazines() {
  if (!PageMagazinesEnabled) {
    return;
  }

  for (uint_fast32_t processorIndex = 0; processorIndex < NumProcessors; ++processorIndex) {
    auto processor = (*Processors)[processorIndex];
    Spinlock::Region magazineLock(processor->heapMagazineLock);
    for (size_t classIndex = 0; classIndex < kHeapClassCount; ++classIndex) {
      auto &magazine = processor->heapMagazines[classIndex];
      drainMagazineLocked(classIndex, magazine, magazine.count);
    }
  }
}

void removeMagazineEntries(Slab *slab) {
  if (!PageMagazinesEnabled) {
    return;
  }

  for (uint_fast32_t processorIndex = 0; processorIndex < NumProcessors; ++processorIndex) {
    auto processor = (*Processors)[processorIndex];
    Spinlock::Region lock(processor->heapMagazineLock);
    auto &magazine = processor->heapMagazines[slab->classIndex];
    size_t output = 0;
    for (size_t i = 0; i < magazine.count; ++i) {
      if (headerFor(magazine.entries[i])->slab != slab) {
        magazine.entries[output++] = magazine.entries[i];
      }
    }
    magazine.count = static_cast<unsigned>(output);
  }
}

// Gives back an allocation's hold on its slab, once the allocation is on a free list or in a
// magazine, so that the slab cannot be freed with the allocation in neither. Giving back the last
// hold retires the slab, unless it is its class's only one.
//
// The last hold goes from one straight to kRetiring rather than through zero. At zero, another
// thread could take an allocation from the slab, give it back and retire the slab itself, so the
// slab may be gone as soon as a hold is given back.
void releaseSlabAllocation(Slab *slab, size_t classIndex) {
  auto state = __atomic_load_n(&slab->state, __ATOMIC_RELAXED);
  while (state > 1) {
    if (__atomic_compare_exchange_n(&slab->state, &state, state - 1, true, __ATOMIC_RELEASE,
                                    __ATOMIC_RELAXED)) {
      return;
    }
  }

  // Decided under the class lock, which retiring needs. The count can still rise meanwhile, since
  // taking an allocation from a magazine does not hold it.
  auto &heapClass = Classes[classIndex];
  auto previous = lockClass(heapClass);
  for (;;) {
    if ((state == 1) && (heapClass.slabCount > 1)) {
      if (__atomic_compare_exchange_n(&slab->state, &state, kRetiring, true, __ATOMIC_ACQ_REL,
                                      __ATOMIC_RELAXED)) {
        break;
      }
    } else if (__atomic_compare_exchange_n(&slab->state, &state, state - 1, true, __ATOMIC_RELEASE,
                                           __ATOMIC_RELAXED)) {
      unlockClass(heapClass, previous);
      return;
    }
  }

  Slab **link = &heapClass.slabs;
  while (*link && (*link != slab)) {
    link = &(*link)->next;
  }
  if (!*link) {
    panic("Kernel heap slab list is corrupt");
  }
  *link = slab->next;
  --heapClass.slabCount;
  unlockClass(heapClass, previous);

  removeMagazineEntries(slab);
  slab->magic = kFreeMagic;
  freePool(slab, KernelUse::kHeap);
}

Slab *createSlabWithPressure(size_t classIndex) {
  auto slab = createSlab(classIndex);
  if (slab) {
    return slab;
  }

  drainHeapMagazines();
  return createSlab(classIndex);
}

void *allocateSmall(size_t size) {
  auto classIndex = classFor(size);
  for (;;) {
    if (PageMagazinesEnabled) {
      auto processor = currentPcb();
      {
        Spinlock::Region lock(processor->heapMagazineLock);
        auto &magazine = processor->heapMagazines[classIndex];
        if (!magazine.count) {
          refillMagazine(classIndex, magazine);
        }
        while (magazine.count) {
          auto pointer = magazine.entries[--magazine.count];
          if (acquireSlabAllocation(headerFor(pointer)->slab)) {
            finishAllocation(pointer, classIndex);
            return pointer;
          }
        }
      }
    } else if (auto pointer = takeCentral(classIndex)) {
      return pointer;
    }

    auto slab = createSlabWithPressure(classIndex);
    if (!slab) {
      errno = ENOMEM;
      return nullptr;
    }
    attachSlab(slab);
  }
}

void *allocateDirect(size_t size, size_t alignment) {
  constexpr size_t kOverhead = sizeof(AllocationHeader) + kRedzoneSize;
  if ((alignment > SIZE_MAX - kOverhead) || (size > SIZE_MAX - kOverhead - alignment + 1)) {
    errno = ENOMEM;
    return nullptr;
  }

  auto total = size + sizeof(AllocationHeader) + kRedzoneSize + alignment - 1;
  void *mapping;
  try {
    mapping = allocatePool(total, MemoryPermissions::kReadWrite, KernelUse::kHeap);
  } catch (OutOfMemoryException &) {
    drainHeapMagazines();
    try {
      mapping = allocatePool(total, MemoryPermissions::kReadWrite, KernelUse::kHeap);
    } catch (OutOfMemoryException &) {
      errno = ENOMEM;
      return nullptr;
    }
  }

  auto address = reinterpret_cast<uintptr_t>(mapping) + sizeof(AllocationHeader);
  auto pointer = reinterpret_cast<void *>(alignUp(address, alignment));
  auto header = headerFor(pointer);
  header->magic = kAllocatedMagic;
  header->slab = nullptr;
  header->mapping = mapping;
  header->usable = size;
  poisonAllocation(pointer, size);
  __atomic_add_fetch(&DirectBytes, size, __ATOMIC_RELAXED);
  return pointer;
}

void freeSmall(void *pointer, AllocationHeader *header) {
  auto slab = header->slab;
  if ((slab->magic != kAllocatedMagic) || (slab->classIndex >= kHeapClassCount)) {
    panic("Kernel heap allocation has invalid slab metadata");
  }

  auto classIndex = slab->classIndex;
  validateRedzone(pointer, header->usable);
#ifdef DBG
  memset(pointer, 0xdd, header->usable);
#endif
  header->magic = kFreeMagic;

  if (PageMagazinesEnabled) {
    auto processor = currentPcb();
    Spinlock::Region lock(processor->heapMagazineLock);
    auto &magazine = processor->heapMagazines[classIndex];
    if (magazine.count == kHeapMagazineCapacity) {
      drainMagazineLocked(classIndex, magazine, kHeapMagazineBatch);
    }
    magazine.entries[magazine.count++] = pointer;
  } else {
    auto &heapClass = Classes[classIndex];
    auto previous = lockClass(heapClass);
    auto entry = static_cast<FreeEntry *>(pointer);
    entry->next = slab->freeList;
    slab->freeList = entry;
    unlockClass(heapClass, previous);
  }

  __atomic_add_fetch(&Classes[classIndex].frees, 1, __ATOMIC_RELAXED);

  // Last, since the slab may be gone once it returns, and outside this processor's magazine lock,
  // since retiring takes every magazine's.
  releaseSlabAllocation(slab, classIndex);
}

} // namespace

uint64_t heapBytesInUse() {
  uint64_t bytes = __atomic_load_n(&DirectBytes, __ATOMIC_RELAXED);
  for (size_t index = 0; index < kHeapClassCount; ++index) {
    // Frees first, so a free racing this cannot be counted without its allocation. An allocation
    // racing it is missed, which is the figure a moment earlier.
    auto frees = __atomic_load_n(&Classes[index].frees, __ATOMIC_RELAXED);
    auto allocations = __atomic_load_n(&Classes[index].allocations, __ATOMIC_RELAXED);
    if (allocations > frees) {
      bytes += (allocations - frees) * kClassSizes[index];
    }
  }

  return bytes;
}
} // namespace desktop::kernel

extern "C" {

void *malloc(size_t size) noexcept {
  if (size <= desktop::kernel::kSmallAllocationLimit) {
    return desktop::kernel::allocateSmall(size ? size : 1);
  }
  return desktop::kernel::allocateDirect(size, desktop::kernel::kMinimumAlignment);
}

void free(void *pointer) noexcept {
  if (!pointer) {
    return;
  }

  auto header = desktop::kernel::headerFor(pointer);
  if (header->magic != desktop::kernel::kAllocatedMagic) {
    desktop::kernel::panic("Invalid or duplicate kernel heap free");
  }
  if (header->slab) {
    desktop::kernel::freeSmall(pointer, header);
    return;
  }

  desktop::kernel::validateRedzone(pointer, header->usable);
  header->magic = desktop::kernel::kFreeMagic;
  __atomic_sub_fetch(&desktop::kernel::DirectBytes, header->usable, __ATOMIC_RELAXED);
  desktop::kernel::freePool(header->mapping, desktop::kernel::KernelUse::kHeap);
}

void *calloc(size_t count, size_t size) noexcept {
  if (count && (size > SIZE_MAX / count)) {
    errno = ENOMEM;
    return nullptr;
  }
  auto total = count * size;
  auto pointer = malloc(total);
  if (pointer) {
    memset(pointer, 0, total);
  }
  return pointer;
}

size_t malloc_usable_size(void *pointer) noexcept {
  if (!pointer) {
    return 0;
  }
  auto header = desktop::kernel::headerFor(pointer);
  if (header->magic != desktop::kernel::kAllocatedMagic) {
    desktop::kernel::panic("Invalid kernel heap size query");
  }
  return header->usable;
}

void *realloc(void *pointer, size_t size) noexcept {
  if (!pointer) {
    return malloc(size);
  }

  auto oldSize = malloc_usable_size(pointer);
  if (size && (size <= oldSize) && (size > oldSize / 2)) {
    return pointer;
  }

  auto replacement = malloc(size);
  if (!replacement) {
    return nullptr;
  }
  memcpy(replacement, pointer, oldSize < size ? oldSize : size);
  free(pointer);
  return replacement;
}

void *memalign(size_t alignment, size_t size) noexcept {
  if (!alignment || (alignment & (alignment - 1))) {
    errno = EINVAL;
    return nullptr;
  }
  if (alignment <= desktop::kernel::kMinimumAlignment) {
    return malloc(size);
  }
  return desktop::kernel::allocateDirect(size, alignment);
}

int posix_memalign(void **output, size_t alignment, size_t size) noexcept {
  if (!output || (alignment < sizeof(void *)) || (alignment & (alignment - 1))) {
    return EINVAL;
  }
  auto pointer = memalign(alignment, size);
  if (!pointer) {
    return ENOMEM;
  }
  *output = pointer;
  return 0;
}

void *aligned_alloc(size_t alignment, size_t size) noexcept {
  if (!alignment || (alignment & (alignment - 1)) || (size % alignment)) {
    errno = EINVAL;
    return nullptr;
  }
  return memalign(alignment, size);
}

} // extern "C"
