/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Random guests
 *   Desktop Test Suite
 **********************************************************/
#include "guesttest.h"

#if defined(__x86_64__)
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

// Guests of random code, starting from random registers, run by a monitor that answers at random,
// while another thread interrupts them and changes their memory. What is tested is that the kernel
// goes on, and that each call is answered with something its contract allows. See
// fuzzing.md#guests.
namespace desktop::guest_test {
namespace {
constexpr size_t kPage = 0x1000;
constexpr size_t kMemory = 64 * kPage;
constexpr uint64_t kTables = 0x1000;
constexpr uint64_t kSegments = 0x4000;
constexpr uint64_t kInterrupts = 0x5000;
constexpr uint64_t kStack = 0xa000;
constexpr uint64_t kCode = 0x10000;
constexpr size_t kCodeSize = 0x4000;
constexpr uint32_t kProcessors = 2;

// What keeps a guest away from bugs of QEMU's (11.1.4):
//
// - No breakpoint. One that is met while an exception is delivered ends QEMU.
// - No code in the page tables. QEMU waits for itself if reading an instruction marks the page the
//   instruction is in as accessed.
// - Always cr4.PAE. The host keeps the guest's cr0 after an exit with long mode enabled and both
//   paging and PAE off, since QEMU restores cr0 before cr4 (do_vmexit).
// - A task segment that is present and not busy. QEMU ends if a guest takes an interrupt through
//   any other.
// - Nothing in the upper half of rcx. QEMU looks in the wrong place for whether the guest may use a
//   model-specific register (cpu_svm_check_intercept_param), and lets it use the host's.
// - No x87 instruction that stores more than eight bytes (fnstenv, fnsave and fstp's ten). Where
//   the first part of one crosses into another page, QEMU writes the rest to the host's memory that
//   follows the first page, whoever's that is (access_ptr).
//
// Code drawn byte by byte can still come to any of them, but seldom.
const bool kEmulated = isEmulated();
constexpr uint64_t kBreakpointsOff = 0x400;
constexpr uint64_t kPae = 0x20;
constexpr VcpuSegment kTask = {0, 0x89, 0xffff, 0};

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

// A value that means something to a register: an edge, a bit, a vector, or anything.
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

uint32_t modelRegister(Random &random) {
  static constexpr uint32_t kKnown[] = {
      0x10,       0x1b,       0x174,      0x175,      0x176,      0x277,      0x6e0,
      0x808,      0x80b,      0x80f,      0x830,      0x832,      0x838,      0x839,
      0x83e,      0x83f,      0xc0000080, 0xc0000081, 0xc0000082, 0xc0000083, 0xc0000084,
      0xc0000100, 0xc0000101, 0xc0000102, 0xc0000103, 0xc0010114, 0xc0010117};
  switch (random() % 8) {
  case 0:
    return static_cast<uint32_t>(random());
  case 1:
  case 2:
    return 0x800 + static_cast<uint32_t>(random() % 0x40);
  default:
    return pick(kKnown, random);
  }
}

// Writes instructions one after another.
class Writer {
public:
  Writer(uint8_t *code, Random &random) : code_(code), random_(random) {}

  void fill() {
    while (at_ < kCodeSize - 64) {
      instruction();
    }
    if (kEmulated) {
      removeLongStores();
    }
    // Back to the start from the end.
    bytes({0xe9});
    number(static_cast<uint32_t>(-static_cast<int32_t>(at_ + 4)), 4);
  }

private:
  void bytes(std::initializer_list<uint8_t> values) {
    for (auto byte : values) {
      code_[at_++] = byte;
    }
  }
  void number(uint64_t value, size_t size) {
    memcpy(code_ + at_, &value, size);
    at_ += size;
  }
  void set(uint8_t opcode, uint64_t value) {
    bytes({opcode});
    number(value, 4);
  }

  // Every byte that could begin one of x87's long stores, since a jump can land in the middle of an
  // instruction. After 0f 01 it is the end of another's opcode.
  void removeLongStores() {
    for (size_t i = 0; i < at_; ++i) {
      auto begins = (code_[i] == 0xd9) || (code_[i] == 0xdb) || (code_[i] == 0xdd);
      auto ends = (i >= 2) && (code_[i - 2] == 0x0f) && (code_[i - 1] == 0x01);
      if (begins && !ends) {
        code_[i] = 0x90;
      }
    }
  }

