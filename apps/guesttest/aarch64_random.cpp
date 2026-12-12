/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Random guests on aarch64
 *   Desktop Test Suite
 **********************************************************/
#include "guesttest.h"

#if defined(__aarch64__)
#include <algorithm>
#include <atomic>
#include <base/log.h>
#include <base/system/guest.h>
#include <base/system/handle.h>
#include <base/system/pageset.h>
#include <base/system/vmar.h>
#include <chrono>
#include <initializer_list>
#include <random>
#include <stdint.h>
#include <string.h>
#include <thread>
#include <vector>

// aarch64's guests of random code, as random.cpp has x86_64's: started from random registers, run
// by a monitor that answers at random, while another thread interrupts them and changes their
// memory. What is tested is that the kernel goes on, and that each call is answered with something
// its contract allows. See fuzzing.md#guests.
namespace desktop::guest_test {
namespace {
constexpr size_t kPage = 0x1000;
constexpr size_t kMemory = 64 * kPage;
constexpr uint64_t kTables = 0x1000;
constexpr uint64_t kStack = 0xa000;
constexpr uint64_t kCode = 0x10000;
constexpr size_t kCodeSize = 0x4000;
constexpr uint64_t kRedistributors = 0x080a0000;
constexpr uint32_t kProcessors = 2;

using Random = std::mt19937_64;

uint64_t mix(uint64_t seed, uint64_t index) {
  auto value = seed + 0x9e3779b97f4a7c15ull * (index + 1);
  value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
  value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
  return value ^ (value >> 31);
}

template <typename T, size_t Size> T pick(const T (&from)[Size], Random &random) {
  return from[random() % Size];
}

uint64_t value(Random &random) {
  switch (random() % 6) {
  case 0:
    return 0;
  case 1:
    return uint64_t{1} << (random() % 64);
  case 2:
    return random() % 256;
  case 3:
    return ~uint64_t{0} >> (random() % 64);
  case 4:
    return static_cast<uint32_t>(random());
  default:
    return random();
  }
}

// A system register's encoding, as op0, op1, CRn, CRm and op2 from bit 14 down: those the kernel
// keeps or traps, and any other.
uint32_t systemRegister(Random &random) {
  auto encode = [](unsigned op0, unsigned op1, unsigned crn, unsigned crm, unsigned op2) {
    return (op0 << 14) | (op1 << 11) | (crn << 7) | (crm << 3) | op2;
  };
  static const uint32_t kKnown[] = {
      encode(3, 0, 12, 11, 5), encode(3, 0, 12, 11, 6),
      encode(3, 0, 12, 11, 7), // SGIs
      encode(3, 0, 12, 12, 0), encode(3, 0, 12, 12, 1),
      encode(3, 0, 12, 12, 4), // IAR1, EOIR1, CTLR
      encode(3, 0, 12, 12, 7), encode(3, 0, 4, 6, 0),
      encode(3, 0, 12, 11, 1), // IGRPEN1, PMR, DIR
      encode(3, 0, 12, 12, 3), encode(3, 0, 12, 9, 0),
      encode(3, 0, 12, 8, 0), // BPR1, AP1R0, IAR0
      encode(3, 3, 14, 3, 0),  encode(3, 3, 14, 3, 1),
      encode(3, 3, 14, 3, 2), // CNTV
      encode(3, 3, 14, 2, 0),  encode(3, 3, 14, 2, 1),
      encode(3, 3, 14, 2, 2), // CNTP
      encode(3, 3, 14, 0, 2),  encode(3, 3, 14, 0, 1),
      encode(3, 0, 14, 1, 0), // counters, CNTKCTL
      encode(3, 3, 9, 12, 0),  encode(3, 3, 9, 13, 0),
      encode(3, 0, 9, 14, 1), // PMU
      encode(2, 0, 0, 2, 2),   encode(2, 0, 1, 0, 4),
      encode(2, 0, 0, 0, 4), // MDSCR, OSLAR, BVR
      encode(2, 0, 0, 0, 5),   encode(2, 0, 0, 0, 6),
      encode(2, 3, 0, 4, 0), // BCR, WVR, DBGDTR
      encode(3, 0, 1, 0, 0),   encode(3, 0, 1, 0, 1),
      encode(3, 0, 2, 0, 2), // SCTLR, ACTLR, TCR
      encode(3, 0, 12, 0, 0),  encode(3, 0, 2, 0, 0),
      encode(3, 0, 10, 2, 0), // VBAR, TTBR0, MAIR
      encode(3, 0, 0, 4, 0),   encode(3, 0, 0, 6, 1),
      encode(3, 0, 5, 3, 0), // ID, ERRIDR
      encode(3, 0, 15, 0, 0),  encode(3, 3, 15, 2, 0),
      encode(3, 0, 13, 0, 1), // own, CONTEXTIDR
      encode(3, 3, 4, 2, 1),   encode(3, 0, 4, 2, 2),
      encode(3, 3, 13, 2, 0), // DAIF, EL, AMU
  };
  switch (random() % 4) {
  case 0:
    return static_cast<uint32_t>(random() % 0x10000) | 0x8000;
  default:
    return pick(kKnown, random);
  }
}

class Writer {
public:
  Writer(uint32_t *code, Random &random) : code_(code), random_(random) {}

