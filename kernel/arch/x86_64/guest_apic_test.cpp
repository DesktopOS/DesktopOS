/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guest local APIC test
 *   Desktop Kernel Core Component
 **********************************************************/
// <arch/guest_apic.h> on the build machine: what a guest is promised of its interrupt controller
// and timer, then every register written at random, with what must hold whatever it writes.
#include <arch/guest_apic.h>

#include <cstdio>
#include <cstring>
#include <memory>
#include <random>

namespace desktop::kernel {
namespace {

int failures = 0;

void check(const char *what, bool passed) {
  if (!passed) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

// Two thousand host cycles a microsecond, so two for each of the timer's.
constexpr uint64_t kCycles = 2000;
constexpr uint64_t kCyclesPerMillisecond = 1000 * kCycles;
constexpr uint32_t kTimerMasked = 1u << 16;
constexpr uint32_t kTimerPeriodic = 1u << 17;
constexpr uint32_t kTimerDeadline = 2u << 17;

using Write = GuestApic::Write;

uint64_t read(GuestApic &apic, uint32_t reg, uint64_t now = 0) {
  uint64_t value = 0;
  check("a register reads", apic.read(reg, now, value));
  return value;
}

void turnOn(GuestApic &apic) { apic.write(GuestApic::kSpurious, 0x1ff, 0); }

void priorities() {
  GuestApic apic(3, kCyclesPerMillisecond);
  check("the ID is the processor's number", read(apic, GuestApic::kId) == 3);
  check("the logical ID is the cluster and bit", read(apic, GuestApic::kLogicalDestination) == 8);

  apic.raise(0x50);
  check("off, it drops interrupts", apic.waiting() < 0);

  turnOn(apic);
  apic.raise(0x50);
  apic.raise(0x61);
  check("the highest is first", apic.deliverable() == 0x61);
  apic.accept(0x61);
  check("a lower class waits for the end of the one in service", apic.waiting() < 0);
  check("the priority is that of the one in service",
        read(apic, GuestApic::kProcessorPriority) == 0x60);
  apic.raise(0x6f);
  check("so does its own class", apic.waiting() < 0);
  apic.raise(0x71);
  check("a higher class does not", apic.deliverable() == 0x71);
  apic.accept(0x71);

  apic.write(GuestApic::kEndOfInterrupt, 0, 0);
  apic.write(GuestApic::kEndOfInterrupt, 0, 0);
  check("the end of both leaves the next", apic.deliverable() == 0x6f);

  apic.write(GuestApic::kTaskPriority, 0x6f, 0);
  check("the task priority holds its class back", apic.deliverable() < 0);
  check("but it is still waiting", apic.waiting() == 0x6f);
  apic.setTaskClass(6);
  check("cr8 with the class it has keeps the rest", read(apic, GuestApic::kTaskPriority) == 0x6f);
  apic.setTaskClass(5);
  check("lowering it lets the interrupt through", apic.deliverable() == 0x6f);

  check("an end of interrupt must be zero",
        apic.write(GuestApic::kEndOfInterrupt, 1, 0) == Write::kRefused);
  check("the ID cannot be written", apic.write(GuestApic::kId, 0, 0) == Write::kRefused);
  uint64_t value;
  check("there is no register 0x2f", !apic.read(0x2f, 0, value));
}

// When the guest may end an interrupt in memory, where the controller hears of it later.
void laterEnds() {
  GuestApic apic(0, kCyclesPerMillisecond);
  turnOn(apic);
  check("there is nothing to end", !apic.endCanWait());
  apic.raise(0x50);
  check("one raised is not in service", !apic.endCanWait());
  apic.accept(0x50);
  check("the end of the only one can wait", apic.endCanWait());
  apic.raise(0x40);
  check("not with another raised", !apic.endCanWait());
  apic.raise(0x61);
  apic.accept(0x61);
  apic.end();
  check("an end is of the highest", read(apic, 0x12) == 1u << 16);
  apic.end();
  apic.accept(0x40);
  apic.raise(0x71);
  apic.accept(0x71);
  check("nor with two in service", !apic.endCanWait());
}

// What save copies out: VcpuInterruptState's fields, which the build machine has only of its own
// architecture.
struct State {
  uint32_t taskPriority;
  uint32_t spurious;
  uint32_t errorStatus;
  uint32_t errors;
  uint32_t lvt[6];
  uint32_t initialCount;
  uint32_t divide;
  uint32_t request[8];
  uint32_t service[8];
  uint64_t command;
  uint64_t timerExpiry;
  uint64_t deadline;
};

// What a processor that delivers interrupts itself is given, and what it leaves.
void lending() {
  std::atomic<uint32_t> posted[8] = {};
  alignas(16) uint8_t page[4096] = {};
  auto on = [&page](uint32_t reg) -> uint32_t & { return GuestApic::registerOn(page, reg); };
  GuestApic apic(18, kCyclesPerMillisecond, posted);
  turnOn(apic);
  check("there is nothing to lend", !apic.lend(page));
  check("the page has the registers that do not change",
        (on(GuestApic::kId) == read(apic, GuestApic::kId)) &&
            (on(GuestApic::kVersion) == read(apic, GuestApic::kVersion)) &&
            (on(GuestApic::kLogicalDestination) == read(apic, GuestApic::kLogicalDestination)));

  apic.write(GuestApic::kTaskPriority, 0x35, 0);
  apic.raise(0x82);
  apic.accept(0x82);
  apic.raise(0x41);
  apic.raise(0x91);
  check("what is raised is posted", posted[4] == 1u << 17);
  check("the highest of each are told", apic.lend(page) == 0x8291);
  check("what is posted is taken", !posted[2] && !posted[4] && (apic.waiting() < 0));
  check("the registers are at their places", (on(0x08) == 0x35) && (on(0x14) == 1u << 2) &&
                                                 (on(0x22) == 1u << 1) && (on(0x24) == 1u << 17));

  // It takes 0x91, ends both, and lowers the task priority, while another 0x41 and a 0x50 are
  // raised.
  on(0x24) = on(0x14) = 0;
  on(0x08) = 0x10;
  apic.raise(0x41);
  apic.raise(0x50);
  apic.takeBack(page);
  check("the task priority is as it left it", read(apic, GuestApic::kTaskPriority) == 0x10);
  check("what it ended is ended", read(apic, GuestApic::kProcessorPriority) == 0x10);
  check("what was raised meanwhile is kept", apic.deliverable() == 0x50);
  apic.accept(0x50);
  apic.end();
  check("what it did not take is kept, once", apic.deliverable() == 0x41);
  apic.accept(0x41);
  check("the page keeps nothing", (apic.waiting() < 0) && !on(0x22));
}

void commands() {
  GuestApic apic(0x12, kCyclesPerMillisecond);
  turnOn(apic);

  // Fixed, vector 0x40, to the processor with ID 0x12.
  auto command = (uint64_t{0x12} << 32) | 0x40;
  check("a fixed interrupt is to be sent",
        apic.write(GuestApic::kInterruptCommand, command, 0) == Write::kSend);
  check("it names the processor", apic.named(GuestApic::destinationOf(command)));
  check("and no other", !apic.named(GuestApic::destinationOf(command + (uint64_t{1} << 32))));
  check("a broadcast names it", apic.named({GuestApic::Destination::Kind::kOne, 0xffffffff, 0}));
  check("its cluster and bit name it",
        apic.named({GuestApic::Destination::Kind::kOne, 0x1000c, true}));
  check("another bit does not", !apic.named({GuestApic::Destination::Kind::kOne, 0x10008, true}));
  check("nor another cluster", !apic.named({GuestApic::Destination::Kind::kOne, 0x4, true}));

  check("starting a processor is the monitor's",
        apic.write(GuestApic::kInterruptCommand, (uint64_t{1} << 32) | 0x608, 0) ==
            Write::kCommand);
  check("reserved bits are refused",
        apic.write(GuestApic::kInterruptCommand, 1u << 13, 0) == Write::kRefused);

  // An exception's vector is an error, which interrupts if its entry has been given a vector.
  apic.write(GuestApic::kLvtError, 0x33, 0);
  check("an exception's vector is not sent",
        apic.write(GuestApic::kInterruptCommand, 0x0f, 0) == Write::kDone);
  check("it raises the error interrupt", apic.deliverable() == 0x33);
  check("the error is not shown before a write", read(apic, GuestApic::kErrorStatus) == 0);
  apic.write(GuestApic::kErrorStatus, 0, 0);
  check("and is after one", read(apic, GuestApic::kErrorStatus) == 0x20);

  apic.write(GuestApic::kSelfInterrupt, 0x44, 0);
  check("a self interrupt is raised at once", apic.deliverable() == 0x44);
}

void oneShot() {
  GuestApic apic(0, kCyclesPerMillisecond);
  turnOn(apic);
  apic.write(GuestApic::kLvtTimer, 0x40, 0);

  // A divisor of 16 is 3, so 100 counts are 1600 of the timer's cycles and 3200 of the host's.
  apic.write(GuestApic::kDivide, 3, 0);
  apic.write(GuestApic::kInitialCount, 100, 1000);
  check("it expires after its count", apic.expiry() == 4200);
  check("it counts down", read(apic, GuestApic::kCurrentCount, 1000) == 100);
  check("in step with the divisor", read(apic, GuestApic::kCurrentCount, 2600) == 50);
  apic.update(4199);
  check("not before", apic.waiting() < 0);
  apic.update(4200);
  check("it interrupts", apic.deliverable() == 0x40);
  check("once", apic.expiry() == GuestApic::kNever);
  check("its count stays at zero", read(apic, GuestApic::kCurrentCount, 5000) == 0);

  apic.write(GuestApic::kInitialCount, 100, 5000);
  apic.write(GuestApic::kInitialCount, 0, 5000);
  check("a count of zero stops it", apic.expiry() == GuestApic::kNever);
}

void periodic() {
  GuestApic apic(0, kCyclesPerMillisecond);
  turnOn(apic);
  apic.write(GuestApic::kDivide, 0xb, 0);
  apic.write(GuestApic::kLvtTimer, 0x40 | kTimerPeriodic, 0);

  // One millisecond at a divisor of one.
  constexpr uint64_t kPeriod = 1000 * kCycles;
  apic.write(GuestApic::kInitialCount, 1000000, 0);
  check("its first expiry is a period away", apic.expiry() == kPeriod);
  apic.update(kPeriod + 5);
  check("it interrupts", apic.deliverable() == 0x40);
  check("the next is a period from the last", apic.expiry() == 2 * kPeriod);
  apic.update(10 * kPeriod + 5);
  check("those missed are skipped", apic.expiry() == 11 * kPeriod);

  apic.write(GuestApic::kLvtTimer, 0x40 | kTimerPeriodic | kTimerMasked, 0);
  check("masked, nobody has to look", apic.expiry() == GuestApic::kNever);

  // A guest cannot ask for more interrupts than the host would want.
  apic.write(GuestApic::kLvtTimer, 0x40 | kTimerPeriodic, 0);
  apic.write(GuestApic::kInitialCount, 1, 0);
  check("a short period is lengthened", apic.expiry() == GuestApic::kLeastPeriod * kCycles);
}

// A host whose clock is not a whole number of cycles a microsecond, and the longest count there is
// on the fastest.
void hostRates() {
  GuestApic apic(0, 2096061);
  turnOn(apic);
  apic.write(GuestApic::kLvtTimer, 0x40, 0);
  apic.write(GuestApic::kDivide, 0xb, 0);
  apic.write(GuestApic::kInitialCount, 1000000000, 0);
  check("a second is the host's rate", apic.expiry() == 2096061000);
  check("and half of it half the count",
        read(apic, GuestApic::kCurrentCount, 1048030500) == 500000000);

  GuestApic fast(0, 32000000);
  turnOn(fast);
  fast.write(GuestApic::kLvtTimer, 0x40, 0);
  fast.write(GuestApic::kDivide, 0xa, 0);
  fast.write(GuestApic::kInitialCount, 0xffffffff, 0);
  check("the longest count fits", fast.expiry() == uint64_t{0xffffffff} * 128 * 32);
  check("and reads back", read(fast, GuestApic::kCurrentCount, 0) == 0xffffffff);
}

void deadline() {
  GuestApic apic(0, kCyclesPerMillisecond);
  turnOn(apic);
  apic.setDeadline(5000, 1000, 100);
  check("outside its mode a deadline does nothing", !apic.deadline());

  // The guest's counter reads 900 above the host's.
  apic.write(GuestApic::kLvtTimer, 0x40 | kTimerDeadline, 0);
  apic.setDeadline(5000, 1000, 100);
  check("a deadline is in the guest's count", apic.expiry() == 4100);
  check("and reads back", apic.deadline() == 5000);
  apic.countChanged(3000, 100);
  check("it stays at its reading when the count moves", apic.expiry() == 2100);
  apic.update(2100);
  check("it interrupts", apic.deliverable() == 0x40);
  check("and is then zero", !apic.deadline());

  apic.accept(0x40);
  apic.write(GuestApic::kEndOfInterrupt, 0, 0);
  apic.setDeadline(5, 1000, 100);
  apic.update(100);
  check("one in the past interrupts at once", apic.deliverable() == 0x40);

  apic.setDeadline(5000, 1000, 100);
  apic.write(GuestApic::kLvtTimer, 0x40, 0);
  check("leaving the mode drops it", apic.expiry() == GuestApic::kNever);
  check("the reserved mode is refused",
        apic.write(GuestApic::kLvtTimer, 0x40 | (3u << 17), 0) == Write::kRefused);
}

// Registers written at random, biased toward those that exist, with interrupts raised and taken
// between and the clock moving by anything from nothing to years.
void anything(uint64_t seed) {
  std::mt19937_64 random(seed);
  auto apic =
      std::make_unique<GuestApic>(static_cast<uint32_t>(random() % 64), kCyclesPerMillisecond);
  alignas(16) uint8_t page[4096] = {};
  turnOn(*apic);

  uint64_t now = random() >> 8;
  for (unsigned step = 0; step < 200000; ++step) {
    now += random() >> (24 + random() % 40);

    auto value = random() >> (random() % 64);
    if (random() % 2) {
      value &= 0x3ffff;
    }
    auto reg = static_cast<uint32_t>(random() % ((random() % 8) ? 0x40 : 0x100));
    switch (random() % 8) {
    case 0:
    case 1:
    case 2:
      apic->write(reg, value, now);
      break;
    case 3:
      apic->setDeadline(now + (value >> 1), now, now);
      break;
    case 4:
      apic->raise(static_cast<uint8_t>(16 + random() % 240));
      break;
    case 5:
      apic->setTaskClass(random() % 16);
      break;
    case 6:
      apic->countChanged(value, now);
      break;
    case 7: {
      uint64_t read;
      apic->read(reg, now, read);
      break;
    }
    }
    if (random() % 64 == 0) {
      turnOn(*apic);
    }

    // Lent and taken back unused, nothing of it changes.
    if (random() % 8 == 0) {
      State before = {};
      State lent = {};
      State after = {};
      apic->save(before, 0);
      auto status = apic->lend(page);
      apic->save(lent, 0);
      apic->takeBack(page);
      apic->save(after, 0);
      check("what is raised is lent",
            (memcmp(before.request, lent.request, 32) != 0) == ((status & 0xff) != 0));
      check("lending changes nothing", !memcmp(&before, &after, sizeof(before)));
    }

    apic->update(now);
    check("an expired timer is dealt with",
          (apic->expiry() == GuestApic::kNever) || (apic->expiry() > now));

    uint64_t count = 0;
    uint64_t initial = 0;
    apic->read(GuestApic::kCurrentCount, now, count);
    apic->read(GuestApic::kInitialCount, now, initial);
    check("the count is never above where it starts", count <= initial);

    auto vector = apic->deliverable();
    check("what is deliverable is waiting", (vector < 0) || (vector == apic->waiting()));
    if (vector >= 0) {
      check("an exception's vector is never delivered", vector >= 16);
      uint64_t priority = 0;
      apic->read(GuestApic::kProcessorPriority, now, priority);
      check("it is above the processor's priority",
            (vector >> 4) > static_cast<int>(priority >> 4));
      apic->accept(static_cast<uint8_t>(vector));
      check("taken, it is not delivered again", apic->waiting() != vector);
      if (random() % 4) {
        apic->write(GuestApic::kEndOfInterrupt, 0, now);
      }
    }
    if (failures) {
      std::printf("with seed %llu, at step %u\n", static_cast<unsigned long long>(seed), step);
      return;
    }
  }
}
} // namespace
} // namespace desktop::kernel

int main() {
  using namespace desktop::kernel;
  priorities();
  laterEnds();
  lending();
  commands();
  oneShot();
  periodic();
  hostRates();
  deadline();
  for (uint64_t seed = 1; (seed <= 16) && !failures; ++seed) {
    anything(seed);
  }
  return failures ? 1 : 0;
}
