#include <assert.h>
#include <mm/boot.h>
#include <mm/page_db.h>
#include <mm/types.h>

#include <atomic>
#include <utility>
namespace desktop::kernel::mm {
namespace {

// granularity
#define PT_TABLE 0b11 // 4k granule
#define PT_BLOCK 0b01 // 2M granule
// accessibility
#define PT_KERNEL (0 << 6) // privileged, supervisor EL1 access only
#define PT_USER (1 << 6)   // unprivileged, EL0 access allowed
#define PT_RW (0 << 7)     // read-write
#define PT_RO (1 << 7)     // read-only
#define PT_AF (1 << 10)    // accessed flag
#define PT_NX (1UL << 54)  // no execute
// shareability
#define PT_OSH (2 << 8) // outer shareable
#define PT_ISH (3 << 8) // inner shareable
// defined in MAIR register
#define PT_MEM (0 << 2) // normal memory
#define PT_NC (1 << 2)  // non-cachable
#define PT_DEV (2 << 2) // device MMIO

class Pte {
public:
  // It is critical that only hardware types (kPage and kTable) have bit 0 set in their value since
  // this is the PTE valid bit. In other words, all other values must be even numbers.
  enum class Type {
    kInvalid = 0,
    kPage = 1,
    kReserved = 2,
    kTable = 3,
    kBlock = 5,
  };

  constexpr Pte() : underlying_(0) {}
  constexpr Pte(Type type, bool kernel, physaddr_t physaddr = 0,
                Permission perm = Permission::kRead, Cache c = Cache::kNormal)
      : Hardware{} {
    if (type == Type::kPage || type == Type::kBlock) {
      Hardware.shareability_ = std::to_underlying(Shareability::kInnerShareable);
      Hardware.accessFlag_ = 1;
      if (type == Type::kPage) {
        Hardware.notBlock_ = 1;
      }
      if (!kernel) {
        Hardware.notGlobal_ = 1;
      }
    } else if (type == Type::kTable) {
      Hardware.notBlock_ = 1;
      Hardware.ignoredTable_ = 1;
    } else {
      Software.type_ = std::to_underlying(type);
    }

    if (type == Type::kPage || type == Type::kTable || type == Type::kBlock) {
      Hardware.valid_ = 1;
      physicalAddress(physaddr);
      permission(perm);
      cache(c);
    }
  }

  constexpr Pte &cache(Cache cache) {
    assert(valid());
    switch (cache) {
    case Cache::kNormal:
      Hardware.attrIndx_ = 0;
      break;
    case Cache::kNoncached:
      Hardware.attrIndx_ = 1;
      break;
    case Cache::kDevice:
      Hardware.attrIndx_ = 2;
      break;
    }
    return *this;
  }

  constexpr Pte &permission(Permission perm) {
    assert(valid());
    assert(perm != Permission::kNoAccess);

    // Start from a common place: read-only.

    if (Hardware.ignoredTable_) {
      Hardware.readOnlyTable_ = 1;
      Hardware.pxnTable_ = 1;
      Hardware.uxnTable_ = 1;
    } else {
      Hardware.readOnly_ = 1;
      Hardware.pxn_ = 1;
      Hardware.uxn_ = 1;
    }

    // Check for write.
    if (perm == Permission::kReadWrite || perm == Permission::kReadWriteExecute) {
      if (Hardware.ignoredTable_) {
        Hardware.readOnlyTable_ = 0;
      } else {
        Hardware.readOnly_ = 0;
      }
    }

    // Check for execute.
    if (perm == Permission::kReadExecute || perm == Permission::kReadWriteExecute) {
      if (Hardware.ignoredTable_) {
        if (Hardware.unprivTable_) {
          Hardware.uxnTable_ = 0;
        } else {
          Hardware.pxnTable_ = 0;
        }
      } else {
        if (Hardware.unpriv_) {
          Hardware.uxn_ = 0;
        } else {
          Hardware.pxn_ = 0;
        }
      }
    }

    return *this;
  }

  constexpr mm::physaddr_t physicalAddress() {
    assert(valid());
    return Hardware.page_ * mm::kPageSize;
  }

  constexpr Pte &physicalAddress(mm::physaddr_t address) {
    assert(valid());
    Hardware.page_ = address / mm::kPageSize;
    return *this;
  }

