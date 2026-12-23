/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Page table entries
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <cassert>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/memory.h>

namespace desktop::kernel {
class Pte {
public:
  // The numeric values matter. Bit 0 is the hardware present bit, so only types the hardware should
  // walk may set it: kPhysical is 1. The software-only types leave bits 0 to 2 clear as well, since
  // Intel's extended page tables, the format of a guest's memory there (eptPage), read those three
  // as read, write and execute, and take an entry with any of them set as present or misconfigured.
  // Neither format reads further on an entry with them clear, so the software types occupy bits 3
  // and 4. Do not add a type that sets bits 0 to 2 and is not a real hardware mapping.
  //
  // kCompressed uses the last value two bits can hold. A fifth software type needs mType widened
  // to six bits: bit 5 is the accessed bit, which nothing reads on an entry the hardware does not
  // walk.
  enum class Type { kInvalid = 0, kPhysical = 1, kReserved = 8, kProtected = 16, kCompressed = 24 };

  // Produces an invalid entry. constexpr so the page table arrays boot fills from assembly can be
  // constinit; they are written before any C++ runs, and a dynamic initializer would run later from
  // .init_array and wipe them.
  constexpr Pte() : mAsInt(0) {}

  // Builds a complete entry in one expression. Attributes not part of every mapping (Global) chain
  // off the result:
  //
  //     Pte(Pte::Type::kPhysical, physical, permissions, cache).global(true)
  //
  // The parameters are named perm and cacheType because permissions and cache are the setters they
  // feed, and a parameter with the same name would hide them.
  constexpr explicit Pte(enum Type type, physaddr_t address = 0,
                         MemoryPermissions perm = MemoryPermissions::kRead,
                         MemoryCache cacheType = MemoryCache::kWriteBack)
      : mAsInt(0) {
    if (type == Type::kProtected) {
      assert(address % kPageSize == 0);
      protectedEntry = {};
      protectedEntry.mType = static_cast<uint64_t>(type);
      protectedEntry.mPfn = address / kPageSize;
      return;
    }

    if (type != Type::kPhysical) {
      software = {};
      software.mType = static_cast<uint64_t>(type);
      return;
    }

    hardware = {};
    hardware.mPresent = 1;
    hardware.mXd = 1;
    physicalAddress(address);
    permissions(perm);
    cache(cacheType);
  }

  // A level 3 entry mapping kLargePageSize bytes directly instead of pointing at a level 2 table.
  //
  // The page size bit is bit 7, which in a leaf is PAT. Because the two meanings conflict, this is
  // a separate factory rather than another Type: a large page cannot be kWriteCombining, and
  // cache() cannot tell which kind of entry it has. A write-combining large mapping needs a level 2
  // table.
  static constexpr Pte largePage(physaddr_t address, MemoryPermissions permissions,
                                 MemoryCache cache = MemoryCache::kWriteBack) {
    assert(address % kLargePageSize == 0);
    assert(cache != MemoryCache::kWriteCombining);

    Pte pte(Type::kPhysical, 0, permissions, cache);
    pte.hardware.mPfn = address / kPageSize;
    pte.hardware.mPat = 1;
    return pte;
  }

  // A level 2 entry mapping kMediumPageSize bytes directly instead of pointing at a level 1 table.
  // Bit 7 is the page size bit here too, so a medium page cannot be kWriteCombining either. It
  // could in principle (PAT moves to bit 12 in a level 2 leaf, which a 2 MB aligned frame leaves
  // clear), but cache() always writes bit 7, and boot replaces these mappings as soon as it can
  // build level 1 tables.
  static constexpr Pte mediumPage(physaddr_t address, MemoryPermissions permissions,
                                  MemoryCache cache = MemoryCache::kWriteBack) {
    assert(address % kMediumPageSize == 0);
    assert(cache != MemoryCache::kWriteCombining);

    Pte pte(Type::kPhysical, 0, permissions, cache);
    pte.hardware.mPfn = address / kPageSize;
    pte.hardware.mPat = 1;
    return pte;
  }

