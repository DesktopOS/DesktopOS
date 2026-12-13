/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AMD's virtualization extensions
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/context.h>
#include <base/system/guest.h>
#include <boost/core/noncopyable.hpp>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/memory.h>
#include <kernel/user_tables.h>

// SVM: the control block that holds a guest processor, the processor's part in running one, and the
// switch between host and guest. What a guest's exits mean is in guest.cpp. Field offsets, bits and
// exit codes are from AMD64 Architecture Programmer's Manual, volume 2, appendices B and C.

namespace desktop::kernel {

// The registers the control block's state save area and VcpuSegment agree on the layout of.
static_assert(sizeof(VcpuSegment) == 16);

// A virtual machine control block (VMCB).
struct Vmcb {
  uint16_t interceptControlReads;
  uint16_t interceptControlWrites;
  uint16_t interceptDebugReads;
  uint16_t interceptDebugWrites;
  uint32_t interceptExceptions;

  // Bit n is exit code 0x60 + n, then 0x80 + n.
  uint32_t interceptInstructions[2];
  uint8_t reserved0[0x40 - 0x14];

  physaddr_t portPermissions;
  physaddr_t registerPermissions;
  uint64_t timeStampOffset;
  uint32_t asid;
  uint32_t flush;
  uint32_t interruptControl;
  uint32_t interruptVector;
  uint64_t interruptShadow;
  uint64_t exitCode;
  uint64_t exitInformation[2];

  // The event whose delivery the exit interrupted, and the one to deliver on entry.
  uint64_t exitEvent;
  uint64_t nestedControl;
  uint8_t reserved1[0xa8 - 0x98];
  uint64_t enterEvent;
  physaddr_t nestedRoot;
  uint64_t branchControl;

  // Which fields the processor may keep from the last time it ran this. Always none.
  uint64_t clean;
  uint64_t nextInstruction;
  uint8_t instructionLength;
  uint8_t instruction[15];
  uint8_t reserved2[0x400 - 0xe0];

  // The state save area.
  VcpuSegment es;
  VcpuSegment cs;
  VcpuSegment ss;
  VcpuSegment ds;
  VcpuSegment fs;
  VcpuSegment gs;
  VcpuSegment gdtr;
  VcpuSegment ldtr;
  VcpuSegment idtr;
  VcpuSegment tr;
  uint8_t reserved3[0x4cb - 0x4a0];
  uint8_t privilege;
  uint32_t reserved4;
  uint64_t efer;
  uint8_t reserved5[0x548 - 0x4d8];
  uint64_t cr4;
  uint64_t cr3;
  uint64_t cr0;
  uint64_t dr7;
  uint64_t dr6;
  uint64_t rflags;
  uint64_t rip;
  uint8_t reserved6[0x5d8 - 0x580];
  uint64_t rsp;
  uint8_t reserved7[0x5f8 - 0x5e0];
  uint64_t rax;
  uint64_t star;
  uint64_t lstar;
  uint64_t cstar;
  uint64_t sfmask;
  uint64_t kernelGsBase;
  uint64_t sysenterCs;
  uint64_t sysenterEsp;
  uint64_t sysenterEip;
  uint64_t cr2;
  uint8_t reserved8[0x668 - 0x648];
  uint64_t pat;
  uint8_t reserved9[0x1000 - 0x670];
};

static_assert(offsetof(Vmcb, interceptInstructions) == 0x0c);
static_assert(offsetof(Vmcb, portPermissions) == 0x40);
static_assert(offsetof(Vmcb, asid) == 0x58);
static_assert(offsetof(Vmcb, exitCode) == 0x70);
static_assert(offsetof(Vmcb, exitEvent) == 0x88);
static_assert(offsetof(Vmcb, nestedControl) == 0x90);
static_assert(offsetof(Vmcb, enterEvent) == 0xa8);
static_assert(offsetof(Vmcb, nestedRoot) == 0xb0);
static_assert(offsetof(Vmcb, nextInstruction) == 0xc8);
static_assert(offsetof(Vmcb, es) == 0x400);
static_assert(offsetof(Vmcb, privilege) == 0x4cb);
static_assert(offsetof(Vmcb, efer) == 0x4d0);
static_assert(offsetof(Vmcb, cr4) == 0x548);
static_assert(offsetof(Vmcb, rip) == 0x578);
static_assert(offsetof(Vmcb, rsp) == 0x5d8);
static_assert(offsetof(Vmcb, rax) == 0x5f8);
static_assert(offsetof(Vmcb, cr2) == 0x640);
static_assert(offsetof(Vmcb, pat) == 0x668);
static_assert(sizeof(Vmcb) == 0x1000);

// What svmSwitch (svm.S) works from. Everything else it needs is in the control blocks.
struct SvmSwitch {
  // The guest's control block, and this processor's for the host registers VMRUN leaves alone.
  physaddr_t guest;
  physaddr_t host;

