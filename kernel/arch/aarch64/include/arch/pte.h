/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Page table entries
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <array>
#include <cassert>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/memory.h>

namespace desktop::kernel {
// The MAIR_EL1 attribute indices this kernel installs, and the register value that defines them.
// An entry names one of these in its AttrIndx field rather than describing its own cacheability,
// which is the whole of the difference between the ARM encoding and the x86 one.
constexpr uint64_t kMairNormal = 0; // Normal, inner and outer write-back read/write-allocate
constexpr uint64_t kMairNormalUncached = 1; // Normal, non-cacheable
constexpr uint64_t kMairDevice = 2;         // Device-nGnRnE
constexpr uint64_t kMairNormalWriteThrough = 3;
constexpr uint64_t kMairValue = 0xbb0044ff;

class Pte {
public:
  // The numeric values are load bearing, and they are the same values the x86-64 port uses because
  // the two hardware encodings agree on the low two bits by luck: bit 0 is the ARM valid bit, so
  // only a type the hardware should walk may have it set, and kReserved's bit 1 lands in the
  // block/table selector, which the hardware never reads on an invalid entry. Do not add an
  // odd-valued type that is not a real hardware mapping.
  enum class Type { kInvalid = 0, kPhysical = 1, kReserved = 2, kProtected = 4 };

  // Produces an invalid entry, and is constexpr so that the page table arrays boot fills from
  // assembly can be declared constinit. Those arrays are written before any C++ runs, so a dynamic
  // initializer would run afterwards from .init_array and wipe live page tables.
  constexpr Pte() : mAsInt(0) {}

  // Builds a complete entry in one expression. Attributes that are not part of every mapping
  // (Global) chain off the result:
  //
  //     Pte(Pte::Type::kPhysical, physical, permissions, cache).global(true)
  //
  // This is the table-or-page descriptor, bits [1:0] = 0b11. ARM spells a pointer to the next table
  // and a level 3 leaf page the same way, which is what lets one constructor serve both, exactly as
  // the present bit does on x86-64. A block descriptor is 0b01 and comes from largePage() below.
  //
  // The parameters are named perm and cacheType rather than permissions and cache because the
  // setters they feed carry those names, and a parameter would hide the member function it is
  // trying to call.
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
    hardware.mValid = 1;
    hardware.mNotBlock = 1;

    // Without the access flag the first touch of the page faults so that software can maintain it,
    // and nothing here wants to. The kernel never ages a page this way.
    hardware.mAccessFlag = 1;
    hardware.mShareability = kInnerShareable;

    // ARM spells this bit not-global, so an entry that has not been asked to be global has to say
    // so explicitly -- the cleared state means the opposite of what it means on x86-64. Getting
    // this wrong makes every user mapping global, which is to say it survives the TTBR0 write that
    // switches address spaces and stays visible to the next process.
    hardware.mNotGlobal = 1;

    // Not executable and not writable until asked, so that a partly built entry denies rather than
    // grants. permissions() below sets what is actually wanted.
    hardware.mPxn = 1;
    hardware.mUxn = 1;

    physicalAddress(address);
    permissions(perm);
    cache(cacheType);
  }

  // A level 1 entry that maps kLargePageSize bytes directly rather than pointing at a level 2
  // table -- a block descriptor, bits [1:0] = 0b01.
  //
  // Unlike x86-64 there is no bit whose meaning changes between a block and a page, so this takes
  // any cache type. The signature keeps the write-combining parameter the other port's does only so
  // that the portable callers in kernel/memory/ read the same on both.
  static constexpr Pte largePage(physaddr_t address, MemoryPermissions permissions,
                                 MemoryCache cache = MemoryCache::kWriteBack) {
    assert(address % kLargePageSize == 0);

    Pte pte(Type::kPhysical, 0, permissions, cache);
    pte.hardware.mNotBlock = 0;
    pte.hardware.mPfn = address / kPageSize;
    return pte;
  }

