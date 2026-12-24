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
#include <arch/guest_cpu.h>
#include <base/system/guest.h>
#include <boost/core/noncopyable.hpp>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/memory.h>
#include <kernel/user_tables.h>

// SVM: the control block that holds a guest processor, the processor's part in running one, and the
// switch between host and guest. What a guest's exits mean to the rest of the kernel is in
// guest.cpp. Field offsets, bits and exit codes are from AMD64 Architecture Programmer's Manual,
// volume 2, appendices B and C.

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
  uint8_t reserved0[0x3c - 0x14];

  // An intercepted pause exits only once `pauseCount` have come, each within `pauseThreshold`
  // cycles of the one before.
  uint16_t pauseThreshold;
  uint16_t pauseCount;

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
static_assert(offsetof(Vmcb, pauseThreshold) == 0x3c);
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
    kIret = 0x74,
    kCpuid = 0x72,
    kInvd = 0x76,
    kPause = 0x77,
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

  // Whether this processor has SVM, which is all the boot processor asks before choosing it.
  static bool present();

  // Whether guests' memory is mapped in 2 MB pages, which every processor with nested paging can,
  // once the boot processor's initializeProcessor has run.
  static bool hasBlocks();

  // Readies this processor for guests, or says why it cannot and returns false. The boot
  // processor's turn also says what it has. resumeProcessor gives SVM its registers again after
  // power took them.
  static bool initializeProcessor();
  static void resumeProcessor();

  // Guests' memory is translated by `memory`. Who keeps the guest's interrupt controller makes no
  // difference here. Throws if there is no memory for the control block.
  Svm(const UserTables &memory, bool);
  ~Svm();

  // The pages one of these holds.
  static constexpr unsigned kPages = 2;

  // Nothing to do: the control block is in memory, where any processor reaches it.
  void take() {}

  // Puts every register but those of the time stamp counter and the interrupt controller as a reset
  // does.
  void reset();

  // Runs the guest until it exits. Interrupts are off, and stay off; one that arrives ends this and
  // is taken once the caller turns them back on. `timeStampOffset` is what the guest's time stamp
  // counter reads above this processor's.
  GuestExit run(uint64_t timeStampOffset);

  // Has the next entry find none of the guest's translations cached.
  void forgetTranslations() { asidGeneration_ = 0; }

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
  bool setCstar(uint64_t value);
  uint64_t pat() const { return vmcb_->pat; }
  uint64_t efer() const { return vmcb_->efer & ~kEferSvm; }
  uint64_t timeStampAux() const { return timeStampAux_; }
  uint64_t cstar() const { return vmcb_->cstar; }

  bool privileged() const { return vmcb_->privilege == 0; }
  bool interruptsOn() const { return switch_.registers.rflags & kInterruptFlag; }

  // Whether the guest would take an interrupt now: they are on, the last instruction did not hold
  // them back, and no other event is to be delivered first.
  bool interruptible() const { return interruptsOn() && !(vmcb_->interruptShadow & 1) && !event_; }

  // The same of a non-maskable interrupt, which another being handled holds back as well.
  bool takesNonMaskable() const { return !interruptShadow() && !nonMaskableBlocked() && !event_; }
  bool nonMaskableBlocked() const { return handling_ != Handling::kNone; }
  void setNonMaskableBlocked(bool on);

  // Delivers an event on the next entry. False if one is already to be.
  bool raiseInterrupt(uint8_t vector) { return raise(vector | GuestEvent::kValid); }
  bool raiseNonMaskable() {
    return raise(GuestEvent::kNonMaskableVector | GuestEvent::kNonMaskable | GuestEvent::kValid);
  }
  bool raiseException(uint8_t vector) {
    return raise(vector | GuestEvent::kException | GuestEvent::kValid);
  }
  bool raiseException(uint8_t vector, uint32_t code) {
    return raise(vector | GuestEvent::kException | GuestEvent::kCodeValid | GuestEvent::kValid |
                 (uint64_t{code} << 32));
  }

  // The event the next entry delivers, and whether the guest holds interrupts back for one
  // instruction: VcpuInterruptState's.
  uint64_t event() const { return event_; }
  void setEvent(uint64_t event) { event_ = event; }
  bool interruptShadow() const { return vmcb_->interruptShadow & 1; }
  void setInterruptShadow(bool on) { vmcb_->interruptShadow = on ? 1 : 0; }

  // Asks for an exit once the guest would take an interrupt of this priority class, or whatever its
  // task priority for a class of zero, which is for one that priority already allows.
  void openWindow(uint8_t priority);
  void closeWindow();

  // Asks for an exit once the guest would take a non-maskable interrupt, or no longer. The guest's
  // iret exits before it runs, and what comes after it only as it next takes interrupts or leaves
  // for another reason.
  void setNonMaskableWindow(bool on) { nonMaskableWindow_ = on; }

  uint8_t taskClass() const { return vmcb_->interruptControl & kTaskClass; }
  void setTaskClass(uint8_t level) {
    vmcb_->interruptControl = (vmcb_->interruptControl & ~kTaskClass) | level;
  }

  // The guest's code at rip, as far as the processor fetched it: for a memory access, on a
  // processor that says.
  unsigned instruction(uint8_t (&bytes)[15]) const;

  // As Vmx's, for processors whose interrupts the kernel delivers.
  static PostedInterrupts *posted() { return nullptr; }
  static bool lendInterrupts(GuestApic &) { return false; }
  static bool takeBackInterrupts(GuestApic &) { return false; }
  static void allowInterrupts() { asm volatile("sti" ::: "memory"); }

  // Where the instruction that caused an exit ends.
  uint64_t nextInstruction() const;

  // Carries on from there.
  void skipInstruction();

private:
  static constexpr uint64_t kEferSvm = 1u << 12;
  static constexpr uint64_t kInterruptFlag = 1u << 9;

  // Vmcb::interruptControl.
  static constexpr uint32_t kTaskClass = 0xf;
  static constexpr uint32_t kWindowRequest = 1u << 8;
  static constexpr unsigned kWindowPriorityShift = 16;
  static constexpr uint32_t kWindowAnyPriority = 1u << 20;
  static constexpr uint32_t kVirtualMasking = 1u << 24;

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

  // What the exit means, and what it leaves the guest.
  GuestExit classify();

  // After an exit for a debug exception or an alignment check, which the guest is to have after
  // all: delivers it on the next entry, in place of an event whose delivery raised it, as the
  // processor does. They exit because delivering either can raise it again, without end, in a guest
  // arranged so, and no interrupt gets in between.
  void returnException();

  // After an exit with kWindow.
  void windowOpened();

  // After an exit with kIret, and once whether the iret has run can be told.
  void returning();
  void lookForReturn();

  // Lets the guest use its debug registers, which it is kept from until it tries to.
  void enableDebugRegisters();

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

  // Whether the guest handles a non-maskable interrupt, which the processor does not say: from its
  // delivery until the guest's iret, which is intercepted meanwhile. The iret itself is still part
  // of it, so it is over once the guest is at another instruction than the one at `returnFrom_`.
  enum class Handling : uint8_t { kNone, kInHandler, kReturning };
  Handling handling_ = Handling::kNone;
  uint64_t returnFrom_ = 0;
  bool nonMaskableWindow_ = false;

  // What vmcb_'s identifier was chosen for.
  const Processor *processor_ = nullptr;
  uint64_t asidGeneration_ = 0;
  uint64_t memoryGeneration_ = 0;
};
} // namespace desktop::kernel
