/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel's virtualization extensions
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/context.h>
#include <arch/guest_cpu.h>
#include <atomic>
#include <base/system/guest.h>
#include <boost/core/noncopyable.hpp>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/user_tables.h>

// VMX: the control structure that holds a guest processor, the processor's part in running one, and
// the switch between host and guest. What a guest's exits mean to the rest of the kernel is in
// guest.cpp. Field encodings, controls, the checks entry makes and exit reasons are from Intel's
// Software Developer's Manual, volume 3, chapters 25 to 29 and appendices A to C.

namespace desktop::kernel {

// What vmxSwitch (vmx.S) works from. Everything else it needs is in the control structure.
struct VmxSwitch {
  // Whether the control structure has entered the guest since it was last cleared, which VMRESUME
  // needs and VMLAUNCH refuses.
  uint64_t launched;

  // The guest's x87 and vector registers, and which of them it has on.
  FpuState *vectors;
  uint64_t xcr0;

  // Neither entry nor exit switches cr2.
  uint64_t cr2;

  // rsp, rip and rflags are in the control structure for the switch.
  VcpuGeneralState registers;
};

// One guest processor, as the hardware holds it.
//
// Its control structure is loaded on at most one processor at a time, as VMX requires, and only by
// a thread that has claimed the guest processor (Vcpu::Claim) and called take(). A processor clears
// the one it has loaded when it switches threads (unloadProcessor), so a structure is on the
// processor its last user is running on, or on none.
class Vmx : private boost::noncopyable {
public:
  // The control structure's fields this class uses, by their encodings.
  enum Field : uint32_t {
    kVirtualProcessorId = 0x0000,
    kPostedVector = 0x0002,
    kGuestEsSelector = 0x0800,
    kGuestCsSelector = 0x0802,
    kGuestSsSelector = 0x0804,
    kGuestDsSelector = 0x0806,
    kGuestFsSelector = 0x0808,
    kGuestGsSelector = 0x080a,
    kGuestLdtrSelector = 0x080c,
    kGuestTrSelector = 0x080e,
    kGuestInterruptStatus = 0x0810,
    kHostEsSelector = 0x0c00,
    kHostCsSelector = 0x0c02,
    kHostSsSelector = 0x0c04,
    kHostDsSelector = 0x0c06,
    kHostFsSelector = 0x0c08,
    kHostGsSelector = 0x0c0a,
    kHostTrSelector = 0x0c0c,
    kRegisterBitmap = 0x2004,
    kExitStoreList = 0x2006,
    kExitLoadList = 0x2008,
    kEntryLoadList = 0x200a,
    kTimeStampOffset = 0x2010,
    kApicPage = 0x2012,
    kPostedDescriptor = 0x2016,
    kExtendedPagePointer = 0x201a,
    kEndExitBitmap = 0x201c,
    kGuestPhysicalAddress = 0x2400,
    kLinkPointer = 0x2800,
    kGuestDebugControl = 0x2802,
    kGuestPat = 0x2804,
    kGuestEfer = 0x2806,
    kGuestDirectoryPointer = 0x280a,
    kHostPat = 0x2c00,
    kHostEfer = 0x2c02,
    kPinControls = 0x4000,
    kPrimaryControls = 0x4002,
    kExceptionBitmap = 0x4004,
    kExitControls = 0x400c,
    kExitStoreCount = 0x400e,
    kExitLoadCount = 0x4010,
    kEntryControls = 0x4012,
    kEntryLoadCount = 0x4014,
    kEntryInterruption = 0x4016,
    kEntryExceptionCode = 0x4018,
    kTaskPriorityThreshold = 0x401c,
    kSecondaryControls = 0x401e,
    kPauseGap = 0x4020,
    kPauseWindow = 0x4022,
    kInstructionError = 0x4400,
    kExitReason = 0x4402,
    kExitInterruption = 0x4404,
    kExitInterruptionCode = 0x4406,
    kVectoringInformation = 0x4408,
    kVectoringCode = 0x440a,
    kExitInstructionLength = 0x440c,
    kGuestEsLimit = 0x4800,
    kGuestCsLimit = 0x4802,
    kGuestSsLimit = 0x4804,
    kGuestDsLimit = 0x4806,
    kGuestFsLimit = 0x4808,
    kGuestGsLimit = 0x480a,
    kGuestLdtrLimit = 0x480c,
    kGuestTrLimit = 0x480e,
    kGuestGdtrLimit = 0x4810,
    kGuestIdtrLimit = 0x4812,
    kGuestEsAccess = 0x4814,
    kGuestCsAccess = 0x4816,
    kGuestSsAccess = 0x4818,
    kGuestDsAccess = 0x481a,
    kGuestFsAccess = 0x481c,
    kGuestGsAccess = 0x481e,
    kGuestLdtrAccess = 0x4820,
    kGuestTrAccess = 0x4822,
    kGuestInterruptibility = 0x4824,
    kGuestActivity = 0x4826,
    kGuestSysenterCs = 0x482a,
    kHostSysenterCs = 0x4c00,
    kCr0Mask = 0x6000,
    kCr4Mask = 0x6002,
    kCr0Shadow = 0x6004,
    kCr4Shadow = 0x6006,
    kExitQualification = 0x6400,
    kGuestCr0 = 0x6800,
    kGuestCr3 = 0x6802,
    kGuestCr4 = 0x6804,
    kGuestEsBase = 0x6806,
    kGuestCsBase = 0x6808,
    kGuestSsBase = 0x680a,
    kGuestDsBase = 0x680c,
    kGuestFsBase = 0x680e,
    kGuestGsBase = 0x6810,
    kGuestLdtrBase = 0x6812,
    kGuestTrBase = 0x6814,
    kGuestGdtrBase = 0x6816,
    kGuestIdtrBase = 0x6818,
    kGuestDr7 = 0x681a,
    kGuestRsp = 0x681c,
    kGuestRip = 0x681e,
    kGuestRflags = 0x6820,
    kGuestPendingDebug = 0x6822,
    kGuestSysenterEsp = 0x6824,
    kGuestSysenterEip = 0x6826,
    kHostCr0 = 0x6c00,
    kHostCr3 = 0x6c02,
    kHostCr4 = 0x6c04,
    kHostFsBase = 0x6c06,
    kHostGsBase = 0x6c08,
    kHostTrBase = 0x6c0a,
    kHostGdtrBase = 0x6c0c,
    kHostIdtrBase = 0x6c0e,
    kHostSysenterEsp = 0x6c10,
    kHostSysenterEip = 0x6c12,
    kHostRsp = 0x6c14,
    kHostRip = 0x6c16,
  };