  constexpr Pte &cache(MemoryCache cache) {
    assert(present());

    switch (cache) {
    case MemoryCache::kWriteBack:
      hardware.mAttrIndex = kMairNormal;
      break;

    case MemoryCache::kWriteThrough:
      hardware.mAttrIndex = kMairNormalWriteThrough;
      break;

    // ARM has no write-combining memory type. Normal non-cacheable is the closest: writes may be
    // merged and reordered, which is what a caller asking for write-combining wants, and unlike
    // Device memory it permits unaligned and speculative access.
    case MemoryCache::kUncacheable:
    case MemoryCache::kWriteCombining:
      hardware.mAttrIndex = kMairNormalUncached;
      break;

    case MemoryCache::kStrongUncacheable:
      hardware.mAttrIndex = kMairDevice;

      // Shareability is ignored for Device memory, and the architecture asks that it be programmed
      // as outer shareable there rather than left at whatever normal memory wanted.
      hardware.mShareability = kOuterShareable;
      break;
    }

    return *this;
  }

  // ARM says not-global, so the sense is inverted. Everything else about the meaning matches x86's
  // global bit: the entry survives an address space switch.
  constexpr Pte &global(bool global) {
    assert(present());
    hardware.mNotGlobal = !global;
    return *this;
  }

  // Grants EL0 access. Unlike x86-64 the bit is not demanded at every level of the walk -- ARM's
  // table descriptor permission bits are restrictive only, so an intermediate table left permissive
  // grants nothing by itself -- but it is set on the whole path anyway, so that the two ports'
  // paging code reads the same.
  //
  // A user mapping must never also be global: global entries survive the TTBR0 write that switches
  // address spaces, so one left behind would stay visible to the next process.
  //
  // The two execute-never bits swap. Executability is carried in mPxn while an entry is a kernel
  // mapping and in mUxn once it is a user one, so that a page the kernel may execute does not
  // become one that user mode may, and -- the more important direction -- a page user mode may
  // execute never becomes one the kernel will. Swapping is its own inverse, which is what makes
  // this safe to call either way.
  constexpr Pte &user(bool user) {
    assert(present());
    assert(!user || !global());

    if (user != static_cast<bool>(hardware.mUser)) {
      auto pxn = hardware.mPxn;
      hardware.mPxn = hardware.mUxn;
      hardware.mUxn = pxn;
    }

    hardware.mUser = user;
    return *this;
  }

  constexpr bool user() const { return hardware.mUser; }

  // Software owns a page copied out of a pageset even when its current hardware permissions are
  // read-only. One of the architecture's software-defined bits carries that fact independently of
  // AP[2].
  constexpr Pte &copied(bool copied) {
    assert(present() || protectedPage());
    hardware.mCopied = copied;
    return *this;
  }

  constexpr bool copied() const {
    assert(present() || protectedPage());
    return hardware.mCopied;
  }

  constexpr bool global() const { return !hardware.mNotGlobal; }

  constexpr bool invalid() const { return software.mType == static_cast<uint64_t>(Type::kInvalid); }

  // AP[1] is the read-only bit and AP[0] is the EL0 bit, so writability is set here and user() owns
  // the other half. The execute-never bit written is the one user() is not currently holding the
  // executability in.
  constexpr Pte &permissions(MemoryPermissions permissions) {
    assert(present());
    assert(permissions != MemoryPermissions::kNoAccess);

    hardware.mReadOnly = (permissions != MemoryPermissions::kReadWrite) &&
                         (permissions != MemoryPermissions::kReadWriteExecute);

    bool execute = (permissions == MemoryPermissions::kReadExecute) ||
                   (permissions == MemoryPermissions::kReadWriteExecute);

    if (hardware.mUser) {
      hardware.mUxn = !execute;
      hardware.mPxn = 1;
    } else {
      hardware.mPxn = !execute;
      hardware.mUxn = 1;
    }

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

  // The hardware's valid bit. Named for what the portable code asks of it rather than for what ARM
  // calls it, because kernel/memory/ asks the same question of both ports.
  constexpr bool present() const { return hardware.mValid; }

  // A physical page retained behind kNoAccess. Its invalid descriptor faults in hardware while
  // keeping the page frame and software ownership where the kernel can recover them.
  constexpr bool protectedPage() const {
    return software.mType == static_cast<uint64_t>(Type::kProtected);
  }

  // Whether a write through this entry is allowed. The permissions setter above is not readable
  // back -- kRead and kNoAccess share an encoding -- so this asks the one question a caller
  // reaching a page some other way has to ask for itself.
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
    hardware.mReadOnly = 1;
    return *this;
  }

  constexpr bool writable() const { return present() && !hardware.mReadOnly; }

  constexpr bool reserved() const {
    return software.mType == static_cast<uint64_t>(Type::kReserved);
  }

  // Whether this entry points at another table rather than mapping memory. Only meaningful at
  // levels 0 to 2; at level 3 the same encoding means a page.
  constexpr bool table() const { return present() && hardware.mNotBlock; }

