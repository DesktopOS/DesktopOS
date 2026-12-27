/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Running a guest processor
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/apic.h>
#include <arch/guest_apic.h>
#include <arch/guest_cpu.h>
#include <arch/svm.h>
#include <arch/time.h>
#include <arch/vmx.h>
#include <atomic>
#include <kernel/debug.h>
#include <kernel/guest.h>
#include <kernel/guest_blocks.h>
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

// The one of KVM's hypercalls the kernel answers (VcpuParavirtualState's kVcpuCalls), and what it
// answers where it cannot and to others, as KVM does.
constexpr uint64_t kSendInterrupts = 10;
constexpr int64_t kCallNotPermitted = -1;
constexpr int64_t kCallInvalid = -22;
constexpr int64_t kCallUnknown = -1000;

// The byte of KVM's steal time record that says the processor has lost the host's, and its bits:
// the kernel's, and the one another of the guest's processors sets to have this one's translations
// dropped.
constexpr uint64_t kPreemptedByte = 16;
constexpr uint8_t kPreempted = 1u << 0;
constexpr uint8_t kFlushTranslations = 1u << 1;

// A guest processor on x86_64: its registers, its interrupt controller, and the loop that runs it,
// with `Cpu` the extension's class (Svm or Vmx). See kernel/guests.md.
template <typename Cpu> class Processor : public Vcpu {
public:
  Processor(const GuestRef &guest, uint32_t number)
      : Vcpu(guest, number), cpu_(guest->memory().tables(), guest->monitorInterrupts()),
        apic_(number, (TscRate.hertz() + 500) / 1000,
              cpu_.posted() ? cpu_.posted()->raised : nullptr),
        timeStampOffset_(-cycles()) {}

  SystemCallError runGuest(VcpuExit &exit) override;
  SystemCallError readState(VcpuStateKind kind, void *state) override;
  SystemCallError writeState(VcpuStateKind kind, const void *state) override;

  void interrupt(uint32_t vector, uint8_t) override {
    apic_.raise(static_cast<uint8_t>(vector));
    auto *posted = cpu_.posted();
    if (!posted) {
      notify();
      return;
    }

    // The processor takes all that are raised at once, so only the first is to tell it.
    auto first = posted->announce();
    notify([first](int processor) {
      if (first) {
        sendIpi(kGuestVector, static_cast<uint32_t>(pcb(processor)->apicId));
      }
    });
  }

  void switchedAway() override;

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

  // Runs the guest until the monitor is to look at it, with `exit` saying why.
  void runUntilExit(VcpuExit &exit);

  // For a guest whose monitor keeps its interrupt controller: whether it would now take what the
  // monitor asked to be told of (kVcpuInterruptWindow and kVcpuNonMaskableWindow), and, with
  // interrupts off just before it runs, asks for an exit when it would.
  bool windowOpen() const;
  void prepareWindows();

  // Waits, halted, for an interrupt the guest would take. False if it must return first.
  bool waitForInterrupt();

  // With interrupts off, just before the guest runs: takes back what switchedAway said, and drops
  // the guest's translations if another of its processors asked for that meanwhile. False if the
  // record's page is not there to say so in.
  bool takeBackPreempted();

  // With interrupts off, around a run. offerEnd lets the guest end the interrupt in service by
  // clearing the byte it returns, or returns null where it may not, and takeEnd takes the offer
  // back, or ends the interrupt if the guest did.
  volatile uint8_t *offerEnd();
  void takeEnd(volatile uint8_t *offer);

  // With interrupts off, just before the guest runs: delivers the interrupt it would take and asks
  // for an exit when it would take one it cannot yet, or leaves both to a processor that does them
  // itself; and has the timer interrupt this processor.
  void prepareInterrupts(uint64_t now);
  void prepareTimer();

  // Deals with the exit that just happened. True if the monitor has to, with `exit` filled in.
  bool handleExit(const GuestExit &stop, VcpuExit &exit);
  bool handlePageFault(const GuestExit &stop, VcpuExit &exit);
  bool handleModelRegister(const GuestExit &stop, VcpuExit &exit);
  void handleCall();
  void handleXsetbv();

  // Whether the register is the interrupt controller's or its timer's, and the monitor keeps it.
  bool monitorKeeps(uint32_t index) const {
    return monitorInterrupts() && ((index == kApicBase) || (index == kTimeStampDeadline) ||
                                   ((index >= kApicFirst) && (index <= kApicLast)));
  }

  Access readModelRegister(uint32_t index, uint64_t &value);
  Access writeModelRegister(uint32_t index, uint64_t value, VcpuExit &exit);

  // Sends the interrupt a command describes to the processors it names.
  void send(uint64_t command);

  // Sends an interrupt to each processor in a 128-bit map, whose first bit is `first`'s, and says
  // how many it reached, or kCallInvalid.
  int64_t sendToMap(const uint64_t (&map)[2], uint64_t first, uint64_t command);

  // The guest waits for another of its processors, which may be waiting for the host's that this
  // one has: lets whatever waits for that run first. Between two instructions.
  void giveWay();

  // What the guest's time stamp counter reads at `now`.
  uint64_t guestTime(uint64_t now) const { return now + timeStampOffset_; }
  void setGuestOffset(uint64_t offset);

  Cpu cpu_;
  GuestApic apic_;

  // Guests' time stamp counters start from zero. Added to cycles().
  uint64_t timeStampOffset_;

  // Whether the guest executed hlt and has had no interrupt since.
  bool halted_ = false;

  // The rest of VcpuParavirtualState.
  uint64_t endOfInterrupt_ = 0;
  uint32_t flags_ = 0;

  // The windows this run is to end at, and the priority class of the interrupt that waits for one,
  // or zero.
  bool interruptWindow_ = false;
  bool nonMaskableWindow_ = false;
  uint8_t windowPriority_ = 0;

  // Whether the stolen time record may say that this processor lost the host's.
  bool preempted_ = false;

  // Whether a switch away from the thread now is one to say so for: the guest has something to run,
  // and is between two instructions. In the middle of one, an address it has translated already may
  // still be used, which a drop of its translations as it next runs comes too late for.
  bool betweenInstructions_ = false;
};

