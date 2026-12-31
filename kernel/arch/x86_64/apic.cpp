/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   APIC support
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/apic.h>
#include <arch/cpuid.h>
#include <arch/msr.h>
#include <emmintrin.h>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/processor.h>
#include <kernel/runtime.h>

namespace desktop::kernel {

enum class IpiShorthand { kNone, kSelf, kAll, kAllExcludingSelf };

volatile uint32_t *ApicBase;
uint64_t ApicTimerHertz;
bool X2ApicMode;
static Spinlock IoApicLock("io apic", Irql::kHigh);
std::vector<IoApic> IoApics;

namespace {
// IA32_APIC_BASE: the controller's enable bit, and x2APIC mode, which needs it.
constexpr uint32_t kIA32ApicBase = 0x1b;
constexpr uint64_t kApicBaseEnabled = 1 << 11;
constexpr uint64_t kApicBaseExtended = 1 << 10;

// CPUID leaf 1, ECX bit 21: the processor implements x2APIC mode.
constexpr uint32_t kCpuidX2Apic = 1u << 21;

// The first x2APIC register; register n of the xAPIC window is MSR kX2ApicMsrs + n / 16.
constexpr uint32_t kX2ApicMsrs = 0x800;

// ICR bit 12, in xAPIC mode only: the previous command has not been delivered yet.
constexpr uint32_t kDeliveryPending = 0x1000;

// ICR bit 14, the level, which every delivery mode but INIT deassert takes as asserted.
constexpr uint32_t kLevelAssert = 0x4000;

uint32_t x2ApicMsr(ApicRegister reg) { return kX2ApicMsrs + (static_cast<uint32_t>(reg) >> 4); }

// Sends one interprocessor interrupt: `command` is the ICR's low half (vector, delivery mode, level
// and shorthand), and `destination` the target's APIC ID, ignored with a shorthand. The caller
// keeps interrupts off throughout.
//
// In xAPIC mode the destination is written first, since writing the low half sends, and the
// previous command must have left. In x2APIC mode the whole register is one write. That write is
// not serializing, unlike the xAPIC window's uncached store, so a fence first makes what this
// processor stored before it visible to the target before the interrupt can arrive, as a TLB
// shootdown requires.
void writeInterruptCommand(uint32_t destination, uint32_t command) {
  if (X2ApicMode) {
    asm volatile("mfence; lfence" ::: "memory");
    writeMsr(x2ApicMsr(ApicRegister::kIcrLow), (uint64_t{destination} << 32) | command);
    return;
  }

  while (readApicRegister(ApicRegister::kIcrLow) & kDeliveryPending) {
    _mm_pause();
  }

  *addPtr(ApicBase, static_cast<unsigned>(ApicRegister::kIcrHigh)) = destination << 24;
  *addPtr(ApicBase, static_cast<unsigned>(ApicRegister::kIcrLow)) = command;
}
} // namespace

void selectApicMode() {
  auto supported = (cpuid(1).ecx & kCpuidX2Apic) != 0;
  auto enabledByFirmware = (readMsr(kIA32ApicBase) & kApicBaseExtended) != 0;

  X2ApicMode = enabledByFirmware || (supported && commandLineNumber("x2apic", 1));
  enterApicMode();
  DbgPrintf("Local APICs in %s mode%s", X2ApicMode ? "x2APIC" : "xAPIC",
            enabledByFirmware ? ", as firmware left them" : "");
}

void enterApicMode() {
  auto base = readMsr(kIA32ApicBase);
  if (X2ApicMode && !(base & kApicBaseExtended)) {
    // From xAPIC mode the controller may go straight to x2APIC mode; it must be enabled to.
    writeMsr(kIA32ApicBase, base | kApicBaseEnabled | kApicBaseExtended);
  }
}

uint32_t localApicId() {
  auto id = readApicRegister(ApicRegister::kLocalApicId);
  return X2ApicMode ? id : (id >> 24);
}

uint32_t readApicRegister(ApicRegister reg) {
  if (X2ApicMode) {
    return static_cast<uint32_t>(readMsr(x2ApicMsr(reg)));
  }

  return *addPtr(ApicBase, static_cast<unsigned>(reg));
}

void sendIpi(uint8_t vector, uint32_t apicId, ApicDeliveryMode mode) {
  InterruptProtection::Region ipr(Irql::kHigh);
  writeInterruptCommand(apicId, (static_cast<uint32_t>(mode) << 8) | kLevelAssert | vector);
}

void sendSelfIpi(uint8_t vector) {
  writeInterruptCommand(0,
                        (static_cast<uint32_t>(IpiShorthand::kSelf) << 18) | kLevelAssert | vector);
}

void sendIpiToAll(uint8_t vector) {
  InterruptProtection::Region ipr(Irql::kHigh);
  writeInterruptCommand(0,
                        (static_cast<uint32_t>(IpiShorthand::kAll) << 18) | kLevelAssert | vector);
}

void sendNmi() {
  InterruptProtection::Region ipr(Irql::kHigh);
  writeInterruptCommand(0, (static_cast<uint32_t>(IpiShorthand::kAllExcludingSelf) << 18) |
                               (static_cast<uint32_t>(ApicDeliveryMode::kNmi) << 8) | kLevelAssert);
}

// The count is in APIC cycles, a few to a microsecond, and rounded up, so that a deadline has
// passed when the interrupt comes rather than being a fraction of a microsecond ahead, which would
// take another.
//
// A count of zero stops the timer rather than firing it, so the minimum is one cycle, the soonest
// the timer can fire. The maximum is the 32-bit register's; a later deadline fires early and the
// caller rearms for the remainder.
void setApicTimer(uint64_t microseconds) {
  // Over an hour is more than the register holds at any rate a processor has.
  microseconds = std::min(microseconds, uint64_t{UINT32_MAX});
  auto cycles = (microseconds * ApicTimerHertz + 999999) / 1000000;

  cycles = std::max(cycles, uint64_t{1});
  cycles = std::min(cycles, uint64_t{UINT32_MAX});
  writeApicRegister(ApicRegister::kInitialCount, static_cast<uint32_t>(cycles));
}

// Stops the timer when there is nothing to wait for. An initial count of zero stops it; it is not a
// deadline of zero.
void stopApicTimer() { writeApicRegister(ApicRegister::kInitialCount, 0); }

void writeApicRegister(ApicRegister reg, uint32_t value) {
  if (X2ApicMode) {
    writeMsr(x2ApicMsr(reg), value);
    return;
  }

  *addPtr(ApicBase, static_cast<unsigned>(reg)) = value;
}

namespace {
// A redirection entry: in its low half the vector, the line's polarity and trigger, the mask, and
// for a remapped one the last bit of the index its high half holds the rest of, beside the bit that
// says it is remapped. Otherwise the high half is the destination's APIC ID, in the top byte.
constexpr uint32_t kActiveLow = 1u << 13;
constexpr unsigned kTriggerShift = 15;
constexpr uint32_t kMasked = 1u << 16;
constexpr unsigned kIndexLastShift = 11;
constexpr uint32_t kRemapped = 1u << 16;
constexpr unsigned kIndexShift = 17;

// One of an I/O APIC's registers, reached by writing its number and then using the data window, so
// the lock is held.
uint32_t readIoApic(const IoApic &ioApic, uint32_t number) {
  *(ioApic.address) = number;
  return *(ioApic.address + 4);
}

void writeIoApic(const IoApic &ioApic, uint32_t number, uint32_t value) {
  *(ioApic.address) = number;
  *(ioApic.address + 4) = value;
}

constexpr uint32_t redirectionLow(unsigned input) { return 0x10 + input * 2; }
constexpr uint32_t redirectionHigh(unsigned input) { return 0x11 + input * 2; }

// The I/O APIC a line is an input of, and which.
struct IoApicInput {
  const IoApic &ioApic;
  unsigned input;
};

IoApicInput ioApicInput(int irq) {
  // Sorted from the highest first line to the lowest.
  for (const auto &ioApic : IoApics) {
    if (static_cast<int>(ioApic.irqBase) <= irq) {
      return {ioApic, static_cast<unsigned>(irq) - static_cast<unsigned>(ioApic.irqBase)};
    }
  }

  throw InvalidOperationException();
}

// Writes the entry of a masked line, which `flags`, the bits of its low half besides the vector,
// may unmask. The remapper is asked outside the lock, whose level is above its own.
void route(const IoApicInput &at, unsigned line, uint32_t flags) {
  auto vector = static_cast<uint8_t>(kIrq0Vector + line);
  uint32_t low = vector | (static_cast<uint32_t>(ApicDeliveryMode::kFixed) << 8) | flags;

  // The boot processor, whose APIC ID is zero.
  uint32_t high = 0;
  if (at.ioApic.remapper) {
    auto index = at.ioApic.remapper->route(line, vector, (flags & (1u << kTriggerShift)) != 0);
    low |= ((index >> 15) & 1) << kIndexLastShift;
    high = ((index & 0x7fff) << kIndexShift) | kRemapped;
  }

  Spinlock::Region lock(IoApicLock);
  writeIoApic(at.ioApic, redirectionHigh(at.input), high);
  writeIoApic(at.ioApic, redirectionLow(at.input), low);
}
} // namespace

void writeIoApicIrq(int irq, bool activeHigh, IrqTriggerMode mode) {
  auto at = ioApicInput(irq);
  {
    Spinlock::Region lock(IoApicLock);
    writeIoApic(at.ioApic, redirectionLow(at.input),
                readIoApic(at.ioApic, redirectionLow(at.input)) | kMasked);
  }

  route(at, static_cast<unsigned>(irq),
        (activeHigh ? 0 : kActiveLow) | (static_cast<uint32_t>(mode) << kTriggerShift));
  DbgPrintf("Programming IRQ %d, active %d, trigger %d", irq, static_cast<int>(activeHigh),
            static_cast<int>(mode));
}

// Masks or unmasks one line, leaving its vector, destination and trigger mode unchanged.
//
// Read-modify-write under the same lock writeIoApicIrq takes, since the index register write and
// data window access must not be interleaved with another processor's.
void maskIoApicIrq(int irq, bool masked) {
  auto at = ioApicInput(irq);
  Spinlock::Region lock(IoApicLock);
  auto value = readIoApic(at.ioApic, redirectionLow(at.input));
  writeIoApic(at.ioApic, redirectionLow(at.input), masked ? (value | kMasked) : (value & ~kMasked));
}

// Every wired line's redirection entry, for restoring after a suspend: power removal resets the
// I/O APICs to every line masked, and the entries are the only record of which lines user space
// has unmasked and how each was configured. Indexed by line, so no allocation is needed while the
// other processors are stopped.
static uint64_t SavedRedirections[kWiredLineCount];
static bool SavedRedirectionValid[kWiredLineCount];

// The number of redirection entries an I/O APIC has, from its version register's maximum entry
// field (the count minus one).
static unsigned redirectionCount(const IoApic &ioApic) {
  return ((readIoApic(ioApic, 1) >> 16) & 0xff) + 1;
}

void remapIoApic(uint8_t id, IoApicRemapper &remapper) {
  for (auto &ioApic : IoApics) {
    if (ioApic.id != id) {
      continue;
    }

    unsigned count = 0;
    {
      Spinlock::Region lock(IoApicLock);
      count = redirectionCount(ioApic);
    }

    ioApic.remapper = &remapper;
    for (unsigned input = 0; input < count; ++input) {
      uint32_t low = 0;
      {
        Spinlock::Region lock(IoApicLock);
        low = readIoApic(ioApic, redirectionLow(input));
        writeIoApic(ioApic, redirectionLow(input), low | kMasked);
      }

      // Only the lines this kernel set up, which name the vector it gives each. The unit refuses
      // the format the others are in.
      auto line = static_cast<unsigned>(ioApic.irqBase) + input;
      if ((line < kWiredLineCount) && ((low & 0xff) == kIrq0Vector + line)) {
        route({ioApic, input}, line, low & (kActiveLow | (1u << kTriggerShift) | kMasked));
      }
    }
  }
}

void saveIoApics() {
  Spinlock::Region lock(IoApicLock);

  for (unsigned line = 0; line < kWiredLineCount; ++line) {
    SavedRedirectionValid[line] = false;
  }

  for (const auto &ioApic : IoApics) {
    auto count = redirectionCount(ioApic);
    for (unsigned entry = 0; entry < count; ++entry) {
      auto line = ioApic.irqBase + entry;
      if (line >= kWiredLineCount) {
        break;
      }

      uint64_t low = readIoApic(ioApic, redirectionLow(entry));
      uint64_t high = readIoApic(ioApic, redirectionHigh(entry));
      SavedRedirections[line] = (high << 32) | low;
      SavedRedirectionValid[line] = true;
    }
  }
}

void restoreIoApics() {
  Spinlock::Region lock(IoApicLock);

  for (const auto &ioApic : IoApics) {
    auto count = redirectionCount(ioApic);
    for (unsigned entry = 0; entry < count; ++entry) {
      auto line = ioApic.irqBase + entry;
      if ((line >= kWiredLineCount) || !SavedRedirectionValid[line]) {
        continue;
      }

      // The destination first, then the low half, whose mask bit may enable the line.
      writeIoApic(ioApic, redirectionHigh(entry),
                  static_cast<uint32_t>(SavedRedirections[line] >> 32));
      writeIoApic(ioApic, redirectionLow(entry), static_cast<uint32_t>(SavedRedirections[line]));
    }
  }
}

void maskIoApicsExcept(const uint32_t *keep, size_t count) {
  Spinlock::Region lock(IoApicLock);

  for (const auto &ioApic : IoApics) {
    auto entries = redirectionCount(ioApic);
    for (unsigned entry = 0; entry < entries; ++entry) {
      auto line = ioApic.irqBase + entry;
      if ((line >= kWiredLineCount) || !SavedRedirectionValid[line] ||
          (std::find(keep, keep + count, line) != keep + count)) {
        continue;
      }

      writeIoApic(ioApic, redirectionLow(entry),
                  static_cast<uint32_t>(SavedRedirections[line]) | kMasked);
    }
  }
}

// The current redirection entry, for the self test, which has no other way to check the mask.
uint32_t readIoApicIrq(int irq) {
  auto at = ioApicInput(irq);
  Spinlock::Region lock(IoApicLock);
  return readIoApic(at.ioApic, redirectionLow(at.input));
}
} // namespace desktop::kernel