  void update(Pte pte);

private:
  static constexpr uint64_t kInnerShareable = 3;
  static constexpr uint64_t kOuterShareable = 2;

  union {
    struct {
      uint64_t mValid : 1;
      uint64_t mNotBlock : 1;
      uint64_t mAttrIndex : 3;
      uint64_t mNonSecure : 1;
      uint64_t mUser : 1;
      uint64_t mReadOnly : 1;
      uint64_t mShareability : 2;
      uint64_t mAccessFlag : 1;
      uint64_t mNotGlobal : 1;
      uint64_t mPfn : 36;
      uint64_t mReserved : 4;
      uint64_t mContiguous : 1;
      uint64_t mPxn : 1;
      uint64_t mUxn : 1;
      uint64_t mCopied : 1;
      uint64_t mSoftware : 3;
      uint64_t mIgnored : 5;
    } hardware;

    struct {
      uint64_t mType : 3;
      uint64_t mIgnored : 61;
    } software;

    struct {
      uint64_t mType : 3;
      uint64_t mIgnored : 9;
      uint64_t mPfn : 36;
      uint64_t mIgnored2 : 7;
      uint64_t mCopied : 1;
      uint64_t mIgnored3 : 8;
    } protectedEntry;

    uint64_t mAsInt;
  };
} Packed(8);

// The whole class is a view onto one hardware page table entry. Anything that changes the size
// silently corrupts every page table in the system.
static_assert(sizeof(Pte) == sizeof(uint64_t));

// Constant-evaluate the constructor, which is what lets boot build page tables at compile time
// rather than poking them from assembly. These also pin down the encoding: a hardware type must set
// the valid bit, a software type must not, and the frame number has to survive a round trip.
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).present());
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).physicalAddress() ==
              0x1000);
static_assert(Pte(Pte::Type::kReserved).reserved());
static_assert(Pte(Pte::Type::kInvalid).invalid());
static_assert(!Pte(Pte::Type::kReserved).invalid());
// A mapping is local unless asked to be global, which is what the inverted hardware bit makes easy
// to get backwards, and a user mapping may never be global.
static_assert(!Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).global());
static_assert(
    Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).global(true).global());

// The user bit is off unless asked for, and asking for it does not disturb the rest of the entry.
static_assert(!Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user());
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user(true).user());
static_assert(
    Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user(true).physicalAddress() ==
    0x1000);
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).writable());
static_assert(!Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kRead).writable());

// A block descriptor is not a table descriptor, and a large page keeps its address.
static_assert(!Pte::largePage(kLargePageSize, MemoryPermissions::kReadWrite).table());
static_assert(Pte::largePage(kLargePageSize, MemoryPermissions::kReadWrite).physicalAddress() ==
              kLargePageSize);
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kRead).table());

// Walks `root` -- the physical address of a level 0 table, which need not be the loaded one -- to
// the level 3 entry covering `address`, or nullptr if no table on the way exists. The walk goes
// through the direct map, which is how every walk on this port is done: there is no recursive self
// map, because TTBR1 keeps the kernel's tables in a root of their own.
Pte *findUserPte(physaddr_t root, void *address);

// The kernel's translation root, which is TTBR1 and is not what currentPageDirectory() answers --
// that is TTBR0, the process half. Read by the path that starts a processor, since a processor
// coming up has to be told the root the kernel replaced its boot one with.
physaddr_t kernelPageDirectory();

void freePte(void *address);
Pte *getPte(void *address, int level);
void invalidateLocalTlb();
void reservePte(void *address);

// Where the kernel is mapped, and what virtualAddressToPhysical() subtracts. The gigabyte starting
// here is the Device block start.S installs over everything below RAM; the gigabyte after it is the
// one the image was loaded into.
constexpr uintptr_t kKernelMappingBase = 0xffffffff80000000;

// Anything in the gigabyte of Device memory below RAM, by its physical address. Usable from the
// instruction after the MMU comes on and unaffected by the address space the kernel later builds
// for itself, because that carries the same block descriptor over.
inline void *deviceAddress(physaddr_t address) {
  assert(address < kLargePageSize);
  return reinterpret_cast<void *>(kKernelMappingBase + address);
}

extern Pte DirectMap3[512];
extern Pte KernelPageDirectory[512];

namespace boot {
extern std::array<Pte, 512> KernelL1;
}
} // namespace desktop::kernel
