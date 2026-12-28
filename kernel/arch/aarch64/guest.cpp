/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Running a guest processor
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/hyp.h>
#include <arch/interrupt_controller.h>
#include <arch/time.h>
#include <cstring>
#include <kernel/guest.h>
#include <kernel/guest_blocks.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/spinlock.h>
#include <kernel/user_tables.h>

// A guest processor on aarch64, which EL2 runs (hyp.S): its registers, the GIC's virtual CPU
// interface and the redistributor it is given, and its virtual timer. See kernel/guests.md#aarch64.
namespace desktop::kernel {
namespace {

// ESR_EL2.EC, why the guest stopped.
enum ExceptionClass : uint64_t {
  kUnknown = 0x00,
  kWait = 0x01,
  kPointerAuthentication = 0x09,
  kHypervisorCall = 0x16,
  kSecureCall = 0x17,
  kSystemRegister = 0x18,
  kInstructionAbort = 0x20,
  kDataAbort = 0x24,
};

// HCR_EL2 while a guest runs: stage 2 on; set/way maintenance upgraded and trapped; physical
// interrupts and system errors to EL2, the virtual ones to the guest; its TLB maintenance broadcast
// to the inner shareable domain, as are its barriers; and wfi, smc, ACTLR_EL1, the implementation's
// own registers, LORegions and the error records trapped. HypDescription::hcr adds the register
// width and pointer authentication.
constexpr uint64_t kHcr = (1 << 0) | (1 << 1) | (1 << 3) | (1 << 4) | (1 << 5) | (1 << 9) |
                          (1 << 10) | (1 << 13) | (uint64_t{1} << 19) | (uint64_t{1} << 20) |
                          (uint64_t{1} << 21) | (uint64_t{1} << 22) | (uint64_t{1} << 35) |
                          (uint64_t{1} << 36);

// MDCR_EL2: the performance monitors, the debug registers, the OS lock and the debug ROM are the
// monitor's, so their accesses exit.
constexpr uint64_t kMdcrTraps = (1 << 5) | (1 << 6) | (1 << 9) | (1 << 10) | (1 << 11);

// CPTR_EL2: trace and the activity monitors trapped as well.
constexpr uint64_t kCptrTraps = (1 << 20) | (uint64_t{1} << 30);

// CNTHCTL_EL2: the guest reads the physical counter, but its physical timer is trapped.
constexpr uint64_t kCounterAccess = 1 << 0;
constexpr uint64_t kTimerAccess = 1 << 1;

// PSTATE, as SPSR_ELx holds it.
constexpr uint64_t kModeMask = 0x1f;
constexpr uint64_t kModeEl0t = 0x0;
constexpr uint64_t kModeEl1t = 0x4;
constexpr uint64_t kModeEl1h = 0x5;
constexpr uint64_t kPstateMasked = 0x3c0; // DAIF
constexpr uint64_t kPstatePan = 1 << 22;
constexpr uint64_t kPstateWritable =
    0xf0000000 | (1 << 24) | (1 << 23) | kPstatePan | (1 << 12) | kPstateMasked | 0xf;

// SCTLR_EL1 as after a reset, its reserved-as-one bits, and SPAN, clear for an exception to set
// PAN.
constexpr uint64_t kSctlrReset = 0x30d00800;
constexpr uint64_t kSctlrSpan = 1 << 23;

// CNTV_CTL_EL0.
constexpr uint64_t kTimerEnable = 1 << 0;
constexpr uint64_t kTimerMask = 1 << 1;

// The GIC. The virtual timer's private interrupt, and the maintenance interrupt the host takes
// while a guest runs.
constexpr unsigned kTimerInterrupt = 27;
constexpr unsigned kMaintenanceInterrupt = 25;
constexpr unsigned kMostInterrupts = 1020;
constexpr unsigned kPrivateInterrupts = 32;

// ICH_LR<n>_EL2.
constexpr unsigned kListStateShift = 62;
constexpr uint64_t kListPending = 1;
constexpr uint64_t kListActive = 2;
constexpr uint64_t kListGroup1 = uint64_t{1} << 60;
constexpr uint64_t kListEnded = uint64_t{1} << 41;
constexpr unsigned kListPriorityShift = 48;

// ICH_HCR_EL2: the virtual CPU interface on, and a maintenance interrupt when at most one list
// register holds an interrupt.
constexpr uint64_t kInterfaceOn = 1 << 0;
constexpr uint64_t kInterfaceUnderflow = 1 << 1;

// ICH_VMCR_EL2: groups 0 and 1 enabled, and the priority mask.
constexpr uint64_t kMachineGroup0 = 1 << 0;
constexpr uint64_t kMachineGroup1 = 1 << 1;
constexpr unsigned kMachineMaskShift = 24;

// Each processor's redistributor: RD_base, then SGI_base.
constexpr uint64_t kRedistributorBytes = 0x20000;
constexpr uint64_t kSgiBase = 0x10000;

// The system registers the kernel answers for, encoded as VcpuExit::address has them.
constexpr uint32_t encoding(unsigned op0, unsigned op1, unsigned crn, unsigned crm, unsigned op2) {
  return (op0 << 14) | (op1 << 11) | (crn << 7) | (crm << 3) | op2;
}
constexpr uint32_t kSgi1 = encoding(3, 0, 12, 11, 5);
constexpr uint32_t kAlternateSgi1 = encoding(3, 0, 12, 11, 6);
constexpr uint32_t kSgi0 = encoding(3, 0, 12, 11, 7);
constexpr uint32_t kDebugControl = encoding(2, 0, 0, 2, 2); // MDSCR_EL1

// The processor that last ran a guest processor, by an identity no other is given, so that EL2
// invalidates what another left under the same VMID before running this one there.
constexpr unsigned kMostProcessors = 256;
uint64_t LastRan[kMostProcessors];
std::atomic<uint64_t> NextIdentity{1};

// Whether each processor has the virtual timer's interrupt enabled, which only a guest raises.
bool TimerListening[kMostProcessors];

uint64_t counter() {
  uint64_t count;
  asm volatile("isb\n"
               "mrs %0, cntvct_el0"
               : "=r"(count));
  return count;
}

bool guestInterruptIsr(void *) { return true; }

class Processor : public Vcpu {
public:
  Processor(const GuestRef &guest, uint32_t number, physaddr_t page);
  ~Processor() override { freePage(page_); }

