/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Handle table
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <boost/core/noncopyable.hpp>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/account.h>
#include <kernel/object.h>
#include <kernel/spinlock.h>
#include <memory>
#include <vector>

namespace desktop::kernel {

// A handle removed from one table and not yet added to another, as while it travels in a channel
// message. It is a table entry's object and rights without the handle value, which only means
// something in its own table.
//
// Moved, never copied: it is still the handle it was in the table, and closing it with an unread
// message is the handle's close (Object::handleClosed), which a copy would report twice.
struct TransferredHandle {
  TransferredHandle() = default;
  TransferredHandle(TransferredHandle &&other) noexcept
      : object(std::move(other.object)), rights(other.rights) {}
  TransferredHandle &operator=(TransferredHandle &&other) noexcept;
  TransferredHandle(const TransferredHandle &) = delete;
  TransferredHandle &operator=(const TransferredHandle &) = delete;
  ~TransferredHandle() { close(); }

  ObjectRef object;
  HandleRights rights;

private:
  // Closes the handle if it still holds an object.
  void close() noexcept;
};

// Process-local object references and immutable rights. Handles encode a 32-bit slot and a nonzero
// 32-bit generation, advanced on reuse to reject stale handles until that generation wraps.
//
// The table grows a chunk of slots at a time and never shrinks. Its chunks are charged to the
// process's memory account, so the kernel memory limit (see "Kernel memory charges" in
// kernel/memory/memory.md) is what bounds how many handles a process holds; the slot width is a
// bound no process reaches first.
class HandleTable : private boost::noncopyable {
public:
  // `account` pays for the table's growth, or null for the kernel's own process.
  explicit HandleTable(MemoryAccount *account);
  ~HandleTable();

  // Installs an object reference with the supplied rights. Throws OutOfMemoryException if growing
  // the table would pass the account's kernel limit or the slot width, or std::bad_alloc if the
  // allocation fails.
  // Process::teardown clears handles to break process/thread reference cycles.
  // This kind-erased overload supports handleDuplicate; typed overloads check rights.
  handle add(ObjectRef object, HandleRights rights);

  template <typename T>
  handle add(const boost::intrusive_ptr<T> &object, typename T::Rights rights) {
    return add(ObjectRef(object), HandleRights(rights));
  }

  // For an object held by pointer rather than reference, such as an address space: taking the
  // pointer builds the table's reference to it.
  template <typename T> handle add(T *object, typename T::Rights rights) {
    return add(ObjectRef(object), HandleRights(rights));
  }

  // Installs `count` handles, storing each handle value in `values`. All or nothing: it throws
  // before changing anything if the table cannot grow to hold them all, so channelRead never has to
  // take back handles it already installed.
  //
  // The objects are moved out of `objects`, leaving each null.
  void addAll(TransferredHandle *objects, size_t count, handle *values);

  // Reserves room for `count` handles while running out of memory still costs nothing, so a later
  // addAll of that many cannot fail. A caller moving handles between tables cannot put them back in
  // the table it emptied, so it reserves first (like RangeAllocator::reserve).
  void reserve(size_t count);

  // Why take() refused, mapped to the errno the caller reports. Each is a different mistake by the
  // calling process.
  enum class TakeResult {
    kTaken,

    // A handle referred to nothing: kBadFile.
    kNoHandle,

    // A handle lacks the right to be transferred: kAccessDenied.
    kNoTransferRight,

    // The list named one handle twice, or named an object the caller forbids: kInvalid.
    kRefused
  };

  // Removes `count` handles, storing each one's object and rights in `taken`. Every handle must
  // exist and carry kTransfer, no slot may appear twice, and none may refer to an object in
  // `forbidden` (which is how channelWrite refuses to send a channel its own end). Nothing is
  // removed unless everything can be, so a failing write leaves the sender with all its handles.
  //
  // Duplicates are refused: freeing one slot twice would put it on the free list twice and give it
  // to two later handles.
  TakeResult take(const handle *values, size_t count, TransferredHandle *taken,
                  const Object *const *forbidden = nullptr, size_t forbiddenCount = 0);

  // The object the handle refers to, or null, with `rights` receiving the handle's rights. Null
  // rather than an exception because every caller is a system call handler choosing an errno, and
  // using a stale handle is an ordinary program mistake, not a kernel error.
  //
  // The rights come from the same lookup as the object, so the caller checks the handle it resolved
  // rather than whatever occupies the slot later. `rights` is kNone when nothing was found.
  ObjectRef lookup(handle value, HandleRights &rights);