  // A leaf in Intel's extended page table format, which a guest's memory takes there (Vmx). Bits 0
  // to 2 are read, write and execute, and bits 3 to 5 the memory type, which the guest's own page
  // attributes then refine as they do a page's cache type on the host. Bit 6, which would ignore
  // them, stays clear. The copied and lazy bits are where they are in the host format, which these
  // tables leave alone, and so are the frame and the write bit, so physicalAddress(), writable(),
  // readOnly(), copied() and lazy() serve either format. permissions(), cache(), user() and
  // global() do not.
  static constexpr Pte eptPage(physaddr_t address, MemoryPermissions permissions,
                               MemoryCache cache = MemoryCache::kWriteBack) {
    assert(permissions != MemoryPermissions::kNoAccess);

    Pte pte;
    pte.hardware = {};
    pte.hardware.mPresent = 1;
    pte.physicalAddress(address);
    pte.hardware.mWrite = (permissions == MemoryPermissions::kReadWrite) ||
                          (permissions == MemoryPermissions::kReadWriteExecute);
    pte.hardware.mUser = (permissions == MemoryPermissions::kReadExecute) ||
                         (permissions == MemoryPermissions::kReadWriteExecute);

    // Uncacheable 0, write-combining 1, write-through 4 and write-back 6, in bits 3 to 5.
    unsigned type = 6;
    switch (cache) {
    case MemoryCache::kWriteBack:
      break;
    case MemoryCache::kWriteThrough:
      type = 4;
      break;
    case MemoryCache::kUncacheable:
    case MemoryCache::kStrongUncacheable:
      type = 0;
      break;
    case MemoryCache::kWriteCombining:
      type = 1;
      break;
    }

    pte.hardware.mWt = type & 1;
    pte.hardware.mCd = (type >> 1) & 1;
    pte.hardware.mAccessed = (type >> 2) & 1;
    return pte;
  }

  // eptPage for a level 2 entry mapping kMediumPageSize bytes. Bit 7 is the page size bit in this
  // format too, and means nothing else in a leaf, so any cache type is allowed.
  static constexpr Pte eptMediumPage(physaddr_t address, MemoryPermissions permissions,
                                     MemoryCache cache = MemoryCache::kWriteBack) {
    assert(address % kMediumPageSize == 0);

    auto pte = eptPage(address, permissions, cache);
    pte.hardware.mPat = 1;
    return pte;
  }

  constexpr Pte &cache(MemoryCache cache) {
    assert(present());

    switch (cache) {
    case MemoryCache::kWriteBack:
      break;

    case MemoryCache::kWriteThrough:
      hardware.mWt = 1;
      break;

    case MemoryCache::kUncacheable:
      hardware.mCd = 1;
      break;

    case MemoryCache::kStrongUncacheable:
      hardware.mWt = 1;
      hardware.mCd = 1;
      break;

    case MemoryCache::kWriteCombining:
      hardware.mPat = 1;
      break;
    }

    return *this;
  }

  constexpr Pte &global(bool global) {
    assert(present());
    hardware.mGlobal = global;
    return *this;
  }

  // Grants ring three access. The processor requires this bit at every level of the walk, so
  // intermediate tables on the path to a user page need it too.
  //
  // User mappings must never be global: global entries survive the cr3 reload that switches address
  // spaces and would stay visible to the next process.
  constexpr Pte &user(bool user) {
    assert(present());
    assert(!user || !hardware.mGlobal);
    hardware.mUser = user;
    return *this;
  }

  constexpr bool user() const { return hardware.mUser; }

  // A copied page belongs to this address space rather than to the pageset a copy-on-write mapping
  // still refers to. Stored in a bit the processor ignores, so changing permissions does not lose
  // it.
  constexpr Pte &copied(bool copied) {
    assert(present() || protectedPage() || compressed());
    hardware.mCopied = copied;
    return *this;
  }

  constexpr bool copied() const {
    assert(present() || protectedPage() || compressed());
    return hardware.mCopied;
  }

  // A lazily freed page: the program has said it no longer needs the contents, and the kernel may
  // take the frame whenever memory runs short. The entry is kProtected, keeping the frame where the
  // processor cannot use it, so the first access faults: a write takes the page back, and a read
  // makes the entry present and read-only, still marked, so reads see the old contents until the
  // frame is taken and the first write still faults. See "Lazily freed memory" in
  // kernel/memory/memory.md.
  constexpr Pte &lazy(bool lazy) {
    assert(present() || protectedPage());
    hardware.mLazy = lazy;
    return *this;
  }

  constexpr bool lazy() const {
    assert(present() || protectedPage());
    return hardware.mLazy;
  }

  // A page the memory sweep could not compress, which it passes over for a while. Kept in a bit the
  // processor ignores; anything that rebuilds the entry clears it, which only makes the sweep try
  // the page sooner. See kernel/memory/compression.md#pages-that-do-not-compress.
  constexpr Pte &incompressible(bool incompressible) {
    assert(present());
    hardware.mIncompressible = incompressible;
    return *this;
  }

