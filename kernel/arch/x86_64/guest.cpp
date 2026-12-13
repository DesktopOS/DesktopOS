/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Running a guest processor
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/guest_apic.h>
#include <arch/svm.h>
#include <arch/time.h>
#include <kernel/guest.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <x86intrin.h>

namespace desktop::kernel {
namespace {

// The host's cycles, which carry on over a suspend. Guests' timers and time stamp counters are
// kept in these.
uint64_t cycles() { return __rdtsc() + monotonicCycleOffset(); }

// The model-specific registers the kernel keeps for a guest, besides those the guest reaches
// itself (createPermissions in svm.cpp). Every other is its monitor's.
enum ModelRegister : uint32_t {
  kTimeStampCounter = 0x10,
  kApicBase = 0x1b,
  kPat = 0x277,
  kTimeStampDeadline = 0x6e0,
  kApicFirst = 0x800,
  kApicLast = 0x8ff,
  kEfer = 0xc0000080,
  kTimeStampAux = 0xc0000103,
};

// What the local APIC's base register always reads, with the bit that marks processor zero: at the
// usual address, on, in x2APIC mode.
constexpr uint64_t kApicBaseValue = 0xfee00000 | (1u << 11) | (1u << 10);
constexpr uint64_t kApicBootProcessor = 1u << 8;

// A guest processor on x86_64: its registers, its interrupt controller, and the loop that runs it.
// See kernel/guests.md.
class Processor : public Vcpu {
public:
  Processor(const GuestRef &guest, uint32_t number)
      : Vcpu(guest, number), svm_(guest->memory().tables()),
        apic_(number, TscCyclesInOneMicrosecond), timeStampOffset_(-cycles()) {}

  SystemCallError runGuest(VcpuExit &exit) override;
  SystemCallError readState(VcpuStateKind kind, void *state) override;
  SystemCallError writeState(VcpuStateKind kind, const void *state) override;

  void interrupt(uint32_t vector, uint8_t) override {
    apic_.raise(static_cast<uint8_t>(vector));
    notify();
  }

private:
  // How an access to a model-specific register went.
  enum class Access {
    kDone,
    // The guest takes a general protection exception.
    kRefused,
    // The register is the monitor's, or what was written needs it.
    kMonitor,
  };

  // Makes the changes the monitor asked for, or returns false for ones it cannot have.
  bool applyChanges(const VcpuExit &exit);

  // Waits, halted, for an interrupt the guest would take. False if it must return first.
  bool waitForInterrupt();

  // With interrupts off, just before the guest runs: delivers the interrupt it would take, asks for
  // an exit when it would take one it cannot yet, and has the timer interrupt this processor.
  void prepareInterrupts(uint64_t now);
  void prepareTimer();

  // Deals with the exit that just happened. True if the monitor has to, with `exit` filled in.
  bool handleExit(VcpuExit &exit);
  bool handlePageFault(VcpuExit &exit);
  bool handlePort(VcpuExit &exit);
  bool handleModelRegister(VcpuExit &exit);
  void handleXsetbv();

  Access readModelRegister(uint32_t index, uint64_t &value);
  Access writeModelRegister(uint32_t index, uint64_t value, VcpuExit &exit);

  // Sends the interrupt a command describes to the processors it names.
  void send(uint64_t command);

  // What the guest's time stamp counter reads at `now`.
  uint64_t guestTime(uint64_t now) const { return now + timeStampOffset_; }
  void setGuestTime(uint64_t value);

  Svm svm_;
  GuestApic apic_;

  // Guests' time stamp counters start from zero. Added to cycles().
  uint64_t timeStampOffset_;

