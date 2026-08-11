/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handle table
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/object.h>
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
      entry.rights = HandleRights();
      entry.nextFree = firstFree_;
      firstFree_ = slot;
    }
  }
}

handle HandleTable::add(ObjectRef object, HandleRights rights) {
  if (!object) {
    throw InvalidParameterException();
  }

  Lock::Region lock(lock_);
  size_t slot;

  if (firstFree_ != kEndOfFreeList) {
    slot = firstFree_;
    firstFree_ = entries_[slot].nextFree;

    // Skipping zero on wrap is what keeps handle zero invalid.
    if (!++entries_[slot].generation) {
      entries_[slot].generation = 1;
    }
  } else {
    if (entries_.size() == kMaxEntries) {
      DbgPrintf("Handle table is full");
      throw OutOfMemoryException();
    }

    // push_back gives the strong guarantee, and boost::intrusive_ptr moves rather than copies, so
    // a reallocation that fails leaves the table exactly as it was.
    entries_.push_back(Entry{nullptr, HandleRights(), kEndOfFreeList, 1});
    slot = entries_.size() - 1;
  }

  entries_[slot].object = std::move(object);
  entries_[slot].rights = rights;

  return (static_cast<handle>(entries_[slot].generation) << kGenerationShift) |
         static_cast<handle>(slot);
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

bool HandleTable::remove(handle value) {
  // Deliberately outlives the lock below. Dropping the last reference destroys the object, and a
  // destructor is arbitrary kernel code: Thread's takes the pool lock, Object::close takes its
  // parent's lock, and an object holding a handle to this same process would re-enter this table
  // and deadlock on a lock that does not recurse.
  ObjectRef released;

  {
    Lock::Region lock(lock_);
    auto entry = find(value);
    if (!entry) {
      return false;
    }

    released = std::move(entry->object);
    entry->nextFree = firstFree_;
    firstFree_ = static_cast<uint32_t>(value & kSlotMask);
  }

  return true;
}

} // namespace desktop::kernel