  constexpr bool reserved() { return Software.type_ == std::to_underlying(Type::kReserved); }

  void update(Pte pte) {
    static_cast<volatile Pte *>(this)->underlying_ = pte.underlying_;
    std::atomic_thread_fence(std::memory_order_seq_cst);
  }
  constexpr bool valid() { return Hardware.valid_; }

private:
  enum class Shareability {
    kNonShareable = 0b00,
    kReserved = 0b01,
    kOuterShareable = 0b10,
    kInnerShareable = 0b11,
  };

  union {
    struct {
      uint64_t valid_ : 1;
      uint64_t notBlock_ : 1;
      uint64_t attrIndx_ : 3;
      uint64_t secure_ : 1;
      uint64_t unpriv_ : 1;
      uint64_t readOnly_ : 1;
      uint64_t shareability_ : 2;
      uint64_t accessFlag_ : 1;
      uint64_t notGlobal_ : 1;
      uint64_t page_ : 38;
      uint64_t guardedPage_ : 1;
      uint64_t dirtyBitModifier_ : 1;
      uint64_t contiguous_ : 1;
      uint64_t pxn_ : 1;
      uint64_t uxn_ : 1;
      uint64_t ignoredTable_ : 1;
      uint64_t ignored_ : 3;
      uint64_t pxnTable_ : 1;
      uint64_t uxnTable_ : 1;
      uint64_t unprivTable_ : 1;
      uint64_t readOnlyTable_ : 1;
      uint64_t nsTable_ : 1;
    } Hardware;

    struct {
      uint64_t type_ : 2;
      uint64_t ignored_ : 62;
    } Software;

    uint64_t underlying_;
  };
};
static_assert(sizeof(Pte) == sizeof(uint64_t));

physaddr_t physicalMapPtePa;
extern "C" Pte ttbr1[512] __attribute__((aligned(kPageSize))) = {};

Pte *getPte(void *address, int level) {
  uintptr_t va = reinterpret_cast<uintptr_t>(address);
  int shift = 39;
  int idx = (va >> 39) & 0x1ff;
  Pte *pte = &ttbr1[idx];

  for (int i = 1; i <= level; ++i) {
    shift -= 9;
    idx = (va >> shift) & 0x1ff;
    Pte *pteArray = static_cast<Pte *>(physicalAddressToVirtual(pte->physicalAddress()));
    pte = &pteArray[idx];
  }

  return pte;
}

} // namespace

void mapPage(void *address, physaddr_t physical, Permission perm, Cache cache) {
  auto pte = getPte(address, 3);
  assert(pte->reserved());

  Pte temp(Pte::Type::kPage, true, physical, perm, cache);
  pte->update(temp);
}

void reservePte(void *address) {
  for (int i = 0; i < 3; ++i) {
    auto pte = getPte(address, i);
    if (pte->valid()) {
      continue;
    }

    Pte temp(Pte::Type::kTable, true, PageDb::allocate(kPageSize, true), Permission::kReadWrite);
    pte->update(temp);
  }

  Pte temp(Pte::Type::kReserved, true);
  auto pte = getPte(address, 3);
  assert(!pte->valid());
  pte->update(temp);
}

namespace boot {

extern "C" constexpr Pte initial_selfmap[512] __attribute__((aligned(kPageSize))) = {
    Pte(Pte::Type::kBlock, true, 0, Permission::kReadWriteExecute),
    {},
    {},
    Pte(Pte::Type::kBlock, true, 0xC0000000, Permission::kReadWrite, Cache::kDevice)};

constexpr Pte physicalMapPte[512] __attribute__((aligned(kPageSize))) = {
    Pte(Pte::Type::kBlock, true, 0, Permission::kReadWrite),
    Pte(Pte::Type::kBlock, true, 0x40000000, Permission::kReadWrite),
    Pte(Pte::Type::kBlock, true, 0x80000000, Permission::kReadWrite)};

void pagingInit() {
  physicalMapPtePa = kernelImageVaToPhysical(physicalMapPte);
  Pte physicalMapPtr(Pte::Type::kTable, true, physicalMapPtePa, mm::Permission::kReadWrite);
  ttbr1[511].update(physicalMapPtr);
}

void remapKernelImage() {}
} // namespace boot
} // namespace desktop::kernel::mm