  constexpr bool incompressible() const {
    assert(present());
    return hardware.mIncompressible;
  }

  constexpr bool invalid() const { return software.mType == static_cast<uint64_t>(Type::kInvalid); }

  constexpr Pte &permissions(MemoryPermissions permissions) {
    assert(present());
    assert(permissions != MemoryPermissions::kNoAccess);

    hardware.mXd = (permissions != MemoryPermissions::kReadExecute) &&
                   (permissions != MemoryPermissions::kReadWriteExecute);

    hardware.mWrite = (permissions == MemoryPermissions::kReadWrite) ||
                      (permissions == MemoryPermissions::kReadWriteExecute);

    return *this;
  }

  // Removes write permission, leaving the frame, cache type, execute permission and copied bit as
  // they were.
  //
  // Separate from permissions(), which sets what a mapping allows; this sets what one page
  // currently allows. A file cache page is mapped read-only in a writable mapping until its first
  // write is approved, and again each time it is written back. See services/files.md.
  constexpr Pte &readOnly() {
    assert(present());
    hardware.mWrite = false;
    return *this;
  }

  constexpr physaddr_t physicalAddress() const {
    assert(present() || protectedPage());
    return hardware.mPfn * kPageSize;
  }

  constexpr Pte &physicalAddress(physaddr_t address) {
    assert(present());
    assert(address % kPageSize == 0);
    hardware.mPfn = address / kPageSize;
    return *this;
  }

  constexpr bool present() const { return hardware.mPresent; }

  // A physical page kept behind kNoAccess. The processor sees an invalid entry, but the kernel can
  // still restore or free the page.
  constexpr bool protectedPage() const {
    return software.mType == static_cast<uint64_t>(Type::kProtected);
  }

  // Whether writes through this entry are allowed. permissions() cannot be read back (kRead and
  // kNoAccess share an encoding), so this answers the one question callers need.
  constexpr bool writable() const { return hardware.mWrite; }

  constexpr bool reserved() const {
    return software.mType == static_cast<uint64_t>(Type::kReserved);
  }

  // Whether this entry points at another table. Only meaningful above the leaves, where bit 7 is
  // the page size bit that largePage and mediumPage set instead.
  constexpr bool table() const { return present() && !hardware.mPat; }

  // Encodes a 36-bit compressed handle in an invalid entry's frame field.
  // Preserve `copied` so release still identifies privately owned COW pages.
  // See <kernel/compress.h>.
  static constexpr Pte compressedPage(uint64_t handle, bool copied) {
    Pte pte;
    pte.compressedEntry = {};
    pte.compressedEntry.mType = static_cast<uint64_t>(Type::kCompressed);
    pte.compressedEntry.mHandle = handle;
    pte.compressedEntry.mCopied = copied;
    return pte;
  }

  // Whether this is a compressed page. The hardware sees an invalid entry either way; unlike
  // kProtected there is no frame, so physicalAddress() must not be called and any walk that frees
  // what an entry refers to must check this first.
  constexpr bool compressed() const {
    return software.mType == static_cast<uint64_t>(Type::kCompressed);
  }

  constexpr uint64_t compressedHandle() const {
    assert(compressed());
    return compressedEntry.mHandle;
  }

  void update(Pte pte);

  // Clears the processor's record that the page was used through this entry (the accessed bit) and
  // says whether there was one. Atomic, since the processor may be setting it or the dirty bit.
  // Invalidates nothing: a translation the TLB still holds goes on being used without another
  // record, so a page can look unused until the TLB lets go of it. Not for a guest's entries, where
  // Intel's format has the memory type in this bit. See kernel/memory/memory.md#pages-in-use.
  bool takeAccessed();

  // Stores `pte` only if the entry still holds `expected`, as one atomic exchange, and says whether
  // it did: for an intermediate table two processors may make at once.
  bool install(Pte expected, Pte pte);

private:
  union {
    struct {
      uint64_t mPresent : 1;
      uint64_t mWrite : 1;
      uint64_t mUser : 1;
      uint64_t mWt : 1;
      uint64_t mCd : 1;
      uint64_t mAccessed : 1;
      uint64_t mDirty : 1;
      uint64_t mPat : 1;
      uint64_t mGlobal : 1;
      uint64_t mCopied : 1;
      uint64_t mLazy : 1;
      uint64_t mIncompressible : 1;
      uint64_t mPfn : 40;
      uint64_t mIgnored2 : 7;
      uint64_t mKey : 4;
      uint64_t mXd : 1;
    } hardware;

