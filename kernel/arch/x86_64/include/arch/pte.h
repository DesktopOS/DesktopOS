/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
  // The numeric values are load bearing. Bit 0 of a page table entry is the
  // hardware present bit, so only a type the hardware should walk may have it
  // set -- kPhysical is 1, and every software-only type must be even. The
  // software types deliberately occupy encodings the hardware never inspects,
  // because it stops at the present bit. Do not add an odd-valued type that is
  // not a real hardware mapping.
  //
  // kCompressed exhausts the even values three bits can hold. A fifth software
  // type has to widen mType to four, which is free on both ports -- bit 3 is
  // PWT here and AttrIndx[0] on aarch64, and neither is read on an entry the
  // hardware does not walk.
  enum class Type { kInvalid = 0, kPhysical = 1, kReserved = 2, kProtected = 4, kCompressed = 6 };

  // Produces an invalid entry, and is constexpr so that the page table arrays
  // boot fills from assembly can be declared constinit. That matters: those
  // arrays are written before any C++ runs, so a dynamic initializer would run
  // afterwards from .init_array and wipe live page tables. This constructor
  // used to be deliberately empty to avoid exactly that, which worked only for
  // as long as nobody gave the class a real one. constinit turns that standing
  // hazard into a compile error instead of a comment.
  constexpr Pte() : mAsInt(0) {}

  // Builds a complete entry in one expression. Attributes that are not part of
  // every mapping (Global) chain off the result:
  //
  //     Pte(Pte::Type::kPhysical, physical, permissions, cache).global(true)
  //
  // The parameters are named perm and cacheType rather than permissions and
  // cache because the setters they feed carry those names, and a parameter
  // would hide the member function it is trying to call.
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

  // A level 3 entry that maps kLargePageSize bytes directly rather than pointing
  // at a level 2 table.
  //
  // The page size bit is bit 7, which in a leaf entry is PAT. That aliasing is
  // why this is a named factory rather than another Type: the two meanings of
  // the bit cannot coexist, so a large page cannot express kWriteCombining, and
  // cache() has no way to tell which kind of entry it is looking at. Callers
  // that need a write-combining large mapping have to build a level 2 table.
  static constexpr Pte largePage(physaddr_t address, MemoryPermissions permissions,
                                 MemoryCache cache = MemoryCache::kWriteBack) {
    assert(address % kLargePageSize == 0);
    assert(cache != MemoryCache::kWriteCombining);

    Pte pte(Type::kPhysical, 0, permissions, cache);
    pte.hardware.mPfn = address / kPageSize;
    pte.hardware.mPat = 1;
    return pte;
  }

  // A level 2 entry that maps kMediumPageSize bytes directly rather than pointing at a level 1
  // table. Bit 7 is the page size bit at this level too, so the same restriction holds: a medium
  // page cannot express kWriteCombining either. It could in principle -- PAT moves to bit 12 for a
  // level 2 leaf, which a 2 MiB aligned frame number leaves clear -- but cache() writes bit 7
  // whatever kind of entry it is given, and teaching it the difference is not worth doing for a
  // mapping boot replaces as soon as it can build level 1 tables.
  static constexpr Pte mediumPage(physaddr_t address, MemoryPermissions permissions,
                                  MemoryCache cache = MemoryCache::kWriteBack) {
    assert(address % kMediumPageSize == 0);
    assert(cache != MemoryCache::kWriteCombining);

    Pte pte(Type::kPhysical, 0, permissions, cache);
    pte.hardware.mPfn = address / kPageSize;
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

  // Grants ring three access. The processor demands this bit at every level of the walk, not just
  // on the leaf, so an intermediate table on the path to a user page needs it too.
  //
  // A user mapping must never also be global: global entries survive the cr3 reload that switches
  // address spaces, so one left behind would stay visible to the next process.
  constexpr Pte &user(bool user) {
    assert(present());
    assert(!user || !hardware.mGlobal);
    hardware.mUser = user;
    return *this;
  }

  constexpr bool user() const { return hardware.mUser; }

  // A copied page belongs to this address space rather than to the pageset a copy-on-write
  // mapping still names. Kept in a bit the processor ignores so that changing hardware
  // permissions does not erase the ownership decision.
  constexpr Pte &copied(bool copied) {
    assert(present() || protectedPage() || compressed());
    hardware.mCopied = copied;
    return *this;
  }

  constexpr bool copied() const {
    assert(present() || protectedPage() || compressed());
    return hardware.mCopied;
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

  // Takes away the right to write through this entry, leaving everything else about it -- the
  // frame, the cache type, the execute permission and whether the page was copied -- exactly as it
  // was.
  //
  // Separate from permissions() because that one is told what a mapping allows, and this is told
  // what one page of it is allowed right now: a page of the file cache is mapped read-only in a
  // writable window until its first write has been asked about, and goes back to being so every
  // time it is written back. See services/files.md.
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

  // A physical page retained behind kNoAccess. The processor sees an invalid entry, while the
  // kernel keeps enough information to restore or release the page later.
  constexpr bool protectedPage() const {
    return software.mType == static_cast<uint64_t>(Type::kProtected);
  }

  // Whether a write through this entry is allowed. The permissions setter above is not readable
  // back -- kRead and kNoAccess share an encoding -- so this asks the one question a caller
  // reaching a page some other way has to ask for itself.
  constexpr bool writable() const { return hardware.mWrite; }

  constexpr bool reserved() const {
    return software.mType == static_cast<uint64_t>(Type::kReserved);
  }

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

  // Whether this names a compressed page. The processor sees an invalid entry either way; what
  // separates this from kProtected is that there is no frame, so physicalAddress() must not be
  // asked and every walk that frees what an entry names has to check this first.
  constexpr bool compressed() const {
    return software.mType == static_cast<uint64_t>(Type::kCompressed);
  }

  constexpr uint64_t compressedHandle() const {
    assert(compressed());
    return compressedEntry.mHandle;
  }

  void update(Pte pte);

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
      uint64_t mIgnored : 2;
      uint64_t mPfn : 40;
      uint64_t mIgnored2 : 7;
      uint64_t mKey : 4;
      uint64_t mXd : 1;
    } hardware;

    struct {
      uint64_t mType : 3;
      uint64_t mIgnored : 61;
    } software;

    struct {
      uint64_t mType : 3;
      uint64_t mIgnored : 6;
      uint64_t mCopied : 1;
      uint64_t mIgnored2 : 2;
      uint64_t mPfn : 40;
      uint64_t mIgnored3 : 12;
    } protectedEntry;

    // The handle sits inside the frame number field above, at bits 12 to 47, which is where the
    // aarch64 port's own field is exactly. The copied bit is where hardware.mCopied is, so that
    // copied() reads the same bit whatever kind of entry it is looking at.
    struct {
      uint64_t mType : 3;
      uint64_t mIgnored : 6;
      uint64_t mCopied : 1;
      uint64_t mIgnored2 : 2;
      uint64_t mHandle : 36;
      uint64_t mIgnored3 : 16;
    } compressedEntry;

    uint64_t mAsInt;
  };
} Packed(8);

