/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD's virtualization extensions
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/cpuid.h>
#include <arch/msr.h>
#include <arch/svm.h>
#include <atomic>
#include <cstring>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/processor.h>
#include <utility>

namespace desktop::kernel {

// svm.S.
void svmSwitch(SvmSwitch *context);

// What one processor needs to run guests. Only that processor uses its own, with interrupts off.
struct Svm::Processor {
  // A machine with more processors runs no guests.
  static constexpr unsigned kMost = 64;
  static Processor All[kMost];

  // Where VMRUN keeps the host's registers, and where svmSwitch keeps the others with VMSAVE.
  physaddr_t save;
  physaddr_t host;

  // Address space identifiers are given out in order, and all of them again, after a flush, once
  // they run out. `generation` counts those rounds, and an identifier from an earlier one is no
  // longer its holder's. Zero is the host's.
  uint32_t nextAsid;
  uint32_t asidLimit;
  uint64_t generation;

  // Gives SVM its registers, and no identifier anyone has been given yet.
  void turnOn() {
    writeMsr(kEferRegister, readMsr(kEferRegister) | kEferSvm);
    writeMsr(kSaveRegister, save);
    ++generation;
    nextAsid = asidLimit;
  }

  static constexpr uint32_t kEferRegister = 0xc0000080;
  static constexpr uint32_t kSaveRegister = 0xc0010117;
};

Svm::Processor Svm::Processor::All[kMost];

namespace {
constexpr uint32_t kTimeStampAuxRegister = 0xc0000103;

// The bits of dr7 that turn a breakpoint on.
constexpr uint64_t kBreakpointsOn = 0xff;

constexpr uint16_t kAllRegisters = 0xffff;

// What the boot processor has, which the others are taken to have too.
bool HasNextInstruction;
bool HasTimeStampAux;
bool HasPauseFilter;
bool HasBlocks;

// What a guest may reach without an exit: no port, and of the model-specific registers those that
// VMLOAD and VMSAVE switch. The same for every guest. A set bit is an exit.
physaddr_t PortPermissions;
physaddr_t RegisterPermissions;

void createPermissions() {
  PortPermissions = allocatePages(2, false);
  memset(physicalAddressToVirtual(PortPermissions), 0xff, 4 * kPageSize);

  RegisterPermissions = allocatePages(1, false);
  auto *bits = static_cast<uint8_t *>(physicalAddressToVirtual(RegisterPermissions));
  memset(bits, 0xff, 2 * kPageSize);

  // Two bits a register, in 2 KB for each range of 0x2000: the one at zero, then the one at
  // 0xc0000000.
  constexpr uint32_t kSysenter[] = {0x174, 0x175, 0x176};
  constexpr uint32_t kExtended[] = {0x81, 0x82, 0x83, 0x84, 0x100, 0x101, 0x102};
  auto pass = [bits](size_t range, uint32_t index) {
    bits[range * 0x800 + index / 4] &= static_cast<uint8_t>(~(3u << ((index % 4) * 2)));
  };
  for (auto index : kSysenter) {
    pass(0, index);
  }
  for (auto index : kExtended) {
    pass(1, index);
  }
}

constexpr uint32_t kSvmFeatures = 0x8000000a;

// Why this processor cannot run guests, or null. `asids` receives how many address space
// identifiers it has.
const char *missing(uint32_t &asids) {
  constexpr uint32_t kNestedPaging = 1u << 0;
  constexpr uint32_t kVmCr = 0xc0010114;
  constexpr uint64_t kVmCrDisabled = 1u << 4;

  if (!Svm::present()) {
    return "the processor has no SVM";
  }

  auto features = cpuid(kSvmFeatures);
  asids = features.ebx;
  if (!(features.edx & kNestedPaging) || (asids < 2)) {
    return "the processor has no nested paging";
  }
  if (readMsr(kVmCr) & kVmCrDisabled) {
    return "the firmware has turned SVM off";
  }
  return nullptr;
}

// The bit that intercepts an instruction or interrupt, in the word for its group of 32 exit codes.
constexpr uint32_t intercept(Svm::Exit exit) { return 1u << (exit & 0x1f); }
} // namespace

bool Svm::hasBlocks() { return HasBlocks; }

bool Svm::present() {
  constexpr uint32_t kSvm = 1u << 2;
  return (cpuid(0x80000000).eax >= kSvmFeatures) && (cpuid(0x80000001).ecx & kSvm);
}

bool Svm::initializeProcessor() {
  auto number = currentPcb()->number;
  uint32_t asids = 0;
  auto *reason = (number < Processor::kMost) ? missing(asids) : "there are too many processors";
  if (reason) {
    reportPrintf("Guests: off, %s", reason);
    return false;
  }

  if (number == 0) {
    constexpr uint32_t kNextInstruction = 1u << 3;
    constexpr uint32_t kRdtscp = 1u << 27;
    constexpr uint32_t kPauseFilter = (1u << 10) | (1u << 12);
    HasNextInstruction = cpuid(0x8000000a).edx & kNextInstruction;
    HasTimeStampAux = cpuid(0x80000001).edx & kRdtscp;
    HasPauseFilter = (cpuid(0x8000000a).edx & kPauseFilter) == kPauseFilter;
    HasBlocks = commandLineNumber("guestlarge", 1);
    createPermissions();
    reportPrintf("Guests: SVM, %u address space identifiers, 2 MB pages %s", asids,
                 HasBlocks ? "on" : "off");
  }

  auto &processor = Processor::All[number];
  processor.save = allocatePage(true);
  processor.host = allocatePage(true);
  processor.asidLimit = asids;
  processor.turnOn();
  return true;
}

void Svm::resumeProcessor() { Processor::All[currentPcb()->number].turnOn(); }

Svm::Svm(const UserTables &memory, bool) : memory_(memory) {
  auto control = allocatePage(true);
  try {
    vectorsPage_ = allocatePage(true);
  } catch (...) {
    freePage(control);
    throw;
  }

  vmcb_ = static_cast<Vmcb *>(physicalAddressToVirtual(control));
  switch_.guest = control;
  switch_.vectors = static_cast<FpuState *>(physicalAddressToVirtual(vectorsPage_));

  vmcb_->interceptDebugReads = kAllRegisters;
  vmcb_->interceptDebugWrites = kAllRegisters;
  vmcb_->interceptExceptions = (1u << GuestEvent::kDebug) | (1u << GuestEvent::kAlignmentCheck) |
                               (1u << GuestEvent::kMachineCheck);
  vmcb_->interceptInstructions[0] =
      intercept(kInterrupt) | intercept(kNonMaskable) | intercept(kManagement) | intercept(kInit) |
      intercept(kRdpmc) | intercept(kCpuid) | intercept(kInvd) | intercept(kHlt) |
      intercept(kInvlpga) | intercept(kPort) | intercept(kMsr) | intercept(kShutdown);
  vmcb_->interceptInstructions[1] = intercept(kVmrun) | intercept(kVmmcall) | intercept(kVmload) |
                                    intercept(kVmsave) | intercept(kStgi) | intercept(kClgi) |
                                    intercept(kSkinit) | intercept(kWbinvd) | intercept(kMonitor) |
                                    intercept(kMwait) | intercept(kMwaitConditional) |
                                    intercept(kXsetbv) | intercept(kRdpru);
  if (HasPauseFilter) {
    // As KVM has them: some tens of microseconds of spinning.
    vmcb_->interceptInstructions[0] |= intercept(kPause);
    vmcb_->pauseCount = 3000;
    vmcb_->pauseThreshold = 128;
  }
  vmcb_->portPermissions = PortPermissions;
  vmcb_->registerPermissions = RegisterPermissions;
  vmcb_->nestedControl = 1;
  vmcb_->nestedRoot = memory_.root;
  reset();
}

Svm::~Svm() {
  freePage(switch_.guest);
  freePage(vectorsPage_);
}

void Svm::reset() {
  switch_.registers = {};
  switch_.registers.rip = 0xfff0;
  switch_.registers.rflags = 2;
  switch_.xcr0 = 1;
  event_ = 0;
  vmcb_->interruptShadow = 0;
  // Set whole: after a refused entry this may have lost the masking, without which a guest with its
  // interrupts off would hold off the host's as well.
  vmcb_->interruptControl = kVirtualMasking;
  vmcb_->interceptInstructions[0] &= ~intercept(kWindow);
  setNonMaskableBlocked(false);
  nonMaskableWindow_ = false;

  resetGuestVectors(*switch_.vectors);
  [[maybe_unused]] auto written = writeSystem(guestResetState());
  assert(written);
}

void Svm::chooseAsid(Processor &processor) {
  constexpr uint32_t kFlushAll = 1;

  auto memoryGeneration = memory_.tag.generation.load();
  vmcb_->flush = 0;
  if ((processor_ == &processor) && (asidGeneration_ == processor.generation) &&
      (memoryGeneration_ == memoryGeneration)) {
    return;
  }

  if (processor.nextAsid >= processor.asidLimit) {
    ++processor.generation;
    processor.nextAsid = 1;
    vmcb_->flush = kFlushAll;
  }
  vmcb_->asid = processor.nextAsid++;
  processor_ = &processor;
  asidGeneration_ = processor.generation;
  memoryGeneration_ = memoryGeneration;
}

GuestExit Svm::run(uint64_t timeStampOffset) {
  auto *block = currentPcb();
  auto &processor = Processor::All[block->number];

  // Named before chooseAsid reads how often the memory's translations were invalidated; see
  // processorsUsing in paging.cpp.
  block->guestTables.store(memory_.root);
  chooseAsid(processor);

  auto &registers = switch_.registers;
  vmcb_->rax = registers.rax;
  vmcb_->rsp = registers.rsp;
  vmcb_->rip = registers.rip;
  vmcb_->rflags = registers.rflags;
  vmcb_->timeStampOffset = timeStampOffset;
  if (handling_ == Handling::kReturning && nonMaskableWindow_) {
    openWindow(0);
  }
  vmcb_->enterEvent = std::exchange(event_, 0);
  if (((vmcb_->enterEvent & GuestEvent::kTypeMask) == GuestEvent::kNonMaskable) &&
      (vmcb_->enterEvent & GuestEvent::kValid)) {
    setNonMaskableBlocked(true);
  }
  switch_.host = processor.host;

  if (timeStampAux_) {
    writeMsr(kTimeStampAuxRegister, timeStampAux_);
  }
  if (debugOn_) {
    loadDebugRegisters();
  }

  svmSwitch(&switch_);

  if (debugOn_) {
    saveDebugRegisters();
  }
  if (vmcb_->dr6 != kGuestInitialDr6) {
    asm volatile("mov %0, %%dr6" ::"r"(kGuestInitialDr6));
  }
  if (timeStampAux_) {
    // Zero is the host's, and what rdtscp gives every program.
    writeMsr(kTimeStampAuxRegister, 0);
  }

  registers.rax = vmcb_->rax;
  registers.rsp = vmcb_->rsp;
  registers.rip = vmcb_->rip;
  registers.rflags = vmcb_->rflags;
  keepInterruptedEvent();
  lookForReturn();
  block->guestTables.store(0);

  // The processor drops a machine check it exits for, where it keeps an interrupt.
  if (vmcb_->exitCode == kException + GuestEvent::kMachineCheck) {
    asm volatile("int $0x12" ::: "memory");
  }
  return classify();
}

void Svm::keepInterruptedEvent() {
  if (GuestEvent::kept(vmcb_->exitEvent)) {
    event_ = vmcb_->exitEvent;
  }
}

GuestExit Svm::classify() {
  GuestExit exit;
  switch (auto code = vmcb_->exitCode) {
  case kInterrupt:
  case kNonMaskable:
  case kManagement:
  case kInit:
  case kException + GuestEvent::kMachineCheck:
    // The host's, and taken by now or once interrupts are on.
    return exit;

  case kException + GuestEvent::kDebug:
  case kException + GuestEvent::kAlignmentCheck:
    returnException();
    return exit;

  case kWindow:
    windowOpened();
    return exit;

  case kNestedPageFault: {
    constexpr uint64_t kWrite = 1u << 1;
    constexpr uint64_t kFetch = 1u << 4;
    constexpr uint64_t kPageTable = uint64_t{1} << 33;
    auto error = vmcb_->exitInformation[0];
    exit.kind = GuestExit::Kind::kMemory;
    exit.address = vmcb_->exitInformation[1];
    exit.access = ((error & kWrite) ? kVcpuAccessWrite : 0) |
                  ((error & kFetch) ? kVcpuAccessFetch : 0) |
                  ((error & kPageTable) ? kVcpuAccessPageTable : 0);
    return exit;
  }

  case kPort: {
    constexpr uint64_t kIn = 1u << 0;
    constexpr uint64_t kString = 1u << 2;
    constexpr uint64_t kRepeat = 1u << 3;
    auto information = vmcb_->exitInformation[0];
    exit.kind = GuestExit::Kind::kPort;
    exit.port = static_cast<uint16_t>(information >> 16);
    exit.size = (information >> 4) & 7;
    exit.access = ((information & kIn) ? 0 : kVcpuAccessWrite) |
                  ((information & kString) ? kVcpuAccessString : 0) |
                  ((information & kRepeat) ? kVcpuAccessRepeat : 0);
    return exit;
  }

  case kMsr:
    exit.kind = GuestExit::Kind::kModelRegister;
    exit.access = (vmcb_->exitInformation[0] == 1) ? kVcpuAccessWrite : 0;
    return exit;

  case kCpuid:
    exit.kind = GuestExit::Kind::kIdentity;
    return exit;

  case kHlt:
    exit.kind = GuestExit::Kind::kHalt;
    return exit;

  case kVmmcall:
    exit.kind = GuestExit::Kind::kCall;
    return exit;

  case kPause:
    exit.kind = GuestExit::Kind::kSpin;
    return exit;

  case kIret:
    returning();
    return exit;

  case kXsetbv:
    exit.kind = GuestExit::Kind::kXsetbv;
    return exit;

  case kInvd:
  case kWbinvd:
    // The processor keeps its caches coherent with everything a guest can reach.
    skipInstruction();
    return exit;

  case kRdpmc:
    raiseException(GuestEvent::kGeneralProtection, 0);
    return exit;

  case kShutdown:
    // What the processor leaves in the control block after one is undefined.
    reset();
    exit.kind = GuestExit::Kind::kShutdown;
    return exit;

  case kInvalid:
    // Nor does it say what it leaves after refusing to enter, which may be the host's registers.
    reset();
    exit.kind = GuestExit::Kind::kInvalidState;
    return exit;

  default:
    if ((code >= kReadDebug) && (code < kException)) {
      enableDebugRegisters();
      return exit;
    }

    // What is left are the instructions of SVM itself and the monitor and mwait pair, none of which
    // a guest has.
    raiseException(GuestEvent::kInvalidOpcode);
    return exit;
  }
}

void Svm::setRegisters(const VcpuGeneralState &state) {
  constexpr uint64_t kFlags = 0x3f7fd5;
  constexpr uint64_t kAlwaysSet = 2;

  // What holds interrupts back for one instruction is over once that instruction is.
  if (state.rip != switch_.registers.rip) {
    vmcb_->interruptShadow = 0;
  }
  switch_.registers = state;
  switch_.registers.rflags = (state.rflags & kFlags) | kAlwaysSet;
}

void Svm::readSystem(VcpuSystemState &state) const {
  state = {};
  state.cs = vmcb_->cs;
  state.ds = vmcb_->ds;
  state.es = vmcb_->es;
  state.fs = vmcb_->fs;
  state.gs = vmcb_->gs;
  state.ss = vmcb_->ss;
  state.tr = vmcb_->tr;
  state.ldtr = vmcb_->ldtr;
  state.gdtr = vmcb_->gdtr;
  state.idtr = vmcb_->idtr;

  // The processor keeps the privilege level apart from the stack segment it belongs to.
  constexpr unsigned kPrivilegeShift = 5;
  state.ss.attributes = static_cast<uint16_t>((state.ss.attributes & ~(3u << kPrivilegeShift)) |
                                              (vmcb_->privilege << kPrivilegeShift));

  state.cr0 = vmcb_->cr0;
  state.cr2 = vmcb_->cr2;
  state.cr3 = vmcb_->cr3;
  state.cr4 = vmcb_->cr4;
  state.efer = efer();
  state.xcr0 = switch_.xcr0;
  state.pat = vmcb_->pat;
  memcpy(state.dr, debug_, sizeof(state.dr));
  state.dr6 = vmcb_->dr6;
  state.dr7 = vmcb_->dr7;
  state.star = vmcb_->star;
  state.lstar = vmcb_->lstar;
  state.cstar = vmcb_->cstar;
  state.sfmask = vmcb_->sfmask;
  state.kernelGsBase = vmcb_->kernelGsBase;
  state.sysenterCs = vmcb_->sysenterCs;
  state.sysenterEsp = vmcb_->sysenterEsp;
  state.sysenterEip = vmcb_->sysenterEip;
  state.timeStampCounterAux = timeStampAux_;
}

bool Svm::writeSystem(const VcpuSystemState &state) {
  // VMRUN checks the control registers and refuses a guest whose do not fit together. What VMLOAD
  // and this class load are not its to check.
  constexpr uint64_t kEferBits =
      kEferSyscall | kEferLongMode | kEferLongModeActive | kEferNoExecute;
  const uint64_t addresses[] = {
      state.cs.base, state.ds.base, state.es.base,      state.fs.base,     state.gs.base,
      state.ss.base, state.tr.base, state.ldtr.base,    state.gdtr.base,   state.idtr.base,
      state.lstar,   state.cstar,   state.kernelGsBase, state.sysenterEsp, state.sysenterEip};
  for (auto address : addresses) {
    if (!isCanonical(address)) {
      return false;
    }
  }
  if ((state.efer & ~kEferBits) || !isXcr0(state.xcr0) || !isPageAttributes(state.pat) ||
      (state.cr0 >> 32) || (state.dr6 >> 32) || (state.dr7 >> 32) || (state.sfmask >> 32) ||
      !setTimeStampAux(state.timeStampCounterAux)) {
    return false;
  }

  vmcb_->cs = state.cs;
  vmcb_->ds = state.ds;
  vmcb_->es = state.es;
  vmcb_->fs = state.fs;
  vmcb_->gs = state.gs;
  vmcb_->ss = state.ss;
  vmcb_->tr = state.tr;
  vmcb_->ldtr = state.ldtr;
  vmcb_->gdtr = state.gdtr;
  vmcb_->idtr = state.idtr;
  vmcb_->privilege = (state.ss.attributes >> 5) & 3;
  vmcb_->cr0 = state.cr0;
  vmcb_->cr2 = state.cr2;
  vmcb_->cr3 = state.cr3;
  vmcb_->cr4 = state.cr4;
  vmcb_->efer = state.efer | kEferSvm;
  switch_.xcr0 = state.xcr0;
  vmcb_->pat = state.pat;
  memcpy(debug_, state.dr, sizeof(debug_));
  vmcb_->dr6 = state.dr6;
  vmcb_->dr7 = state.dr7;
  if (state.dr7 & kBreakpointsOn) {
    enableDebugRegisters();
  }
  vmcb_->star = state.star;
  vmcb_->lstar = state.lstar;
  vmcb_->cstar = state.cstar;
  vmcb_->sfmask = state.sfmask;
  vmcb_->kernelGsBase = state.kernelGsBase;
  vmcb_->sysenterCs = state.sysenterCs;
  vmcb_->sysenterEsp = state.sysenterEsp;
  vmcb_->sysenterEip = state.sysenterEip;
  return true;
}

bool Svm::setXcr0(uint64_t value) {
  if (!isXcr0(value)) {
    return false;
  }
  switch_.xcr0 = value;
  return true;
}

bool Svm::setPat(uint64_t value) {
  if (!isPageAttributes(value)) {
    return false;
  }
  vmcb_->pat = value;
  return true;
}

bool Svm::setEfer(uint64_t value) {
  // The processor keeps the active bit itself, and takes a write of what was read.
  constexpr uint64_t kWritable = kEferSyscall | kEferLongMode | kEferNoExecute;
  constexpr uint64_t kPaging = 1u << 31;

  auto changed = (value ^ efer()) & ~kEferLongModeActive;
  if ((changed & ~kWritable) || ((changed & kEferLongMode) && (vmcb_->cr0 & kPaging))) {
    return false;
  }
  vmcb_->efer ^= changed;
  return true;
}

bool Svm::setCstar(uint64_t value) {
  if (!isCanonical(value)) {
    return false;
  }
  vmcb_->cstar = value;
  return true;
}

bool Svm::setTimeStampAux(uint64_t value) {
  if ((value >> 32) || (value && !HasTimeStampAux)) {
    return false;
  }
  timeStampAux_ = value;
  return true;
}

void Svm::returnException() {
  // Set in dr7 by whoever debugs the debugger, and cleared on the way to a handler.
  constexpr uint64_t kGeneralDetect = 1u << 13;

  auto vector = static_cast<uint8_t>(vmcb_->exitCode - kException);
  event_ = 0;
  if (vector == GuestEvent::kAlignmentCheck) {
    raiseException(vector, 0);
    return;
  }

  // dr6 already says why.
  vmcb_->dr7 &= ~kGeneralDetect;
  raiseException(vector);
}

void Svm::closeWindow() {
  vmcb_->interruptControl &=
      ~(kWindowRequest | kWindowAnyPriority | (kTaskClass << kWindowPriorityShift));
  vmcb_->interceptInstructions[0] &= ~intercept(kWindow);
}

void Svm::openWindow(uint8_t priority) {
  closeWindow();
  windowPriority_ = priority;
  uint32_t at = (priority && windowInclusive_) ? (priority - 1) : priority;
  vmcb_->interruptControl |=
      kWindowRequest | (priority ? (at << kWindowPriorityShift) : kWindowAnyPriority);
  vmcb_->interceptInstructions[0] |= intercept(kWindow);
}

void Svm::setNonMaskableBlocked(bool on) {
  handling_ = on ? Handling::kInHandler : Handling::kNone;
  if (on) {
    vmcb_->interceptInstructions[0] |= intercept(kIret);
  } else {
    vmcb_->interceptInstructions[0] &= ~intercept(kIret);
  }
}

void Svm::returning() {
  handling_ = Handling::kReturning;
  returnFrom_ = switch_.registers.rip;
  vmcb_->interceptInstructions[0] &= ~intercept(kIret);
}

void Svm::lookForReturn() {
  if ((handling_ == Handling::kReturning) && (switch_.registers.rip != returnFrom_)) {
    handling_ = Handling::kNone;
  }
}

void Svm::windowOpened() {
  if (windowPriority_ && (taskClass() >= windowPriority_)) {
    windowInclusive_ = true;
  }
}

unsigned Svm::instruction(uint8_t (&bytes)[15]) const {
  auto length = std::min<unsigned>(vmcb_->instructionLength & 0xf, sizeof(bytes));
  memcpy(bytes, vmcb_->instruction, length);
  return length;
}

uint64_t Svm::nextInstruction() const {
  if (vmcb_->exitCode == kPort) {
    return vmcb_->exitInformation[1];
  }
  if (HasNextInstruction) {
    return vmcb_->nextInstruction;
  }

  // Without prefixes, which none of these has a use for.
  unsigned length = 0;
  switch (vmcb_->exitCode) {
  case kHlt:
    length = 1;
    break;
  case kCpuid:
  case kMsr:
  case kInvd:
  case kWbinvd:
  case kPause:
    length = 2;
    break;
  case kVmmcall:
  case kXsetbv:
    length = 3;
    break;
  }
  return switch_.registers.rip + length;
}

void Svm::skipInstruction() {
  switch_.registers.rip = nextInstruction();
  vmcb_->interruptShadow = 0;
}

void Svm::enableDebugRegisters() {
  debugOn_ = true;
  vmcb_->interceptDebugReads = 0;
  vmcb_->interceptDebugWrites = 0;
}

void Svm::loadDebugRegisters() {
  asm volatile("mov %0, %%dr0" ::"r"(debug_[0]));
  asm volatile("mov %0, %%dr1" ::"r"(debug_[1]));
  asm volatile("mov %0, %%dr2" ::"r"(debug_[2]));
  asm volatile("mov %0, %%dr3" ::"r"(debug_[3]));
}

void Svm::saveDebugRegisters() {
  asm volatile("mov %%dr0, %0" : "=r"(debug_[0]));
  asm volatile("mov %%dr1, %0" : "=r"(debug_[1]));
  asm volatile("mov %%dr2, %0" : "=r"(debug_[2]));
  asm volatile("mov %%dr3, %0" : "=r"(debug_[3]));
  asm volatile("mov %0, %%dr7" ::"r"(kGuestInitialDr7));

  if (!(vmcb_->dr7 & kBreakpointsOn)) {
    debugOn_ = false;
    vmcb_->interceptDebugReads = kAllRegisters;
    vmcb_->interceptDebugWrites = kAllRegisters;
  }
}
} // namespace desktop::kernel
