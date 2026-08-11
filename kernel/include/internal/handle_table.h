/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handle table (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <boost/core/noncopyable.hpp>
#include <cstdint>
#include <desktop/object.h>
#include <desktop/syncbase.h>
#include <desktop/types.h>
#include <vector>

namespace desktop::kernel {

// A process's handles. A handle is a process-local name for a kernel object, and holding one holds
// a reference to it: the object lives until the last handle and the last ObjectRef are gone.
//
// A handle is a slot index in the low sixteen bits and a generation in the high sixteen. The
// generation advances every time a slot is reused and is never zero, so a handle whose object was
// closed is refused rather than naming whatever object took the slot -- and so that zero, which a
// caller who never initialised the value passes, is never valid.
//
// The rights a handle carries are recorded here beside the reference and not on the object, which
// is what lets two handles to one object permit different things. They are fixed when the handle is
// made: nothing raises the rights of a handle that exists, so a caller holding one can reason about
// what it allows without asking again.
class HandleTable : private boost::noncopyable {
public:
  HandleTable();
  ~HandleTable();

  // Installs a reference to the object with the given rights and returns the handle naming it.
  // Throws OutOfMemoryException when the table is full and std::bad_alloc when it cannot grow. A
  // caller reaching this from a system call wants EMFILE for the first, which SystemCallError does
  // not name yet.
  //
  // A handle to the process owning the table, or to one of its own threads -- each of which holds
  // a reference to the process -- is a cycle nothing collects by reference counting alone. What
  // breaks it is Process::teardown calling clear() below once the last thread is gone, rather than
  // a check here: a cycle is two hops long and this sees one end of it.
  //
  // The kind-erased form, which handleDuplicate needs: it is given a handle and told nothing about
  // what it names. Everything else goes through one of the two below, which take the rights
  // enumeration belonging to what is being installed and so cannot be handed another kind's.
  handle add(ObjectRef object, HandleRights rights);

  template <typename T> handle add(boost::intrusive_ptr<T> object, typename T::Rights rights) {
    return add(ObjectRef(object), HandleRights(rights));
  }

  // For an object reached by pointer rather than by reference count, which is how an address space
  // is added: taking the address of the reference is what builds the table's reference to it.
  template <typename T> handle add(T *object, typename T::Rights rights) {
    return add(ObjectRef(object), HandleRights(rights));
  }

  // The object the handle names, or null if it names nothing, with `rights` receiving what the
  // handle carries. Null rather than an exception because every caller is a system call handler
  // choosing an errno, and because holding a stale handle is an ordinary thing for a program to do
  // rather than an error in the kernel.
  //
  // The rights come back from the same acquisition that produced the object, so what a caller
  // checks them against is the handle it resolved rather than whatever occupies the slot by the
  // time it asks. `rights` is left as kNone when nothing was found.
  ObjectRef lookup(handle value, HandleRights &rights);

  // The same, refusing a handle whose object is not a T, and reporting its rights as the
  // enumeration T defines. Mirrors Object::open<T> except in returning null where that throws, for
  // the reason above.
  //
  // Putting the kind back on the rights here is what makes them safe to read. The type is settled
  // by the same cast that settles the object, so a handler that resolved a Pageset can only compare
  // against PagesetRights, and a bit is never interpreted against a kind it was not defined for.
  template <typename T> boost::intrusive_ptr<T> lookup(handle value, typename T::Rights &rights) {
    HandleRights held;
    auto object = boost::dynamic_pointer_cast<T>(lookup(value, held));
    rights = held.as<typename T::Rights>();
    return object;
  }

  // Releases the handle, dropping the reference it holds. Returns false if it named nothing.
  bool remove(handle value);

  // Releases every handle at once, which is what a process gives up when it is taken apart. The
  // table stays usable and empty afterwards rather than becoming unusable, because the destructor
  // is not the only caller.
  void clear();

private:
  static constexpr uint32_t kEndOfFreeList = 0xffffffff;
  static constexpr unsigned kGenerationShift = 16;

  // The slot index is sixteen bits wide, so this is the size of the table rather than a policy.
  static constexpr size_t kMaxEntries = 0x10000;
  static constexpr handle kSlotMask = 0xffff;

  // A free entry has no object and carries the index of the next free one, so that releasing a
  // handle allocates nothing and therefore cannot fail. nextFree is thirty-two bits because
  // sixteen cannot hold kEndOfFreeList alongside every slot index.
  struct Entry {
    ObjectRef object;
    HandleRights rights;
    uint32_t nextFree;
    uint16_t generation;
  };

  // The lock must already be held. Returns the entry the handle names, or null.
  Entry *find(handle value);

  std::vector<Entry> entries_;
  uint32_t firstFree_;

  // The table's own lock rather than the owning process's. Object::lock_ is taken by
  // Object::waitMultiple on arbitrary objects and by addChild and removeChild, and putting a
  // handle table acquisition into that set would order this against every object in the system.
  Spinlock lock_;
};
} // namespace desktop::kernel
