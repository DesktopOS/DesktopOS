/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Memory manager (private)
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <boost/core/noncopyable.hpp>
#include <boost/intrusive/slist.hpp>
#include <cstdint>
#include <desktop/debug.h>
#include <desktop/runtime.h>
#include <desktop/syncbase.h>
#include <desktop/types.h>
#include <internal/boot.h>
#include <internal/kernel.h>
#include <internal/memory.h>
#include <internal/runtime.h>
#include <sys/mman.h>

namespace desktop::kernel {
class Pte;

class PageDatabaseEntry : public boost::intrusive::slist_base_hook<>, private boost::noncopyable {
public:
  enum class Type { kReserved, kFree, kInUse };

  PageDatabaseEntry(enum Type type, Pte *mappingPte);
  Pte *mappingPte();
  physaddr_t physicalAddress();
  enum Type type();
  void type(enum Type type);

private:
  union {
    Pte *mappingPte_;
    enum Type type_ : 3;
  };
};

typedef boost::intrusive::slist<PageDatabaseEntry> PageList;

class Pte {
public:
  // The numeric values are load bearing. Bit 0 of a page table entry is the
  // hardware present bit, so only a type the hardware should walk may have it
  // set -- kPhysical is 1, and every software-only type must be even. The
  // software types deliberately occupy encodings the hardware never inspects,
  // because it stops at the present bit. Do not add an odd-valued type that is
  // not a real hardware mapping.
  enum class Type { kInvalid = 0, kPhysical = 1, kReserved = 2 };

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

  constexpr physaddr_t physicalAddress() const {
    assert(present());
    return hardware.mPfn * kPageSize;
  }

  constexpr Pte &physicalAddress(physaddr_t address) {
    assert(present());
    assert(address % kPageSize == 0);
    hardware.mPfn = address / kPageSize;
    return *this;
  }

  constexpr bool present() const { return hardware.mPresent; }

  // Whether a write through this entry is allowed. The permissions setter above is not readable
  // back -- kRead and kNoAccess share an encoding -- so this asks the one question a caller
  // reaching a page some other way has to ask for itself.
  constexpr bool writable() const { return hardware.mWrite; }

  constexpr bool reserved() const {
    return software.mType == static_cast<uint64_t>(Type::kReserved);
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
      uint64_t mIgnored : 3;
      uint64_t mPfn : 40;
      uint64_t mIgnored2 : 7;
      uint64_t mKey : 4;
      uint64_t mXd : 1;
    } hardware;

    struct {
      uint64_t mType : 2;
      uint64_t mIgnored : 62;
    } software;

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

// The user bit is off unless asked for, and asking for it does not disturb the rest of the entry.
static_assert(!Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user());
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user(true).user());
static_assert(
    Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user(true).physicalAddress() ==
    0x1000);

physaddr_t allocatePage(bool zeroed);

// Walks `root` -- the physical address of a level 4 table, which need not be the loaded one -- to
// the level 1 entry covering `address`, or nullptr if no table on the way exists. The walk goes
// through the direct map rather than through getPte, which reads the recursive self map and so can
// only reach the address space that is currently loaded.
Pte *findUserPte(physaddr_t root, void *address);

void freePage(physaddr_t address);
void freePte(void *address);
void freePool(void *address, size_t size);
void freePage(physaddr_t address);
void invalidateLocalTlb();

// Removes a translation, or every translation if no address is given, from every processor. It is
// an interprocessor interrupt that busy-waits for all of them to answer, so it is not cheap and the
// callers that take down a range trade one of these against a flush of everything.
void invalidateTlb(void *address = nullptr);

// Gets every processor off `root` and onto `replacement` before the tables behind `root` are freed.
// A processor still translating through pages that have gone back to the free list faults on its
// next instruction, and faults again pushing the frame for that one.
void abandonAddressSpace(physaddr_t root, physaddr_t replacement);
PageDatabaseEntry *getPageEntry(physaddr_t address);
Pte *getPte(void *address, int level);
void mapPage(void *address, physaddr_t physical, MemoryPermissions permissions,
             MemoryCache cache = MemoryCache::kWriteBack);

void reservePte(void *address);
void switchPageTables(physaddr_t address);
void unmapPage(void *address, bool freePage);

template <class T> T pageAlign(T address) {
  return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) &
                             ~static_cast<uintptr_t>(kPageSize - 1));
}

template <class T> size_t pagesInSpan(T address, size_t size) {
  return ((reinterpret_cast<uintptr_t>(address) & (kPageSize - 1)) + size + kPageSize - 1) /
         kPageSize;
}

template <class T> T pageOffset(T address) {
  return reinterpret_cast<T>(reinterpret_cast<uintptr_t>(address) &
                             static_cast<uintptr_t>(kPageSize - 1));
}

extern PageList freePageList;
extern Pte DirectMap3[512];
extern Pte KernelPageDirectory[512];
extern PageDatabaseEntry *pageDatabase;
extern PageDatabaseEntry *pageDatabaseEnd;
} // namespace desktop::kernel