  // An address that is mostly memory, and else a device, a page table or nothing at all.
  uint32_t address() {
    switch (random_() % 8) {
    case 0:
      return static_cast<uint32_t>(random_());
    case 1:
      return static_cast<uint32_t>(kTables + random_() % 0x8000);
    case 2:
      return 0xfee00000 + static_cast<uint32_t>(random_() % kPage);
    default:
      return static_cast<uint32_t>(random_() % (kMemory + 4 * kPage));
    }
  }

  void instruction();

  uint8_t *code_;
  Random &random_;
  size_t at_ = 0;
};

void Writer::instruction() {
  auto low = static_cast<uint8_t>(random_());
  switch (random_() % 24) {
  case 0:
  case 1:
  case 2:
    // A model-specific register.
    set(0xb9, modelRegister(random_));
    set(0xb8, value(random_));
    set(0xba, (random_() % 2) ? 0 : value(random_));
    bytes({0x0f, static_cast<uint8_t>((random_() % 4) ? 0x30 : 0x32)});
    break;
  case 3:
    bytes({0xfb, 0xf4});
    break;
  case 4: {
    static constexpr uint8_t kOne[] = {0xf4, 0xfa, 0xfb, 0x90, 0xcc, 0xf1, 0xce, 0x9c, 0x9d,
                                       0x6c, 0x6e, 0xec, 0xed, 0xee, 0xef, 0xc3, 0xcf, 0x58};
    bytes({pick(kOne, random_)});
    break;
  }
  case 5:
    bytes({0xcd, low});
    break;
  case 6: {
    // Ports, alone and repeated.
    static constexpr uint8_t kPorts[] = {0xe4, 0xe5, 0xe6, 0xe7};
    bytes({pick(kPorts, random_), low});
    break;
  }
  case 7:
    bytes({0xf3, static_cast<uint8_t>(0x6c + low % 4)});
    break;
  case 8: {
    // cpuid, rdtsc, rdpmc, wbinvd, invd, ud2, clts, sysenter, sysexit, syscall, sysret, rsm.
    static constexpr uint8_t kTwo[] = {0xa2, 0x31, 0x33, 0x09, 0x08, 0x0b,
                                       0x06, 0x34, 0x35, 0x05, 0x07, 0xaa};
    bytes({0x0f, pick(kTwo, random_)});
    break;
  }
  case 9:
  case 10:
    // Everything named by a third byte: SVM's own, xsetbv, monitor and mwait, swapgs and rdtscp.
    bytes({0x0f, 0x01, static_cast<uint8_t>(0xc0 | low)});
    break;
  case 11:
    set(0xb8, value(random_));
    bytes({0x0f, 0x22, static_cast<uint8_t>(0xc0 | (low & (kEmulated ? 0x18 : 0x38)))});
    break;
  case 12:
    bytes({0x0f, static_cast<uint8_t>((low & 1) ? 0x20 : 0x21),
           static_cast<uint8_t>(0xc0 | (low & 0x38))});
    break;
  case 13:
    set(0xb8, value(random_));
    bytes({0x0f, 0x23, static_cast<uint8_t>(0xc0 | (low & (kEmulated ? 0x18 : 0x38)))});
    break;
  case 14:
    // Descriptor tables, the machine status word and invlpg.
    bytes({0x0f, 0x01, static_cast<uint8_t>(0x04 | (low & 0x38)), 0x25});
    number(address(), 4);
    break;
  case 15:
  case 16:
    bytes({0x8b, 0x04, 0x25});
    number(address(), 4);
    break;
  case 17:
  case 18:
    bytes({0x89, 0x04, 0x25});
    number(address(), 4);
    break;
  case 19:
    // The flags, with single steps, alignment checks and the privilege of ports among them.
    bytes({0x68});
    number(random_() & 0x3f7fd5, 4);
    bytes({0x9d});
    break;
  case 20:
    // A segment register, and a jump either way.
    bytes({0x66, 0xb8, static_cast<uint8_t>(low & 0x18), 0, 0x8e,
           static_cast<uint8_t>(0xc0 | (low & 0x38)), 0xeb, static_cast<uint8_t>(random_())});
    break;
  case 21:
  case 22: {
    // KVM's calls, mostly the one there is, by either processor's instruction.
    set(0xb8, (random_() % 8) ? 10 : value(random_));
    set(0xbb, value(random_));
    set(0xb9, (random_() % 2) ? random_() % 4 : value(random_));
    set(0xba, (random_() % 2) ? 0 : value(random_));
    set(0xbe, (random_() % 4) ? low : value(random_));
    bytes({0x0f, 0x01, static_cast<uint8_t>((random_() % 2) ? 0xd9 : 0xc1)});
    break;
  }
  default:
    for (auto count = 1 + random_() % 8; count; --count) {
      bytes({static_cast<uint8_t>(random_())});
    }
    break;
  }
}

class Guest {
public:
  Guest(uint64_t seed, uint64_t steps)
      : seed_(seed), steps_(steps), random_(seed), monitorInterrupts_(random_() % 3 == 0) {}
  ~Guest();

