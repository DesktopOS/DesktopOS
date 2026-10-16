/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Handle table
 *   Desktop Kernel Core Component
 **********************************************************/
#include "object_int.h"

#include <algorithm>
#include <iterator>
#include <kernel/observer.h>
#include <utility>

namespace desktop::kernel {

TransferredHandle &TransferredHandle::operator=(TransferredHandle &&other) noexcept {
  if (this != &other) {
    close();
    object = std::move(other.object);
    rights = other.rights;
  }

  return *this;
}

void TransferredHandle::close() noexcept {
  if (object) {
    object->handleClosed(rights);
    object.reset();
  }
}

HandleTable::HandleTable(MemoryAccount *account) : firstFree_(kEndOfFreeList), account_(account) {}

// Releases through clear() rather than the chunks' destructors, so a table is emptied the same way
// whether its process was torn down or just stopped being referenced. Usually the table is already
// empty: Process::teardown clears it when the last thread dies, which breaks handles a process
// holds to itself.
HandleTable::~HandleTable() { clear(); }

void HandleTable::clear() {
  // One slot at a time, so releasing a table allocates nothing. The process has no threads by now,
  // so nothing can add a handle behind the cursor.
  for (uint32_t slot = 0;; ++slot) {
    // Both outlive the lock below: dropping the last object reference runs arbitrary kernel code,
    // and cancelling a binding takes the watched object's lock.
    ObjectRef released;
    HandleRights rights;
    Bindings detached;

    {
      Spinlock::Region lock(lock_);
      if (slot == size()) {
        return;
      }

      auto &entry = at(slot);
      if (!entry.object) {
        continue;
      }

      released = std::move(entry.object);
      rights = entry.rights;
      detached.splice_after(detached.before_begin(), entry.bindings);
      entry.rights = HandleRights();
      entry.nextFree = firstFree_;
      firstFree_ = slot;
    }

    cancelBindings(detached, SystemCallError::kCanceled);
    released->handleClosed(rights);
  }
}

handle HandleTable::add(ObjectRef object, HandleRights rights) {
  if (!object) {
    throw InvalidParameterException();
  }

  // Opened before the handle is installed, since another thread could close it as soon as it is,
  // and a close reported before its open would take a count below zero.
  auto *opened = object.get();
  opened->handleOpened(rights);

  try {
    Spinlock::Region lock(lock_);
    reserveLocked(1);
    return installLocked(std::move(object), rights);
  } catch (...) {
    // Nothing was installed, so `object` still holds its reference.
    opened->handleClosed(rights);
    throw;
  }
}

void HandleTable::addAll(TransferredHandle *objects, size_t count, handle *values) {
  for (size_t i = 0; i < count; ++i) {
    if (!objects[i].object) {
      throw InvalidParameterException();
    }
  }

  Spinlock::Region lock(lock_);

  // Reserve every slot first, so the loop below cannot stop halfway with only some of a message's
  // handles installed.
  reserveLocked(count);

  for (size_t i = 0; i < count; ++i) {
    values[i] = installLocked(std::move(objects[i].object), objects[i].rights);
  }
}

void HandleTable::reserve(size_t count) {
  Spinlock::Region lock(lock_);
  reserveLocked(count);
}

handle HandleTable::installLocked(ObjectRef object, HandleRights rights) {
  assert(firstFree_ != kEndOfFreeList);

  auto slot = firstFree_;
  auto &entry = at(slot);
  firstFree_ = entry.nextFree;

  // Skipping zero on wrap keeps handle zero invalid. A never-used slot has generation zero, so this
  // also gives it its first generation.
  if (!++entry.generation) {
    entry.generation = 1;
  }

  entry.object = std::move(object);
  entry.rights = rights;

  return (static_cast<handle>(entry.generation) << kGenerationShift) | static_cast<handle>(slot);
}

void HandleTable::reserveLocked(size_t count) {
  // Counted as needed rather than maintained: the free list is only walked as far as the request,
  // so an ordinary add looks at one entry.
  size_t available = 0;
  for (auto slot = firstFree_; (slot != kEndOfFreeList) && (available < count);
       slot = at(slot).nextFree) {
    ++available;
  }

  if (available >= count) {
    return;
  }

  auto added = (count - available + kChunkEntries - 1) / kChunkEntries;
  if ((size() + (added * kChunkEntries)) > kMaxEntries) {
    DbgPrintf("Handle table is full");
    throw OutOfMemoryException();
  }

  // The directory grows geometrically, since reserving exactly would copy it at every chunk. Room
  // for every pointer comes first, so a push_back below cannot throw.
  if (chunks_.capacity() < (chunks_.size() + added)) {
    chunks_.reserve(std::max(chunks_.size() + added, chunks_.capacity() * 2));
  }

  // A chunk at a time, each allocated and paid for before it joins the table. A failure partway
  // leaves the chunks already added as free slots, which is still a consistent table.
  while (added--) {
    auto chunk = std::make_unique<Chunk>();
    if (!charge_.take(account_.get(), sizeof(Chunk))) {
      throw OutOfMemoryException();
    }

    chunks_.push_back(std::move(chunk));

    // Linked from the top down, so the chunk's slots are handed out lowest first.
    for (auto slot = size(); slot-- > (size() - kChunkEntries);) {
      at(static_cast<uint32_t>(slot)).nextFree = firstFree_;
      firstFree_ = static_cast<uint32_t>(slot);
    }
  }
}

HandleTable::TakeResult HandleTable::take(const handle *values, size_t count,
                                          TransferredHandle *taken, const Object *const *forbidden,
                                          size_t forbiddenCount) {
  // Outlives the lock, as in clear().
  Bindings detached;

  Spinlock::Region lock(lock_);

  // Check everything before removing anything, so the pass below cannot stop halfway after the
  // caller has lost the handles before a bad one.
  for (size_t i = 0; i < count; ++i) {
    auto entry = find(values[i]);
    if (!entry) {
      return TakeResult::kNoHandle;
    }

    if (!hasRights(entry->rights, CommonRights::kTransfer)) {
      return TakeResult::kNoTransferRight;
    }

    for (size_t j = 0; j < forbiddenCount; ++j) {
      if (entry->object.get() == forbidden[j]) {
        return TakeResult::kRefused;
      }
    }

    // Compared by slot rather than handle, since two values for one slot cannot both be valid; this
    // catches the same handle listed twice.
    for (size_t j = 0; j < i; ++j) {
      if ((values[j] & kSlotMask) == (values[i] & kSlotMask)) {
        return TakeResult::kRefused;
      }
    }
  }

  // No reference is dropped here, only moved, so no destructor runs under the lock (which remove()
  // and clear() are careful to avoid).
  //
  // Bindings do not travel with the handle. They were requested on a port of this process by a
  // holder that is now giving the handle away, so they end here rather than reporting to a process
  // that no longer has anything to do with them.
  for (size_t i = 0; i < count; ++i) {
    auto entry = find(values[i]);
    taken[i].object = std::move(entry->object);
    taken[i].rights = entry->rights;

    detached.splice_after(detached.before_begin(), entry->bindings);
    entry->rights = HandleRights();
    entry->nextFree = firstFree_;
    firstFree_ = static_cast<uint32_t>(values[i] & kSlotMask);
  }

  lock.release();
  cancelBindings(detached, SystemCallError::kCanceled);
  return TakeResult::kTaken;
}

HandleTable::Entry *HandleTable::find(handle value) {
  auto generation = static_cast<uint32_t>(value >> kGenerationShift);
  auto slot = static_cast<uint32_t>(value & kSlotMask);

  // Checking the generation first rejects handle zero.
  if (!generation || (slot >= size())) {
    return nullptr;
  }

  auto &entry = at(slot);

  // The object check rejects a handle whose slot was freed but not yet reused, so the generation
  // only needs to advance when a slot is reused.
  if (!entry.object || (entry.generation != generation)) {
    return nullptr;
  }

  return &entry;
}

// Exclusive rather than shared, even though this only reads. Spinlock::previousIrql_ is a single
// non-atomic member written by every acquirer, so shared holders arriving at different levels would
// restore whichever level won. It only works now because the one other shared caller arrives at
// passive level; shared lookups are worth enabling once that is fixed.
ObjectRef HandleTable::lookup(handle value, HandleRights &rights) {
  Spinlock::Region lock(lock_);
  auto entry = find(value);
  if (!entry) {
    rights = HandleRights();
    return ObjectRef();
  }

  // Read under the same acquisition as the reference, so the caller checks the rights of the handle
  // it resolved.
  rights = entry->rights;
  return entry->object;
}

bool HandleTable::bind(handle value, Observer &observer) {
  Spinlock::Region lock(lock_);
  auto entry = find(value);
  if (!entry) {
    return false;
  }

  observer.reference();
  entry->bindings.push_back(observer);
  return true;
}

ObserverRef HandleTable::unbind(handle value, const Port *port, uintptr_t key) {
  Spinlock::Region lock(lock_);
  auto entry = find(value);
  if (!entry) {
    return nullptr;
  }

  auto &bindings = entry->bindings;
  for (auto itr = bindings.before_begin();; ++itr) {
    auto next = std::next(itr);
    if (next == bindings.end()) {
      return nullptr;
    }

    if (next->matches(entry->object.get(), port, key)) {
      // Adopt the list's reference.
      ObserverRef found(&*next, false);
      bindings.erase_after(itr);
      return found;
    }
  }
}

void HandleTable::cancelBindings(Bindings &bindings, SystemCallError reason) {
  while (!bindings.empty()) {
    // Adopt the list's reference, so this one keeps the observer alive while cancel() drops the
    // source's.
    ObserverRef observer(&bindings.front(), false);
    bindings.pop_front();
    observer->cancel(reason);
  }
}

bool HandleTable::remove(handle value) {
  // Outlives the lock below. Dropping the last reference runs the object's destructor, which is
  // arbitrary kernel code: Thread's takes the pool lock, Object::close takes its parent's lock, and
  // an object holding a handle to this process would re-enter this table and deadlock on a
  // non-recursive lock.
  ObjectRef released;
  HandleRights rights;
  Bindings detached;

  {
    Spinlock::Region lock(lock_);
    auto entry = find(value);
    if (!entry) {
      return false;
    }

    released = std::move(entry->object);
    rights = entry->rights;
    detached.splice_after(detached.before_begin(), entry->bindings);
    entry->nextFree = firstFree_;
    firstFree_ = static_cast<uint32_t>(value & kSlotMask);
  }

  cancelBindings(detached, SystemCallError::kCanceled);
  released->handleClosed(rights);
  return true;
}

HandleTable::ReplaceResult HandleTable::replace(handle value, HandleRights rights,
                                                handle &replaced) {
  // Both outlive the lock: the object is told of the new rights after it, and dropping this
  // reference can run its destructor.
  ObjectRef object;
  HandleRights before;
  Bindings detached;

  {
    Spinlock::Region lock(lock_);
    auto entry = find(value);
    if (!entry) {
      return ReplaceResult::kNoHandle;
    }

    if (!hasRights(entry->rights, rights)) {
      return ReplaceResult::kNotSubset;
    }

    // Zero is never a generation, as in installLocked, so a handle is never zero.
    if (!++entry->generation) {
      entry->generation = 1;
    }

    object = entry->object;
    before = entry->rights;
    entry->rights = rights;
    detached.splice_after(detached.before_begin(), entry->bindings);
    replaced = (static_cast<handle>(entry->generation) << kGenerationShift) | (value & kSlotMask);
  }

  cancelBindings(detached, SystemCallError::kCanceled);

  // As a duplicate followed by a close would report it, opening first so a count never passes
  // through zero.
  if (static_cast<uint64_t>(before) != static_cast<uint64_t>(rights)) {
    object->handleOpened(rights);
    object->handleClosed(before);
  }

  return ReplaceResult::kReplaced;
}
} // namespace desktop::kernel