// The whole class is a view onto one hardware page table entry. Anything that
// changes the size silently corrupts every page table in the system.
static_assert(sizeof(Pte) == sizeof(uint64_t));

// Constant-evaluate the constructor, which is what lets boot build page tables
// at compile time rather than poking them from assembly. These also pin down
// the encoding: a hardware type must set the present bit, a software type must
// not, and the frame number has to survive a round trip.
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).present());
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).physicalAddress() ==
              0x1000);
static_assert(Pte(Pte::Type::kReserved).reserved());
static_assert(Pte(Pte::Type::kInvalid).invalid());
static_assert(!Pte(Pte::Type::kReserved).invalid());

// What pins the compressed encoding is a run-time check in kernel/memory/compress_test.cpp and not
// a static_assert here. Every assertion above reads back the same union member its constructor
// wrote; a compressed entry is written through one member and read through two others, and reading
// across a union is not something a constant expression may do. The checks are the same ones.
// The user bit is off unless asked for, and asking for it does not disturb the rest of the entry.
static_assert(!Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user());
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user(true).user());
static_assert(
    Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user(true).physicalAddress() ==
    0x1000);

// Walks `root` -- the physical address of a level 4 table, which need not be the loaded one -- to
// the level 1 entry covering `address`, or nullptr if no table on the way exists. The walk goes
// through the direct map rather than through getPte, which reads the recursive self map and so can
// only reach the address space that is currently loaded.
Pte *findUserPte(physaddr_t root, void *address);

void freePte(void *address);
Pte *getPte(void *address, int level);
void invalidateLocalTlb();
void reservePte(void *address);

extern Pte DirectMap3[512];
extern Pte KernelPageDirectory[512];
} // namespace desktop::kernel