  // Like lookup, but refuses a handle whose object is not a T and returns its rights as T's rights
  // type. Returns null rather than throwing, as above.
  //
  // Typing the rights here makes them safe to read: the same cast determines both the object's type
  // and the rights type, so a handler that resolved a Pageset can only compare against
  // PagesetRights.
  template <typename T> boost::intrusive_ptr<T> lookup(handle value, typename T::Rights &rights) {
    HandleRights held;
    auto object = boost::dynamic_pointer_cast<T>(lookup(value, held));
    rights = held.as<typename T::Rights>();
    return object;
  }

  // Records a binding against the handle it was made through, so closing the handle releases it.
  // False if the handle no longer refers to anything; the caller must then cancel the binding
  // itself.
  bool bind(handle value, Observer &observer);

  // Removes the binding `value` made on `port` with `key`, or returns null if there is none. The
  // caller cancels it, since cancelling takes the watched object's lock, which must not be taken
  // inside this table's lock.
  ObserverRef unbind(handle value, const Port *port, uintptr_t key);

  // Cancels bindings removed from a table. No lock may be held, since each takes its watched
  // object's lock.
  static void cancelBindings(Bindings &bindings, SystemCallError reason);

  // Releases the handle, dropping the reference it holds. Returns false if it named nothing.
  bool remove(handle value);

  // Why replace() refused, mapped to the errno the caller reports.
  enum class ReplaceResult {
    kReplaced,

    // The handle referred to nothing: kBadFile.
    kNoHandle,

    // The rights asked for are not a subset of the handle's: kAccessDenied.
    kNotSubset
  };

  // Gives the entry `value` names the rights `rights` and a new generation, and stores its new
  // value in `replaced`, so the old value refers to nothing. Bindings made through the old value
  // are cancelled, since they were checked against rights the entry may no longer have.
  //
  // In place, so it allocates nothing and cannot run out of memory between giving up the old handle
  // and installing the new.
  ReplaceResult replace(handle value, HandleRights rights, handle &replaced);

  // Releases every handle without allocating, as when a process is torn down. The table remains
  // usable and empty, since the destructor is not the only caller.
  void clear();

private:
  static constexpr uint32_t kEndOfFreeList = 0xffffffff;
  static constexpr unsigned kGenerationShift = 32;
  static constexpr handle kSlotMask = 0xffffffff;

  // Slots per chunk. Small, since every process starts with one and most hold a few dozen handles.
  static constexpr unsigned kChunkShift = 6;
  static constexpr size_t kChunkEntries = size_t{1} << kChunkShift;

  // The slot index is 32 bits and kEndOfFreeList must not be one, so the last chunk is never
  // allocated. This is the encoding's limit, not a policy: the account's kernel limit stops a
  // process long before it.
  static constexpr size_t kMaxEntries = (size_t{1} << 32) - kChunkEntries;

  // A free entry has no object and holds the index of the next free entry, so releasing a handle
  // never allocates and cannot fail.
  struct Entry {
    ObjectRef object;
    HandleRights rights;

    // Bindings made through this handle. They are released with it, so a binding cannot keep alive
    // something the process can no longer reach.
    Bindings bindings;

    uint32_t nextFree = kEndOfFreeList;
    uint32_t generation = 0;
  };

  // Entries live in chunks that never move, so growth copies only the directory's pointers and
  // never asks the heap for more than a chunk and the directory.
  struct Chunk {
    Entry entries[kChunkEntries];
  };

  // The entry for a slot below size(). The lock must be held.
  Entry &at(uint32_t slot) {
    return chunks_[slot >> kChunkShift]->entries[slot & (kChunkEntries - 1)];
  }

  size_t size() const { return chunks_.size() * kChunkEntries; }

  // Returns the entry the handle refers to, or null. The lock must be held.
  Entry *find(handle value);

  // Installs the object in a free slot, which must exist. The lock must be held. Cannot fail, since
  // reserveLocked does everything that can, which makes multi-handle installs all or nothing.
  handle installLocked(ObjectRef object, HandleRights rights);

  // Grows the table by whole chunks until `count` slots are free, throwing OutOfMemoryException
  // when the chunks would pass the account's kernel limit or the slot width, and std::bad_alloc
  // when allocating them fails. Installs nothing. The lock must be held.
  void reserveLocked(size_t count);

  std::vector<std::unique_ptr<Chunk>> chunks_;
  uint32_t firstFree_;

  // What growth pays from, and what it has paid: every chunk, but not the directory.
  MemoryAccountRef account_;
  KernelCharge charge_;

  // The table's own lock rather than the process's. Object::lock_ is taken by Object::waitMultiple
  // on arbitrary objects, and taking a handle table lock in that set would order this against every
  // object.
  Spinlock lock_;
};
} // namespace desktop::kernel