  void fill() {
    while (at_ < kCodeSize / 4 - 16) {
      instruction();
    }
    // A branch back to the start.
    put(0x14000000 | (static_cast<uint32_t>(-static_cast<int32_t>(at_)) & 0x3ffffff));
  }

private:
  void put(uint32_t instruction) { code_[at_++] = instruction; }
  unsigned reg() { return static_cast<unsigned>(random_() % 31); }

  // Loads a register with a value in up to four moves.
  void load(unsigned target, uint64_t value) {
    put(0xd2800000 | (static_cast<uint32_t>(value & 0xffff) << 5) | target);
    for (unsigned part = 1; part < 4; ++part) {
      auto bits = static_cast<uint32_t>((value >> (part * 16)) & 0xffff);
      if (bits) {
        put(0xf2800000 | (part << 21) | (bits << 5) | target);
      }
    }
  }

  uint64_t address() {
    switch (random_() % 8) {
    case 0:
      return random_() & ((uint64_t{1} << 40) - 1);
    case 1:
      return kTables + random_() % 0x2000;
    case 2:
      return kRedistributors + random_() % 0x40000;
    case 3:
      return 0x10000000 + random_() % kPage;
    default:
      return random_() % (kMemory + 4 * kPage);
    }
  }

  void instruction();

  uint32_t *code_;
  Random &random_;
  size_t at_ = 0;
};

void Writer::instruction() {
  auto low = static_cast<uint32_t>(random_());
  switch (random_() % 20) {
  case 0:
  case 1:
  case 2: {
    // A system register read or written, with a value to write.
    auto name = systemRegister(random_);
    auto target = reg();
    load(target, value(random_));
    put(0xd5100000 | ((random_() % 2) << 21) | (name << 5) | target);
    break;
  }
  case 3:
    // wfi, wfe, sev, sevl, yield, nop, isb, dsb, dmb, clrex, eret.
    put(pick({0xd503207fu, 0xd503205fu, 0xd503209fu, 0xd50320bfu, 0xd503203fu, 0xd503201fu,
              0xd5033fdfu, 0xd5033f9fu, 0xd5033fbfu, 0xd503305fu, 0xd69f03e0u},
             random_));
    break;
  case 4:
    // hvc, smc, svc, brk, hlt, udf.
    put(pick({0xd4000002u, 0xd4000003u, 0xd4000001u, 0xd4200000u, 0xd4400000u, 0x00000000u},
             random_) |
        ((random_() % 2) ? (low & 0xffff) << 5 : 0));
    break;
  case 5:
    // An immediate to PSTATE: DAIF, SPSel, PAN, UAO, SSBS, DIT.
    put(0xd500401f | (pick({3u, 3u, 0u, 0u, 0u, 3u}, random_) << 16) | ((low & 0xf) << 8) |
        (pick({6u, 7u, 5u, 4u, 3u, 1u}, random_) << 5));
    break;
  case 6:
  case 7: {
    // Cache, translation and TLB maintenance, at an address.
    auto target = reg();
    load(target, address());
    put(0xd5080000 | ((low & 0x7fff) << 5) | target);
    break;
  }
  case 8:
  case 9:
  case 10:
  case 11: {
    // A load or store of each size, at an address.
    auto base = reg();
    load(base, address());
    auto size = random_() % 4;
    auto opc = random_() % 4;
    put(0x39000000 | static_cast<uint32_t>(size << 30) | static_cast<uint32_t>(opc << 22) |
        (base << 5) | reg());
    break;
  }
  case 12: {
    // A pair, an exclusive or an acquire at an address.
    auto base = reg();
    load(base, address() & ~uint64_t{15});
    put(pick({0xa9000000u, 0xa9400000u, 0xc85f7c00u, 0xc8007c00u, 0xc8dffc00u, 0x2d000000u},
             random_) |
        (base << 5) | reg() | ((random_() % 2) ? reg() << 10 : 0));
    break;
  }
  case 13:
    // A register loaded with something.
    load(reg(), value(random_));
    break;
  case 14:
    // A branch somewhere in the code.
    put(0x14000000 |
        ((static_cast<uint32_t>(random_() % (kCodeSize / 4)) - static_cast<uint32_t>(at_)) &
         0x3ffffff));
    break;
  default:
    put(static_cast<uint32_t>(random_()));
    break;
  }
}

class Guest {
public:
  Guest(uint64_t seed, uint64_t steps) : seed_(seed), steps_(steps), random_(seed) {}
  ~Guest();

