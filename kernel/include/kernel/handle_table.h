/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Handle table
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <boost/core/noncopyable.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/object.h>
#include <kernel/spinlock.h>
#include <vector>

namespace desktop::kernel {

// A handle that has been taken out of one table and not yet put into another, which is what a
// handle is while it is travelling in a channel message. It is the pair a table entry holds --
// what is named and what the name permits -- with the name itself gone, since a handle value means
// nothing outside the table it came from.
struct TransferredHandle {
  ObjectRef object;
  HandleRights rights;
};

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

  template <typename T>
  handle add(const boost::intrusive_ptr<T> &object, typename T::Rights rights) {
    return add(ObjectRef(object), HandleRights(rights));
  }

  // For an object reached by pointer rather than by reference count, which is how an address space
  // is added: taking the address of the reference is what builds the table's reference to it.
  template <typename T> handle add(T *object, typename T::Rights rights) {
    return add(ObjectRef(object), HandleRights(rights));
  }

  // Installs `count` handles at once, `values` receiving the handle naming each. Either all of
  // them are installed or none are: it throws before touching anything if the table cannot be
  // grown to hold them all, which is what lets channelRead deliver a message's handles without
  // having to take back the ones it managed to install.
  //
  // The objects are moved out of `objects`, so each is null afterwards.
  void addAll(TransferredHandle *objects, size_t count, handle *values);

  // Room for a number of handles, taken while running out of memory still costs nothing, so that a
  // later addAll of that many cannot be the step that fails. RangeAllocator::reserve is here for
  // the same reason: a caller moving handles out of one table and into another has no way back to
  // the table it emptied, so it asks for the room before it begins.
  void reserve(size_t count);

  // Why take() refused, which is the errno the caller reports. Separate answers rather than a bool
  // for the reason lookup() hands back null: every caller is a system call handler choosing one,
  // and each of these is a different mistake by the process that made the call.
  enum class TakeResult {
    kTaken,

    // A handle named nothing, which is kBadFile.
    kNoHandle,

    // A handle named something it may not give away, which is kAccess.
    kNoTransferRight,

    // The list named one handle twice, or named something the caller refuses to move, which is
    // kInvalid.
    kRefused
  };

  // Removes `count` handles at once, `taken` receiving what each named and what it permitted.
  // Every one must exist and carry kTransfer, no two may name the same slot, and none may name an
  // object in `forbidden` -- which is how channelWrite refuses to send a channel one of its own
  // ends. Nothing is removed unless all of it can be, so a write that is going to fail leaves the
  // sender holding everything it had.
  //
  // A duplicate is refused rather than tolerated: one slot named twice would be freed twice, which
  // puts it on the free list twice and hands the same slot out to two later handles.
  TakeResult take(const handle *values, size_t count, TransferredHandle *taken,
                  const Object *const *forbidden = nullptr, size_t forbiddenCount = 0);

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
  // enumeration T defines. Returns null rather than throwing, for the reason above.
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

  // Records a binding against the handle it was made through, so that closing the handle is what
  // takes it back. False when the handle no longer names anything, in which case the caller holds a
  // binding nothing will ever cancel and has to cancel it itself.
  bool bind(handle value, Observer &observer);

  // Takes back the binding `value` made on `port` with `key`, or null if it made no such one. The
  // caller cancels it, because cancelling reaches the watched object's lock and this table's lock
  // is not one that may be taken inside of.
  ObserverRef unbind(handle value, const Port *port, uintptr_t key);

  // Cancels bindings taken off a table. No lock may be held: each of these reaches the lock of
  // whatever it was watching.
  static void cancelBindings(Bindings &bindings, SystemCallError reason);

  // Releases the handle, dropping the reference it holds. Returns false if it named nothing.
  bool remove(handle value);

  // Releases every handle without allocating, which is what a process gives up when it is taken
  // apart. The table stays usable and empty afterwards rather than becoming unusable, because the
  // destructor is not the only caller.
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

    // What this handle asked to be told about. They go when it does, which is what stops a binding
    // from holding open something the process can no longer reach.
    Bindings bindings;

    uint32_t nextFree;
    uint16_t generation;
  };

  // The lock must already be held. Returns the entry the handle names, or null.
  Entry *find(handle value);

  // The lock must already be held, and a free slot must exist. Takes one and puts the object in
  // it. Everything that can fail is reserveLocked's, so this cannot, which is what makes an
  // install of several handles all or nothing.
  handle installLocked(ObjectRef object, HandleRights rights);

  // The lock must already be held. Grows the table until `count` slots are free, throwing
  // OutOfMemoryException when it is full and std::bad_alloc when it cannot grow. Nothing is
  // installed, so a caller that gets past this has as many slots as it asked for.
  void reserveLocked(size_t count);

  std::vector<Entry> entries_;
  uint32_t firstFree_;

  // The table's own lock rather than the owning process's. Object::lock_ is taken by
  // Object::waitMultiple on arbitrary objects, and putting a handle table acquisition into that set
  // would order this against every object in the system.
  Spinlock lock_;
};
} // namespace desktop::kernel