  // The guest's x87 and vector registers, and which of them it has on.
  FpuState *vectors;
  uint64_t xcr0;

  // rax, rsp, rip and rflags are in the control block for the switch.
  VcpuGeneralState registers;
};

// One guest processor, as the hardware holds it.
class Svm : private boost::noncopyable {
public:
  // Exit codes. Instructions and interrupts from kInterrupt on are intercepted by the bit of the
  // same number; see Vmcb::interceptInstructions.
  enum Exit : uint64_t {
    kReadDebug = 0x20,
    kWriteDebug = 0x30,
    kException = 0x40,
    kInterrupt = 0x60,
    kNonMaskable = 0x61,
    kManagement = 0x62,
    kInit = 0x63,
    kWindow = 0x64,
    kRdpmc = 0x6f,
    kCpuid = 0x72,
    kInvd = 0x76,
    kHlt = 0x78,
    kInvlpga = 0x7a,
    kPort = 0x7b,
    kMsr = 0x7c,
    kShutdown = 0x7f,
    kVmrun = 0x80,
    kVmmcall = 0x81,
    kVmload = 0x82,
    kVmsave = 0x83,
    kStgi = 0x84,
    kClgi = 0x85,
    kSkinit = 0x86,
    kWbinvd = 0x89,
    kMonitor = 0x8a,
    kMwait = 0x8b,
    kMwaitConditional = 0x8c,
    kXsetbv = 0x8d,
    kRdpru = 0x8e,
    kNestedPageFault = 0x400,
    kInvalid = ~uint64_t{0},
  };

  // Vectors of the exceptions raised or intercepted here.
  static constexpr uint8_t kDebug = 1;
  static constexpr uint8_t kInvalidOpcode = 6;
  static constexpr uint8_t kGeneralProtection = 13;
  static constexpr uint8_t kAlignmentCheck = 17;
  static constexpr uint8_t kMachineCheck = 18;

  // Registers of the model-specific kind that a guest reaches without an exit, or that are kept in
  // the control block.
  static constexpr uint64_t kEferSyscall = 1u << 0;
  static constexpr uint64_t kEferLongMode = 1u << 8;
  static constexpr uint64_t kEferLongModeActive = 1u << 10;
  static constexpr uint64_t kEferNoExecute = 1u << 11;

  // Turns SVM on for this processor if it has what is needed, as it starts and again after power
  // took its registers. See guestsSupported for the result.
  static void initializeProcessor();
  static void resumeProcessor();

  // Guests' memory is translated by `memory`. Throws if there is no memory for the control block.
  explicit Svm(const UserTables &memory);
  ~Svm();

  // The pages one of these holds.
  static constexpr unsigned kPages = 2;

  // Puts every register but those of the time stamp counter and the interrupt controller as a reset
  // does.
  void reset();

  // Runs the guest until it exits. Interrupts are off, and stay off; one that arrives ends this and
  // is taken once the caller turns them back on. `timeStampOffset` is what the guest's time stamp
  // counter reads above this processor's.
  void run(uint64_t timeStampOffset);

  VcpuGeneralState &registers() { return switch_.registers; }
  FpuState &vectors() { return *switch_.vectors; }

  // Takes general registers, dropping flags that do not exist.
  void setRegisters(const VcpuGeneralState &state);

  // All but the time stamp counter, which is zero on reading and ignored on writing. Writing
  // returns false, changing nothing, for a value that would fault here rather than in the guest.
  void readSystem(VcpuSystemState &state) const;
  bool writeSystem(const VcpuSystemState &state);

  // Each false if the value is one the instruction or register refuses.
  bool setXcr0(uint64_t value);
  bool setPat(uint64_t value);
  bool setEfer(uint64_t value);
  bool setTimeStampAux(uint64_t value);
  uint64_t pat() const { return vmcb_->pat; }
  uint64_t efer() const { return vmcb_->efer & ~kEferSvm; }
  uint64_t timeStampAux() const { return timeStampAux_; }

  bool privileged() const { return vmcb_->privilege == 0; }
  bool interruptsOn() const { return switch_.registers.rflags & kInterruptFlag; }

  // Whether the guest would take an interrupt now: they are on, the last instruction did not hold
  // them back, and no other event is to be delivered first.
  bool interruptible() const { return interruptsOn() && !(vmcb_->interruptShadow & 1) && !event_; }

