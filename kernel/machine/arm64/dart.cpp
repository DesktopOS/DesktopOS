/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Apple's IOMMU
 *   Desktop Kernel Core Component
 **********************************************************/
#include "dart.h"

#include <algorithm>
#include <arch/interrupt_controller.h>
#include <atomic>
#include <cstdio>
#include <iterator>
#include <kernel/commandline.h>
#include <kernel/iommu.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>

// The DART (device address resolution table) of an M1 Pro. Each PCIe port has one of its own, which
// sees 16 streams of 32-bit addresses. OpenBSD's apldart.c is the reference.
//
// A stream has up to four tables, of which one translates far more than 32 bits. Its entries lead
// to tables of pages, and a table of either kind is one page of 16 KB. Translating is turned on for
// a stream, and a stream it is off for reaches nothing.
namespace desktop::kernel::dart {
namespace {

// Registers, of 32 bits. Of the last three there is one for each stream, or in the tables' case
// four.
constexpr size_t kCommand = 0x20;
constexpr size_t kCommandStreams = 0x34;
constexpr size_t kError = 0x40;
constexpr size_t kErrorAddressLow = 0x50;
constexpr size_t kErrorAddressHigh = 0x54;
constexpr size_t kConfiguration = 0x60;
constexpr size_t kStreamsEnabled = 0xfc;
constexpr size_t kControl = 0x100;
constexpr size_t kTables = 0x200;
constexpr size_t kRegisterWindow = 0x4000;

constexpr unsigned kStreams = 16;
constexpr unsigned kTablesPerStream = 4;

// Forgets what the unit has cached for the streams chosen, and says when it has.
constexpr uint32_t kForget = 1u << 20;
constexpr uint32_t kBusy = 1u << 2;

// Set by firmware, and until the machine restarts nothing else can be changed.
constexpr uint32_t kLocked = 1u << 15;

constexpr uint32_t kTranslate = 1u << 7;

constexpr uint32_t kTableValid = 1u << 31;
constexpr unsigned kTableAddressShift = 12;

// An error that has not been written back yet, its stream, and what went wrong.
constexpr uint32_t kErrorPending = 1u << 31;
constexpr uint32_t streamOf(uint32_t error) { return (error >> 24) & 0xf; }
constexpr uint32_t kErrorWriting = 1u << 3;
constexpr uint32_t kErrorReading = 1u << 4;

// A table's entries hold an address shifted right, over a bit that says there is one. One for a
// page says too which part of it may be reached, in units of four bytes: here all.
constexpr unsigned kAddressShift = 4;
constexpr uint64_t kAddress = 0x000000fffffffc00;
constexpr uint64_t kValid = 1;
constexpr uint64_t kWholePage = uint64_t{0xfff} << 40;

constexpr unsigned kPageOrder = 2;
constexpr size_t kUnitPage = kPageSize << kPageOrder;
constexpr unsigned kPageBits = 14;
constexpr unsigned kIndexBits = kPageBits - 3;
static_assert(kUnitPage == size_t{1} << kPageBits);

constexpr uint64_t kAddressEnd = uint64_t{1} << 32;

// How long the kernel waits for a unit to forget.
constexpr uint64_t kTimeout = 1000000;

// How many errors a unit reports a second.
constexpr unsigned kLinesPerSecond = 8;

// What an error says went wrong: the first of these whose bit is set.
constexpr struct {
  uint32_t bit;
  const char *text;
} kReasons[] = {
    {1u << 0, "a stream with no table"},
    {1u << 1, "an unmapped region"},
    {1u << 2, "an unmapped address"},
};

void storeBarrier() { asm volatile("dsb sy" ::: "memory"); }

class Unit;

// One stream's tables.
class Context final : public iommu::Tables {
public:
  Context(Unit &unit, uint32_t stream, physaddr_t root)
      : unit_(unit), stream_(stream), root_(root) {}