template <typename Cpu> SystemCallError Processor<Cpu>::runGuest(VcpuExit &exit) {
  cpu_.take();
  if (!applyChanges(exit)) {
    return SystemCallError::kInvalid;
  }

  exit = {};
  {
    // Leaves as well if what resolves a fault throws.
    struct Running {
      Processor &processor;
      explicit Running(Processor &processor) : processor(processor) {
        currentThread()->setVcpu(&processor);
      }
      ~Running() {
        processor.betweenInstructions_ = false;
        currentThread()->setVcpu(nullptr);
      }
    } running(*this);
    runUntilExit(exit);
  }

  exit.registers = cpu_.registers();
  if (monitorInterrupts()) {
    exit.taskPriority = cpu_.taskClass();
    exit.accepts = (cpu_.interruptible() ? kVcpuAcceptsInterrupt : 0) |
                   (cpu_.takesNonMaskable() ? kVcpuAcceptsNonMaskable : 0);
  }
  return SystemCallError::kSuccess;
}

template <typename Cpu> void Processor<Cpu>::runUntilExit(VcpuExit &exit) {
  for (;;) {
    betweenInstructions_ = true;
    if (halted_ && !waitForInterrupt()) {
      clearKick();
      exit.reason = VcpuExitReason::kKicked;
      return;
    }
    if (windowOpen()) {
      exit.reason = VcpuExitReason::kInterruptWindow;
      return;
    }

    updateStolenTime();
    asm volatile("cli" ::: "memory");
    if (!enterGuest()) {
      asm volatile("sti" ::: "memory");
      clearKick();
      exit.reason = VcpuExitReason::kKicked;
      return;
    }
    if (!takeBackPreempted()) {
      leaveGuest();
      asm volatile("sti" ::: "memory");
      // Brings the page back, or finds it gone for good.
      if (!currentProcess()->addressSpace().touch(reinterpret_cast<void *>(stolenTime()), 64,
                                                  true)) {
        setStolenTime(0);
        preempted_ = false;
        cpu_.forgetTranslations();
      }
      continue;
    }

    prepareInterrupts(cycles());
    prepareTimer();
    auto *offer = offerEnd();
    auto stop = cpu_.run(monotonicCycleOffset() + timeStampOffset_);
    if (!cpu_.takeBackInterrupts(apic_) && !monitorInterrupts()) {
      // The guest can have changed its task priority through cr8.
      apic_.setTaskClass(cpu_.taskClass());
    }
    takeEnd(offer);
    betweenInstructions_ = stop.kind == GuestExit::Kind::kNone;
    leaveGuest();
    cpu_.allowInterrupts();

    if (handleExit(stop, exit)) {
      return;
    }
  }
}