  // How many answers were wrong.
  int run();

private:
  bool create();
  void fill();
  void processor(uint32_t number);
  void disturb();
  bool map(uint64_t address, size_t size, MemoryPermissions protection);

  static VcpuSystemState startingState(Random &random);
  void perturb(VcpuSystemState &state, Random &random);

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

  // Whether this program keeps the guest's interrupt controllers.
  const bool monitorInterrupts_;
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
  if (kEmulated && (address < kCode) && (protection == MemoryPermissions::kReadWriteExecute)) {
    protection = MemoryPermissions::kReadWrite;
  }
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
  auto error = createGuest(guest_, memory_, monitorInterrupts_ ? kGuestMonitorInterrupts : 0);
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
  return !failures_ && map(0, kCode, MemoryPermissions::kReadWriteExecute) &&
         map(kCode, kMemory - kCode, MemoryPermissions::kReadWriteExecute);
}

// Tables for 64-bit mode, segments, a gate for every vector, and the code.
void Guest::fill() {
  auto *bytes = reinterpret_cast<uint8_t *>(mapped_);
  auto *words = reinterpret_cast<uint64_t *>(mapped_);
  auto at = [words](uint64_t address) -> uint64_t & { return words[address / 8]; };

  at(kTables) = (kTables + 0x1000) | 7;
  at(kTables + 0x1000) = (kTables + 0x2000) | 7;
  for (uint64_t i = 0; i < 512; ++i) {
    at(kTables + 0x2000 + i * 8) = (i << 21) | 0x87;
  }
  at(kSegments + 8) = 0x00af9b000000ffff;
  at(kSegments + 16) = 0x00cf93000000ffff;
  at(kSegments + 24) = 0x00affb000000ffff;

  Writer(bytes + kCode, random_).fill();
  for (uint64_t vector = 0; vector < 256; ++vector) {
    auto handler = kCode + random_() % kCodeSize;
    auto type = (random_() % 4) ? 0xee : 0x8e + random_() % 2;
    at(kInterrupts + vector * 16) = (handler & 0xffff) | (uint64_t{8} << 16) |
                                    (static_cast<uint64_t>(type) << 40) | ((handler >> 16) << 48);
    at(kInterrupts + vector * 16 + 8) = 0;
  }
}

// 64-bit mode mostly, or protected mode without paging, or real mode.
VcpuSystemState Guest::startingState(Random &random) {
  VcpuSystemState state = {};
  state.tr = kTask;
  state.ldtr = {0, 0x82, 0xffff, 0};
  state.gdtr = {0, 0, 31, kSegments};
  state.idtr = {0, 0, 0xfff, kInterrupts};
  state.cr0 = 0x80010033;
  state.cr3 = kTables;
  state.cr4 = 0x40620;
  state.efer = 0xd01;
  state.xcr0 = 7;
  state.pat = 0x0007040600070406;
  state.dr6 = 0xffff0ff0;
  state.dr7 = kBreakpointsOff;
  state.cs = {8, 0xa9b, 0xffffffff, 0};
  state.ds = state.es = state.fs = state.gs = state.ss = {16, 0xc93, 0xffffffff, 0};

  auto mode = random() % 8;
  if (mode == 0) {
    state.cr0 = 0x10;
    state.cr4 = kEmulated ? kPae : 0;
    state.efer = 0;
    state.cs = {kCode >> 4, 0x9b, 0xffff, kCode};
    state.ds = state.es = state.fs = state.gs = state.ss = {0, 0x93, 0xffff, 0};
  } else if (mode == 1) {
    state.cr0 = 0x33;
    state.cr4 = kEmulated ? kPae : 0;
    state.efer = 0;
    state.cs.attributes = 0xc9b;
  }
  return state;
}

void Guest::perturb(VcpuSystemState &state, Random &random) {
  auto *words = reinterpret_cast<uint64_t *>(&state);
  for (auto count = 1 + random() % 3; count; --count) {
    auto &word = words[random() % (sizeof(state) / sizeof(uint64_t))];
    word = (random() % 2) ? word ^ (uint64_t{1} << (random() % 64)) : value(random);
  }
  if (kEmulated) {
    state.dr7 = kBreakpointsOff;
    state.cr4 |= kPae;
    state.tr = kTask;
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
    auto *registers = reinterpret_cast<uint64_t *>(&general);
    for (size_t i = 0; i < sizeof(general) / sizeof(uint64_t); ++i) {
      registers[i] = value(random);
    }
    auto based = state.cs.base == kCode;
    if (kEmulated) {
      general.rcx = static_cast<uint32_t>(general.rcx);
    }
    general.rip = (based ? 0 : kCode) + random() % kCodeSize;
    general.rsp = kStack - 0x800 * number;
    general.rflags = (random() % 4) ? 0x202 : random();
    write(VcpuStateKind::kGeneral, general);
  };
  start();

  // Records anywhere past the code, and the calls on or off.
  auto share = [&] {
    auto record = [&](uint64_t alignment) {
      constexpr uint64_t kFrom = kCode + kCodeSize;
      return (random() % 4)
                 ? mapped_ + kFrom + (random() % (kMemory - kFrom)) / alignment * alignment
                 : 0;
    };
    write(VcpuStateKind::kParavirtual,
          VcpuParavirtualState{record(64), record(4), static_cast<uint32_t>(random() % 2), 0});
  };
  share();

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
    if (exit.changes ||
        ((exit.reason > VcpuExitReason::kInvalidState) &&
         (!monitorInterrupts_ || (exit.reason != VcpuExitReason::kInterruptWindow))) ||
        (exit.instructionLength > sizeof(exit.instruction)) ||
        ((exit.reason == VcpuExitReason::kPortAccess) && (exit.size != 1) && (exit.size != 2) &&
         (exit.size != 4))) {
      base::logError("Guests: seed %llu: an exit for %u makes no sense.",
                     static_cast<unsigned long long>(seed_), static_cast<unsigned>(exit.reason));
      ++failures_;
    }

    if ((exit.reason == VcpuExitReason::kShutdown) ||
        (exit.reason == VcpuExitReason::kInvalidState) || (random() % 32 == 0)) {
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
      share();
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
    exit.registers.rax = value(random);
    if (exit.reason == VcpuExitReason::kProcessorIdentity) {
      exit.registers.rbx = value(random);
      exit.registers.rcx = kEmulated ? static_cast<uint32_t>(value(random)) : value(random);
      exit.registers.rdx = value(random);
    }
    if (exit.nextInstruction && (random() % 8)) {
      exit.registers.rip = exit.nextInstruction;
    } else if (exit.reason != VcpuExitReason::kKicked) {
      exit.registers.rip = kCode + random() % kCodeSize;
    }
    if (random() % 8 == 0) {
      exit.changes = (random() % 2 ? kVcpuRegisters : 0) | kVcpuException |
                     (random() % 2 ? kVcpuExceptionCode : 0);
      exit.exception = static_cast<uint8_t>(random() % 40);
      exit.exceptionCode = static_cast<uint32_t>(value(random));
    }
    if (monitorInterrupts_ && (random() % 2)) {
      // Those it would take, mostly.
      auto low = static_cast<uint32_t>(random());
      auto taken = (random() % 16) ? exit.accepts : ~0u;
      auto kinds = kVcpuInterruptWindow | kVcpuNonMaskableWindow | kVcpuTaskPriority |
                   ((taken & kVcpuAcceptsInterrupt) ? kVcpuInterrupt : 0) |
                   ((taken & kVcpuAcceptsNonMaskable) ? kVcpuNonMaskable : 0);
      exit.changes |= low & kinds;
      exit.interrupt = static_cast<uint8_t>(random());
      exit.windowPriority = random() % 17;
      exit.taskPriority = random() % 17;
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
        expect("vcpuInterrupt", base::vcpuInterrupt(vcpu, 16 + random() % 240, 0),
               {monitorInterrupts_ ? SystemCallError::kInvalid : SystemCallError::kSuccess});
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