  void map(uint64_t address, const physaddr_t *frames, size_t count) override;
  void unmap(uint64_t address, size_t count) override;

private:
  // The entry for the page at `address`, making the table it is in when `create` is set, or null if
  // there is none and it is not. Tables are never freed: a translation lasts until the machine
  // stops.
  uint64_t *entry(uint64_t address, bool create) {
    constexpr uint64_t kIndex = (uint64_t{1} << kIndexBits) - 1;
    auto slot = static_cast<uint64_t *>(physicalAddressToVirtual(root_)) +
                ((address >> (kPageBits + kIndexBits)) & kIndex);
    if (!(*slot & kValid)) {
      if (!create) {
        return nullptr;
      }

      auto table = allocatePages(kPageOrder, true);
      countKernelPages(KernelUse::kDevices, int64_t{1} << kPageOrder);

      // The new table is zeroed before the entry that leads to it can be seen.
      storeBarrier();
      __atomic_store_n(slot, (table >> kAddressShift) | kValid, __ATOMIC_RELEASE);
    }

    auto table = (*slot & kAddress) << kAddressShift;
    return static_cast<uint64_t *>(physicalAddressToVirtual(table)) +
           ((address >> kPageBits) & kIndex);
  }

  Unit &unit_;
  const uint32_t stream_;
  const physaddr_t root_;
};

class Unit final : public iommu::Unit {
public:
  Unit(const boot::IommuDescription &description, size_t index)
      : description_(description.units[index]), requesterMask_(description.requesterMask) {
    for (size_t i = 0; i < description.streamCount; ++i) {
      if ((description.streams[i].unit == index) && (streamCount_ < std::size(streams_))) {
        streams_[streamCount_++] = description.streams[i];
      }
    }

    windowCount_ = std::min(description.windowCount, std::size(windows_));
    std::copy_n(description.windows, windowCount_, windows_);
  }

  bool start();

  bool covers(uint32_t requester) const override {
    uint32_t stream;
    return streamFor(requester, stream);
  }

  // The functions of one device are one stream, as the mask says.
  uint32_t seenAs(uint32_t requester) const override { return requester & requesterMask_; }

  size_t pageSize() const override { return kUnitPage; }
  size_t deviceAddresses(PhysicalRange *ranges, size_t capacity) const override;
  iommu::Tables *attach(uint32_t requester) override;

  physaddr_t registers() const override { return description_.registers.start; }
  size_t registersSize() const override { return description_.registers.size; }

  // Has the unit forget what it cached for `streams`, a bit for each, and waits until it has.
  void forget(uint32_t streams);

private:
  uint32_t read(size_t offset) const {
    return *reinterpret_cast<volatile const uint32_t *>(registers_ + offset);
  }

  void write(size_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(registers_ + offset) = value;
  }

  // The stream a requester is, from the PCI host's map. A Mac has one host, in segment 0.
  bool streamFor(uint32_t requester, uint32_t &stream) const {
    if (requester >> 16) {
      return false;
    }

    auto seen = requester & requesterMask_;
    for (size_t i = 0; i < streamCount_; ++i) {
      const auto &map = streams_[i];
      if ((seen >= map.requesterBase) && (seen - map.requesterBase < map.count)) {
        stream = map.streamBase + (seen - map.requesterBase);
        return stream < kStreams;
      }
    }
    return false;
  }

  bool requesterFor(uint32_t stream, uint32_t &requester) const {
    for (size_t i = 0; i < streamCount_; ++i) {
      const auto &map = streams_[i];
      if ((stream >= map.streamBase) && (stream - map.streamBase < map.count)) {
        requester = map.requesterBase + (stream - map.streamBase);
        return true;
      }
    }
    return false;
  }

  void turnOn();

  static bool isr(void *context);
  static void deferred(void *context);
  void report();

