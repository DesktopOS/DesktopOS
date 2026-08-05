/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory manager (internal)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cstdint>
#include <desktop/memory.h>
#include <desktop/types.h>

namespace desktop::kernel {
constexpr unsigned kPageSize = 0x1000;

// A level 3 entry with the page size bit set maps this much memory directly
// instead of pointing at a level 2 table. Boot uses these to cover physical
// memory before there is an allocator to build real tables with, and the
// direct map below is built entirely out of them.
constexpr uint64_t kLargePageSize = 0x40000000;

// The direct map. Every byte of physical RAM is permanently readable and
// writable at kDirectMapBase plus its physical address, so reaching physical
// memory costs an addition rather than a temporary mapping.
//
// It occupies level 4 entry 510 -- the slot the per-processor hyperspace
// window used to hold -- which is 512 GB of address space, laid out with 1 GB
// pages. The mappings are global and no-execute, and they outlive every
// address space switch.
//
// Only the part of it that covers real memory is present; see
// initializeDirectMap. Nothing may ask for a virtual address here without
// having got the physical address from the page database first, because the
// map deliberately does not distinguish RAM from the holes inside it.
constexpr uintptr_t kDirectMapBase = 0xffffff0000000000;

inline void *physicalAddressToVirtual(physaddr_t address) {
  return reinterpret_cast<void *>(kDirectMapBase + address);
}

// The first address that is not user space. Everything at or above it is either the non-canonical
// hole or the kernel half, so it is also the bound every pointer arriving from a system call is
// checked against.
constexpr uintptr_t kUserAddressLimit = 0x0000800000000000;

// Whether a range a system call was handed lies entirely in user space. Every handler that takes a
// pointer asks this before doing anything with it.
//
// The subtraction is arranged so that it cannot wrap: address + length would overflow to a small
// number for a large enough length and let the range through.
inline bool isUserRange(const void *address, size_t length) {
  auto start = reinterpret_cast<uintptr_t>(address);
  return (length <= kUserAddressLimit) && (start <= kUserAddressLimit - length);
}

void *allocatePool(size_t size, MemoryPermissions permissions);
void commitPages(void *start, size_t size, MemoryPermissions permissions);
void decommitPages(void *address, size_t size);
void freeReservation(void *address, size_t size);
void protectPages(void *start, size_t size, MemoryPermissions permissions);
void *reserveMapping(size_t size);

// User address spaces.
//
// An address space is named by the physical address of its level 4 table. The upper half of that
// table is shared with the kernel and mapped global, so switching between address spaces neither
// disturbs nor has to shoot down anything the kernel relies on. The lower half belongs to the
// process, is never global, and is what these functions build.
//
// The tables are edited through the direct map, so an address space can be populated before it is
// ever loaded.
//
// Where the initial user stack goes. The top page of the lower half is left unmapped as a guard,
// which also keeps the initial stack pointer canonical: kUserAddressLimit itself is the first
// non-canonical address, and iretq faults rather than loading one into rsp.
constexpr uintptr_t kUserStackTop = kUserAddressLimit - 0x1000;
constexpr size_t kUserStackSize = 8 * 0x1000;

physaddr_t createUserAddressSpace();
physaddr_t currentPageDirectory();
void destroyUserAddressSpace(physaddr_t root);

// Backs [address, address + size) in `root` with freshly zeroed pages, rounded out to whole pages.
// Pages that are already mapped are left as they are, so segments that share one do not collide.
void allocateUserPages(physaddr_t root, void *address, size_t size, MemoryPermissions permissions);

// The reverse. Releases every page backing [address, address + size) and shoots the range down.
// Pages in the range that are not mapped are skipped rather than being an error.
void freeUserPages(physaddr_t root, void *address, size_t size);

// The same, for pages this address space did not produce and does not own: the entries go and the
// memory stays. A page reached through a pageset belongs to the pageset, which may have it mapped
// elsewhere as well, and gives it back itself when nothing maps it any more.
void unmapUserPages(physaddr_t root, void *address, size_t size);

// Writes into an address space without loading it, by reaching each destination page through the
// direct map. This is how an image is placed into a process that is not running yet.
void copyToUserAddressSpace(physaddr_t root, void *address, const void *source, size_t size);

// The other direction, and the one a system call uses to take a pointer argument. Returns false,
// having copied nothing, if any page of the range is unmapped.
//
// Going through the direct map rather than dereferencing the pointer is the point: the kernel is
// running in the caller's address space and could read it directly, but a bad pointer would then
// fault with a kernel code segment and be indistinguishable from a kernel bug -- the fault handler
// would panic rather than blaming the process.
bool copyFromUserAddressSpace(physaddr_t root, void *destination, const void *address, size_t size);

// Loads an address space, if it is not the one already loaded. Every page the kernel cares about is
// global, so this costs the user half's translations and nothing else.
void switchAddressSpace(physaddr_t pageDirectory);
void mapUserPage(physaddr_t root, void *address, physaddr_t physical, MemoryPermissions permissions,
                 MemoryCache cache);

// The physical page backing `address` in `root`, or 0 if nothing is mapped there. Lets a caller
// reach a user page's contents through the direct map without switching address spaces.
physaddr_t userPhysicalAddress(physaddr_t root, void *address);
} // namespace desktop::kernel