  // Delivers an event on the next entry. False if one is already to be.
  bool raiseInterrupt(uint8_t vector) { return raise(vector | kValid); }
  bool raiseException(uint8_t vector) { return raise(vector | kExceptionType | kValid); }
  bool raiseException(uint8_t vector, uint32_t code) {
    return raise(vector | kExceptionType | kCodeValid | kValid | (uint64_t{code} << 32));
  }

  // After an exit for a debug exception or an alignment check, which the guest is to have after
  // all: delivers it on the next entry, in place of an event whose delivery raised it, as the
  // processor does. They exit because delivering either can raise it again, without end, in a guest
  // arranged so, and no interrupt gets in between.
  void returnException();

  // The event the next entry delivers, in the event injection field's form, and whether the guest
  // holds interrupts back for one instruction: VcpuInterruptState's. An event is valid if it is
  // zero, or of a type raise gives or keepInterruptedEvent keeps with no reserved bit set.
  uint64_t event() const { return event_; }
  static bool eventValid(uint64_t event);
  void setEvent(uint64_t event) { event_ = event; }
  bool interruptShadow() const { return vmcb_->interruptShadow & 1; }
  void setInterruptShadow(bool on) { vmcb_->interruptShadow = on ? 1 : 0; }

  // Asks for an exit with kWindow once the guest would take an interrupt of this priority class, or
  // whatever its task priority for a class of zero, which is for one that priority already allows.
  void openWindow(uint8_t priority);
  void closeWindow();

  // After an exit with kWindow.
  void windowOpened();

  uint8_t taskClass() const { return vmcb_->interruptControl & kTaskClass; }
  void setTaskClass(uint8_t level) {
    vmcb_->interruptControl = (vmcb_->interruptControl & ~kTaskClass) | level;
  }

  // Why the last run ended.
  uint64_t exitCode() const { return vmcb_->exitCode; }
  uint64_t exitInformation(unsigned index) const { return vmcb_->exitInformation[index]; }

  // The guest's code at rip, as far as the processor fetched it: for a memory access, on a
  // processor that says.
  unsigned instruction(uint8_t (&bytes)[15]) const;

  // Where the instruction that caused an exit ends.
  uint64_t nextInstruction() const;

  // Carries on from there.
  void skipInstruction();

  // Lets the guest use its debug registers, which it is kept from until it tries to.
  void enableDebugRegisters();

private:
  static constexpr uint64_t kEferSvm = 1u << 12;
  static constexpr uint64_t kInterruptFlag = 1u << 9;

  // Vmcb::interruptControl.
  static constexpr uint32_t kTaskClass = 0xf;
  static constexpr uint32_t kWindowRequest = 1u << 8;
  static constexpr unsigned kWindowPriorityShift = 16;
  static constexpr uint32_t kWindowAnyPriority = 1u << 20;
  static constexpr uint32_t kVirtualMasking = 1u << 24;

  // Vmcb::enterEvent and exitEvent. An external interrupt is type zero.
  static constexpr uint64_t kTypeMask = 7u << 8;
  static constexpr uint64_t kNonMaskableType = 2u << 8;
  static constexpr uint64_t kExceptionType = 3u << 8;
  static constexpr uint64_t kCodeValid = 1u << 11;
  static constexpr uint64_t kValid = 1u << 31;

  bool raise(uint64_t event) {
    if (event_) {
      return false;
    }
    event_ = event;
    return true;
  }

  // Chooses the address space identifier to run under on this processor, whose bookkeeping this is,
  // so that the guest finds no translation from before its memory last changed.
  struct Processor;
  void chooseAsid(Processor &processor);

  // Keeps an event the exit came in the middle of, to deliver on the next entry.
  void keepInterruptedEvent();

  void loadDebugRegisters();
  void saveDebugRegisters();

  const UserTables &memory_;
  Vmcb *vmcb_;
  SvmSwitch switch_{};

  // Where switch_.vectors is.
  physaddr_t vectorsPage_;

  // The event to deliver on the next entry, or zero.
  uint64_t event_ = 0;

  uint64_t timeStampAux_ = 0;

  // dr0 to dr3, which the processor holds only while the guest runs with them on.
  uint64_t debug_[4] = {};
  bool debugOn_ = false;

  // The priority a window was last asked for at, and whether this processor opens one at the task
  // priority's own class, where the manual says only above it, as QEMU's emulation does.
  uint8_t windowPriority_ = 0;
  bool windowInclusive_ = false;

  // What vmcb_'s identifier was chosen for.
  const Processor *processor_ = nullptr;
  uint64_t asidGeneration_ = 0;
  uint64_t memoryGeneration_ = 0;
};
} // namespace desktop::kernel