  // Whether this processor has VMX, which is all the boot processor asks before choosing it.
  static bool present();

  // Whether the processor maps guests' memory in 2 MB pages, once the boot processor's
  // initializeProcessor has run.
  static bool hasBlocks();

  // Readies this processor for guests, or says why it cannot and returns false. The boot
  // processor's turn also says what it has.
  static bool initializeProcessor();

  // Clears the control structure this processor has loaded and leaves VMX operation, before the
  // processor loses power. The next guest it runs enters VMX operation again.
  static void suspendProcessor();

  // As this processor switches threads, with interrupts off: clears the control structure the
  // thread it leaves has loaded.
  static void unloadProcessor();

  // Guests' memory is translated by `memory`. With `monitorInterrupts` the guest's monitor keeps
  // its interrupt controller, and the processor delivers none of its interrupts itself. Throws if
  // there is no memory for the control structure.
  Vmx(const UserTables &memory, bool monitorInterrupts);
  ~Vmx();

  // The pages one of these holds: the control structure, the vector registers, the lists of
  // model-specific registers the switch loads and stores with the interrupts posted, and the
  // registers of the interrupt controller that the processor keeps.
  static constexpr unsigned kPages = 4;

  // Makes the control structure loadable on the calling thread's processor: once this returns it is
  // loaded there or nowhere. With interrupts on, first, by a thread that has claimed the processor.
  void take();

  // Puts every register but those of the time stamp counter and the interrupt controller as a reset
  // does.
  void reset();

  // Runs the guest until it exits. Interrupts are off, and stay off; one that arrives ends this and
  // is taken once the caller turns them back on, with allowInterrupts. `timeStampOffset` is what
  // the guest's time stamp counter reads above this processor's.
  GuestExit run(uint64_t timeStampOffset);
  void allowInterrupts();

  // For a processor that delivers the guest's interrupts itself
  // (kernel/guests.md#delivery-by-the-processor): where they are raised, or null for one that does
  // not. With interrupts off, after the guest processor is said to run, lendInterrupts gives the
  // next run the interrupt controller's state, and takeBackInterrupts puts it back as the guest
  // left it. Both false for a processor that does not, which has done nothing.
  PostedInterrupts *posted() const { return posted_; }
  bool lendInterrupts(GuestApic &apic);
  bool takeBackInterrupts(GuestApic &apic);

  // Has the next entry find none of the guest's translations cached. Without virtual processor
  // identifiers none does.
  void forgetTranslations() { tagGeneration_ = 0; }

  VcpuGeneralState &registers() { return switch_.registers; }
  FpuState &vectors() { return *switch_.vectors; }

  // Takes general registers, dropping flags that do not exist.
  void setRegisters(const VcpuGeneralState &state);

  // All but the time stamp counter, which is zero on reading and ignored on writing. Writing
  // returns false, changing nothing, for a value that would fault here rather than in the guest.
  void readSystem(VcpuSystemState &state);
  bool writeSystem(const VcpuSystemState &state);