  const boot::IommuUnitDescription description_;
  const uint32_t requesterMask_;
  boot::IommuStreams streams_[boot::IommuDescription::kMaxStreams];
  size_t streamCount_ = 0;
  boot::MemoryRange windows_[boot::IommuDescription::kMaxWindows];
  size_t windowCount_ = 0;

  volatile uint8_t *registers_ = nullptr;

  // Changed only by attach, which the translations' lock serializes.
  bool on_ = false;

  Spinlock commandLock_{"dart commands"};

  // The last error and its address, for the report, and how many there were since the one before.
  std::atomic<uint32_t> error_{0};
  std::atomic<uint64_t> errorAddress_{0};
  std::atomic<uint32_t> errors_{0};
  uint64_t windowStart_ = 0;
  unsigned linesInWindow_ = 0;
  Dpc dpc_{deferred, this};
};

void Context::map(uint64_t address, const physaddr_t *frames, size_t count) {
  for (size_t i = 0; i < count; i += size_t{1} << kPageOrder) {
    *entry(address + i * kPageSize, true) = (frames[i] >> kAddressShift) | kWholePage | kValid;
  }

  // The unit may have cached that there was nothing here.
  unit_.forget(1u << stream_);
}

void Context::unmap(uint64_t address, size_t count) {
  for (size_t i = 0; i < count; i += size_t{1} << kPageOrder) {
    if (auto slot = entry(address + i * kPageSize, false)) {
      *slot = 0;
    }
  }
  unit_.forget(1u << stream_);
}

void Unit::forget(uint32_t streams) {
  Spinlock::Region lock(commandLock_);
  storeBarrier();
  write(kCommandStreams, streams);
  write(kCommand, kForget);

  auto start = getMonotonicTicks();
  while (read(kCommand) & kBusy) {
    // Memory must not be freed while the unit might still use it.
    if (getMonotonicTicks() - start > kTimeout) {
      panic("The DART did not complete the kernel's command");
    }
    cpuRelax();
  }
}

bool Unit::start() {
  if ((description_.registers.start % kPageSize) ||
      (description_.registers.size < kRegisterWindow)) {
    printf("DART: unit at %llx has registers the kernel cannot use.\n",
           static_cast<unsigned long long>(description_.registers.start));
    return false;
  }

  registers_ = static_cast<volatile uint8_t *>(
      mapIoSpace(description_.registers.start, kRegisterWindow, MemoryPermissions::kReadWrite,
                 MemoryCache::kStrongUncacheable));
  if (description_.eventInterrupt) {
    installInterruptHandler(static_cast<int>(description_.eventInterrupt), isr, this);
  }

  for (size_t i = 0; i < streamCount_; ++i) {
    const auto &map = streams_[i];
    printf("DART: unit at %llx has requesters %04x-%04x as streams %x-%x.\n",
           static_cast<unsigned long long>(description_.registers.start), map.requesterBase,
           map.requesterBase + map.count - 1, map.streamBase, map.streamBase + map.count - 1);
  }
  return true;
}

// Every stream off and without tables, whatever firmware left.
void Unit::turnOn() {
  if (read(kConfiguration) & kLocked) {
    printf("DART: unit at %llx was locked by firmware.\n",
           static_cast<unsigned long long>(description_.registers.start));
    throw AccessDeniedException();
  }

  for (unsigned stream = 0; stream < kStreams; ++stream) {
    write(kControl + stream * sizeof(uint32_t), 0);
  }
  for (unsigned table = 0; table < kStreams * kTablesPerStream; ++table) {
    write(kTables + table * sizeof(uint32_t), 0);
  }
  forget((1u << kStreams) - 1);

  write(kError, read(kError));
  if (description_.eventInterrupt) {
    configureInterrupt(static_cast<int>(description_.eventInterrupt), true, false, Irql::kDevice);
  }
  on_ = true;
}

// Every address but those of the host's windows, where an access may reach another function, and
// the page whose writes are message interrupts, which the port takes before they get here.
size_t Unit::deviceAddresses(PhysicalRange *ranges, size_t capacity) const {
  PhysicalRange taken[boot::IommuDescription::kMaxWindows + 1];
  size_t count = 0;
  for (size_t i = 0; i < windowCount_; ++i) {
    taken[count++] = {windows_[i].start, windows_[i].size};
  }
  if (auto doorbell = messageInterruptDoorbell()) {
    taken[count++] = {alignDown(doorbell, kUnitPage), kUnitPage};
  }
  return iommu::addressesOutside(taken, count, kAddressEnd, ranges, capacity);
}

iommu::Tables *Unit::attach(uint32_t requester) {
  uint32_t stream = 0;
  if (!streamFor(requester, stream)) {
    throw OutOfMemoryException();
  }
  if (!on_) {
    turnOn();
  }

  auto root = allocatePages(kPageOrder, true);
  countKernelPages(KernelUse::kDevices, int64_t{1} << kPageOrder);
  auto context = new Context(*this, stream, root);

  write(kTables + stream * kTablesPerStream * sizeof(uint32_t),
        static_cast<uint32_t>(root >> kTableAddressShift) | kTableValid);
  forget(1u << stream);
  write(kStreamsEnabled, read(kStreamsEnabled) | (1u << stream));
  write(kControl + stream * sizeof(uint32_t), kTranslate);
  return context;
}

// The line stays up until the error has been written back.
bool Unit::isr(void *context) {
  auto &unit = *static_cast<Unit *>(context);
  auto error = unit.read(kError);
  if (!(error & kErrorPending)) {
    return false;
  }

  auto address = uint64_t{unit.read(kErrorAddressHigh)} << 32 | unit.read(kErrorAddressLow);
  unit.write(kError, error);
  unit.errorAddress_.store(address, std::memory_order_relaxed);
  unit.error_.store(error, std::memory_order_relaxed);
  unit.errors_.fetch_add(1, std::memory_order_release);
  unit.dpc_.queue();
  return true;
}

void Unit::deferred(void *context) { static_cast<Unit *>(context)->report(); }

void Unit::report() {
  auto count = errors_.exchange(0, std::memory_order_acquire);
  auto error = error_.load(std::memory_order_relaxed);
  auto address = errorAddress_.load(std::memory_order_relaxed);
  if (!count) {
    return;
  }

  uint32_t requester = 0;
  auto known = requesterFor(streamOf(error), requester);
  if (known) {
    if (auto translation = iommu::existingTranslation(requester)) {
      for (uint32_t i = 0; i < count; ++i) {
        translation->countFault();
      }
    }
  }

  auto now = getMonotonicTicks();
  if (now - windowStart_ >= 1000000) {
    windowStart_ = now;
    linesInWindow_ = 0;
  }
  if (++linesInWindow_ > kLinesPerSecond) {
    return;
  }

  auto reason = std::find_if(std::begin(kReasons), std::end(kReasons),
                             [&](const auto &each) { return (error & each.bit) != 0; });
  printf("DART: %s by %s %x, %s device address %llx (%08x).\n",
         (reason != std::end(kReasons)) ? reason->text : "a refused access",
         known ? "requester" : "stream", known ? requester : streamOf(error),
         (error & kErrorWriting)   ? "writing"
         : (error & kErrorReading) ? "reading"
                                   : "at",
         static_cast<unsigned long long>(address), error);
}
} // namespace

void start(const boot::IommuDescription &description) {
  if (!commandLineNumber("iommu", 1)) {
    // A device behind a DART that is off reaches nothing, so there is no doing without.
    printf("DART: iommu=0 does not apply to a Mac.\n");
  }

  for (size_t i = 0; i < description.unitCount; ++i) {
    if (description.units[i].kind != boot::IommuKind::kDart) {
      continue;
    }
    auto unit = new Unit(description, i);
    if (unit->start()) {
      iommu::addUnit(*unit);
    }
  }
}
} // namespace desktop::kernel::dart