    struct {
      uint64_t mType : 5;
      uint64_t mIgnored : 59;
    } software;

    // The copied and lazy bits are at the same positions as hardware.mCopied and hardware.mLazy, so
    // both survive a page being put behind kNoAccess and brought back.
    struct {
      uint64_t mType : 5;
      uint64_t mIgnored : 4;
      uint64_t mCopied : 1;
      uint64_t mLazy : 1;
      uint64_t mIgnored2 : 1;
      uint64_t mPfn : 40;
      uint64_t mIgnored3 : 12;
    } protectedEntry;

    // The handle occupies the frame number field, bits 12 to 47, the same position as on aarch64.
    // The copied bit is at the same position as hardware.mCopied, so copied() reads it from any
    // kind of entry.
    struct {
      uint64_t mType : 5;
      uint64_t mIgnored : 4;
      uint64_t mCopied : 1;
      uint64_t mIgnored2 : 2;
      uint64_t mHandle : 36;
      uint64_t mIgnored3 : 16;
    } compressedEntry;

    uint64_t mAsInt;
  };
} Packed(8);

// This class is a view onto one hardware entry. Changing its size would corrupt every page table.
static_assert(sizeof(Pte) == sizeof(uint64_t));

// Constant-evaluate the constructor, which lets boot build page tables at compile time. These also
// pin down the encoding: hardware types set the present bit, software types do not, and the frame
// number round-trips.
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).present());
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).physicalAddress() ==
              0x1000);
static_assert(Pte(Pte::Type::kReserved).reserved());
static_assert(Pte::eptPage(0x1000, MemoryPermissions::kRead).present());
static_assert(!Pte::eptPage(0x1000, MemoryPermissions::kRead).writable());
static_assert(Pte::eptPage(0x1000, MemoryPermissions::kReadWrite).writable());
static_assert(Pte::eptPage(0x1000, MemoryPermissions::kReadWrite).physicalAddress() == 0x1000);
static_assert(!Pte::eptMediumPage(0x200000, MemoryPermissions::kReadWrite).table());
static_assert(Pte::eptMediumPage(0x200000, MemoryPermissions::kReadWrite).physicalAddress() ==
              0x200000);
static_assert(!Pte::mediumPage(0x200000, MemoryPermissions::kReadWrite).table());
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWriteExecute).table());
static_assert(Pte(Pte::Type::kInvalid).invalid());
static_assert(!Pte(Pte::Type::kReserved).invalid());

// The compressed encoding is checked at run time in kernel/memory/compress_test.cpp rather than
// here: every assertion above reads back the union member its constructor wrote, but a compressed
// entry is written through one member and read through two others, which a constant expression
// cannot do.
//
// The user bit is off by default, and setting it leaves the rest of the entry unchanged.
static_assert(!Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user());
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user(true).user());
static_assert(
    Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user(true).physicalAddress() ==
    0x1000);

// Walks `root` (the physical address of a level 4 table, not necessarily the loaded one) to the
// level 1 entry covering `address`, or nullptr if an intermediate table is missing, as it is where
// a guest's block is mapped (kernel/guest_blocks.h). Walks through the direct map rather than
// getPte, which uses the recursive self map and can only reach the loaded address space.
Pte *findUserPte(physaddr_t root, const void *address);

// Whether the processor records in a page's entry that the page was used. Every one does.
inline bool recordsAccesses() { return true; }

void freePte(void *address);
Pte *getPte(void *address, int level);
void invalidateLocalTlb();
// False when there is no memory for a table, which leaves the entry as it was. It throws nothing,
// since the kernel heap's own pages come through here.
[[nodiscard]] bool reservePte(void *address);

// 1 GB below the pool, for the firmware framebuffer, with aslr=0.
constexpr uintptr_t kFixedEarlyDeviceBase = 0xfffffe0000000000;

// Kernel page tables are edited through the recursive self map, at Layout.selfMapSlot.
constexpr bool kHasSelfMap = true;

// The direct map's two level 3 tables, for the two level 4 slots it spans unless it starts on a
// slot's boundary (kernel/layout.md).
extern Pte DirectMap3[1024];
extern Pte KernelPageDirectory[512];
} // namespace desktop::kernel
