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
// The MAIR_EL1 attribute indices this kernel installs, and the register value defining them. An
// entry selects one through its AttrIndx field instead of encoding cacheability itself; this is the
// main difference from the x86 encoding.
constexpr uint64_t kMairNormal = 0; // Normal, inner and outer write-back read/write-allocate
constexpr uint64_t kMairNormalUncached = 1; // Normal, non-cacheable
constexpr uint64_t kMairDevice = 2;         // Device-nGnRnE
constexpr uint64_t kMairNormalWriteThrough = 3;
constexpr uint64_t kMairDevicePosted = 4; // Device-nGnRE
constexpr uint64_t kMairValue = 0x4bb0044ff;

// Whether writes to a physical address may be acknowledged before they reach the device, as PCI's
// memory writes are: whether it is in one of the windows addPostedWindow was given. On an Apple
// chip PCIe refuses writes that ask for an answer from the device, and the chip's own registers
// refuse the ones that do not.
bool isPosted(physaddr_t address);
void addPostedWindow(physaddr_t start, uint64_t size);

class Pte {
public:
  // The numeric values matter, and match the x86-64 port because the two encodings happen to agree
  // on the low two bits: bit 0 is ARM's valid bit, so only types the hardware should walk may set
  // it, and kReserved's bit 1 falls in the block/table selector, which is ignored on an invalid
  // entry. Do not add an odd-valued type that is not a real hardware mapping.
  //
  // kCompressed uses the last even value three bits can hold. A fifth software type needs mType
  // widened to four bits, which is free on both ports: bit 3 is AttrIndx[0] here and PWT on x86-64,
  // and neither is read on an entry the hardware does not walk.
  enum class Type { kInvalid = 0, kPhysical = 1, kReserved = 2, kProtected = 4, kCompressed = 6 };

  // Produces an invalid entry. constexpr so the page table arrays boot fills from assembly can be
  // constinit; they are written before any C++ runs, and a dynamic initializer would run later from
  // .init_array and wipe them.
  constexpr Pte() : mAsInt(0) {}

  // Constructs a table or level-3 page descriptor (bits 1:0 = 0b11).
  // Use largePage() for block descriptors (0b01); chain optional attributes such as
  // global(true) onto the result.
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

    // Set the access flag, or the first touch faults where the processor does not set it itself.
    // Only takeAccessed clears it.
    hardware.mAccessFlag = 1;
    hardware.mShareability = kInnerShareable;

    // ARM's bit is not-global, so non-global must be set explicitly; the cleared state means the
    // opposite of x86-64's. Getting this wrong makes user mappings global, belonging to every ASID
    // and so staying visible to the next process.
    hardware.mNotGlobal = 1;

    // Not executable or writable until requested, so a partly built entry denies rather than
    // grants. permissions() below sets the requested access.
    hardware.mPxn = 1;
    hardware.mUxn = 1;

