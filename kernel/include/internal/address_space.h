/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Address space object (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/memory.h>
#include <desktop/object.h>
#include <internal/memory.h>

namespace desktop::kernel {

// One user address space: the level 4 table whose lower half belongs to a process, and the arena
// anonymous mappings come out of. The upper half is the kernel's and is shared by every address
// space, so what this owns is the lower half and the tables that reach it.
//
// It is an object so that a handle can name it. That is what lets one process build another's
// memory without being that process, which is what a loader outside the kernel needs.
//
// It has no name in the object namespace. A path under the owning process would make
// Object::parent_ a reference back to the process while the process holds one forward, and nothing
// collects a cycle.
class AddressSpace : public Object {
public:
  ~AddressSpace();

  // A fresh address space: the kernel half shared, the user half empty. The arena is empty until a
  // loader says where the image ended, so mapAnonymous fails until then.
  static AddressSpaceRef create();

  // The address space boot built, wrapped so that the system process has one like every other
  // process. It owns nothing -- those tables outlive every object -- and only the first call may
  // create it.
  static AddressSpaceRef createSystem();

  // The physical address of the level 4 table, which is what the scheduler loads into cr3.
  physaddr_t root() const;

  bool isSystem() const;

  // Anonymous, zeroed, read/write memory. The C library builds its heap and every thread control
  // block out of this, so it is reached from a system call rather than only from a loader.
  //
  // Addresses come from a bump pointer. Freeing releases the pages but not the addresses, so a
  // program that maps and unmaps in a loop exhausts the arena rather than reusing it. That is
  // enough for a heap, which grows and rarely gives back, and is the piece to replace first when
  // this becomes a real virtual memory manager.
  void *mapAnonymous(size_t size);
  void unmapAnonymous(void *address, size_t size);

  // Where the arena runs. A loader sets this once, after placing an image, because where the arena
  // can start is a property of what was loaded rather than of the address space.
  void setArena(uintptr_t start, uintptr_t limit);

  // The page granular operations, forwarded to the architecture's page table code. They are here so
  // that a caller holding an address space does not also have to carry its root around.
  void allocate(void *address, size_t size, MemoryPermissions permissions);
  void free(void *address, size_t size);
  void copyIn(void *address, const void *source, size_t size);
  bool copyOut(void *destination, const void *address, size_t size);
  physaddr_t physicalAddress(void *address);

private:
  AddressSpace(physaddr_t root, bool owned);

  uintptr_t mappingLimit_;
  uintptr_t mappingNext_;
  physaddr_t root_;

  // Whether the destructor releases the tables. The system address space is the one boot built and
  // is only wrapped, never owned.
  bool owned_;
};
} // namespace desktop::kernel