  SystemCallError runGuest(VcpuExit &exit) override;
  SystemCallError readState(VcpuStateKind kind, void *state) override;
  SystemCallError writeState(VcpuStateKind kind, const void *state) override;

  void interrupt(uint32_t vector, uint8_t priority) override {
    raise(vector, priority);
    notify();
  }

private:
  bool applyChanges(const VcpuExit &exit);

  // Waits, after wfi, for an interrupt the guest would take. False if it must return first.
  bool waitForInterrupt();

  // With interrupts off, just before the guest runs: fills the list registers, and has the timer
  // interrupt this processor when the guest's would fire.
  void prepare();

  // Deals with the exit that just happened. True if the monitor has to, with `exit` filled in.
  bool handleExit(HypExit kind, VcpuExit &exit);
  bool handleAbort(VcpuExit &exit, bool fetch);
  bool handleSystemRegister(VcpuExit &exit);

  // The guest takes a synchronous exception at EL1.
  void raiseException(uint64_t exceptionClass, uint64_t syndrome, uint64_t address);
  void skipInstruction() { hyp_.pc += 4; }

  uint64_t readRegister(unsigned n) const { return (n == 31) ? 0 : hyp_.x[n]; }
  void writeRegister(unsigned n, uint64_t value) {
    if (n != 31) {
      hyp_.x[n] = value;
    }
  }

  // VcpuInterruptState, which writeInterrupts checks first, changing nothing if it refuses it.
  void readInterrupts(VcpuInterruptState &state);
  bool writeInterrupts(const VcpuInterruptState &state);

  // The interrupt controller.
  void raise(uint32_t id, uint8_t priority);
  void sendSoftwareInterrupt(uint64_t value);
  bool timerFiring(uint64_t now) const;
  bool deliverable(uint64_t now);
  bool redistributor(uint64_t address, uint64_t syndrome);
  uint64_t readRedistributor(uint32_t frame, uint64_t offset, unsigned size);
  void writeRedistributor(uint64_t offset, unsigned size, uint64_t value);
  uint8_t priorityOf(uint32_t id) const {
    return (id < kPrivateInterrupts) ? privatePriorities_[id] : priorities_[id];
  }

  // The guest's virtual count at the host's count `now`.
  uint64_t guestTime(uint64_t now) const { return now - hyp_.counterOffset; }

  const physaddr_t page_;
  HypGuest &hyp_;
  const uint64_t identity_;

  // Whether the guest executed wfi and has had no interrupt since.
  bool halted_ = false;

  // Interrupts raised and not yet in a list register, and the priority each shared one was raised
  // with. Raised from any thread.
  Spinlock pendingLock_{"guest interrupts", Irql::kIpi};
  uint64_t pending_[kMostInterrupts / 64 + 1] = {};
  uint8_t priorities_[kMostInterrupts] = {};
  std::atomic<bool> anyPending_{false};