    physicalAddress(address);
    permissions(perm);
    cache(cacheType);
  }

  // A level 1 block descriptor (bits [1:0] = 0b01) mapping kLargePageSize bytes directly instead of
  // pointing at a level 2 table.
  //
  // Unlike x86-64, no bit changes meaning between blocks and pages, so any cache type is allowed.
  // The write-combining parameter only matches the other port's signature for the callers in
  // kernel/memory/.
  static constexpr Pte largePage(physaddr_t address, MemoryPermissions permissions,
                                 MemoryCache cache = MemoryCache::kWriteBack) {
    assert(address % kLargePageSize == 0);

    Pte pte(Type::kPhysical, address, permissions, cache);
    pte.hardware.mNotBlock = 0;
    return pte;
  }

  // A level 2 block descriptor mapping kMediumPageSize. Same encoding as largePage, differing only
  // in the level and alignment.
  static constexpr Pte mediumPage(physaddr_t address, MemoryPermissions permissions,
                                  MemoryCache cache = MemoryCache::kWriteBack) {
    assert(address % kMediumPageSize == 0);

    Pte pte(Type::kPhysical, address, permissions, cache);
    pte.hardware.mNotBlock = 0;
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

    // ARM has no write-combining type. Normal non-cacheable is closest: writes may be merged and
    // reordered, and unlike Device memory it allows unaligned and speculative access.
    case MemoryCache::kUncacheable:
    case MemoryCache::kWriteCombining:
      hardware.mAttrIndex = kMairNormalUncached;
      break;

    case MemoryCache::kStrongUncacheable:
      hardware.mAttrIndex = kMairDevice;
      if !consteval {
        if (isPosted(physicalAddress())) {
          hardware.mAttrIndex = kMairDevicePosted;
        }
      }

      // Shareability is ignored for Device memory, and the architecture recommends programming it
      // as outer shareable.
      hardware.mShareability = kOuterShareable;
      break;
    }

    return *this;
  }

  // ARM's bit is not-global, so the sense is inverted. Otherwise it matches x86's global bit: the
  // entry survives an address space switch.
  constexpr Pte &global(bool global) {
    assert(present());
    hardware.mNotGlobal = !global;
    return *this;
  }

  // Sets EL0 access and swaps PXN/UXN to preserve the mapping's execute permission.
  // User mappings must be non-global so they cannot survive an address-space switch.
  // Intermediate table permissions only restrict access; set the whole path for
  // consistency with the x86-64 paging interface.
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

  // The hardware valid bit, named for what the portable code in kernel/memory/ asks of both ports.
  constexpr bool present() const { return hardware.mValid; }

  // A physical page kept behind kNoAccess. The invalid descriptor faults in hardware while keeping
  // the frame and ownership recoverable by the kernel.
  constexpr bool protectedPage() const {
    return software.mType == static_cast<uint64_t>(Type::kProtected);
  }

  // Removes write permission, leaving the frame, cache type, execute permission and copied bit as
  // they were.
  //
  // Separate from permissions(), which sets what a mapping allows; this sets what one page
  // currently allows. A file cache page is mapped read-only in a writable mapping until its first
  // write is approved, and again each time it is written back. See services/files.md.
  constexpr Pte &readOnly() {
    assert(present());
    hardware.mReadOnly = !hardware.mGuest;
    return *this;
  }

  // Whether writes through this entry are allowed. permissions() cannot be read back (kRead and
  // kNoAccess share an encoding), so this answers the one question callers need.
  constexpr bool writable() const {
    return present() && (hardware.mGuest ? hardware.mReadOnly : !hardware.mReadOnly);
  }

  // A leaf of a guest's tables, which EL2 walks as the second stage of the guest's translation
  // (<arch/hyp.h>). Its bits mean other things than a process's: MemAttr where AttrIndx and NS are,
  // read permission where AP[1] is, write permission where AP[2] is, the other way up, and XN[1]
  // where UXN is, with XN[0] clear so the guest's EL1 may execute what its EL0 may. A bit for
  // software marks it, so that writable() and readOnly() read the write bit the right way; nothing
  // else asks of a guest's entry what only a process's has.
  //
  // Stage 2's attributes combine with the guest's own, the stronger winning, so normal write-back
  // leaves the choice to the guest.
  static constexpr Pte guestPage(physaddr_t address, MemoryPermissions permissions,
                                 MemoryCache cache = MemoryCache::kWriteBack) {
    assert(permissions != MemoryPermissions::kNoAccess);

    // MemAttr[3:0], outer then inner: write-back 0b1111, write-through 0b1010, non-cacheable
    // 0b0101, Device-nGnRnE 0b0000.
    uint64_t attributes = 0;
    switch (cache) {
    case MemoryCache::kWriteBack:
      attributes = 0b1111;
      break;
    case MemoryCache::kWriteThrough:
      attributes = 0b1010;
      break;
    case MemoryCache::kUncacheable:
    case MemoryCache::kWriteCombining:
      attributes = 0b0101;
      break;
    case MemoryCache::kStrongUncacheable:
      attributes = 0b0000;
      break;
    }

    Pte pte;
    pte.hardware = {};
    pte.hardware.mValid = 1;
    pte.hardware.mNotBlock = 1;
    pte.hardware.mAttrIndex = attributes & 7;
    pte.hardware.mNonSecure = attributes >> 3;
    pte.hardware.mUser = 1;
    pte.hardware.mReadOnly = (permissions == MemoryPermissions::kReadWrite) ||
                             (permissions == MemoryPermissions::kReadWriteExecute);
    pte.hardware.mShareability =
        (cache == MemoryCache::kStrongUncacheable) ? kOuterShareable : kInnerShareable;
    pte.hardware.mAccessFlag = 1;
    pte.hardware.mUxn = (permissions != MemoryPermissions::kReadExecute) &&
                        (permissions != MemoryPermissions::kReadWriteExecute);
    pte.hardware.mGuest = 1;
    pte.physicalAddress(address);
    return pte;
  }

  // guestPage for a level 2 block descriptor mapping kMediumPageSize bytes.
  static constexpr Pte guestMediumPage(physaddr_t address, MemoryPermissions permissions,
                                       MemoryCache cache = MemoryCache::kWriteBack) {
    assert(address % kMediumPageSize == 0);

    auto pte = guestPage(address, permissions, cache);
    pte.hardware.mNotBlock = 0;
    return pte;
  }

  constexpr bool reserved() const {
    return software.mType == static_cast<uint64_t>(Type::kReserved);
  }

  // Whether this entry points at another table. Only meaningful at levels 0 to 2; the same encoding
  // means a page at level 3.
  constexpr bool table() const { return present() && hardware.mNotBlock; }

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

  // Clears the processor's record that the page was used through this entry (the access flag) and
  // says whether there was one. Only where recordsAccesses(): elsewhere the next use would fault.
  // Atomic, since the processor may be setting it. Invalidates nothing: a translation the TLB still
  // holds goes on being used without another record, so a page can look unused until the TLB lets
  // go of it. See kernel/memory/memory.md#pages-in-use.
  bool takeAccessed();

  // Stores `pte` only if the entry still holds `expected`, as one atomic exchange, and says whether
  // it did: for an intermediate table two processors may make at once.
  bool install(Pte expected, Pte pte);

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
      uint64_t mLazy : 1;
      uint64_t mGuest : 1;
      uint64_t mIncompressible : 1;
      uint64_t mIgnored : 5;
    } hardware;

    struct {
      uint64_t mType : 3;
      uint64_t mIgnored : 61;
    } software;

    // The copied and lazy bits are at the same positions as hardware.mCopied and hardware.mLazy, so
    // both survive a page being put behind kNoAccess and brought back.
    struct {
      uint64_t mType : 3;
      uint64_t mIgnored : 9;
      uint64_t mPfn : 36;
      uint64_t mIgnored2 : 7;
      uint64_t mCopied : 1;
      uint64_t mLazy : 1;
      uint64_t mIgnored3 : 7;
    } protectedEntry;

    // The handle occupies exactly the frame number field above, bits 12 to 47 (on x86-64, the low
    // 36 bits of a 40-bit field). The copied bit is at the same position as hardware.mCopied, so
    // copied() reads it from any kind of entry.
    struct {
      uint64_t mType : 3;
      uint64_t mIgnored : 9;
      uint64_t mHandle : 36;
      uint64_t mIgnored2 : 7;
      uint64_t mCopied : 1;
      uint64_t mIgnored3 : 8;
    } compressedEntry;

    uint64_t mAsInt;
  };
} Packed(8);