  // Each false if the value is one the instruction or register refuses.
  bool setXcr0(uint64_t value);
  bool setPat(uint64_t value);
  bool setEfer(uint64_t value);
  bool setTimeStampAux(uint64_t value);
  bool setCstar(uint64_t value);
  uint64_t pat();
  uint64_t efer();
  uint64_t timeStampAux() const { return timeStampAux_; }
  uint64_t cstar() const { return cstar_; }

  bool privileged();
  bool interruptsOn() const { return switch_.registers.rflags & kInterruptFlag; }

  // Whether the guest would take an interrupt now: they are on, the last instruction did not hold
  // them back, and no other event is to be delivered first.
  bool interruptible() const { return interruptsOn() && !interruptShadow() && !event_; }

  // The same of a non-maskable interrupt, which another being handled holds back as well.
  bool takesNonMaskable() const { return !interruptShadow() && !nonMaskableBlocked() && !event_; }
  bool nonMaskableBlocked() const { return blocking_ & kBlockingNonMaskable; }
  void setNonMaskableBlocked(bool on) {
    blocking_ = (blocking_ & ~kBlockingNonMaskable) | (on ? kBlockingNonMaskable : 0);
    blockingChanged_ = true;
  }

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
  bool interruptShadow() const { return blocking_ & (kBlockingSti | kBlockingMovSs); }
  void setInterruptShadow(bool on);

  // Asks for an exit once the guest would take an interrupt whatever its task priority, for a class
  // of zero, or once the task priority is below another class, which it is not yet. Where the
  // processor does not deliver interrupts itself.
  void openWindow(uint8_t priority) {
    window_ = !priority;
    windowPriority_ = priority;
  }
  void closeWindow() {
    window_ = false;
    windowPriority_ = 0;
  }

  // Asks for an exit once the guest would take a non-maskable interrupt, or no longer.
  void setNonMaskableWindow(bool on) { nonMaskableWindow_ = on; }

  // The task priority class, which cr8 reads and writes without an exit.
  uint8_t taskClass() const;
  void setTaskClass(uint8_t level);

  // The processor does not say what the guest's code was.
  unsigned instruction(uint8_t (&)[15]) const { return 0; }

  // Where the instruction that caused an exit ends.
  uint64_t nextInstruction() const { return switch_.registers.rip + exitLength_; }

  // Carries on from there.
  void skipInstruction();

  // Encodes a guest's segment attributes, in VcpuSegment's form, as an access rights field, and
  // decodes one. A segment that is not present is unusable. Entry checks that a usable code or data
  // segment has been accessed and that the task register's segment is busy, as every one the
  // processor itself loads has been and is, so those bits are set.
  static constexpr uint32_t accessRights(uint16_t attributes, bool taskRegister) {
    uint32_t rights = (attributes & 0xffu) | ((attributes & 0xf00u) << 4);
    if (!(attributes & kSegmentPresent)) {
      return rights | kUnusable;
    }
    if (attributes & kSegmentNotSystem) {
      rights |= kSegmentAccessed;
    }
    if (taskRegister && ((rights & 0x5) == 0x1)) {
      rights |= kTssBusy;
    }
    return rights;
  }
  static constexpr uint16_t attributes(uint32_t rights) {
    auto attributes = static_cast<uint16_t>((rights & 0xffu) | ((rights >> 4) & 0xf00u));
    return (rights & kUnusable) ? static_cast<uint16_t>(attributes & ~kSegmentPresent) : attributes;
  }

  // The interruption information an entry delivers `event` with, and whether an error code goes
  // with it: processors without kAnyExceptionCode take one with exactly the exceptions that push
  // one, and none in real mode.
  static constexpr uint32_t interruption(uint64_t event, bool protectedMode, bool anyCode) {
    auto information = static_cast<uint32_t>(event);
    if (anyCode || ((event & GuestEvent::kTypeMask) != GuestEvent::kException)) {
      return information;
    }
    information &= ~static_cast<uint32_t>(GuestEvent::kCodeValid);
    constexpr uint32_t kPushesCode =
        (1u << 8) | (1u << 10) | (1u << 11) | (1u << 12) | (1u << 13) | (1u << 14) | (1u << 17);
    auto vector = information & 0xff;
    if (protectedMode && (vector < 32) && (kPushesCode & (1u << vector))) {
      information |= GuestEvent::kCodeValid;
    }
    return information;
  }

private:
  static constexpr uint64_t kInterruptFlag = 1u << 9;
  static constexpr uint64_t kTrapFlag = 1u << 8;

  // The guest interruptibility state.
  static constexpr uint32_t kBlockingSti = 1u << 0;
  static constexpr uint32_t kBlockingMovSs = 1u << 1;
  static constexpr uint32_t kBlockingNonMaskable = 1u << 3;