template <typename Cpu> bool Processor<Cpu>::windowOpen() const {
  return (interruptWindow_ && cpu_.interruptible() &&
          (!windowPriority_ || (windowPriority_ > cpu_.taskClass()))) ||
         (nonMaskableWindow_ && cpu_.takesNonMaskable());
}

template <typename Cpu> void Processor<Cpu>::prepareWindows() {
  if (interruptWindow_) {
    cpu_.openWindow((windowPriority_ > cpu_.taskClass()) ? 0 : windowPriority_);
  } else {
    cpu_.closeWindow();
  }
  cpu_.setNonMaskableWindow(nonMaskableWindow_);
}

template <typename Cpu> void Processor<Cpu>::switchedAway() {
  if (!betweenInstructions_ || preempted_ || !stolenTime()) {
    return;
  }
  if (auto *byte = monitorByte(stolenTime() + kPreemptedByte)) {
    __atomic_fetch_or(byte, kPreempted, __ATOMIC_SEQ_CST);
    preempted_ = true;
  }
}

template <typename Cpu> bool Processor<Cpu>::takeBackPreempted() {
  if (!preempted_) {
    return true;
  }
  auto *byte = monitorByte(stolenTime() + kPreemptedByte);
  if (!byte) {
    return false;
  }

  // A processor that asks does so in one exchange with the kernel's bit still set, after it changed
  // the guest's tables: either this sees the request, or that processor sees the bit clear and
  // interrupts this one.
  preempted_ = false;
  if (__atomic_exchange_n(byte, 0, __ATOMIC_SEQ_CST) & kFlushTranslations) {
    cpu_.forgetTranslations();
  }
  return true;
}

template <typename Cpu> volatile uint8_t *Processor<Cpu>::offerEnd() {
  // Where the processor delivers interrupts, ending one by the register is no exit.
  if (!endOfInterrupt_ || cpu_.posted() || !apic_.endCanWait()) {
    return nullptr;
  }
  volatile auto *byte = monitorByte(endOfInterrupt_);
  if (byte) {
    *byte = 1;
  }
  return byte;
}

template <typename Cpu> void Processor<Cpu>::takeEnd(volatile uint8_t *offer) {
  if (!offer) {
    return;
  }
  if (*offer & 1) {
    *offer = 0;
  } else {
    apic_.end();
  }
}

template <typename Cpu> bool Processor<Cpu>::applyChanges(const VcpuExit &exit) {
  constexpr uint8_t kMostClass = 15;
  if (((exit.changes & kVcpuTaskPriority) && (exit.taskPriority > kMostClass)) ||
      ((exit.changes & kVcpuInterruptWindow) && (exit.windowPriority > kMostClass))) {
    return false;
  }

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

  if (exit.changes & kVcpuTaskPriority) {
    cpu_.setTaskClass(exit.taskPriority);
  }
  if ((exit.changes & kVcpuInterrupt) &&
      (!cpu_.interruptible() || !cpu_.raiseInterrupt(exit.interrupt))) {
    return false;
  }
  if ((exit.changes & kVcpuNonMaskable) && (!cpu_.takesNonMaskable() || !cpu_.raiseNonMaskable())) {
    return false;
  }
  interruptWindow_ = (exit.changes & kVcpuInterruptWindow) != 0;
  nonMaskableWindow_ = (exit.changes & kVcpuNonMaskableWindow) != 0;
  windowPriority_ = exit.windowPriority;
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
      timeout = static_cast<int64_t>(TscRate.microseconds(expiry - now)) + 1;
    }
    betweenInstructions_ = false;
    halt(timeout, [this] { return apic_.deliverable() >= 0; });
    betweenInstructions_ = true;
  }
}

