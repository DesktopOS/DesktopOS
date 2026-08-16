/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handle table
 *   Desktop Kernel Core Component
 **********************************************************/
#include "object_int.h"

#include <iterator>
#include <kernel/observer.h>
#include <utility>

namespace desktop::kernel {

HandleTable::HandleTable() : firstFree_(kEndOfFreeList) {}

// Through clear() rather than by letting the vector destruct, so that the one place a table gives
// everything up is the same whether a process was taken apart or simply stopped being referenced.
// Ordinarily there is nothing left by now: Process::teardown clears the table when the last thread
// of the process dies, which is what breaks a handle a process holds to itself.
HandleTable::~HandleTable() { clear(); }

void HandleTable::clear() {
  // Deliberately outlives the lock below, for the reason remove() gives: dropping the last
  // reference to an object runs its destructor, which is arbitrary kernel code and may reach back
  // into this table.
  std::vector<ObjectRef> released;

  // The same, and for the same reason: cancelling one reaches the lock of whatever it was watching.
  Bindings detached;

  {
    Lock::Region lock(lock_);
    released.reserve(entries_.size());

    // Slot by slot rather than by discarding the table, so that the generations survive. They are
    // what makes a handle whose object is gone name nothing; a table that started again from an
    // empty one would hand the same value back out for something else.
    for (uint32_t slot = 0; slot < entries_.size(); ++slot) {
      auto &entry = entries_[slot];
      if (!entry.object) {
        continue;
      }

      released.push_back(std::move(entry.object));
      detached.splice_after(detached.before_begin(), entry.bindings);
      entry.rights = HandleRights();
      entry.nextFree = firstFree_;
      firstFree_ = slot;
    }
  }

  cancelBindings(detached, SystemCallError::kCanceled);
}

handle HandleTable::add(ObjectRef object, HandleRights rights) {
  if (!object) {
    throw InvalidParameterException();
  }

  Lock::Region lock(lock_);
  reserveLocked(1);
  return installLocked(std::move(object), rights);
}

void HandleTable::addAll(TransferredHandle *objects, size_t count, handle *values) {
  for (size_t i = 0; i < count; ++i) {
    if (!objects[i].object) {
      throw InvalidParameterException();
    }
  }

  Lock::Region lock(lock_);

  // Every slot first, so that the loop below cannot stop halfway with some of a message's handles
  // installed and the rest of them nowhere.
  reserveLocked(count);

  for (size_t i = 0; i < count; ++i) {
    values[i] = installLocked(std::move(objects[i].object), objects[i].rights);
  }
}

void HandleTable::reserve(size_t count) {
  Lock::Region lock(lock_);
  reserveLocked(count);
}

handle HandleTable::installLocked(ObjectRef object, HandleRights rights) {
  assert(firstFree_ != kEndOfFreeList);

  auto slot = firstFree_;
  firstFree_ = entries_[slot].nextFree;

  // Skipping zero on wrap is what keeps handle zero invalid. A slot that has never been used
  // carries generation zero, so this is also what gives a fresh one its first generation.
  if (!++entries_[slot].generation) {
    entries_[slot].generation = 1;
  }

  entries_[slot].object = std::move(object);
  entries_[slot].rights = rights;

  return (static_cast<handle>(entries_[slot].generation) << kGenerationShift) |
         static_cast<handle>(slot);
}

void HandleTable::reserveLocked(size_t count) {
  // Counted rather than kept, because the free list is walked no further than the request: an
  // ordinary add asks for one and looks at one entry.
  size_t available = 0;
  for (auto slot = firstFree_; (slot != kEndOfFreeList) && (available < count);
       slot = entries_[slot].nextFree) {
    ++available;
  }

  if (available >= count) {
    return;
  }

  auto shortfall = count - available;
  if ((entries_.size() + shortfall) > kMaxEntries) {
    DbgPrintf("Handle table is full");
    throw OutOfMemoryException();
  }

  // Reserved in one go, so that the only thing here which can throw does so before the free list
  // has been touched. The push_backs afterwards cannot: the capacity is already there, and
  // boost::intrusive_ptr moves rather than copies.
  entries_.reserve(entries_.size() + shortfall);

  while (shortfall--) {
    entries_.push_back(Entry{nullptr, HandleRights(), Bindings(), firstFree_, 0});
    firstFree_ = static_cast<uint32_t>(entries_.size() - 1);
  }
}

HandleTable::TakeResult HandleTable::take(const handle *values, size_t count,
                                          TransferredHandle *taken, const Object *const *forbidden,
                                          size_t forbiddenCount) {
  // Outlives the lock, for the reason clear() gives.
  Bindings detached;

  Lock::Region lock(lock_);

  // Checked in full before anything is removed, so that the pass below cannot stop halfway and
  // leave the caller having lost the handles it named ahead of the one that was wrong.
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

    // Slot rather than handle, because two values naming one slot cannot both be valid -- so this
    // is the same list twice over rather than a caller that happened to write a stale value down.
    for (size_t j = 0; j < i; ++j) {
      if ((values[j] & kSlotMask) == (values[i] & kSlotMask)) {
        return TakeResult::kRefused;
      }
    }
  }

