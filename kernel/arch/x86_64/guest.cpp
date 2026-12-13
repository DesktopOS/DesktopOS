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
#include <arch/guest_cpu.h>
#include <arch/svm.h>
#include <arch/time.h>
#include <arch/vmx.h>
#include <atomic>
#include <kernel/debug.h>
#include <kernel/guest.h>
#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <x86intrin.h>

namespace desktop::kernel {
namespace {

// Chosen by the boot processor, and kNone once any processor cannot run guests. All of them start
// before any program does.
std::atomic<GuestExtension> Extension{GuestExtension::kNone};

// The host's cycles, which carry on over a suspend. Guests' timers and time stamp counters are
// kept in these.
uint64_t cycles() { return __rdtsc() + monotonicCycleOffset(); }

// The model-specific registers the kernel keeps for a guest, besides those the guest reaches
// itself (createPermissions in svm.cpp, createBitmap in vmx.cpp). Every other is its monitor's.
enum ModelRegister : uint32_t {
  kTimeStampCounter = 0x10,
  kApicBase = 0x1b,
  kPat = 0x277,
  kTimeStampDeadline = 0x6e0,
  kApicFirst = 0x800,
  kApicLast = 0x8ff,
  kEfer = 0xc0000080,
  kCstar = 0xc0000083,
  kTimeStampAux = 0xc0000103,
};

// What the local APIC's base register always reads, with the bit that marks processor zero: at the
// usual address, on, in x2APIC mode.
constexpr uint64_t kApicBaseValue = 0xfee00000 | (1u << 11) | (1u << 10);
constexpr uint64_t kApicBootProcessor = 1u << 8;

// A guest processor on x86_64: its registers, its interrupt controller, and the loop that runs it,
// with `Cpu` the extension's class (Svm or Vmx). See kernel/guests.md.
template <typename Cpu> class Processor : public Vcpu {
public:
  Processor(const GuestRef &guest, uint32_t number)
      : Vcpu(guest, number), cpu_(guest->memory().tables()),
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
  bool handleExit(const GuestExit &stop, VcpuExit &exit);
  bool handlePageFault(const GuestExit &stop, VcpuExit &exit);
  bool handleModelRegister(const GuestExit &stop, VcpuExit &exit);
  void handleXsetbv();

  Access readModelRegister(uint32_t index, uint64_t &value);
  Access writeModelRegister(uint32_t index, uint64_t value, VcpuExit &exit);

  // Sends the interrupt a command describes to the processors it names.
  void send(uint64_t command);

  // What the guest's time stamp counter reads at `now`.
  uint64_t guestTime(uint64_t now) const { return now + timeStampOffset_; }
  void setGuestTime(uint64_t value);

  Cpu cpu_;
  GuestApic apic_;

  // Guests' time stamp counters start from zero. Added to cycles().
  uint64_t timeStampOffset_;

  // Whether the guest executed hlt and has had no interrupt since.
  bool halted_ = false;
};

template <typename Cpu> SystemCallError Processor<Cpu>::runGuest(VcpuExit &exit) {
  cpu_.take();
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
    auto stop = cpu_.run(monotonicCycleOffset() + timeStampOffset_);
    leaveGuest();
    asm volatile("sti" ::: "memory");

    // On AMD's processors the guest changes its task priority without an exit.
    apic_.setTaskClass(cpu_.taskClass());
    if (handleExit(stop, exit)) {
      break;
    }
  }