  int run();

private:
  bool create();
  void fill();
  void processor(uint32_t number);
  void disturb();
  bool map(uint64_t address, size_t size, MemoryPermissions protection);

  static VcpuSystemState startingState(Random &random);
  static void perturb(VcpuSystemState &state, Random &random);

  void expect(const char *what, SystemCallError error,
              std::initializer_list<SystemCallError> allowed) {
    if (std::find(allowed.begin(), allowed.end(), error) == allowed.end()) {
      base::logError("Guests: seed %llu: %s returned %d.", static_cast<unsigned long long>(seed_),
                     what, static_cast<int>(error));
      ++failures_;
    }
  }

  const uint64_t seed_;
  const uint64_t steps_;
  Random random_;
  GuestHandle guest_;
  VmarHandle memory_;
  VmarHandle window_;
  PagesetHandle pages_;
  uintptr_t mapped_ = 0;
  std::atomic<uint64_t> vcpus_[kProcessors] = {};
  std::atomic<uint32_t> running_{0};
  std::atomic<int> failures_{0};
};

Guest::~Guest() {
  for (auto &vcpu : vcpus_) {
    (void)base::handleClose(VcpuHandle(vcpu.load()));
  }
  (void)base::handleClose(window_);
  (void)base::handleClose(pages_);
  (void)base::handleClose(memory_);
  (void)base::handleClose(guest_);
}

bool Guest::map(uint64_t address, size_t size, MemoryPermissions protection) {
  VmarMapRequest request = {};
  request.vmar = memory_;
  request.requestedStart = address;
  request.size = size;
  request.protection = request.maximumProtection = protection;
  request.cache = MemoryCache::kWriteBack;
  request.pageset = pages_;
  request.pagesetOffset = address;
  uintptr_t start;
  auto error = base::vmarMap(&request, &start);
  expect("vmarMap", error, {SystemCallError::kSuccess});
  return error == SystemCallError::kSuccess;
}

bool Guest::create() {
  auto error = createGuest(guest_, memory_);
  expect("guestCreate", error, {SystemCallError::kSuccess});
  if (error != SystemCallError::kSuccess) {
    return false;
  }
  expect("pagesetCreate", base::pagesetCreate(kMemory, 0, &pages_), {SystemCallError::kSuccess});
  expect("pagesetAlloc", base::pagesetAlloc(pages_, 0, kMemory), {SystemCallError::kSuccess});
  expect("vmarReserve", base::vmarReserve(kCurrentAddressSpace, kMemory, 0, &mapped_, &window_),
         {SystemCallError::kSuccess});

  VmarMapRequest request = {};
  request.vmar = window_;
  request.requestedStart = mapped_;
  request.size = kMemory;
  request.protection = request.maximumProtection = MemoryPermissions::kReadWrite;
  request.cache = MemoryCache::kWriteBack;
  request.pageset = pages_;
  expect("vmarMap", base::vmarMap(&request, &mapped_), {SystemCallError::kSuccess});
  return !failures_ && map(0, kMemory, MemoryPermissions::kReadWriteExecute);
}

// Translation tables for the first gigabyte, in 2 MiB blocks of normal memory or a device's, and
// random code.
void Guest::fill() {
  auto *words = reinterpret_cast<uint64_t *>(mapped_);
  auto at = [words](uint64_t address) -> uint64_t & { return words[address / 8]; };
  at(kTables) = (kTables + 0x1000) | 3;
  for (uint64_t i = 0; i < 512; ++i) {
    at(kTables + 0x1000 + i * 8) =
        (i << 21) | 0x401 | ((i == 0) ? 0x300 : ((random_() % 2) ? 0x4 : 0x300));
  }
  Writer(reinterpret_cast<uint32_t *>(mapped_ + kCode), random_).fill();
}

VcpuSystemState Guest::startingState(Random &random) {
  VcpuSystemState state = {};
  state.sctlr = 0x30d00800 | ((random() % 4) ? 0x1005 : 0);
  state.tcr = 25 | (1 << 8) | (1 << 10) | (3 << 12) | (1 << 23) | (uint64_t{1} << 32);
  state.mair = 0x04ff;
  state.ttbr0 = kTables;
  state.vbar = kCode + (random() % (kCodeSize / 0x800)) * 0x800;
  state.cpacr = (random() % 4) ? (3 << 20) : 0;
  state.spEl0 = state.spEl1 = kStack;
  state.redistributors = (random() % 4) ? kRedistributors : 0;
  state.timerControl = random() % 4;
  state.timerCompare = random() % 100000;
  return state;
}

void Guest::perturb(VcpuSystemState &state, Random &random) {
  auto *words = reinterpret_cast<uint64_t *>(&state);
  for (auto count = 1 + random() % 3; count; --count) {
    auto &word = words[random() % (sizeof(state) / sizeof(uint64_t))];
    word = (random() % 2) ? word ^ (uint64_t{1} << (random() % 64)) : value(random);
  }
}

void Guest::processor(uint32_t number) {
  Random random(mix(seed_, 1 + number));
  VcpuHandle vcpu;
  auto error = base::vcpuCreate(guest_, number, &vcpu);
  expect("vcpuCreate", error, {SystemCallError::kSuccess});
  if (error != SystemCallError::kSuccess) {
    return;
  }
  vcpus_[number] = static_cast<uint64_t>(vcpu);

  auto write = [&](VcpuStateKind kind, const auto &state) {
    expect("vcpuWriteState", base::vcpuWriteState(vcpu, kind, &state, sizeof(state)),
           {SystemCallError::kSuccess, SystemCallError::kInvalid, SystemCallError::kBusy});
  };
  auto start = [&] {
    auto state = startingState(random);
    if (random() % 4 == 0) {
      perturb(state, random);
    }
    write(VcpuStateKind::kSystem, state);

    VcpuGeneralState general = {};
    for (auto &x : general.x) {
      x = value(random);
    }
    general.pc = kCode + (random() % (kCodeSize / 4)) * 4;
    general.pstate = (random() % 4) ? pick({0x3c5u, 0x3c4u, 0x0u, 0x5u, 0x3c0u}, random) : random();
    write(VcpuStateKind::kGeneral, general);
  };
  start();

  VcpuExit exit = {};
  for (uint64_t step = 0; step < steps_; ++step) {
    auto changes = exit.changes;
    error = base::vcpuRun(vcpu, &exit);
    expect("vcpuRun", error,
           {SystemCallError::kSuccess, SystemCallError::kBusy,
            changes ? SystemCallError::kInvalid : SystemCallError::kSuccess});
    if (error != SystemCallError::kSuccess) {
      exit.changes = 0;
      continue;
    }

    auto sensible = !exit.changes && (exit.target < 32);
    switch (exit.reason) {
    case VcpuExitReason::kMemoryAccess:
      sensible &= !exit.size || (exit.size == 1) || (exit.size == 2) || (exit.size == 4) ||
                  (exit.size == 8);
      break;
    case VcpuExitReason::kReadRegister:
    case VcpuExitReason::kWriteRegister:
      sensible &= (exit.address < 0x10000) && (exit.address >> 14 >= 2) &&
                  (exit.nextInstruction == exit.registers.pc + 4);
      break;
    case VcpuExitReason::kHypervisorCall:
    case VcpuExitReason::kKicked:
      break;
    default:
      sensible = false;
      break;
    }
    if (!sensible) {
      base::logError("Guests: seed %llu: an exit for %u makes no sense.",
                     static_cast<unsigned long long>(seed_), static_cast<unsigned>(exit.reason));
      ++failures_;
    }

    if (random() % 32 == 0) {
      start();
      exit.changes = 0;
      continue;
    }
    if (random() % 32 == 0) {
      VcpuSystemState state;
      error = base::vcpuReadState(vcpu, VcpuStateKind::kSystem, &state, sizeof(state));
      expect("vcpuReadState", error, {SystemCallError::kSuccess, SystemCallError::kBusy});
      if (error == SystemCallError::kSuccess) {
        perturb(state, random);
        write(VcpuStateKind::kSystem, state);
      }
    }
    if (random() % 32 == 0) {
      VcpuVectorState state;
      auto *words = reinterpret_cast<uint32_t *>(&state);
      for (size_t i = 0; i < sizeof(state) / sizeof(uint32_t); ++i) {
        words[i] = static_cast<uint32_t>(random());
      }
      write(VcpuStateKind::kVector, state);
    }

    exit.changes = kVcpuRegisters;
    exit.registers.x[exit.target % 31] = value(random);
    exit.registers.x[0] = (random() % 2) ? exit.registers.x[0] : value(random);
    if (exit.nextInstruction && (random() % 8)) {
      exit.registers.pc = exit.nextInstruction;
    } else if (exit.reason != VcpuExitReason::kKicked) {
      exit.registers.pc = kCode + (random() % (kCodeSize / 4)) * 4;
    }
    if (random() % 8 == 0) {
      exit.changes = (random() % 2 ? kVcpuRegisters : 0) | kVcpuException |
                     (random() % 2 ? kVcpuExceptionCode : 0);
      exit.exception = static_cast<uint8_t>(random() % 70);
      exit.exceptionCode = static_cast<uint32_t>(value(random));
      exit.address = value(random);
    }
  }
}

// Until every processor is done: wakes them, interrupts them, reads what they hold, and takes their
// memory away and puts it back.
void Guest::disturb() {
  Random random(mix(seed_, 0));
  auto protections = {MemoryPermissions::kRead, MemoryPermissions::kReadWrite,
                      MemoryPermissions::kReadWriteExecute};
  while (running_) {
    auto vcpu = VcpuHandle(vcpus_[random() % kProcessors].load());
    if (static_cast<uint64_t>(vcpu)) {
      switch (random() % 4) {
      case 0:
        expect(
            "vcpuInterrupt",
            base::vcpuInterrupt(vcpu, 32 + random() % 988, static_cast<uint32_t>(random() % 256)),
            {SystemCallError::kSuccess});
        break;
      case 1: {
        VcpuGeneralState state;
        expect("vcpuReadState",
               base::vcpuReadState(vcpu, VcpuStateKind::kGeneral, &state, sizeof(state)),
               {SystemCallError::kSuccess, SystemCallError::kBusy});
        break;
      }
      case 2: {
        auto address = (random() % (kMemory / kPage)) * kPage;
        expect("vmarFree", base::vmarFree(memory_, address, kPage), {SystemCallError::kSuccess});
        std::this_thread::yield();
        (void)map(address, kPage, protections.begin()[random() % protections.size()]);
        break;
      }
      default:
        break;
      }
      expect("vcpuKick", base::vcpuKick(vcpu), {SystemCallError::kSuccess});
    }
    std::this_thread::sleep_for(std::chrono::microseconds(random() % 200));
  }
}

int Guest::run() {
  if (!create()) {
    return failures_;
  }
  fill();

  std::vector<std::thread> threads;
  running_ = kProcessors;
  for (uint32_t number = 0; number < kProcessors; ++number) {
    threads.emplace_back([this, number] {
      processor(number);
      --running_;
    });
  }
  disturb();
  for (auto &thread : threads) {
    thread.join();
  }
  return failures_;
}
} // namespace

int runRandomGuests(uint64_t seed, uint64_t guests, uint64_t steps) {
  auto failures = 0;
  for (uint64_t guest = 0; guest < guests; ++guest) {
    base::logInfo("Guests: random guest, seed %llu.",
                  static_cast<unsigned long long>(seed + guest));
    failures += Guest(seed + guest, steps).run();
  }
  return failures;
}
} // namespace desktop::guest_test
#endif
