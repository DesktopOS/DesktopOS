/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Address space object
 *   Desktop Kernel Core Component
 **********************************************************/
#include <private/memory.h>

#include <internal/address_space.h>

namespace desktop::kernel {

static AddressSpace *SystemAddressSpace;

AddressSpace::AddressSpace(physaddr_t root, bool owned)
    : mappingLimit_(0), mappingNext_(0), root_(root), owned_(owned) {
  initializationComplete();
}

AddressSpace::~AddressSpace() {
  if (!owned_) {
    return;
  }

  // Freeing the tables that are loaded would leave this processor translating through pages that
  // have gone back to the free list. Nothing reaches here in that state today -- a process is held
  // by every thread it has -- but the cost of being sure is one comparison.
  //
  // Only this processor is covered. Another one still holding these tables needs a shootdown
  // interrupt, which does not exist yet.
  if (currentPcb()->pageDirectory == root_) {
    switchAddressSpace(SystemAddressSpace->root());
    currentPcb()->pageDirectory = SystemAddressSpace->root();
  }

  destroyUserAddressSpace(root_);
}

void AddressSpace::allocate(void *address, size_t size, MemoryPermissions permissions) {
  allocateUserPages(root_, address, size, permissions);
}

void AddressSpace::copyIn(void *address, const void *source, size_t size) {
  copyToUserAddressSpace(root_, address, source, size);
}

bool AddressSpace::copyOut(void *destination, const void *address, size_t size) {
  return copyFromUserAddressSpace(root_, destination, address, size);
}

AddressSpaceRef AddressSpace::create() {
  return (new AddressSpace(createUserAddressSpace(), true))->makeShared<AddressSpace>();
}

AddressSpaceRef AddressSpace::createSystem() {
  if (SystemAddressSpace) {
    throw InvalidOperationException();
  }

  auto space = (new AddressSpace(currentPageDirectory(), false))->makeShared<AddressSpace>();

  // The kernel's address space outlives every reference to it, and the destructor above reaches for
  // it while releasing somebody else's.
  SystemAddressSpace = space.get();
  SystemAddressSpace->reference();
  return space;
}

void AddressSpace::free(void *address, size_t size) { freeUserPages(root_, address, size); }

bool AddressSpace::isSystem() const { return !owned_; }

void *AddressSpace::mapAnonymous(size_t size) {
  if (!size) {
    return nullptr;
  }

  auto rounded = alignUp(size, kPageSize);
  uintptr_t address;

  {
    Lock::Region lock(lock_);

    // The subtraction cannot wrap: the two are equal until setArena moves them apart, and setArena
    // refuses a limit below the start. An address space with no arena fails here, which is what the
    // system process wants -- the kernel does not allocate out of the user half.
    if ((rounded < size) || (rounded > mappingLimit_ - mappingNext_)) {
      return nullptr;
    }

    address = mappingNext_;

    // A page of untouched address space between mappings, so that running off the end of one faults
    // instead of reaching the next.
    mappingNext_ += rounded + kPageSize;
  }

  // Outside the lock. Backing the range can allocate physical pages and build page tables, which is
  // more work than a spinlock should cover, and the range is already this caller's: the arena only
  // ever moves forwards, so nothing else can be handed the same addresses.
  allocateUserPages(root_, reinterpret_cast<void *>(address), rounded,
                    MemoryPermissions::kReadWrite);

  return reinterpret_cast<void *>(address);
}

physaddr_t AddressSpace::physicalAddress(void *address) {
  return userPhysicalAddress(root_, address);
}

physaddr_t AddressSpace::root() const { return root_; }

void AddressSpace::setArena(uintptr_t start, uintptr_t limit) {
  if ((start >= limit) || (limit > kUserAddressLimit)) {
    throw InvalidParameterException();
  }

  Lock::Region lock(lock_);

  if (mappingLimit_) {
    throw InvalidOperationException();
  }

  mappingNext_ = start;
  mappingLimit_ = limit;
}

void AddressSpace::unmapAnonymous(void *address, size_t size) {
  freeUserPages(root_, address, size);
}
} // namespace desktop::kernel
