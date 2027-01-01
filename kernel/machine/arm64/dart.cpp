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

// The DART (device address resolution table) of an M1 Pro, which sees 16 streams of 32-bit
// addresses. Each PCIe port has one of its own, and each USB controller and the built-in display
// two. OpenBSD's apldart.c is the reference.
//
// A stream has up to four tables, of which one translates far more than 32 bits. Its entries lead
// to tables of pages, and a table of either kind is one page of 16 KB. Translating is turned on for
// a stream, and a stream it is off for reaches nothing.
//
// The display's are in use when the kernel starts, and locked: where a stream's tables are cannot
// be changed. What the boot loader entered there stays, and what the kernel adds goes beside it.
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

// For what is not memory, which the processors' caches do not hold.
constexpr uint64_t kUncached = 1u << 1;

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

class Dart;

// What is known of a stream's device, for the report of an error.
class Streams {
public:
  virtual ~Streams() = default;

  // The requester that is stream `stream` of `dart`, if any.
  virtual bool requesterFor(const Dart &dart, uint32_t stream, uint32_t &requester) const = 0;
};

// One DART. It is without power until the driver of what is behind it has turned that on, and its
// registers are not touched before the first stream is served or kept.
class Dart {
public:
  Dart(const boot::IommuUnitDescription &description, const Streams &streams)
      : description_(description), streams_(streams) {}

  // Maps the registers, and takes the interrupt.
  bool start();

  // Has the stream translate through the tables at `root`, if it does not yet. Called for one
  // stream at a time.
  void serve(uint32_t stream, physaddr_t root);

  // Takes the stream as the boot loader left it, translating, and gives the place of its tables.
  // Zero if it is not.
  physaddr_t keep(uint32_t stream);

  // Has the unit forget what it cached for the stream, if it serves it, and waits until it has.
  void forget(uint32_t stream) {
    if (served_.load(std::memory_order_acquire) & (1u << stream)) {
      forgetAll(1u << stream);
    }
  }

  PhysicalRange registers() const {
    return {description_.registers.start, description_.registers.size};
  }

private:
  uint32_t read(size_t offset) const {
    return *reinterpret_cast<volatile const uint32_t *>(registers_ + offset);
  }

  void write(size_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(registers_ + offset) = value;
  }

  void turnOn();
  void takeErrors();
  void forgetAll(uint32_t streams);

  static bool isr(void *context);
  static void deferred(void *context);
  void report();

  const boot::IommuUnitDescription description_;
  const Streams &streams_;
  volatile uint8_t *registers_ = nullptr;

  // Whether the unit has been taken from firmware, and the streams it serves, a bit for each.
  // Changed only by serve.
  std::atomic<bool> on_{false};
  std::atomic<uint32_t> served_{0};

  Spinlock commandLock_{"dart commands"};

  // The last error and its address, for the report, and how many there were since the one before.
  std::atomic<uint32_t> error_{0};
  std::atomic<uint64_t> errorAddress_{0};
  std::atomic<uint32_t> errors_{0};
  uint64_t windowStart_ = 0;
  unsigned linesInWindow_ = 0;
  Dpc dpc_{deferred, this};
};

// One device's tables, and the streams that walk them: the same ones, or, of a device that was
// running, each stream those it had, which are all given the same entries.
class Context final : public iommu::Tables {
public:
  struct Place {
    Dart *dart = nullptr;
    uint32_t stream = 0;
  };

  Context(const Place *places, size_t count) : shared_(allocatePages(kPageOrder, true)) {
    countKernelPages(KernelUse::kDevices, int64_t{1} << kPageOrder);
    roots_[0] = static_cast<uint64_t *>(physicalAddressToVirtual(shared_));
    rootCount_ = 1;
    std::copy_n(places, count, places_);
    placeCount_ = count;
  }

  Context(const Place *places, uint64_t *const *roots, size_t count) {
    std::copy_n(roots, count, roots_);
    rootCount_ = count;
    std::copy_n(places, count, places_);
    placeCount_ = count;
  }

  // Points each stream at the tables, unless they are its own.
  void serve() {
    for (size_t i = 0; shared_ && (i < placeCount_); ++i) {
      places_[i].dart->serve(places_[i].stream, shared_);
    }
  }

  // Enters a run of registers for the first stream alone.
  void mapRegisters(uint64_t address, physaddr_t registers, size_t size);