// This class is a view onto one hardware entry. Changing its size would corrupt every page table.
static_assert(sizeof(Pte) == sizeof(uint64_t));

// Constant-evaluate the constructor, which lets boot build page tables at compile time. These also
// pin down the encoding: hardware types set the valid bit, software types do not, and the frame
// number round-trips.
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).present());
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).physicalAddress() ==
              0x1000);
static_assert(Pte(Pte::Type::kReserved).reserved());
static_assert(Pte(Pte::Type::kInvalid).invalid());
static_assert(!Pte(Pte::Type::kReserved).invalid());

// The compressed encoding is checked at run time in kernel/memory/compress_test.cpp rather than
// here: every assertion above reads back the union member its constructor wrote, but a compressed
// entry is written through one member and read through two others, which a constant expression
// cannot do.
//
// Mappings are local unless requested global (easy to get backwards with the inverted bit), and
// user mappings are never global.
static_assert(!Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).global());
static_assert(
    Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).global(true).global());

// The user bit is off by default, and setting it leaves the rest of the entry unchanged.
static_assert(!Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user());
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user(true).user());
static_assert(
    Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).user(true).physicalAddress() ==
    0x1000);
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kReadWrite).writable());
static_assert(!Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kRead).writable());

// A block descriptor is not a table descriptor, and a large page keeps its address.
static_assert(Pte::guestPage(0x1000, MemoryPermissions::kReadWrite).writable());
static_assert(!Pte::guestPage(0x1000, MemoryPermissions::kRead).writable());
static_assert(!Pte::guestPage(0x1000, MemoryPermissions::kReadWrite).readOnly().writable());
static_assert(Pte::guestPage(0x1000, MemoryPermissions::kReadWrite).physicalAddress() == 0x1000);