  exit.registers = cpu_.registers();
  return SystemCallError::kSuccess;
}

template <typename Cpu> bool Processor<Cpu>::applyChanges(const VcpuExit &exit) {
  if (exit.changes & kVcpuException) {
    // Vector 2 is the NMI, which is not an exception.
    if ((exit.exception >= 32) || (exit.exception == 2)) {
      return false;
    }
    auto raised = (exit.changes & kVcpuExceptionCode)
                      ? cpu_.raiseException(exit.exception, exit.exceptionCode)
                      : cpu_.raiseException(exit.exception);
    if (!raised) {
      return false;
    }
    halted_ = false;
  }

  if (exit.changes & kVcpuRegisters) {
    cpu_.setRegisters(exit.registers);
    halted_ = false;
  }
  return true;
}

template <typename Cpu> bool Processor<Cpu>::waitForInterrupt() {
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

template <typename Cpu> void Processor<Cpu>::prepareInterrupts(uint64_t now) {
  apic_.update(now);
  if (auto vector = apic_.deliverable(); (vector >= 0) && cpu_.interruptible()) {
    apic_.accept(static_cast<uint8_t>(vector));
    cpu_.raiseInterrupt(static_cast<uint8_t>(vector));
  }

  cpu_.setTaskClass(apic_.taskClass());
  auto next = apic_.waiting();
  if (next < 0) {
    cpu_.closeWindow();
  } else {
    auto priority = static_cast<uint8_t>(next >> 4);
    cpu_.openWindow((priority > apic_.taskClass()) ? 0 : priority);
  }
}

template <typename Cpu> void Processor<Cpu>::prepareTimer() {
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

template <typename Cpu> bool Processor<Cpu>::handleExit(const GuestExit &stop, VcpuExit &exit) {
  switch (stop.kind) {
  case GuestExit::Kind::kNone:
    return false;

  case GuestExit::Kind::kMemory:
    return handlePageFault(stop, exit);

  case GuestExit::Kind::kPort:
    exit.reason = VcpuExitReason::kPortAccess;
    exit.port = stop.port;
    exit.size = stop.size;
    exit.access = stop.access;
    exit.nextInstruction = cpu_.nextInstruction();
    return true;

  case GuestExit::Kind::kModelRegister:
    return handleModelRegister(stop, exit);

  case GuestExit::Kind::kIdentity:
    exit.reason = VcpuExitReason::kProcessorIdentity;
    exit.nextInstruction = cpu_.nextInstruction();
    return true;

  case GuestExit::Kind::kHalt:
    cpu_.skipInstruction();
    if (!cpu_.interruptsOn()) {
      exit.reason = VcpuExitReason::kHalted;
      return true;
    }
    halted_ = true;
    return false;

  case GuestExit::Kind::kXsetbv:
    handleXsetbv();
    return false;

  case GuestExit::Kind::kShutdown:
    exit.reason = VcpuExitReason::kShutdown;
    return true;

  case GuestExit::Kind::kInvalidState:
    exit.reason = VcpuExitReason::kInvalidState;
    return true;
  }
  return false;
}

template <typename Cpu>
bool Processor<Cpu>::handlePageFault(const GuestExit &stop, VcpuExit &exit) {
  auto write = (stop.access & kVcpuAccessWrite) != 0;
  auto fetch = (stop.access & kVcpuAccessFetch) != 0;
  auto result = guest().memory().fault(reinterpret_cast<void *>(stop.address), write, fetch,
                                       !currentThread()->servicingPager());

  // A wait for a pager also ends when the thread is to end, which is not the guest's to be told.
  if (result.resolved || currentThread()->wantedAtReturn()) {
    return false;
  }

  exit.reason = VcpuExitReason::kMemoryAccess;
  exit.address = stop.address;
  exit.access = stop.access;
  exit.error = result.error;
  exit.instructionLength = static_cast<uint8_t>(cpu_.instruction(exit.instruction));
  return true;
}

template <typename Cpu>
bool Processor<Cpu>::handleModelRegister(const GuestExit &stop, VcpuExit &exit) {
  auto &registers = cpu_.registers();
  auto index = static_cast<uint32_t>(registers.rcx);
  auto write = (stop.access & kVcpuAccessWrite) != 0;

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
    cpu_.skipInstruction();
    return false;

  case Access::kRefused:
    cpu_.raiseException(GuestEvent::kGeneralProtection, 0);
    return false;

  case Access::kMonitor:
    break;
  }

  // A command is written once the controller has it, whatever the monitor makes of it.
  if (exit.reason == VcpuExitReason::kInterruptCommand) {
    cpu_.skipInstruction();
    return true;
  }

  exit.reason = write ? VcpuExitReason::kWriteRegister : VcpuExitReason::kReadRegister;
  exit.nextInstruction = cpu_.nextInstruction();
  return true;
}

template <typename Cpu>
typename Processor<Cpu>::Access Processor<Cpu>::readModelRegister(uint32_t index, uint64_t &value) {
  auto now = cycles();
  switch (index) {
  case kTimeStampCounter:
    value = guestTime(now);
    return Access::kDone;
  case kApicBase:
    value = kApicBaseValue | (number() ? 0 : kApicBootProcessor);
    return Access::kDone;
  case kPat:
    value = cpu_.pat();
    return Access::kDone;
  case kTimeStampDeadline:
    apic_.update(now);
    value = apic_.deadline();
    return Access::kDone;
  case kEfer:
    value = cpu_.efer();
    return Access::kDone;
  case kCstar:
    value = cpu_.cstar();
    return Access::kDone;
  case kTimeStampAux:
    value = cpu_.timeStampAux();
    return Access::kDone;
  }

  if ((index >= kApicFirst) && (index <= kApicLast)) {
    return apic_.read(index - kApicFirst, now, value) ? Access::kDone : Access::kRefused;
  }
  return Access::kMonitor;
}

template <typename Cpu>
typename Processor<Cpu>::Access Processor<Cpu>::writeModelRegister(uint32_t index, uint64_t value,
                                                                   VcpuExit &exit) {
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
    return answer(cpu_.setPat(value));
  case kTimeStampDeadline:
    apic_.setDeadline(value, guestTime(now), now);
    return Access::kDone;
  case kEfer:
    return answer(cpu_.setEfer(value));
  case kCstar:
    return answer(cpu_.setCstar(value));
  case kTimeStampAux:
    return answer(cpu_.setTimeStampAux(value));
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

template <typename Cpu> void Processor<Cpu>::send(uint64_t command) {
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

template <typename Cpu> void Processor<Cpu>::handleXsetbv() {
  // As the instruction does, which is intercepted before it checks: ring zero, and the one register
  // there is.
  auto &registers = cpu_.registers();
  auto value = (registers.rdx << 32) | static_cast<uint32_t>(registers.rax);
  if (cpu_.privileged() && !static_cast<uint32_t>(registers.rcx) && cpu_.setXcr0(value)) {
    cpu_.skipInstruction();
  } else {
    cpu_.raiseException(GuestEvent::kGeneralProtection, 0);
  }
}

template <typename Cpu> void Processor<Cpu>::setGuestTime(uint64_t value) {
  auto now = cycles();
  timeStampOffset_ = value - now;
  apic_.countChanged(value, now);
}

template <typename Cpu> SystemCallError Processor<Cpu>::readState(VcpuStateKind kind, void *state) {
  cpu_.take();
  switch (kind) {
  case VcpuStateKind::kGeneral:
    *static_cast<VcpuGeneralState *>(state) = cpu_.registers();
    return SystemCallError::kSuccess;

  case VcpuStateKind::kSystem: {
    auto &system = *static_cast<VcpuSystemState *>(state);
    cpu_.readSystem(system);
    system.timeStampCounter = guestTime(cycles());
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kVector:
    readVectorState(cpu_.vectors(), *static_cast<VcpuVectorState *>(state));
    return SystemCallError::kSuccess;

  case VcpuStateKind::kStolenTime:
    return readStolenTime(state);

  case VcpuStateKind::kInterrupts: {
    auto &interrupts = *static_cast<VcpuInterruptState *>(state);
    interrupts = {};
    apic_.save(interrupts, timeStampOffset_);
    interrupts.flags =
        (halted_ ? kVcpuHalted : 0) | (cpu_.interruptShadow() ? kVcpuInterruptShadow : 0);
    interrupts.event = cpu_.event();
    return SystemCallError::kSuccess;
  }
  }
  return SystemCallError::kInvalid;
}

template <typename Cpu>
SystemCallError Processor<Cpu>::writeState(VcpuStateKind kind, const void *state) {
  cpu_.take();
  switch (kind) {
  case VcpuStateKind::kGeneral:
    cpu_.setRegisters(*static_cast<const VcpuGeneralState *>(state));
    halted_ = false;
    return SystemCallError::kSuccess;

  case VcpuStateKind::kSystem: {
    const auto &system = *static_cast<const VcpuSystemState *>(state);
    if (!cpu_.writeSystem(system)) {
      return SystemCallError::kInvalid;
    }
    setGuestTime(system.timeStampCounter);
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kVector:
    return writeVectorState(cpu_.vectors(), *static_cast<const VcpuVectorState *>(state))
               ? SystemCallError::kSuccess
               : SystemCallError::kInvalid;

  case VcpuStateKind::kStolenTime:
    return writeStolenTime(state);

  case VcpuStateKind::kInterrupts: {
    const auto &interrupts = *static_cast<const VcpuInterruptState *>(state);
    if ((interrupts.flags & ~(kVcpuHalted | kVcpuInterruptShadow)) ||
        !GuestEvent::valid(interrupts.event) || !apic_.restore(interrupts, timeStampOffset_)) {
      return SystemCallError::kInvalid;
    }
    cpu_.setEvent(interrupts.event);
    halted_ = interrupts.flags & kVcpuHalted;
    cpu_.setInterruptShadow(interrupts.flags & kVcpuInterruptShadow);
    return SystemCallError::kSuccess;
  }
  }
  return SystemCallError::kInvalid;
}
} // namespace

GuestExtension guestExtension() { return Extension.load(std::memory_order_relaxed); }

bool guestsSupported() { return guestExtension() != GuestExtension::kNone; }

void initializeGuests() {
  if (currentPcb()->number == 0) {
    if (Svm::present()) {
      Extension.store(GuestExtension::kSvm);
    } else if (Vmx::present()) {
      Extension.store(GuestExtension::kVmx);
    } else {
      reportPrintf("Guests: off, the processor has neither SVM nor VMX");
      return;
    }
  }

  auto ready = false;
  switch (guestExtension()) {
  case GuestExtension::kNone:
    return;
  case GuestExtension::kSvm:
    ready = Svm::initializeProcessor();
    break;
  case GuestExtension::kVmx:
    ready = Vmx::initializeProcessor();
    break;
  }
  if (!ready) {
    Extension.store(GuestExtension::kNone);
  }
}

void suspendGuests() {
  if (guestExtension() == GuestExtension::kVmx) {
    Vmx::suspendProcessor();
  }
}

void resumeGuests() {
  if (guestExtension() == GuestExtension::kSvm) {
    Svm::resumeProcessor();
  }
}

void unloadGuest() {
  if (guestExtension() == GuestExtension::kVmx) {
    Vmx::unloadProcessor();
  }
}

VcpuRef Vcpu::create(const GuestRef &guest, uint32_t number) {
  VcpuRef vcpu;
  if (guestExtension() == GuestExtension::kVmx) {
    vcpu = (new Processor<Vmx>(guest, number))->makeShared<Vcpu>();
  } else {
    vcpu = (new Processor<Svm>(guest, number))->makeShared<Vcpu>();
  }
  return vcpu->attach() ? vcpu : nullptr;
}

uint64_t Vcpu::kernelBytes() {
  return (guestExtension() == GuestExtension::kVmx)
             ? sizeof(Processor<Vmx>) + Vmx::kPages * kPageSize
             : sizeof(Processor<Svm>) + Svm::kPages * kPageSize;
}
} // namespace desktop::kernel