  // No reference is dropped here, only moved out, so this does not run a destructor under the lock
  // -- which is the thing remove() and clear() go out of their way to avoid.
  //
  // The bindings do not travel with the handle. What was asked for was to be told on a port of this
  // process, by a holder that is giving the handle away, so the binding ends here rather than
  // reporting to a process that no longer has anything to do with it.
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
  auto generation = static_cast<uint16_t>(value >> kGenerationShift);
  size_t slot = value & kSlotMask;

  // Testing the generation before indexing anything is what refuses handle zero.
  if (!generation || (slot >= entries_.size())) {
    return nullptr;
  }

  auto &entry = entries_[slot];

  // The object test refuses a handle whose slot has been freed but not yet reused, which is why
  // the generation only has to advance when a slot is taken again.
  if (!entry.object || (entry.generation != generation)) {
    return nullptr;
  }

  return &entry;
}

// Exclusive rather than shared, even though this reads. Spinlock::previousIrql_ is a single
// non-atomic member that every acquirer writes, so concurrent shared holders arriving at different
// levels lower to whichever one won. It is benign today only because the one other shared caller
// arrives at passive level; a shared lookup is worth having once that is fixed.
ObjectRef HandleTable::lookup(handle value, HandleRights &rights) {
  Lock::Region lock(lock_);
  auto entry = find(value);
  if (!entry) {
    rights = HandleRights();
    return ObjectRef();
  }

  // Read under the same acquisition as the reference, so the rights a caller goes on to check are
  // the ones belonging to the handle it resolved rather than to whatever a slot holds afterwards.
  rights = entry->rights;
  return entry->object;
}

bool HandleTable::bind(handle value, Observer &observer) {
  Lock::Region lock(lock_);
  auto entry = find(value);
  if (!entry) {
    return false;
  }

  observer.reference();
  entry->bindings.push_back(observer);
  return true;
}

ObserverRef HandleTable::unbind(handle value, const Port *port, uintptr_t key) {
  Lock::Region lock(lock_);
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
      // The reference the list held, taken without adding one.
      ObserverRef found(&*next, false);
      bindings.erase_after(itr);
      return found;
    }
  }
}

void HandleTable::cancelBindings(Bindings &bindings, SystemCallError reason) {
  while (!bindings.empty()) {
    // The reference the list held, taken without adding one, so that what cancel() drops is the
    // source's and this is what is left holding it while that happens.
    ObserverRef observer(&bindings.front(), false);
    bindings.pop_front();
    observer->cancel(reason);
  }
}

bool HandleTable::remove(handle value) {
  // Deliberately outlives the lock below. Dropping the last reference destroys the object, and a
  // destructor is arbitrary kernel code: Thread's takes the pool lock, Object::close takes its
  // parent's lock, and an object holding a handle to this same process would re-enter this table
  // and deadlock on a lock that does not recurse.
  ObjectRef released;
  Bindings detached;

  {
    Lock::Region lock(lock_);
    auto entry = find(value);
    if (!entry) {
      return false;
    }

    released = std::move(entry->object);
    detached.splice_after(detached.before_begin(), entry->bindings);
    entry->nextFree = firstFree_;
    firstFree_ = static_cast<uint32_t>(value & kSlotMask);
  }

  cancelBindings(detached, SystemCallError::kCanceled);
  return true;
}

} // namespace desktop::kernel