static_assert(!Pte::largePage(kLargePageSize, MemoryPermissions::kReadWrite).table());
static_assert(Pte::largePage(kLargePageSize, MemoryPermissions::kReadWrite).physicalAddress() ==
              kLargePageSize);
static_assert(Pte(Pte::Type::kPhysical, 0x1000, MemoryPermissions::kRead).table());

// Walks `root` (the physical address of a level 0 table, not necessarily the loaded one) to the
// level 3 entry covering `address`, or nullptr if an intermediate table is missing. Walks go
// through the direct map; there is no recursive self map because TTBR1 keeps the kernel's tables in
// a separate root.
Pte *findUserPte(physaddr_t root, const void *address);

// Whether the processor records in a page's entry that the page was used, by setting the access
// flag: FEAT_HAFDBS, optional from Armv8.1. Without it the first use after the flag is cleared
// faults, so the kernel does not clear it and never knows which pages are in use.
extern bool AccessesRecorded;
inline bool recordsAccesses() { return AccessesRecorded; }

// The kernel's translation root (TTBR1). currentPageDirectory() returns TTBR0, the process half.
// Read when starting a processor, which must be given the root that replaced the boot one.
physaddr_t kernelPageDirectory();

void freePte(void *address);
Pte *getPte(void *address, int level);
void invalidateLocalTlb();
// False when there is no memory for a table, which leaves the entry as it was. It throws nothing,
// since the kernel heap's own pages come through here.
[[nodiscard]] bool reservePte(void *address);

// The early devices region is a gigabyte of Device memory here: the boot tables map it at
// kLinkMappingBase, and with aslr=0 it stays there.
constexpr uintptr_t kFixedEarlyDeviceBase = kLinkMappingBase;

// The kernel's tables are reached through the direct map; there is no self map.
constexpr bool kHasSelfMap = false;

// A device in the early devices gigabyte (boot::mapEarlyDevices), by physical address. The boot
// tables map it at kLinkMappingBase, which Layout starts with, and once boot has chosen the layout,
// every address space it builds maps it at Layout.earlyDevices with the same block descriptor.
inline void *earlyDeviceAddress(physaddr_t address) {
  assert(address - Layout.earlyDevicesPhysical < kLargePageSize);
  return reinterpret_cast<void *>(Layout.earlyDevices + (address - Layout.earlyDevicesPhysical));
}

// Maps a device's registers for the kernel to drive it. They are never unmapped, and are in the
// early devices gigabyte if that is where the device is. Not before the kernel's pool exists.
volatile uint8_t *mapDeviceRegisters(physaddr_t address, size_t size);

// The direct map's two level 1 tables, for the two level 0 slots it spans unless it starts on a
// slot's boundary (kernel/layout.md).
extern Pte DirectMap3[1024];
extern Pte KernelPageDirectory[512];

namespace boot {
extern Pte KernelL1[512];
}
} // namespace desktop::kernel