  // Whether the guest executed hlt and has had no interrupt since.
  bool halted_ = false;
};

SystemCallError Processor::runGuest(VcpuExit &exit) {
  if (!applyChanges(exit)) {
    return SystemCallError::kInvalid;
  }

  exit = {};
  for (;;) {
    if (halted_ && !waitForInterrupt()) {
      clearKick();
      exit.reason = VcpuExitReason::kKicked;
      break;
    }

    updateStolenTime();
    asm volatile("cli" ::: "memory");
    if (!enterGuest()) {
      asm volatile("sti" ::: "memory");
      clearKick();
      exit.reason = VcpuExitReason::kKicked;
      break;
    }

    prepareInterrupts(cycles());
    prepareTimer();
    svm_.run(monotonicCycleOffset() + timeStampOffset_);
    leaveGuest();

    // The processor drops a machine check it exits for, where it keeps an interrupt.
    if (svm_.exitCode() == Svm::kException + Svm::kMachineCheck) {
      asm volatile("int $0x12" ::: "memory");
    }
    asm volatile("sti" ::: "memory");

    // The guest changes its task priority without an exit.
    apic_.setTaskClass(svm_.taskClass());
    if (handleExit(exit)) {
      break;
    }
  }

  exit.registers = svm_.registers();
  return SystemCallError::kSuccess;
}

bool Processor::applyChanges(const VcpuExit &exit) {
  if (exit.changes & kVcpuException) {
    // Vector 2 is the NMI, which is not an exception.
    if ((exit.exception >= 32) || (exit.exception == 2)) {
      return false;
    }
    auto raised = (exit.changes & kVcpuExceptionCode)
                      ? svm_.raiseException(exit.exception, exit.exceptionCode)
                      : svm_.raiseException(exit.exception);
    if (!raised) {
      return false;
    }
    halted_ = false;
  }

  if (exit.changes & kVcpuRegisters) {
    svm_.setRegisters(exit.registers);
    halted_ = false;
  }
  return true;
}

bool Processor::waitForInterrupt() {
  for (;;) {
    auto now = cycles();
    apic_.update(now);
    if (apic_.deliverable() >= 0) {
      halted_ = false;
      return true;
    }
    if (wanted()) {
      return false;
    }

    int64_t timeout = -1;
    if (auto expiry = apic_.expiry(); expiry != GuestApic::kNever) {
      timeout = static_cast<int64_t>((expiry - now) / TscCyclesInOneMicrosecond) + 1;
    }
    halt(timeout, [this] { return apic_.deliverable() >= 0; });
  }
}

void Processor::prepareInterrupts(uint64_t now) {
  apic_.update(now);
  if (auto vector = apic_.deliverable(); (vector >= 0) && svm_.interruptible()) {
    apic_.accept(static_cast<uint8_t>(vector));
    svm_.raiseInterrupt(static_cast<uint8_t>(vector));
  }

  svm_.setTaskClass(apic_.taskClass());
  auto next = apic_.waiting();
  if (next < 0) {
    svm_.closeWindow();
  } else {
    auto priority = static_cast<uint8_t>(next >> 4);
    svm_.openWindow((priority > apic_.taskClass()) ? 0 : priority);
  }
}

void Processor::prepareTimer() {
  auto expiry = apic_.expiry();
  if (expiry == GuestApic::kNever) {
    return;
  }

  // Rounded up, so that the timer has expired when the interrupt comes.
  auto due = expiry / TscCyclesInOneMicrosecond + 1;
  if (due < currentPcb()->schedulerDeadline.load(std::memory_order_relaxed)) {
    requestPreemption(due);
  }
}

bool Processor::handleExit(VcpuExit &exit) {
  switch (auto code = svm_.exitCode()) {
  case Svm::kInterrupt:
  case Svm::kNonMaskable:
  case Svm::kManagement:
  case Svm::kInit:
  case Svm::kException + Svm::kMachineCheck:
    // The host's, and taken by now.
    return false;

  case Svm::kException + Svm::kDebug:
  case Svm::kException + Svm::kAlignmentCheck:
    svm_.returnException();
    return false;

  case Svm::kWindow:
    svm_.windowOpened();
    return false;

  case Svm::kNestedPageFault:
    return handlePageFault(exit);

  case Svm::kPort:
    return handlePort(exit);

  case Svm::kMsr:
    return handleModelRegister(exit);

  case Svm::kCpuid:
    exit.reason = VcpuExitReason::kProcessorIdentity;
    exit.nextInstruction = svm_.nextInstruction();
    return true;

  case Svm::kHlt:
    svm_.skipInstruction();
    if (!svm_.interruptsOn()) {
      exit.reason = VcpuExitReason::kHalted;
      return true;
    }
    halted_ = true;
    return false;

  case Svm::kXsetbv:
    handleXsetbv();
    return false;

  case Svm::kInvd:
  case Svm::kWbinvd:
    // The processor keeps its caches coherent with everything a guest can reach.
    svm_.skipInstruction();
    return false;

  case Svm::kRdpmc:
    svm_.raiseException(Svm::kGeneralProtection, 0);
    return false;

  case Svm::kShutdown:
    // What the processor leaves in the control block after one is undefined.
    svm_.reset();
    exit.reason = VcpuExitReason::kShutdown;
    return true;

  case Svm::kInvalid:
    // Nor does it say what it leaves after refusing to enter, which may be the host's registers.
    svm_.reset();
    exit.reason = VcpuExitReason::kInvalidState;
    return true;

  default:
    if ((code >= Svm::kReadDebug) && (code < Svm::kException)) {
      svm_.enableDebugRegisters();
      return false;
    }

    // What is left are the instructions of SVM itself and the monitor and mwait pair, none of which
    // a guest has.
    svm_.raiseException(Svm::kInvalidOpcode);
    return false;
  }
}

bool Processor::handlePageFault(VcpuExit &exit) {
  constexpr uint64_t kWrite = 1u << 1;
  constexpr uint64_t kFetch = 1u << 4;
  constexpr uint64_t kPageTable = uint64_t{1} << 33;

  auto error = svm_.exitInformation(0);
  auto address = svm_.exitInformation(1);
  auto result = guest().memory().fault(reinterpret_cast<void *>(address), error & kWrite,
                                       error & kFetch, !currentThread()->servicingPager());

  // A wait for a pager also ends when the thread is to end, which is not the guest's to be told.
  if (result.resolved || currentThread()->wantedAtReturn()) {
    return false;
  }

  exit.reason = VcpuExitReason::kMemoryAccess;
  exit.address = address;
  exit.access = ((error & kWrite) ? kVcpuAccessWrite : 0) |
                ((error & kFetch) ? kVcpuAccessFetch : 0) |
                ((error & kPageTable) ? kVcpuAccessPageTable : 0);
  exit.error = result.error;
  exit.instructionLength = static_cast<uint8_t>(svm_.instruction(exit.instruction));
  return true;
}

bool Processor::handlePort(VcpuExit &exit) {
  constexpr uint64_t kIn = 1u << 0;
  constexpr uint64_t kString = 1u << 2;
  constexpr uint64_t kRepeat = 1u << 3;

  auto information = svm_.exitInformation(0);
  exit.reason = VcpuExitReason::kPortAccess;
  exit.port = static_cast<uint16_t>(information >> 16);
  exit.size = (information >> 4) & 7;
  exit.access = ((information & kIn) ? 0 : kVcpuAccessWrite) |
                ((information & kString) ? kVcpuAccessString : 0) |
                ((information & kRepeat) ? kVcpuAccessRepeat : 0);
  exit.nextInstruction = svm_.nextInstruction();
  return true;
}

bool Processor::handleModelRegister(VcpuExit &exit) {
  auto &registers = svm_.registers();
  auto index = static_cast<uint32_t>(registers.rcx);
  auto write = svm_.exitInformation(0) == 1;

  Access access;
  if (write) {
    access = writeModelRegister(index, (registers.rdx << 32) | static_cast<uint32_t>(registers.rax),
                                exit);
  } else {
    uint64_t value = 0;
    access = readModelRegister(index, value);
    if (access == Access::kDone) {
      registers.rax = static_cast<uint32_t>(value);
      registers.rdx = value >> 32;
    }
  }

  switch (access) {
  case Access::kDone:
    svm_.skipInstruction();
    return false;

  case Access::kRefused:
    svm_.raiseException(Svm::kGeneralProtection, 0);
    return false;

  case Access::kMonitor:
    break;
  }

  // A command is written once the controller has it, whatever the monitor makes of it.
  if (exit.reason == VcpuExitReason::kInterruptCommand) {
    svm_.skipInstruction();
    return true;
  }

  exit.reason = write ? VcpuExitReason::kWriteRegister : VcpuExitReason::kReadRegister;
  exit.nextInstruction = svm_.nextInstruction();
  return true;
}

Processor::Access Processor::readModelRegister(uint32_t index, uint64_t &value) {
  auto now = cycles();
  switch (index) {
  case kTimeStampCounter:
    value = guestTime(now);
    return Access::kDone;
  case kApicBase:
    value = kApicBaseValue | (number() ? 0 : kApicBootProcessor);
    return Access::kDone;
  case kPat:
    value = svm_.pat();
    return Access::kDone;
  case kTimeStampDeadline:
    apic_.update(now);
    value = apic_.deadline();
    return Access::kDone;
  case kEfer:
    value = svm_.efer();
    return Access::kDone;
  case kTimeStampAux:
    value = svm_.timeStampAux();
    return Access::kDone;
  }

  if ((index >= kApicFirst) && (index <= kApicLast)) {
    return apic_.read(index - kApicFirst, now, value) ? Access::kDone : Access::kRefused;
  }
  return Access::kMonitor;
}

Processor::Access Processor::writeModelRegister(uint32_t index, uint64_t value, VcpuExit &exit) {
  auto answer = [](bool taken) { return taken ? Access::kDone : Access::kRefused; };
  auto now = cycles();
  switch (index) {
  case kTimeStampCounter:
    setGuestTime(value);
    return Access::kDone;
  case kApicBase:
    // The controller neither moves nor changes mode.
    return answer(value == (kApicBaseValue | (number() ? 0 : kApicBootProcessor)));
  case kPat:
    return answer(svm_.setPat(value));
  case kTimeStampDeadline:
    apic_.setDeadline(value, guestTime(now), now);
    return Access::kDone;
  case kEfer:
    return answer(svm_.setEfer(value));
  case kTimeStampAux:
    return answer(svm_.setTimeStampAux(value));
  }

  if ((index < kApicFirst) || (index > kApicLast)) {
    return Access::kMonitor;
  }

  // One that expired goes first, or a new count would lose it.
  apic_.update(now);
  switch (apic_.write(index - kApicFirst, value, now)) {
  case GuestApic::Write::kDone:
    return Access::kDone;
  case GuestApic::Write::kRefused:
    return Access::kRefused;
  case GuestApic::Write::kSend:
    send(value);
    return Access::kDone;
  case GuestApic::Write::kCommand:
    exit.reason = VcpuExitReason::kInterruptCommand;
    exit.interruptCommand = value;
    return Access::kMonitor;
  }
  return Access::kRefused;
}

void Processor::send(uint64_t command) {
  auto vector = static_cast<uint8_t>(command);
  auto to = GuestApic::destinationOf(command);
  if (to.kind == GuestApic::Destination::Kind::kSelf) {
    apic_.raise(vector);
    return;
  }

  // One processor at most by its ID, and one cluster's by a logical destination.
  uint32_t first = 0;
  auto limit = guest().vcpuLimit();
  if ((to.kind == GuestApic::Destination::Kind::kOne) && (to.id != GuestApic::kEveryone)) {
    constexpr uint32_t kClusterSize = 16;
    first = to.logical ? (to.id >> 16) * kClusterSize : to.id;
    limit = std::min<uint64_t>(limit, uint64_t{first} + (to.logical ? kClusterSize : 1));
  }

  for (auto id = first; id < limit; ++id) {
    auto target = boost::static_pointer_cast<Processor>(guest().vcpu(id));
    if (!target || ((to.kind == GuestApic::Destination::Kind::kOthers) && (target.get() == this)) ||
        ((to.kind == GuestApic::Destination::Kind::kOne) && !target->apic_.named(to))) {
      continue;
    }

    target->interrupt(vector, 0);
    if (GuestApic::toFirstOnly(command)) {
      break;
    }
  }
}

void Processor::handleXsetbv() {
  // As the instruction does, which is intercepted before it checks: ring zero, and the one register
  // there is.
  auto &registers = svm_.registers();
  auto value = (registers.rdx << 32) | static_cast<uint32_t>(registers.rax);
  if (svm_.privileged() && !static_cast<uint32_t>(registers.rcx) && svm_.setXcr0(value)) {
    svm_.skipInstruction();
  } else {
    svm_.raiseException(Svm::kGeneralProtection, 0);
  }
}

void Processor::setGuestTime(uint64_t value) {
  auto now = cycles();
  timeStampOffset_ = value - now;
  apic_.countChanged(value, now);
}

SystemCallError Processor::readState(VcpuStateKind kind, void *state) {
  switch (kind) {
  case VcpuStateKind::kGeneral:
    *static_cast<VcpuGeneralState *>(state) = svm_.registers();
    return SystemCallError::kSuccess;

  case VcpuStateKind::kSystem: {
    auto &system = *static_cast<VcpuSystemState *>(state);
    svm_.readSystem(system);
    system.timeStampCounter = guestTime(cycles());
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kVector:
    readVectorState(svm_.vectors(), *static_cast<VcpuVectorState *>(state));
    return SystemCallError::kSuccess;

  case VcpuStateKind::kStolenTime:
    return readStolenTime(state);

  case VcpuStateKind::kInterrupts: {
    auto &interrupts = *static_cast<VcpuInterruptState *>(state);
    interrupts = {};
    apic_.save(interrupts, timeStampOffset_);
    interrupts.flags =
        (halted_ ? kVcpuHalted : 0) | (svm_.interruptShadow() ? kVcpuInterruptShadow : 0);
    interrupts.event = svm_.event();
    return SystemCallError::kSuccess;
  }
  }
  return SystemCallError::kInvalid;
}

SystemCallError Processor::writeState(VcpuStateKind kind, const void *state) {
  switch (kind) {
  case VcpuStateKind::kGeneral:
    svm_.setRegisters(*static_cast<const VcpuGeneralState *>(state));
    halted_ = false;
    return SystemCallError::kSuccess;

  case VcpuStateKind::kSystem: {
    const auto &system = *static_cast<const VcpuSystemState *>(state);
    if (!svm_.writeSystem(system)) {
      return SystemCallError::kInvalid;
    }
    setGuestTime(system.timeStampCounter);
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kVector:
    return writeVectorState(svm_.vectors(), *static_cast<const VcpuVectorState *>(state))
               ? SystemCallError::kSuccess
               : SystemCallError::kInvalid;

  case VcpuStateKind::kStolenTime:
    return writeStolenTime(state);

  case VcpuStateKind::kInterrupts: {
    const auto &interrupts = *static_cast<const VcpuInterruptState *>(state);
    if ((interrupts.flags & ~(kVcpuHalted | kVcpuInterruptShadow)) ||
        !Svm::eventValid(interrupts.event) || !apic_.restore(interrupts, timeStampOffset_)) {
      return SystemCallError::kInvalid;
    }
    svm_.setEvent(interrupts.event);
    halted_ = interrupts.flags & kVcpuHalted;
    svm_.setInterruptShadow(interrupts.flags & kVcpuInterruptShadow);
    return SystemCallError::kSuccess;
  }
  }
  return SystemCallError::kInvalid;
}
} // namespace

VcpuRef Vcpu::create(const GuestRef &guest, uint32_t number) {
  auto vcpu = (new Processor(guest, number))->makeShared<Vcpu>();
  return vcpu->attach() ? vcpu : nullptr;
}

uint64_t Vcpu::kernelBytes() { return sizeof(Processor) + Svm::kPages * kPageSize; }
} // namespace desktop::kernel
