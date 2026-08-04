/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handle table (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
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
class HandleTable : private boost::noncopyable {
public:
  HandleTable();
  ~HandleTable();

  // Installs a reference to the object and returns the handle naming it. Throws
  // OutOfMemoryException when the table is full and std::bad_alloc when it cannot grow. A caller
  // reaching this from a system call wants EMFILE for the first, which SystemCallError does not
  // name yet.
  //
  // A handle to the process owning the table, or to one of its own threads -- each of which holds
  // a reference to the process -- is a cycle nothing collects. The answer when something can
  // create one is an explicit process teardown that clears the table, not a check here: a cycle is
  // two hops long and this sees one end of it.
  handle add(ObjectRef object);

  // The object the handle names, or null if it names nothing. Null rather than an exception
  // because every caller is a system call handler choosing an errno, and because holding a stale
  // handle is an ordinary thing for a program to do rather than an error in the kernel.
  ObjectRef lookup(handle value);

  // The same, refusing a handle whose object is not a T. Mirrors Object::open<T> except in
  // returning null where that throws, for the reason above.
  template <typename T> boost::intrusive_ptr<T> lookup(handle value) {
    return boost::dynamic_pointer_cast<T>(lookup(value));
  }

  // Releases the handle, dropping the reference it holds. Returns false if it named nothing.
  bool remove(handle value);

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