  void map(uint64_t address, const physaddr_t *frames, size_t count) override;
  void unmap(uint64_t address, size_t count) override;

private:
  // The entry for the page at `address`, making the table it is in when `create` is set, or null if
  // there is none and it is not. Tables are never freed: a translation lasts until the machine
  // stops.
  static uint64_t *entry(uint64_t *root, uint64_t address, bool create) {
    constexpr uint64_t kIndex = (uint64_t{1} << kIndexBits) - 1;
    auto slot = root + ((address >> (kPageBits + kIndexBits)) & kIndex);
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

  void forget() {
    for (size_t i = 0; i < placeCount_; ++i) {
      places_[i].dart->forget(places_[i].stream);
    }
  }

  // The tables all the streams share, if they do.
  const physaddr_t shared_ = 0;
  uint64_t *roots_[boot::IommuDevice::kMaxStreams] = {};
  size_t rootCount_ = 0;
  Place places_[boot::IommuDevice::kMaxStreams];
  size_t placeCount_ = 0;
};

// What is behind a PCIe port: a stream for each device, all at the port's one DART.
class Port final : public iommu::Unit, private Streams {
public:
  Port(const boot::IommuDescription &description, size_t index)
      : dart_(description.units[index], *this), requesterMask_(description.requesterMask) {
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
  PhysicalRange registers(size_t) const override { return dart_.registers(); }

private:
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

  bool requesterFor(const Dart &, uint32_t stream, uint32_t &requester) const override {
    for (size_t i = 0; i < streamCount_; ++i) {
      const auto &map = streams_[i];
      if ((stream >= map.streamBase) && (stream - map.streamBase < map.count)) {
        requester = map.requesterBase + (stream - map.streamBase);
        return true;
      }
    }
    return false;
  }

  Dart dart_;
  const uint32_t requesterMask_;
  boot::IommuStreams streams_[boot::IommuDescription::kMaxStreams];
  size_t streamCount_ = 0;
  boot::MemoryRange windows_[boot::IommuDescription::kMaxWindows];
  size_t windowCount_ = 0;
};

// One of the chip's own devices, and the DARTs in front of it, whose streams are all its own. The
// manager makes a Device for it before its driver has turned it on, so its DARTs are left alone
// until there is memory for it to reach, unless the boot loader left it running.
//
// A running device's own addresses are the ones its tables have nothing near, in any of them. It
// finds the registers it reaches at the low 32 bits of where they are.
class Platform final : public iommu::Unit, private Streams {
public:
  Platform(const boot::IommuDescription &description, size_t index)
      : device_(description.devices[index]),
        requester_((kDeviceSegment << 16) | static_cast<uint32_t>(index)) {
    for (size_t i = 0; i < device_.streamCount; ++i) {
      for (size_t j = 0; (j < i) && !darts_[i]; ++j) {
        if (device_.streams[j].unit == device_.streams[i].unit) {
          darts_[i] = darts_[j];
        }
      }
      if (!darts_[i]) {
        darts_[i] = new Dart(description.units[device_.streams[i].unit], *this);
      }
    }
  }

  bool start();

  bool covers(uint32_t requester) const override { return requester == requester_; }
  uint32_t requesterAt(physaddr_t registers) const override {
    return (registers == device_.registers) ? requester_ : kNoRequester;
  }

  size_t pageSize() const override { return kUnitPage; }
  size_t deviceAddresses(PhysicalRange *ranges, size_t capacity) const override;
  iommu::Tables *attach(uint32_t requester) override;
  size_t registerRuns() const override { return device_.streamCount; }
  PhysicalRange registers(size_t run) const override { return darts_[run]->registers(); }

private:
  // The most runs of addresses a running device may have in use.
  static constexpr size_t kMaxTaken = 16;

  bool keep();
  bool take(uint64_t start, uint64_t size);

  // Where a run of registers is for the device, in whole pages.
  static PhysicalRange windowOf(const boot::MemoryRange &window) {
    auto start = alignDown(window.start, kUnitPage);
    return {start & (kAddressEnd - 1), alignUp(window.start + window.size, kUnitPage) - start};
  }

  bool requesterFor(const Dart &dart, uint32_t stream, uint32_t &requester) const override {
    for (size_t i = 0; i < device_.streamCount; ++i) {
      if ((darts_[i] == &dart) && (device_.streams[i].stream == stream)) {
        requester = requester_;
        return true;
      }
    }
    return false;
  }

  const boot::IommuDevice device_;
  const uint32_t requester_;
  Dart *darts_[boot::IommuDevice::kMaxStreams] = {};

