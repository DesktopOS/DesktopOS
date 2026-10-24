/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Memory
 *   Desktop Base Library
 **********************************************************/
#include <base/handle.h>
#include <base/memory.h>
#include <base/module.h>
#include <base/process.h>
#include <base/system/channel.h>
#include <base/system/handle.h>
#include <base/system/vmar.h>
#include <pthread.h>
#include <string.h>

namespace {
using namespace desktop;
using namespace desktop::base;

// A process-wide reservation, created on first use. The label names it in the kernel's fault
// reports; see library/loader.md.
struct Reservation {
  // The handle, or zero before one exists. Written once by whichever caller wins the exchange below
  // and read without a lock, which is why it holds the raw handle value rather than a VmarHandle.
  uint64_t value;

  size_t size;
  const char *label;
};

// Default reservation for libc allocations. Programs can reserve additional VMARs directly.
Reservation Heap = {0, 0x10000000000, "heap"};

// Every thread stack but the first, which the Loader places. Apart from the heap so a fault in one
// says so: a fault in its guard pages is a stack overflow. 64 GB is 32,768 default stacks at once;
// a thread's stack is released after it ends (see ThreadRecord in mlibc/thread.cpp).
Reservation Stacks = {0, 0x1000000000, "thread-stacks"};

bool failed(SystemCallError error) { return error != SystemCallError::kSuccess; }

SystemCallError reserve(Reservation &reservation, VmarHandle *vmar) {
  if (auto existing = __atomic_load_n(&reservation.value, __ATOMIC_ACQUIRE)) {
    *vmar = VmarHandle(existing);
    return SystemCallError::kSuccess;
  }

  // Zero: start is both the requested and the returned address, and this reservation can go
  // anywhere with room for it.
  uintptr_t start = 0;
  VmarHandle reserved;
  auto result = vmarReserve(kCurrentAddressSpace, reservation.size, 0, &start, &reserved);
  if (failed(result)) {
    return result;
  }

  uint64_t expected = 0;
  if (__atomic_compare_exchange_n(&reservation.value, &expected, static_cast<uint64_t>(reserved),
                                  false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    // Only a label, so a failure costs a less useful fault report and nothing else.
    size_t length = 0;
    while (reservation.label[length]) {
      ++length;
    }
    vmarLabel(reserved, reservation.label, length, start);

    *vmar = reserved;
    return SystemCallError::kSuccess;
  }

  // Another thread won, and its reservation is the one the process uses. This one must be released,
  // or its addresses would be left unreachable and never closed.
  handleClose(reserved);
  *vmar = VmarHandle(expected);
  return SystemCallError::kSuccess;
}

// One reservation the Loader placed an object of this process in, with this process's handle to it,
// which has only the read and write rights. See kAuxImage in <base/module.h>.
struct ImageEntry {
  uintptr_t start;
  size_t size;
  VmarHandle vmar;
};

// The reservations received so far, in pages from the heap rather than from malloc, so protecting
// the image never depends on the allocator. Entries are only added: the Loader unloads nothing, so
// a reservation lasts as long as the process.
pthread_mutex_t ImageLock = PTHREAD_MUTEX_INITIALIZER;
ImageEntry *Images = nullptr;
size_t ImageCount = 0;
size_t ImageCapacity = 0;

constexpr size_t kPageSize = 0x1000;

// Room for `more` entries beyond those held. Under ImageLock.
bool reserveImages(size_t more) {
  if (ImageCount + more <= ImageCapacity) {
    return true;
  }

  auto bytes = ((ImageCount + more) * sizeof(ImageEntry) + kPageSize - 1) & ~(kPageSize - 1);
  bytes = (bytes < 2 * ImageCapacity * sizeof(ImageEntry)) ? 2 * ImageCapacity * sizeof(ImageEntry)
                                                           : bytes;
  uintptr_t grown = 0;
  if (failed(allocate(0, bytes, MemoryPermissions::kReadWrite, &grown))) {
    return false;
  }

  if (Images) {
    memcpy(reinterpret_cast<void *>(grown), Images, ImageCount * sizeof(ImageEntry));
    release(reinterpret_cast<uintptr_t>(Images), ImageCapacity * sizeof(ImageEntry));
  }

  Images = reinterpret_cast<ImageEntry *>(grown);
  ImageCapacity = bytes / sizeof(ImageEntry);
  return true;
}

// Takes whatever the Loader has given since the last call: every object at start-up, then those
// each dlopen placed, which it gives before answering the open. Under ImageLock.
void receiveImages() {
  auto channel = imageChannel();
  if (!static_cast<uint64_t>(channel)) {
    return;
  }

  for (;;) {
    ImageReservation given[kMaxImageReservations];
    HandleInfo handles[kMaxImageReservations];
    size_t bytes = sizeof(given);
    size_t count = kMaxImageReservations;
    if (failed(channelRead(channel, given, &bytes, handles, &count))) {
      return;
    }

    auto room = reserveImages(count);
    for (size_t index = 0; index < count; ++index) {
      VmarHandle vmar(static_cast<uint64_t>(handles[index].handle));

      // Without kTransfer, which it needed to cross the channel: the image is this process's to
      // protect, and this handle goes nowhere else.
      auto kept = room && (index < bytes / sizeof(ImageReservation)) &&
                  (handles[index].type == ObjectType::kVmar) &&
                  !failed(handleReplace(vmar, VmarRights::kRead | VmarRights::kWrite, &vmar));
      if (!kept) {
        handleClose(vmar);
        continue;
      }

      Images[ImageCount++] = {static_cast<uintptr_t>(given[index].start),
                              static_cast<size_t>(given[index].size), vmar};
    }
  }
}

// The reservation holding all of [start, start + size), if any. Under ImageLock.
const ImageEntry *findImage(uintptr_t start, size_t size) {
  for (size_t index = 0; index < ImageCount; ++index) {
    const auto &entry = Images[index];
    if ((start >= entry.start) && (start - entry.start < entry.size) &&
        (size <= entry.size - (start - entry.start))) {
      return &entry;
    }
  }

  return nullptr;
}

// A reservation a program lent the C library, so its address-based calls (mprotect, madvise, mmap
// with MAP_FIXED, munmap) reach memory the program placed there itself. The library owns the handle
// from lending to return. See library/README.md#the-c-library.
struct LentEntry {
  uintptr_t start;
  size_t size;
  VmarHandle vmar;
};

// In pages from the heap, as the image table is, so the calls that use it never depend on the
// allocator, which reaches them itself. Few entries, so a search is a short scan.
pthread_mutex_t LentLock = PTHREAD_MUTEX_INITIALIZER;
LentEntry *Lent = nullptr;
size_t LentCount = 0;
size_t LentCapacity = 0;

// Room for one more entry. Under LentLock.
bool reserveLent() {
  if (LentCount < LentCapacity) {
    return true;
  }

  auto bytes = LentCapacity ? 2 * LentCapacity * sizeof(LentEntry) : kPageSize;
  uintptr_t grown = 0;
  if (failed(allocate(0, bytes, MemoryPermissions::kReadWrite, &grown))) {
    return false;
  }

  if (Lent) {
    memcpy(reinterpret_cast<void *>(grown), Lent, LentCount * sizeof(LentEntry));
    release(reinterpret_cast<uintptr_t>(Lent), LentCapacity * sizeof(LentEntry));
  }

  Lent = reinterpret_cast<LentEntry *>(grown);
  LentCapacity = bytes / sizeof(LentEntry);
  return true;
}
} // namespace

long __desktop_imageProtect(uintptr_t start, size_t size, uint64_t protection) {
  pthread_mutex_lock(&ImageLock);
  auto entry = findImage(start, size);
  if (!entry) {
    receiveImages();
    entry = findImage(start, size);
  }
  auto vmar = entry ? entry->vmar : VmarHandle();
  pthread_mutex_unlock(&ImageLock);

  if (!entry) {
    return static_cast<long>(SystemCallError::kOutOfBounds);
  }

  return static_cast<long>(
      vmarProtect(vmar, start, size, static_cast<MemoryPermissions>(protection)));
}

long __desktop_reservationLend(uint64_t vmar, uintptr_t start, size_t size) {
  if ((start % kPageSize) || !size || (start + size < start)) {
    return static_cast<long>(SystemCallError::kInvalid);
  }

  pthread_mutex_lock(&LentLock);
  auto result = SystemCallError::kSuccess;
  for (size_t index = 0; index < LentCount; ++index) {
    const auto &entry = Lent[index];
    if ((start < entry.start + entry.size) && (entry.start < start + size)) {
      result = SystemCallError::kExists;
    }
  }
  if (result == SystemCallError::kSuccess) {
    if (reserveLent()) {
      Lent[LentCount++] = {start, size, VmarHandle(vmar)};
    } else {
      result = SystemCallError::kNoMemory;
    }
  }
  pthread_mutex_unlock(&LentLock);
  return static_cast<long>(result);
}

long __desktop_reservationReturn(uintptr_t start) {
  pthread_mutex_lock(&LentLock);
  auto vmar = VmarHandle();
  auto found = false;
  for (size_t index = 0; index < LentCount; ++index) {
    if (Lent[index].start == start) {
      vmar = Lent[index].vmar;
      Lent[index] = Lent[--LentCount];
      found = true;
      break;
    }
  }
  pthread_mutex_unlock(&LentLock);

  if (!found) {
    return static_cast<long>(SystemCallError::kNotFound);
  }
  return static_cast<long>(handleClose(vmar));
}

long __desktop_reservationFind(uintptr_t start, size_t size, void *vmar) {
  pthread_mutex_lock(&LentLock);
  auto result = SystemCallError::kOutOfBounds;
  for (size_t index = 0; index < LentCount; ++index) {
    const auto &entry = Lent[index];
    if ((start >= entry.start) && (start - entry.start < entry.size) &&
        (size <= entry.size - (start - entry.start))) {
      *static_cast<VmarHandle *>(vmar) = entry.vmar;
      result = SystemCallError::kSuccess;
      break;
    }
  }
  pthread_mutex_unlock(&LentLock);
  return static_cast<long>(result);
}

long __desktop_processVmar(void *vmar) {
  return static_cast<long>(reserve(Heap, static_cast<VmarHandle *>(vmar)));
}

long __desktop_stackVmar(void *vmar) {
  return static_cast<long>(reserve(Stacks, static_cast<VmarHandle *>(vmar)));
}