  // Segment attributes, in VcpuSegment's form and in an access rights field.
  static constexpr uint16_t kSegmentPresent = 1u << 7;
  static constexpr uint16_t kSegmentNotSystem = 1u << 4;
  static constexpr uint32_t kSegmentAccessed = 1u << 0;
  static constexpr uint32_t kTssBusy = 1u << 1;
  static constexpr uint32_t kUnusable = 1u << 16;

  // What one processor needs to run guests; see vmx.cpp.
  struct Processor;

  // A zeroed page.
  class Page : private boost::noncopyable {
  public:
    Page();
    ~Page();
    physaddr_t address() const { return address_; }
    uint8_t *bytes() const;

  private:
    const physaddr_t address_;
  };

  bool raise(uint64_t event) {
    if (event_) {
      return false;
    }
    event_ = event;
    return true;
  }

  // With interrupts off: loads the control structure on this processor unless it is, and says
  // whether it is.
  bool here();
  bool load(Processor &processor);

  // Writes the control structure out and leaves it on no processor. With interrupts off, on the
  // processor that has it loaded.
  void clear();

  // The controls and the fields that never change, on the first load.
  void writeControls();

  // Writes the host's registers that are this processor's or this thread's.
  void writeHost(Processor &processor);
  void refreshHost();

  // Chooses the virtual processor identifier to run under on this processor, and invalidates what
  // it holds of the guest's memory from before that memory last changed.
  void chooseTags(Processor &processor);

  // Writes the event to deliver, the interruptibility, and the controls that change between runs.
  void prepareEntry();

  // Keeps an event the exit came in the middle of, to deliver on the next entry; and where that was
  // an iret from a non-maskable interrupt, that another is still held back.
  void keepInterruptedEvent();

  // What the exit means, and what it leaves the guest.
  GuestExit classify();
  GuestExit exception();
  GuestExit controlRegister();
  GuestExit refuse(const char *what);

  void enableDebugRegisters();
  void loadDebugRegisters();
  void saveDebugRegisters();

  // The general register an exit qualification names by number.
  uint64_t &general(unsigned number);

  const UserTables &memory_;
  VmxSwitch switch_{};
  const Page structure_;
  const Page vectorsPage_;
  const Page listsPage_;
  const Page apicPage_;

  // The registers the switch loads on entry and stores on exit, and the host's it loads on exit.
  struct ListEntry {
    uint32_t index;
    uint32_t reserved;
    uint64_t value;
  };
  ListEntry *guestList_;
  ListEntry *hostList_;

  // The processor the control structure is loaded on, or -1, and whether it has never been.
  std::atomic<int> loadedOn_{-1};
  bool fresh_ = true;

  // The event to deliver on the next entry, or zero.
  uint64_t event_ = 0;

  // The guest's interruptibility state, which the processor stores on each exit, and whether it has
  // changed since.
  uint32_t blocking_ = 0;
  bool blockingChanged_ = false;

  // The windows wanted, and the primary controls and the threshold of the task priority as last
  // written.
  bool window_ = false;
  uint8_t windowPriority_ = 0;
  bool nonMaskableWindow_ = false;
  uint32_t primary_ = 0;
  uint8_t threshold_ = 0;

  // Where the processor delivers the guest's interrupts itself: those posted to it, on the lists'
  // page, and the interrupt status to enter with, which is the highest vector raised and, above it,
  // the highest in service.
  PostedInterrupts *posted_ = nullptr;
  uint16_t interruptStatus_ = 0;

  // The interrupt the last exit took from this processor's interrupt controller, as the exit
  // reported it, or zero. Its handler has yet to run.
  uint32_t acknowledged_ = 0;

  uint64_t timeStampAux_ = 0;

  // The register 32-bit system calls go to in long mode, which Intel's processors keep but never
  // use.
  uint64_t cstar_ = 0;

  // dr0 to dr3 and dr6, which the processor holds only while the guest runs with them on.
  uint64_t debug_[4] = {};
  uint64_t dr6_ = kGuestInitialDr6;
  bool debugOn_ = false;

  // What the last exit was, as the processor reported it.
  uint32_t exitReason_ = 0;
  uint32_t exitLength_ = 0;

  // The host's registers as written into the control structure, and the calling thread's fs base
  // as take() read it.
  uint64_t hostCr3_ = 0;
  uint64_t hostCr4_ = 0;
  uint64_t hostFsBase_ = 0;
  uint64_t writtenFsBase_ = 0;

  // What the virtual processor identifier was chosen for, and what of the guest's memory this
  // processor was last told to forget.
  const Processor *processor_ = nullptr;
  uint64_t tagGeneration_ = 0;
  uint64_t memoryGeneration_ = 0;
};
} // namespace desktop::kernel