  // The redistributor's state for the processor's own interrupts.
  uint32_t enabled_ = 0;
  uint32_t groups_ = 0;
  uint32_t configuration_ = 0;
  uint8_t privatePriorities_[kPrivateInterrupts] = {};
  bool asleep_ = true;
  uint64_t redistributors_ = 0;
};

Processor::Processor(const GuestRef &guest, uint32_t number, physaddr_t page)
    : Vcpu(guest, number), page_(page),
      hyp_(*static_cast<HypGuest *>(physicalAddressToVirtual(page))),
      identity_(NextIdentity.fetch_add(1)) {
  const auto &description = hypDescription();
  hyp_.pstate = kModeEl1h | kPstateMasked;
  hyp_.hcr = kHcr | description.hcr;
  hyp_.mdcr = description.mdcr | kMdcrTraps;
  hyp_.cptr = description.cptr | kCptrTraps;
  hyp_.cnthctl = (description.cnthctl & ~(kCounterAccess | kTimerAccess)) | kCounterAccess;
  hyp_.counterOffset = counter();
  hyp_.affinity = (uint64_t{1} << 31) | ((number / 16) << 8) | (number % 16);
  asm volatile("mrs %0, midr_el1" : "=r"(hyp_.identity));
  hyp_.system.sctlr = kSctlrReset;
}

SystemCallError Processor::runGuest(VcpuExit &exit) {
  if (!applyChanges(exit)) {
    return SystemCallError::kInvalid;
  }

  hyp_.vttbr = guestTranslation(guest().memory().tables());
  if (!hyp_.vttbr) {
    return SystemCallError::kNoMemory;
  }

  exit = {};
  for (;;) {
    if (halted_ && !waitForInterrupt()) {
      clearKick();
      exit.reason = VcpuExitReason::kKicked;
      break;
    }

    updateStolenTime();
    asm volatile("msr daifset, #3" ::: "memory");
    if (!enterGuest()) {
      asm volatile("msr daifclr, #3" ::: "memory");
      clearKick();
      exit.reason = VcpuExitReason::kKicked;
      break;
    }

    prepare();
    auto &last = LastRan[currentPcb()->number];
    if (last != identity_) {
      hyp_.flush |= kHypFlushGuest;
      last = identity_;
    }

    auto kind = static_cast<HypExit>(hypCall(HypCall::kRun, page_).x[0]);
    leaveGuest();
    asm volatile("msr daifclr, #3" ::: "memory");

    // A list register the guest has finished with is free, and one asking for a maintenance
    // interrupt when it does stops asking.
    for (unsigned i = 0; i < hypDescription().lists; ++i) {
      if (!(hyp_.interface.lists[i] >> kListStateShift)) {
        hyp_.interface.lists[i] = 0;
      }
    }

    if (handleExit(kind, exit)) {
      break;
    }
  }

  static_assert(sizeof(exit.registers.x) == sizeof(hyp_.x));
  memcpy(exit.registers.x, hyp_.x, sizeof(hyp_.x));
  exit.registers.pc = hyp_.pc;
  exit.registers.pstate = hyp_.pstate;
  return SystemCallError::kSuccess;
}

bool Processor::applyChanges(const VcpuExit &exit) {
  if (exit.changes & kVcpuRegisters) {
    VcpuGeneralState registers = exit.registers;
    if (writeState(VcpuStateKind::kGeneral, &registers) != SystemCallError::kSuccess) {
      return false;
    }
  }

  if (exit.changes & kVcpuException) {
    if (exit.exception >= 64) {
      return false;
    }
    raiseException(exit.exception, (exit.changes & kVcpuExceptionCode) ? exit.exceptionCode : 0,
                   exit.address);
    halted_ = false;
  }
  return true;
}

bool Processor::timerFiring(uint64_t now) const {
  return (hyp_.timerControl & kTimerEnable) && !(hyp_.timerControl & kTimerMask) &&
         (guestTime(now) >= hyp_.timerCompare);
}

bool Processor::deliverable(uint64_t now) {
  auto machine = hyp_.interface.machine;
  auto mask = machine >> kMachineMaskShift;
  auto takes = [&](uint8_t priority, bool group1) {
    return (priority < mask) && (machine & (group1 ? kMachineGroup1 : kMachineGroup0));
  };

  if (timerFiring(now) && (enabled_ & (1u << kTimerInterrupt)) &&
      takes(privatePriorities_[kTimerInterrupt], groups_ & (1u << kTimerInterrupt))) {
    return true;
  }

  for (unsigned i = 0; i < hypDescription().lists; ++i) {
    auto list = hyp_.interface.lists[i];
    if (((list >> kListStateShift) & kListPending) &&
        takes(static_cast<uint8_t>(list >> kListPriorityShift), list & kListGroup1)) {
      return true;
    }
  }

  Spinlock::Region lock(pendingLock_);
  for (unsigned word = 0; word < std::size(pending_); ++word) {
    for (auto bits = pending_[word]; bits; bits &= bits - 1) {
      auto id = word * 64 + static_cast<unsigned>(__builtin_ctzll(bits));
      auto group1 = (id >= kPrivateInterrupts) || (groups_ & (1u << id));
      if (((id >= kPrivateInterrupts) || (enabled_ & (1u << id))) &&
          takes(priorityOf(id), group1)) {
        return true;
      }
    }
  }
  return false;
}

bool Processor::waitForInterrupt() {
  for (;;) {
    auto now = counter();
    if (deliverable(now)) {
      halted_ = false;
      return true;
    }
    if (wanted()) {
      return false;
    }

    int64_t timeout = -1;
    if ((hyp_.timerControl & kTimerEnable) && !(hyp_.timerControl & kTimerMask)) {
      auto remaining = hyp_.timerCompare - guestTime(now);
      if (remaining < (uint64_t{1} << 62)) {
        timeout = static_cast<int64_t>(VirtualCounterRate.microseconds(remaining)) + 1;
      }
    }
    halt(timeout, [this] { return anyPending_.load(); });
  }
}

void Processor::raise(uint32_t id, uint8_t priority) {
  Spinlock::Region lock(pendingLock_);
  if (id >= kPrivateInterrupts) {
    priorities_[id] = priority;
  }
  pending_[id / 64] |= uint64_t{1} << (id % 64);
  anyPending_.store(true);
}

void Processor::prepare() {
  auto now = counter();
  auto lists = hypDescription().lists;
  auto *registers = hyp_.interface.lists;

  // The list register holding an interrupt, or a free one.
  auto find = [&](uint32_t id, unsigned &free) {
    free = lists;
    for (unsigned i = 0; i < lists; ++i) {
      if (!registers[i]) {
        free = std::min(free, i);
      } else if (static_cast<uint32_t>(registers[i]) == id) {
        return i;
      }
    }
    return lists;
  };

  auto place = [&](uint32_t id, uint8_t priority, bool group1, bool level) {
    unsigned free;
    auto i = find(id, free);
    if (i < lists) {
      // An edge while the guest handles the last one is pending again; one already pending is the
      // same interrupt.
      registers[i] |= kListPending << kListStateShift;
      return true;
    }
    if (free == lists) {
      return false;
    }
    registers[free] = (kListPending << kListStateShift) | (group1 ? kListGroup1 : 0) |
                      (uint64_t{priority} << kListPriorityShift) | (level ? kListEnded : 0) | id;
    return true;
  };

  // The timer is a level: in a list register from when its condition holds until the guest has
  // handled it, when the maintenance interrupt the list register asks for brings the guest out to
  // look again.
  auto left = false;
  auto firing = timerFiring(now);
  if (firing && (enabled_ & (1u << kTimerInterrupt))) {
    unsigned free;
    if (find(kTimerInterrupt, free) == lists) {
      left = !place(kTimerInterrupt, privatePriorities_[kTimerInterrupt],
                    groups_ & (1u << kTimerInterrupt), true);
    }
  }

  // The host takes the guest's timer interrupt, which brings the guest out to be given it, only
  // while it is not firing: otherwise every entry would leave at once. What ends it is then the
  // guest's own doing, which leaves through the list register or the redistributor.
  auto &listening = TimerListening[currentPcb()->number];
  if (listening == firing) {
    listening = !firing;
    if (firing) {
      maskInterrupt(kTimerInterrupt);
    } else {
      unmaskInterrupt(kTimerInterrupt);
    }
  }

  if (anyPending_.load()) {
    Spinlock::Region lock(pendingLock_);
    for (unsigned word = 0; word < std::size(pending_); ++word) {
      for (auto bits = pending_[word]; bits; bits &= bits - 1) {
        auto id = word * 64 + static_cast<unsigned>(__builtin_ctzll(bits));
        auto own = id < kPrivateInterrupts;
        if (own && !(enabled_ & (1u << id))) {
          continue;
        }
        if (place(id, priorityOf(id), !own || (groups_ & (1u << id)), false)) {
          pending_[word] &= ~(uint64_t{1} << (id % 64));
        } else {
          left = true;
        }
      }
    }

    auto any = false;
    for (auto word : pending_) {
      any |= word != 0;
    }
    anyPending_.store(any);
  }

  hyp_.interface.control = kInterfaceOn | (left ? kInterfaceUnderflow : 0);
}

bool Processor::handleExit(HypExit kind, VcpuExit &exit) {
  if (kind != HypExit::kSynchronous) {
    // An interrupt is the host's, taken by now, and a system error is not the guest's to see.
    return false;
  }

  auto syndrome = hyp_.syndrome;
  switch (syndrome >> 26) {
  case kWait: {
    skipInstruction();
    halted_ = true;
    return false;
  }

  case kHypervisorCall:
    exit.reason = VcpuExitReason::kHypervisorCall;
    exit.nextInstruction = hyp_.pc;
    return true;

  case kSystemRegister:
    return handleSystemRegister(exit);

  case kInstructionAbort:
    return handleAbort(exit, true);

  case kDataAbort:
    return handleAbort(exit, false);

  case kSecureCall:
  case kPointerAuthentication:
  default:
    // There is no secure world, and pointer authentication is the guest's when the processor has
    // it. What is left is what the guest has no such instruction for.
    raiseException(kUnknown, 0, 0);
    return false;
  }
}

bool Processor::handleAbort(VcpuExit &exit, bool fetch) {
  constexpr uint64_t kValid = 1 << 24;
  constexpr uint64_t kSignExtend = 1 << 21;
  constexpr uint64_t kWide = 1 << 15;
  constexpr uint64_t kPageTable = 1 << 7;
  constexpr uint64_t kWrite = 1 << 6;
  constexpr uint64_t kCacheMaintenance = 1 << 8;

  auto syndrome = hyp_.syndrome;
  auto address = ((hyp_.faultPage >> 4) << 12) | (hyp_.faultAddress & 0xfff);
  auto write = !fetch && (syndrome & kWrite);
  auto pageTable = (syndrome & kPageTable) != 0;

  if (!fetch && !pageTable && redistributors_ && (address >= redistributors_) &&
      (address - redistributors_ < kRedistributorBytes * guest().vcpuLimit()) &&
      redistributor(address, syndrome)) {
    return false;
  }

  // Cleaning or invalidating the caches is nothing to do where the guest's stage 2 stops it: at a
  // device, at a page it has not touched or may only read, such as an invalidation of the system
  // image, which would fault again however the page were mapped. The guest's memory is cacheable
  // at stage 2, and the kernel cleans a page to the point of coherency as it maps it.
  if (syndrome & kCacheMaintenance) {
    skipInstruction();
    return false;
  }

  auto result = guest().memory().fault(reinterpret_cast<void *>(address), write, fetch,
                                       !currentThread()->servicingPager());

  // A wait for a pager also ends when the thread is to end, which is not the guest's to be told.
  if (result.resolved || currentThread()->wantedAtReturn()) {
    return false;
  }

  exit.reason = VcpuExitReason::kMemoryAccess;
  exit.address = address;
  exit.access = (write ? kVcpuAccessWrite : 0) | (fetch ? kVcpuAccessFetch : 0) |
                (pageTable ? kVcpuAccessPageTable : 0);
  exit.error = result.error;
  if (!fetch && !pageTable && (syndrome & kValid)) {
    exit.size = static_cast<uint8_t>(1u << ((syndrome >> 22) & 3));
    exit.target = static_cast<uint8_t>((syndrome >> 16) & 0x1f);
    if (!write) {
      exit.access |= ((syndrome & kSignExtend) ? kVcpuAccessSignExtend : 0) |
                     ((syndrome & kWide) ? kVcpuAccessWide : 0);
    }
    exit.nextInstruction = hyp_.pc + 4;
  }
  return true;
}

bool Processor::handleSystemRegister(VcpuExit &exit) {
  auto syndrome = hyp_.syndrome;
  auto read = syndrome & 1;
  auto target = static_cast<unsigned>((syndrome >> 5) & 0x1f);
  auto op0 = static_cast<unsigned>((syndrome >> 20) & 3);
  auto op2 = static_cast<unsigned>((syndrome >> 17) & 7);
  auto op1 = static_cast<unsigned>((syndrome >> 14) & 7);
  auto crn = static_cast<unsigned>((syndrome >> 10) & 0xf);
  auto crm = static_cast<unsigned>((syndrome >> 1) & 0xf);
  auto name = encoding(op0, op1, crn, crm, op2);

  // Set/way cache maintenance, which a guest has no use for: the caches it would clean are coherent
  // with everything it can reach.
  if (op0 == 1) {
    skipInstruction();
    return false;
  }

  switch (name) {
  case kSgi1:
  case kAlternateSgi1:
  case kSgi0:
    if (read) {
      raiseException(kUnknown, 0, 0);
    } else {
      sendSoftwareInterrupt(readRegister(target));
      skipInstruction();
    }
    return false;

  case kDebugControl:
    if (read) {
      writeRegister(target, hyp_.system.mdscr);
    } else {
      hyp_.system.mdscr = readRegister(target);
    }
    skipInstruction();
    return false;
  }

  exit.reason = read ? VcpuExitReason::kReadRegister : VcpuExitReason::kWriteRegister;
  exit.address = name;
  exit.target = static_cast<uint8_t>(target);
  exit.nextInstruction = hyp_.pc + 4;
  return true;
}

void Processor::sendSoftwareInterrupt(uint64_t value) {
  constexpr uint64_t kOthers = uint64_t{1} << 40;
  auto id = static_cast<uint32_t>((value >> 24) & 0xf);
  auto targets = value & 0xffff;
  auto cluster = (value >> 16) & 0xff;
  auto range = (value >> 44) & 0xf;
  auto upper = (value >> 32) & 0xff00ff;

  for (uint32_t n = 0; n < guest().vcpuLimit(); ++n) {
    if (value & kOthers) {
      if (n == number()) {
        continue;
      }
    } else if (upper || (cluster != n / 16) || range || !(targets & (1u << (n % 16)))) {
      continue;
    }

    if (n == number()) {
      raise(id, 0);
    } else if (auto target = guest().vcpu(n)) {
      target->interrupt(id, 0);
    }
  }
}

void Processor::raiseException(uint64_t exceptionClass, uint64_t syndrome, uint64_t address) {
  constexpr uint64_t kLongInstruction = 1 << 25;

  auto &system = hyp_.system;
  uint64_t offset;
  switch (hyp_.pstate & kModeMask) {
  case kModeEl0t:
    offset = 0x400;
    break;
  case kModeEl1t:
    offset = 0;
    break;
  default:
    offset = 0x200;
    break;
  }

  system.esr = (exceptionClass << 26) | kLongInstruction | (syndrome & 0x1ffffff);
  system.far = address;
  system.elr = hyp_.pc;
  system.spsr = hyp_.pstate;
  auto pan = (system.sctlr & kSctlrSpan) ? (hyp_.pstate & kPstatePan) : kPstatePan;
  hyp_.pstate = kModeEl1h | kPstateMasked | pan;
  hyp_.pc = system.vbar + offset;
}

bool Processor::redistributor(uint64_t address, uint64_t syndrome) {
  constexpr uint64_t kValid = 1 << 24;
  constexpr uint64_t kSignExtend = 1 << 21;
  constexpr uint64_t kWide = 1 << 15;
  constexpr uint64_t kWrite = 1 << 6;

  if (!(syndrome & kValid)) {
    return false;
  }

  auto size = 1u << ((syndrome >> 22) & 3);
  auto target = static_cast<unsigned>((syndrome >> 16) & 0x1f);
  auto frame = static_cast<uint32_t>((address - redistributors_) / kRedistributorBytes);
  auto offset = (address - redistributors_) % kRedistributorBytes;

  if (syndrome & kWrite) {
    // A processor programs its own; the rest are ignored.
    if (frame == number()) {
      auto value = readRegister(target);
      writeRedistributor(offset, size,
                         (size == 8) ? value : (value & ((uint64_t{1} << (size * 8)) - 1)));
    }
  } else {
    auto value = readRedistributor(frame, offset, size);
    if ((syndrome & kSignExtend) && (size < 8)) {
      auto shift = 64 - size * 8;
      value = static_cast<uint64_t>(static_cast<int64_t>(value << shift) >> shift);
    }
    if (!(syndrome & kWide)) {
      value &= 0xffffffff;
    }
    writeRegister(target, value);
  }

  skipInstruction();
  return true;
}

uint64_t Processor::readRedistributor(uint32_t frame, uint64_t offset, unsigned size) {
  // An access to part of a register reads its bytes from there on.
  auto part = [&](uint64_t value, uint64_t start) { return value >> ((offset - start) * 8); };

  auto own = frame == number();
  if (offset < kSgiBase) {
    switch (offset & ~uint64_t{3}) {
    case 0x0004: // GICR_IIDR: Arm's, a GICv3
      return 0x0300043b;
    case 0x0008:
    case 0x000c: {
      // GICR_TYPER: the processor's affinity and number, and whether it is the last.
      uint64_t affinity = ((frame / 16) << 8) | (frame % 16);
      auto last = (frame + 1 == guest().vcpuLimit()) ? (1u << 4) : 0;
      return part((affinity << 32) | (uint64_t{frame} << 8) | last, 0x8);
    }
    case 0x0014: // GICR_WAKER
      return (own && asleep_) ? ((1 << 1) | (1 << 2)) : 0;
    case 0xffe8: // GICR_PIDR2: architecture version 3
      return 0x3b;
    default:
      return 0;
    }
  }

  if (!own) {
    return 0;
  }

  offset -= kSgiBase;
  if ((offset >= 0x400) && (offset < 0x420)) {
    uint64_t value = 0;
    for (unsigned i = 0; (i < size) && (offset - 0x400 + i < kPrivateInterrupts); ++i) {
      value |= uint64_t{privatePriorities_[offset - 0x400 + i]} << (i * 8);
    }
    return value;
  }

  switch (offset & ~uint64_t{3}) {
  case 0x0080: // GICR_IGROUPR0
    return part(groups_, 0x80);
  case 0x0100: // GICR_ISENABLER0
  case 0x0180: // GICR_ICENABLER0
    return part(enabled_, offset & ~uint64_t{3});
  case 0x0200:   // GICR_ISPENDR0
  case 0x0280: { // GICR_ICPENDR0
    uint32_t pending;
    {
      Spinlock::Region lock(pendingLock_);
      pending = static_cast<uint32_t>(pending_[0]);
    }
    for (unsigned i = 0; i < hypDescription().lists; ++i) {
      auto list = hyp_.interface.lists[i];
      if (((list >> kListStateShift) & kListPending) &&
          (static_cast<uint32_t>(list) < kPrivateInterrupts)) {
        pending |= 1u << static_cast<uint32_t>(list);
      }
    }
    return part(pending, offset & ~uint64_t{3});
  }
  case 0x0300:   // GICR_ISACTIVER0
  case 0x0380: { // GICR_ICACTIVER0
    uint32_t active = 0;
    for (unsigned i = 0; i < hypDescription().lists; ++i) {
      auto list = hyp_.interface.lists[i];
      if (((list >> kListStateShift) & kListActive) &&
          (static_cast<uint32_t>(list) < kPrivateInterrupts)) {
        active |= 1u << static_cast<uint32_t>(list);
      }
    }
    return part(active, offset & ~uint64_t{3});
  }
  case 0x0c00: // GICR_ICFGR0: software interrupts are edges
    return part(0xaaaaaaaa, 0xc00);
  case 0x0c04: // GICR_ICFGR1
    return part(configuration_, 0xc04);
  default:
    return 0;
  }
}

void Processor::writeRedistributor(uint64_t offset, unsigned size, uint64_t value) {
  if (offset < kSgiBase) {
    if (offset == 0x0014) {
      asleep_ = value & (1 << 1);
    }
    return;
  }

  offset -= kSgiBase;
  if ((offset >= 0x400) && (offset < 0x420)) {
    for (unsigned i = 0; (i < size) && (offset - 0x400 + i < kPrivateInterrupts); ++i) {
      privatePriorities_[offset - 0x400 + i] = static_cast<uint8_t>(value >> (i * 8));
    }
    return;
  }

  // Word registers, written whole.
  if (offset % 4) {
    return;
  }
  auto bits = static_cast<uint32_t>(value);
  switch (offset) {
  case 0x0080:
    groups_ = bits;
    break;
  case 0x0100:
    enabled_ |= bits;
    break;
  case 0x0180:
    enabled_ &= ~bits;
    break;
  case 0x0200:
    for (auto left = bits; left; left &= left - 1) {
      raise(static_cast<uint32_t>(__builtin_ctz(left)), 0);
    }
    break;
  case 0x0280: {
    Spinlock::Region lock(pendingLock_);
    pending_[0] &= ~uint64_t{bits};
    break;
  }
  case 0x0c04:
    configuration_ = bits;
    break;
  default:
    break;
  }
}

SystemCallError Processor::readState(VcpuStateKind kind, void *state) {
  switch (kind) {
  case VcpuStateKind::kGeneral: {
    auto &general = *static_cast<VcpuGeneralState *>(state);
    memcpy(general.x, hyp_.x, sizeof(hyp_.x));
    general.pc = hyp_.pc;
    general.pstate = hyp_.pstate;
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kSystem: {
    auto &system = *static_cast<VcpuSystemState *>(state);
    const auto &from = hyp_.system;
    system.spEl0 = from.spEl0;
    system.spEl1 = from.spEl1;
    system.elr = from.elr;
    system.spsr = from.spsr;
    system.sctlr = from.sctlr;
    system.cpacr = from.cpacr;
    system.ttbr0 = from.ttbr0;
    system.ttbr1 = from.ttbr1;
    system.tcr = from.tcr;
    system.esr = from.esr;
    system.afsr0 = from.afsr0;
    system.afsr1 = from.afsr1;
    system.far = from.far;
    system.mair = from.mair;
    system.amair = from.amair;
    system.vbar = from.vbar;
    system.contextidr = from.contextidr;
    system.tpidr = from.tpidr;
    system.tpidrEl0 = from.tpidrEl0;
    system.tpidrroEl0 = from.tpidrroEl0;
    system.par = from.par;
    system.cntkctl = from.cntkctl;
    system.csselr = from.csselr;
    system.mdscr = from.mdscr;
    system.timerControl = hyp_.timerControl;
    system.timerCompare = hyp_.timerCompare;
    system.counter = guestTime(counter());
    system.countOffset = -hyp_.counterOffset;
    system.redistributors = redistributors_;
    if (hypDescription().keys) {
      memcpy(system.keys, from.keys, sizeof(system.keys));
    }
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kVector: {
    static_assert(sizeof(VcpuVectorState) == sizeof(FpuState));
    memcpy(state, &hyp_.fpu, sizeof(FpuState));
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kParavirtual:
    *static_cast<VcpuParavirtualState *>(state) = {stolenTime(), 0, 0, 0};
    return SystemCallError::kSuccess;

  case VcpuStateKind::kInterrupts:
    readInterrupts(*static_cast<VcpuInterruptState *>(state));
    return SystemCallError::kSuccess;
  }
  return SystemCallError::kInvalid;
}

void Processor::readInterrupts(VcpuInterruptState &state) {
  state = {};
  state.flags = halted_ ? kVcpuHalted : 0;
  state.enabled = enabled_;
  state.groups = groups_;
  state.configuration = configuration_;
  state.asleep = asleep_;
  memcpy(state.privatePriorities, privatePriorities_, sizeof(state.privatePriorities));

  const auto &interface = hyp_.interface;
  state.machine = interface.machine;
  memcpy(state.lists, interface.lists, sizeof(state.lists));
  memcpy(state.activePriorities, interface.activePriorities, sizeof(state.activePriorities));

  Spinlock::Region lock(pendingLock_);
  static_assert(sizeof(state.pending) >= sizeof(pending_));
  memcpy(state.pending, pending_, sizeof(pending_));
  memcpy(state.priorities, priorities_, sizeof(priorities_));
}

bool Processor::writeInterrupts(const VcpuInterruptState &state) {
  // A list register's virtual interrupt ID, its state, group and priority, and the request for a
  // maintenance interrupt as the guest ends a level. Nothing here sets the hardware bit, which
  // would have the guest deactivate a physical interrupt.
  constexpr uint64_t kListBits = (uint64_t{3} << kListStateShift) | kListGroup1 |
                                 (uint64_t{0xff} << kListPriorityShift) | kListEnded | 0xffffffff;
  // ICH_VMCR_EL2's fields: the group enables, VAckCtl, VFIQEn, VCBPR, VEOIM, both binary points
  // and the priority mask.
  constexpr uint64_t kMachineBits = 0x1f | (1 << 9) | (0x3f << 18) | (uint64_t{0xff} << 24);
  const auto &description = hypDescription();
  if ((state.flags & ~kVcpuHalted) || (state.machine & ~kMachineBits)) {
    return false;
  }
  for (unsigned i = 0; i < std::size(state.lists); ++i) {
    auto list = state.lists[i];
    if ((list & ~kListBits) || ((i >= description.lists) && list) ||
        (list && (static_cast<uint32_t>(list) >= kMostInterrupts))) {
      return false;
    }
  }
  for (const auto &group : state.activePriorities) {
    for (unsigned i = description.priorityRegisters; i < std::size(group); ++i) {
      if (group[i]) {
        return false;
      }
    }
  }
  for (unsigned word = kMostInterrupts / 64; word < std::size(state.pending); ++word) {
    auto beyond = (word == kMostInterrupts / 64) ? ~((uint64_t{1} << (kMostInterrupts % 64)) - 1)
                                                 : ~uint64_t{0};
    if (state.pending[word] & beyond) {
      return false;
    }
  }

  halted_ = state.flags & kVcpuHalted;
  enabled_ = state.enabled;
  groups_ = state.groups;
  configuration_ = state.configuration;
  asleep_ = state.asleep != 0;
  memcpy(privatePriorities_, state.privatePriorities, sizeof(privatePriorities_));

  auto &interface = hyp_.interface;
  interface.machine = state.machine;
  memcpy(interface.lists, state.lists, sizeof(interface.lists));
  memcpy(interface.activePriorities, state.activePriorities, sizeof(interface.activePriorities));

  Spinlock::Region lock(pendingLock_);
  memcpy(pending_, state.pending, sizeof(pending_));
  memcpy(priorities_, state.priorities, sizeof(priorities_));
  auto any = false;
  for (auto word : pending_) {
    any |= word != 0;
  }
  anyPending_.store(any);
  return true;
}

SystemCallError Processor::writeState(VcpuStateKind kind, const void *state) {
  switch (kind) {
  case VcpuStateKind::kGeneral: {
    const auto &general = *static_cast<const VcpuGeneralState *>(state);
    auto mode = general.pstate & kModeMask;
    if ((mode != kModeEl0t) && (mode != kModeEl1t) && (mode != kModeEl1h)) {
      return SystemCallError::kInvalid;
    }
    memcpy(hyp_.x, general.x, sizeof(hyp_.x));
    hyp_.pc = general.pc;
    hyp_.pstate = general.pstate & kPstateWritable;
    halted_ = false;
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kSystem: {
    const auto &system = *static_cast<const VcpuSystemState *>(state);
    if ((system.redistributors % kRedistributorBytes) ||
        (system.redistributors >> hypDescription().addressBits)) {
      return SystemCallError::kInvalid;
    }

    auto &to = hyp_.system;
    to.spEl0 = system.spEl0;
    to.spEl1 = system.spEl1;
    to.elr = system.elr;
    to.spsr = system.spsr;
    to.sctlr = system.sctlr;
    to.cpacr = system.cpacr;
    to.ttbr0 = system.ttbr0;
    to.ttbr1 = system.ttbr1;
    to.tcr = system.tcr;
    to.esr = system.esr;
    to.afsr0 = system.afsr0;
    to.afsr1 = system.afsr1;
    to.far = system.far;
    to.mair = system.mair;
    to.amair = system.amair;
    to.vbar = system.vbar;
    to.contextidr = system.contextidr;
    to.tpidr = system.tpidr;
    to.tpidrEl0 = system.tpidrEl0;
    to.tpidrroEl0 = system.tpidrroEl0;
    to.par = system.par;
    to.cntkctl = system.cntkctl;
    to.csselr = system.csselr;
    to.mdscr = system.mdscr;
    hyp_.timerControl = system.timerControl & (kTimerEnable | kTimerMask);
    hyp_.timerCompare = system.timerCompare;
    hyp_.counterOffset = -system.countOffset;
    redistributors_ = system.redistributors;
    if (hypDescription().keys) {
      memcpy(to.keys, system.keys, sizeof(to.keys));
    }
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kVector:
    memcpy(&hyp_.fpu, state, sizeof(FpuState));
    return SystemCallError::kSuccess;

  case VcpuStateKind::kParavirtual: {
    // Stolen time is all there is here.
    const auto &paravirtual = *static_cast<const VcpuParavirtualState *>(state);
    if (!validStolenTime(paravirtual.stolenTime) || paravirtual.endOfInterrupt ||
        paravirtual.flags || paravirtual.reserved) {
      return SystemCallError::kInvalid;
    }
    setStolenTime(paravirtual.stolenTime);
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kInterrupts:
    return writeInterrupts(*static_cast<const VcpuInterruptState *>(state))
               ? SystemCallError::kSuccess
               : SystemCallError::kInvalid;
  }
  return SystemCallError::kInvalid;
}
} // namespace

bool guestsSupported() { return hypDescription().present; }

bool guestBlocksSupported(MemoryCache) { return hypDescription().blocks; }

void initializeGuestProcessor() {
  if (!guestsSupported()) {
    return;
  }

  // Both only bring the guest out, which their being taken has done.
  if (!currentPcb()->number) {
    installInterruptHandler(kMaintenanceInterrupt, guestInterruptIsr, nullptr);
    installInterruptHandler(kTimerInterrupt, guestInterruptIsr, nullptr);
  }
  enableInterrupt(kMaintenanceInterrupt, Irql::kIpi);
  enableInterrupt(kTimerInterrupt, Irql::kIpi);
  maskInterrupt(kTimerInterrupt);
}

VcpuRef Vcpu::create(const GuestRef &guest, uint32_t number) {
  auto page = allocatePage(true);
  Processor *processor;
  try {
    processor = new Processor(guest, number, page);
  } catch (...) {
    freePage(page);
    throw;
  }

  auto vcpu = processor->makeShared<Vcpu>();
  return vcpu->attach() ? vcpu : nullptr;
}

uint64_t Vcpu::kernelBytes() { return sizeof(Processor) + kPageSize; }
} // namespace desktop::kernel