  // Of a running device: each stream's tables, and the addresses that are in use.
  uint64_t *roots_[boot::IommuDevice::kMaxStreams] = {};
  PhysicalRange taken_[kMaxTaken];
  size_t takenCount_ = 0;
};

void Context::mapRegisters(uint64_t address, physaddr_t registers, size_t size) {
  for (size_t at = 0; at < size; at += kUnitPage) {
    *entry(roots_[0], address + at, true) =
        ((registers + at) >> kAddressShift) | kWholePage | kUncached | kValid;
  }
  places_[0].dart->forget(places_[0].stream);
}

void Context::map(uint64_t address, const physaddr_t *frames, size_t count) {
  for (size_t i = 0; i < count; i += size_t{1} << kPageOrder) {
    for (size_t root = 0; root < rootCount_; ++root) {
      *entry(roots_[root], address + i * kPageSize, true) =
          (frames[i] >> kAddressShift) | kWholePage | kValid;
    }
  }

  // The unit may have cached that there was nothing here.
  serve();
  forget();
}

void Context::unmap(uint64_t address, size_t count) {
  for (size_t i = 0; i < count; i += size_t{1} << kPageOrder) {
    for (size_t root = 0; root < rootCount_; ++root) {
      if (auto slot = entry(roots_[root], address + i * kPageSize, false)) {
        *slot = 0;
      }
    }
  }
  forget();
}

void Dart::forgetAll(uint32_t streams) {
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

bool Dart::start() {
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
  return true;
}

bool Port::start() {
  if (!dart_.start()) {
    return false;
  }
  for (size_t i = 0; i < streamCount_; ++i) {
    const auto &map = streams_[i];
    printf("DART: unit at %llx has requesters %04x-%04x as streams %x-%x.\n",
           static_cast<unsigned long long>(dart_.registers().start), map.requesterBase,
           map.requesterBase + map.count - 1, map.streamBase, map.streamBase + map.count - 1);
  }
  return true;
}

bool Platform::start() {
  for (size_t i = 0; i < device_.streamCount; ++i) {
    auto seen = std::find(darts_, darts_ + i, darts_[i]) != darts_ + i;
    if ((device_.streams[i].stream >= kStreams) || (!seen && !darts_[i]->start())) {
      return false;
    }
    printf("DART: unit at %llx has the device at %llx as stream %x.\n",
           static_cast<unsigned long long>(darts_[i]->registers().start),
           static_cast<unsigned long long>(device_.registers), device_.streams[i].stream);
  }
  return device_.streamCount && (!device_.running || keep());
}

// Adds to the addresses in use, which are found in order, so that a run next to the last is part of
// it. False if there is no room.
bool Platform::take(uint64_t start, uint64_t size) {
  if (takenCount_ && (taken_[takenCount_ - 1].start + taken_[takenCount_ - 1].size == start)) {
    taken_[takenCount_ - 1].size += size;
    return true;
  }
  if (takenCount_ == kMaxTaken) {
    return false;
  }
  taken_[takenCount_++] = {start, size};
  return true;
}

// Takes each stream's tables as they are, and finds the addresses nothing is at. A lower table is
// never shared with what was there, so that what the kernel adds and removes is its own.
bool Platform::keep() {
  constexpr size_t kEntries = kUnitPage / sizeof(uint64_t);
  constexpr uint64_t kTableReach = uint64_t{1} << (kPageBits + kIndexBits);
  for (size_t i = 0; i < device_.streamCount; ++i) {
    auto table = darts_[i]->keep(device_.streams[i].stream);
    if (!table) {
      printf(
          "DART: stream %x of the unit at %llx does not translate, which leaves the device out.\n",
          device_.streams[i].stream, static_cast<unsigned long long>(darts_[i]->registers().start));
      return false;
    }

    // Neither it nor those it leads to are in the kernel's memory.
    roots_[i] =
        static_cast<uint64_t *>(mapIoSpace(table, kUnitPage, MemoryPermissions::kReadWrite));
  }

  auto fits = true;
  for (size_t slot = 0; slot < kEntries; ++slot) {
    auto used = false;
    for (size_t i = 0; i < device_.streamCount; ++i) {
      used |= (roots_[i][slot] & kValid) != 0;
    }
    fits &= !used || take(slot * kTableReach, kTableReach);
  }
  auto inUse = takenCount_;
  for (size_t i = 0; fits && (i < device_.windowCount); ++i) {
    auto window = windowOf(device_.windows[i]);
    fits = (window.start + window.size <= device_.addressEnd) &&
           std::none_of(taken_, taken_ + inUse,
                        [&](const auto &each) {
                          return (window.start < each.start + each.size) &&
                                 (each.start < window.start + window.size);
                        }) &&
           (takenCount_ < kMaxTaken);
    if (fits) {
      taken_[takenCount_++] = window;
    }
  }
  if (!fits) {
    printf("DART: the device at %llx uses addresses the kernel has to have.\n",
           static_cast<unsigned long long>(device_.registers));
    return false;
  }
  return true;
}

size_t Platform::deviceAddresses(PhysicalRange *ranges, size_t capacity) const {
  PhysicalRange taken[kMaxTaken];
  std::copy_n(taken_, takenCount_, taken);
  return iommu::addressesOutside(taken, takenCount_, std::min(device_.addressEnd, kAddressEnd),
                                 ranges, capacity);
}

// Every stream off and without tables, whatever firmware left.
void Dart::turnOn() {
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
  forgetAll((1u << kStreams) - 1);

  takeErrors();
}

void Dart::takeErrors() {
  write(kError, read(kError));
  on_.store(true, std::memory_order_release);
  if (description_.eventInterrupt) {
    configureInterrupt(static_cast<int>(description_.eventInterrupt), true, false, Irql::kDevice);
  }
}

physaddr_t Dart::keep(uint32_t stream) {
  auto table = read(kTables + stream * kTablesPerStream * sizeof(uint32_t));
  if (!(table & kTableValid) || !(read(kControl + stream * sizeof(uint32_t)) & kTranslate)) {
    return 0;
  }
  if (!on_.load(std::memory_order_relaxed)) {
    takeErrors();
  }
  served_.fetch_or(1u << stream, std::memory_order_release);
  return physaddr_t{table & ~kTableValid} << kTableAddressShift;
}

void Dart::serve(uint32_t stream, physaddr_t root) {
  if (served_.load(std::memory_order_relaxed) & (1u << stream)) {
    return;
  }
  if (!on_.load(std::memory_order_relaxed)) {
    turnOn();
  }
  write(kTables + stream * kTablesPerStream * sizeof(uint32_t),
        static_cast<uint32_t>(root >> kTableAddressShift) | kTableValid);
  forgetAll(1u << stream);
  write(kStreamsEnabled, read(kStreamsEnabled) | (1u << stream));
  write(kControl + stream * sizeof(uint32_t), kTranslate);
  served_.fetch_or(1u << stream, std::memory_order_release);
}

// Every address but those of the host's windows, where an access may reach another function, and
// the page whose writes are message interrupts, which the port takes before they get here.
size_t Port::deviceAddresses(PhysicalRange *ranges, size_t capacity) const {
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

iommu::Tables *Port::attach(uint32_t requester) {
  uint32_t stream = 0;
  if (!streamFor(requester, stream)) {
    throw OutOfMemoryException();
  }
  const Context::Place place{&dart_, stream};
  auto context = new Context(&place, 1);
  context->serve();
  return context;
}

iommu::Tables *Platform::attach(uint32_t) {
  Context::Place places[boot::IommuDevice::kMaxStreams];
  for (size_t i = 0; i < device_.streamCount; ++i) {
    places[i] = {darts_[i], device_.streams[i].stream};
  }
  if (!device_.running) {
    return new Context(places, device_.streamCount);
  }

  auto context = new Context(places, roots_, device_.streamCount);
  for (size_t i = 0; i < device_.windowCount; ++i) {
    auto window = windowOf(device_.windows[i]);
    context->mapRegisters(window.start, alignDown(device_.windows[i].start, kUnitPage),
                          window.size);
  }
  return context;
}

// The line stays up until the error has been written back.
bool Dart::isr(void *context) {
  auto &unit = *static_cast<Dart *>(context);

  // Another on the line may have power before this one does.
  if (!unit.on_.load(std::memory_order_acquire)) {
    return false;
  }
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

void Dart::deferred(void *context) { static_cast<Dart *>(context)->report(); }

void Dart::report() {
  auto count = errors_.exchange(0, std::memory_order_acquire);
  auto error = error_.load(std::memory_order_relaxed);
  auto address = errorAddress_.load(std::memory_order_relaxed);
  if (!count) {
    return;
  }

  uint32_t requester = 0;
  auto known = streams_.requesterFor(*this, streamOf(error), requester);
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
    auto streams = std::any_of(description.streams, description.streams + description.streamCount,
                               [&](const auto &each) { return each.unit == i; });
    if ((description.units[i].kind != boot::IommuKind::kDart) || !streams) {
      continue;
    }
    auto port = new Port(description, i);
    if (port->start()) {
      iommu::addUnit(*port);
    }
  }
  for (size_t i = 0; i < description.deviceCount; ++i) {
    auto device = new Platform(description, i);
    if (device->start()) {
      iommu::addUnit(*device);
    }
  }
}
} // namespace desktop::kernel::dart
