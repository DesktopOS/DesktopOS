/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guest test
 *   Desktop Test Suite
 **********************************************************/
#pragma once
#include <atomic>
#include <base/log.h>
#include <base/system/guest.h>
#include <base/system/handle.h>
#include <base/system/pageset.h>
#include <base/system/vmar.h>
#include <chrono>
#include <stdint.h>
#include <thread>

namespace desktop::guest_test {

// How many checks have failed, which is GuestTest's exit code.
inline std::atomic<int> failures = 0;

inline bool check(const char *what, bool passed) {
  if (!passed) {
    base::logError("Guests: %s.", what);
    ++failures;
  }
  return passed;
}

inline bool expect(const char *what, SystemCallError error,
                   SystemCallError wanted = SystemCallError::kSuccess) {
  if (error != wanted) {
    base::logError("Guests: %s returned %d, not %d.", what, static_cast<int>(error),
                   static_cast<int>(wanted));
    ++failures;
  }
  return error == wanted;
}

// Waits for a guest or another thread, for no longer than any of them should take: one that failed
// never gets there.
template <typename Condition> bool waitFor(const char *what, Condition reached) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!reached()) {
    if (std::chrono::steady_clock::now() > deadline) {
      return check(what, false);
    }
    std::this_thread::yield();
  }
  return true;
}

// Has VmManager create a guest that this process pays for (services/vms.md#other-monitors).
// `options` are guestCreate's, and so is the error, or that of reaching the service.
SystemCallError createGuest(GuestHandle &guest, VmarHandle &memory, uint32_t options = 0);

// Moves the count a processor that is not running keeps time by, and puts it back. `system` is its
// state. The Processor is the architecture's.
template <typename Processor> void testCountOffset(Processor &processor, VcpuSystemState &system) {
  constexpr uint64_t kAhead = uint64_t{1} << 50;
#if defined(__x86_64__)
  constexpr auto kCount = &VcpuSystemState::timeStampCounter;
#elif defined(__aarch64__)
  constexpr auto kCount = &VcpuSystemState::counter;
#endif
  auto moved = system;
  moved.countOffset += kAhead;
  VcpuSystemState now = {};
  expect("moving the count", processor.write(VcpuStateKind::kSystem, moved));
  expect("reading the moved count", processor.read(VcpuStateKind::kSystem, now));
  check("the count's offset is not the one written", now.countOffset == moved.countOffset);
  auto ahead = now.*kCount - system.*kCount;
  check("the count did not move", (ahead >= kAhead) && (ahead < kAhead + kAhead / 2));
  expect("moving the count back", processor.write(VcpuStateKind::kSystem, system));
}

// Memory the kernel can map in pages of 2 MB, with single pages of them emptied, taken away and
// made read-only: the guest loses those and nothing beside them. `code` adds up the first byte of
// each page from kLargeFirst to kLargeEnd, leaving a one in each, and stops for `done` before each
// pass. The Machine and Processor are the architecture's.
constexpr uint64_t kLargeFirst = 4 << 20;
constexpr uint64_t kLargeEnd = 8 << 20;

template <typename Machine, typename Processor>
void checkLargePages(const uint8_t *code, VcpuExitReason done) {
  constexpr uint64_t kPage = 0x1000;
  constexpr uint64_t kPages = (kLargeEnd - kLargeFirst) / kPage;
  constexpr uint64_t kTaken = kLargeFirst + 700 * kPage;
  Machine machine(kLargeEnd);
  Processor processor(machine, 0, code);
  if (failures || !processor.runTo("the start", done)) {
    return;
  }
  auto &exit = processor.exit;
  auto &count = machine.results().count;

  // What the pages held before, added up, and that each now holds a one.
  auto pass = [&](const char *what, uint64_t wanted) {
    processor.finish();
    if (!processor.runTo(what, done)) {
      return false;
    }
    auto held = true;
    for (auto page = kLargeFirst; page < kLargeEnd; page += kPage) {
      held = held && (machine.bytes[page] == 1);
    }
    return check(what, (count == wanted) && held);
  };
  if (!pass("new memory is not zeroes", 0) || !pass("the guest lost a page", kPages)) {
    return;
  }

  // Emptied, from this side of it.
  auto emptied = kLargeFirst + 5 * kPage;
  expect("pagesetDiscard", base::pagesetDiscard(machine.pages, emptied, kPage));
  check("an emptied page is not zeroes", !machine.bytes[emptied]);
  if (!pass("another page than the one emptied was lost", kPages - 1)) {
    return;
  }

  // A whole 2 MB emptied is new memory again.
  expect("pagesetDiscard", base::pagesetDiscard(machine.pages, kLargeFirst, 2 << 20));
  if (!pass("other memory than the 2 MB emptied was lost", kPages / 2) ||
      !pass("the guest lost a page", kPages)) {
    return;
  }

  // Taken out of the guest, and put back with what it held.
  expect("vmarFree", base::vmarFree(machine.memory, kTaken, kPage));
  processor.finish();
  if (!processor.runTo("a read of a page taken away", VcpuExitReason::kMemoryAccess) ||
      !check("the page is not the one taken away", exit.address == kTaken)) {
    return;
  }
  expect("mapping a page",
         machine.map(kTaken, kPage, MemoryPermissions::kReadWriteExecute, kTaken));
  if (!processor.runTo("the page back", done)) {
    return;
  }
  check("the page taken away lost what it held", count == kPages);

  // Read-only, and writable again.
  expect("vmarProtect", base::vmarProtect(machine.memory, kTaken, kPage, MemoryPermissions::kRead));
  processor.finish();
  if (!processor.runTo("a write to a read-only page", VcpuExitReason::kMemoryAccess) ||
      !check("the write is not to the read-only page",
             (exit.address == kTaken) && (exit.error == SystemCallError::kAccessDenied))) {
    return;
  }
  expect("vmarProtect",
         base::vmarProtect(machine.memory, kTaken, kPage, MemoryPermissions::kReadWriteExecute));
  if (processor.runTo("the page writable", done)) {
    check("the read-only page lost what it held", count == kPages);
  }
}

#if defined(__x86_64__)
// Whether QEMU emulates this processor. It has bugs that a guest can set off, which end QEMU or
// leave it hung (kernel/guests.md#testing).
bool isEmulated();
#endif

// Runs `guests` guests of random code, from seed `seed` on, each of their processors until it has
// returned to the monitor `steps` times. Returns how many answers were wrong (random.cpp, and
// aarch64_random.cpp on aarch64).
int runRandomGuests(uint64_t seed, uint64_t guests, uint64_t steps);
} // namespace desktop::guest_test