template <typename Cpu> void Processor<Cpu>::prepareInterrupts(uint64_t now) {
  if (monitorInterrupts()) {
    prepareWindows();
    return;
  }

  apic_.update(now);
  if (cpu_.lendInterrupts(apic_)) {
    return;
  }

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
  auto due = TscRate.microseconds(expiry) + 1;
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
    if (!cpu_.interruptsOn() || monitorInterrupts()) {
      exit.reason = VcpuExitReason::kHalted;
      return true;
    }
    halted_ = true;
    return false;

  case GuestExit::Kind::kCall:
    handleCall();
    return false;

  case GuestExit::Kind::kSpin:
    cpu_.skipInstruction();
    giveWay();
    return false;

  case GuestExit::Kind::kXsetbv:
    handleXsetbv();
    return false;

  case GuestExit::Kind::kIllegalVector:
    apic_.write(GuestApic::kSelfInterrupt, 0, cycles());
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
  if (monitorKeeps(index)) {
    return Access::kMonitor;
  }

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
  if (monitorKeeps(index)) {
    return Access::kMonitor;
  }

  auto answer = [](bool taken) { return taken ? Access::kDone : Access::kRefused; };
  auto now = cycles();
  switch (index) {
  case kTimeStampCounter:
    setGuestOffset(value - now);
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

template <typename Cpu>
int64_t Processor<Cpu>::sendToMap(const uint64_t (&map)[2], uint64_t first, uint64_t command) {
  // The vector, its delivery mode, and the level and trigger mode, which do nothing here.
  constexpr uint64_t kBits = 0xc7ff;
  if (command & ~kBits) {
    return kCallInvalid;
  }

  // An interrupt that is not an ordinary one, such as a non-maskable one, reaches none of them.
  auto vector = static_cast<uint8_t>(command);
  auto limit = guest().vcpuLimit();
  if (((command >> 8) & 7) || (vector < GuestApic::kFirstVector) || (first >= limit)) {
    return 0;
  }

  int64_t reached = 0;
  for (unsigned word = 0; word < 2; ++word) {
    for (auto bits = map[word]; bits; bits &= bits - 1) {
      auto id = first + word * 64 + static_cast<unsigned>(__builtin_ctzll(bits));
      if (id >= limit) {
        break;
      }
      if (auto target = guest().vcpu(static_cast<uint32_t>(id))) {
        target->interrupt(vector, 0);
        ++reached;
      }
    }
  }
  return reached;
}

template <typename Cpu> void Processor<Cpu>::giveWay() {
  betweenInstructions_ = true;
  Thread::yield();
}

template <typename Cpu> void Processor<Cpu>::handleCall() {
  if (!(flags_ & kVcpuCalls)) {
    cpu_.raiseException(GuestEvent::kInvalidOpcode);
    return;
  }

  // KVM's convention: the call in rax, its arguments in rbx, rcx, rdx and rsi, and the answer in
  // rax.
  auto &registers = cpu_.registers();
  int64_t answer = kCallUnknown;
  if (!cpu_.privileged()) {
    answer = kCallNotPermitted;
  } else if (registers.rax == kSendInterrupts) {
    answer = sendToMap({registers.rbx, registers.rcx}, registers.rdx, registers.rsi);
  }
  registers.rax = static_cast<uint64_t>(answer);
  cpu_.skipInstruction();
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

template <typename Cpu> void Processor<Cpu>::setGuestOffset(uint64_t offset) {
  auto now = cycles();
  timeStampOffset_ = offset;
  apic_.countChanged(guestTime(now), now);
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
    system.countOffset = timeStampOffset_;
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kVector:
    readVectorState(cpu_.vectors(), *static_cast<VcpuVectorState *>(state));
    return SystemCallError::kSuccess;

  case VcpuStateKind::kParavirtual:
    *static_cast<VcpuParavirtualState *>(state) = {stolenTime(), endOfInterrupt_, flags_, 0};
    return SystemCallError::kSuccess;

  case VcpuStateKind::kInterrupts: {
    auto &interrupts = *static_cast<VcpuInterruptState *>(state);
    interrupts = {};
    if (monitorInterrupts()) {
      interrupts.taskPriority = uint32_t{cpu_.taskClass()} << 4;
    } else {
      apic_.save(interrupts, timeStampOffset_);
    }
    interrupts.flags = (halted_ ? kVcpuHalted : 0) |
                       (cpu_.interruptShadow() ? kVcpuInterruptShadow : 0) |
                       (cpu_.nonMaskableBlocked() ? kVcpuNonMaskableBlocked : 0);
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
    setGuestOffset(system.countOffset);
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kVector:
    return writeVectorState(cpu_.vectors(), *static_cast<const VcpuVectorState *>(state))
               ? SystemCallError::kSuccess
               : SystemCallError::kInvalid;

  case VcpuStateKind::kParavirtual: {
    const auto &paravirtual = *static_cast<const VcpuParavirtualState *>(state);
    if (!validStolenTime(paravirtual.stolenTime) || (paravirtual.endOfInterrupt & 3) ||
        !isUserRange(reinterpret_cast<void *>(paravirtual.endOfInterrupt), 4) ||
        (paravirtual.flags & ~kVcpuCalls) || paravirtual.reserved ||
        // These are for the interrupt controller the kernel keeps.
        (monitorInterrupts() && (paravirtual.endOfInterrupt || paravirtual.flags))) {
      return SystemCallError::kInvalid;
    }

    // The record left may hold a request that this processor drop its translations, and the one
    // taken up, if a saved guest's, that it lost its processor.
    if (paravirtual.stolenTime != stolenTime()) {
      setStolenTime(paravirtual.stolenTime);
      preempted_ = paravirtual.stolenTime != 0;
      cpu_.forgetTranslations();
    }
    endOfInterrupt_ = paravirtual.endOfInterrupt;
    flags_ = paravirtual.flags;
    return SystemCallError::kSuccess;
  }

  case VcpuStateKind::kInterrupts: {
    const auto &interrupts = *static_cast<const VcpuInterruptState *>(state);
    auto flags =
        kVcpuInterruptShadow | kVcpuNonMaskableBlocked | (monitorInterrupts() ? 0 : kVcpuHalted);
    if ((interrupts.flags & ~flags) || !GuestEvent::valid(interrupts.event, monitorInterrupts()) ||
        (monitorInterrupts() ? (interrupts.taskPriority > 0xff)
                             : !apic_.restore(interrupts, timeStampOffset_))) {
      return SystemCallError::kInvalid;
    }
    if (monitorInterrupts()) {
      cpu_.setTaskClass(static_cast<uint8_t>(interrupts.taskPriority >> 4));
    }
    cpu_.setEvent(interrupts.event);
    cpu_.setNonMaskableBlocked(interrupts.flags & kVcpuNonMaskableBlocked);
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

// AMD's nested tables have a process's format, in which a block cannot be write-combining
// (Pte::mediumPage).
bool guestBlocksSupported(MemoryCache cache) {
  return (guestExtension() == GuestExtension::kVmx)
             ? Vmx::hasBlocks()
             : (Svm::hasBlocks() && (cache != MemoryCache::kWriteCombining));
}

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

void unloadGuest(Thread *outgoing) {
  if (auto *vcpu = outgoing ? outgoing->vcpu() : nullptr) {
    vcpu->switchedAway();
  }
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
