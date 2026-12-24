/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Intel's virtualization extensions
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/apic.h>
#include <arch/cpuid.h>
#include <arch/descriptor.h>
#include <arch/guest_apic.h>
#include <arch/msr.h>
#include <arch/vmx.h>
#include <atomic>
#include <cstring>
#include <kernel/commandline.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/memory.h>
#include <kernel/processor.h>
#include <utility>

namespace desktop::kernel {

// vmx.S. The switch returns whether the guest ran, and exit lands at vmxExit.
bool vmxSwitch(VmxSwitch *context);
void vmxExit();
void vmxTakeInterrupt(InterruptHandler handler);

// What one processor needs to run guests. Only that processor uses its own, with interrupts off.
struct Vmx::Processor {
  // A machine with more processors runs no guests.
  static constexpr unsigned kMost = 64;
  static Processor All[kMost];

  // Where VMXON keeps what VMX operation needs, which is on while `on` is.
  physaddr_t region;
  bool on;

  // The control structure loaded here, for the thread running here.
  Vmx *loaded;

  // The descriptor tables, whose limits exit leaves at their largest.
  GdtRegister gdtr;
  GdtRegister idtr;

  // Virtual processor identifiers are given out in order, and all of them again, after a flush,
  // once they run out. `generation` counts those rounds, and an identifier from an earlier one is
  // no longer its holder's. Zero is the host's.
  uint32_t nextTag;
  uint64_t generation;

  bool turnOn();
  void turnOff();
};

Vmx::Processor Vmx::Processor::All[kMost];

namespace {
constexpr uint32_t kFeatureControl = 0x3a;
constexpr uint64_t kFeatureLocked = 1u << 0;
constexpr uint64_t kFeatureOutsideSmx = 1u << 2;

constexpr uint32_t kSysenterCs = 0x174;
constexpr uint32_t kSysenterEsp = 0x175;
constexpr uint32_t kSysenterEip = 0x176;
constexpr uint32_t kEfer = 0xc0000080;
constexpr uint32_t kGsBase = 0xc0000101;
constexpr uint32_t kKernelGsBase = 0xc0000102;
constexpr uint32_t kTimeStampAux = 0xc0000103;

// What the processor reports of VMX.
constexpr uint32_t kVmxBasic = 0x480;
constexpr uint32_t kVmxPin = 0x481;
constexpr uint32_t kVmxPrimary = 0x482;
constexpr uint32_t kVmxExit = 0x483;
constexpr uint32_t kVmxEntry = 0x484;
constexpr uint32_t kVmxCr0Fixed0 = 0x486;
constexpr uint32_t kVmxCr4Fixed0 = 0x488;
constexpr uint32_t kVmxSecondary = 0x48b;
constexpr uint32_t kVmxExtendedPages = 0x48c;
constexpr uint32_t kVmxTruePin = 0x48d;
constexpr uint32_t kVmxTruePrimary = 0x48e;
constexpr uint32_t kVmxTrueExit = 0x48f;
constexpr uint32_t kVmxTrueEntry = 0x490;

constexpr uint64_t kCr0Protection = 1u << 0;
constexpr uint64_t kCr0NotWriteThrough = 1u << 29;
constexpr uint64_t kCr0CacheDisable = 1u << 30;
constexpr uint64_t kCr0Paging = 1u << 31;
constexpr uint64_t kCr4Pae = 1u << 5;
constexpr uint64_t kCr4Vmx = 1u << 13;
constexpr uint64_t kCr4Smx = 1u << 14;

// Pin-based controls.
constexpr uint32_t kInterruptExiting = 1u << 0;
constexpr uint32_t kNonMaskableExiting = 1u << 3;
constexpr uint32_t kVirtualNonMaskable = 1u << 5;
constexpr uint32_t kPostInterrupts = 1u << 7;

// Primary processor-based controls.
constexpr uint32_t kWindowExiting = 1u << 2;
constexpr uint32_t kTimeStampOffsetting = 1u << 3;
constexpr uint32_t kHltExiting = 1u << 7;
constexpr uint32_t kInvlpgExiting = 1u << 9;
constexpr uint32_t kMwaitExiting = 1u << 10;
constexpr uint32_t kRdpmcExiting = 1u << 11;
constexpr uint32_t kRdtscExiting = 1u << 12;
constexpr uint32_t kCr3LoadExiting = 1u << 15;
constexpr uint32_t kCr3StoreExiting = 1u << 16;
constexpr uint32_t kTertiary = 1u << 17;
constexpr uint32_t kCr8LoadExiting = 1u << 19;
constexpr uint32_t kCr8StoreExiting = 1u << 20;
constexpr uint32_t kTprShadow = 1u << 21;
constexpr uint32_t kNonMaskableWindowExiting = 1u << 22;
constexpr uint32_t kDebugExiting = 1u << 23;
constexpr uint32_t kPortExiting = 1u << 24;
constexpr uint32_t kPortBitmaps = 1u << 25;
constexpr uint32_t kMonitorTrap = 1u << 27;
constexpr uint32_t kRegisterBitmaps = 1u << 28;
constexpr uint32_t kMonitorExiting = 1u << 29;
constexpr uint32_t kPauseExiting = 1u << 30;
constexpr uint32_t kSecondary = 1u << 31;

// Secondary processor-based controls.
constexpr uint32_t kExtendedPages = 1u << 1;
constexpr uint32_t kRdtscp = 1u << 3;
constexpr uint32_t kVirtualX2Apic = 1u << 4;
constexpr uint32_t kVirtualProcessorIds = 1u << 5;
constexpr uint32_t kWbinvdExiting = 1u << 6;
constexpr uint32_t kUnrestricted = 1u << 7;
constexpr uint32_t kVirtualApicRegisters = 1u << 8;
constexpr uint32_t kDeliverInterrupts = 1u << 9;
constexpr uint32_t kPauseLoopExiting = 1u << 10;
constexpr uint32_t kInvpcid = 1u << 12;

// Exit controls.
constexpr uint32_t kSaveDebug = 1u << 2;
constexpr uint32_t kHostLongMode = 1u << 9;
constexpr uint32_t kExitPerformance = 1u << 12;
constexpr uint32_t kAcknowledgeInterrupt = 1u << 15;
constexpr uint32_t kSavePat = 1u << 18;
constexpr uint32_t kLoadHostPat = 1u << 19;
constexpr uint32_t kSaveEfer = 1u << 20;
constexpr uint32_t kLoadHostEfer = 1u << 21;

// Entry controls.
constexpr uint32_t kLoadDebug = 1u << 2;
constexpr uint32_t kEntryLongMode = 1u << 9;
constexpr uint32_t kEntrySmm = 1u << 10;
constexpr uint32_t kEntryDualMonitor = 1u << 11;
constexpr uint32_t kEntryPerformance = 1u << 13;
constexpr uint32_t kLoadGuestPat = 1u << 14;
constexpr uint32_t kLoadGuestEfer = 1u << 15;

// What the extended page table and virtual processor identifier capabilities say.
constexpr uint64_t kFourLevels = uint64_t{1} << 6;
constexpr uint64_t kWriteBackTables = uint64_t{1} << 14;
constexpr uint64_t kMediumPages = uint64_t{1} << 16;
constexpr uint64_t kInvept = uint64_t{1} << 20;
constexpr uint64_t kInveptSingle = uint64_t{1} << 25;
constexpr uint64_t kInveptAll = uint64_t{1} << 26;
constexpr uint64_t kInvvpid = uint64_t{1} << 32;
constexpr uint64_t kInvvpidAll = uint64_t{1} << 42;

// The types INVEPT and INVVPID take.
constexpr uint64_t kSingleContext = 1;
constexpr uint64_t kAllContexts = 2;

// Exit reasons. Bit 31 of the exit reason field marks an entry that failed.
enum ExitReason : uint32_t {
  kExitException = 0,
  kExitInterrupt = 1,
  kExitTripleFault = 2,
  kExitInit = 3,
  kExitStartup = 4,
  kExitPortManagement = 5,
  kExitManagement = 6,
  kExitWindow = 7,
  kExitNonMaskableWindow = 8,
  kExitTaskSwitch = 9,
  kExitCpuid = 10,
  kExitGetsec = 11,
  kExitHlt = 12,
  kExitInvd = 13,
  kExitRdpmc = 15,
  kExitVmcall = 18,
  kExitVmclear = 19,
  kExitVmxon = 27,
  kExitControlRegister = 28,
  kExitDebugRegister = 29,
  kExitPort = 30,
  kExitReadRegister = 31,
  kExitWriteRegister = 32,
  kExitInvalidState = 33,
  kExitRegisterLoading = 34,
  kExitMwait = 36,
  kExitMonitor = 39,
  kExitPause = 40,
  kExitMachineCheck = 41,
  kExitTaskPriority = 43,
  kExitPageViolation = 48,
  kExitPageMisconfiguration = 49,
  kExitInvept = 50,
  kExitInvvpid = 53,
  kExitWbinvd = 54,
  kExitXsetbv = 55,
  kExitApicWrite = 56,
  kExitVmfunc = 59,
};
constexpr uint32_t kEntryFailed = 1u << 31;

// Interruption types of an exit for an exception, beside GuestEvent's: int1.
constexpr uint32_t kPrivilegedSoftwareException = 5u << 8;

// The pending debug exceptions' single-step bit, and the debug registers' bits a debug exception
// reports. Those of dr6 that are clear while the condition holds are set in the qualification.
constexpr uint64_t kPendingStep = 1u << 14;
constexpr uint64_t kDebugReported = 0x1600f;
constexpr uint64_t kDr6ActiveLow = 0xffff0ff0;
constexpr uint64_t kDr6Enabled = 1u << 12;
constexpr uint64_t kDr7GeneralDetect = 1u << 13;

// The bits of dr7 that turn a breakpoint on.
constexpr uint64_t kBreakpointsOn = 0xff;

// What exit loads into ds, es, fs and gs.
constexpr uint64_t kNullSelector = 0;

// The registers the switch loads on entry and stores on exit for the guest, and loads on exit for
// the host. The system call registers and the swapgs base, which the guest reaches without an exit.
constexpr uint32_t kListed[] = {0xc0000081, 0xc0000082, 0xc0000084, kKernelGsBase};
constexpr unsigned kListLength = sizeof(kListed) / sizeof(kListed[0]);
constexpr unsigned kStarEntry = 0;
constexpr unsigned kLstarEntry = 1;
constexpr unsigned kSfmaskEntry = 2;
constexpr unsigned kKernelGsBaseEntry = 3;

// Where in the page the host's list starts, after the guest's, and the interrupts posted.
constexpr size_t kHostListOffset = 256;
constexpr size_t kPostedOffset = 512;
static_assert(kPostedOffset % alignof(PostedInterrupts) == 0);

// The most virtual processor identifiers there are.
constexpr uint32_t kMostTags = 0xffff;

// What the boot processor found, which the others are taken to have too, and the controls every
// guest runs with but for those that change between runs.
uint32_t Revision;
uint32_t PinControls;
uint32_t PrimaryControls;
uint32_t SecondaryControls;
uint32_t ExitControls;
uint32_t EntryControls;
bool HasVirtualProcessorIds;
bool HasSingleContextFlush;
bool HasAllContextFlush;
bool HasAnyExceptionCode;
bool HasTimeStampAux;
bool HasBlocks;

// Whether the processor delivers guests' interrupts itself, but for a guest whose monitor keeps its
// interrupt controller, and the secondary controls it does so with.
bool DeliversInterrupts;
constexpr uint32_t kDelivering = kVirtualX2Apic | kVirtualApicRegisters | kDeliverInterrupts;

// cr0's and cr4's bits that the guest sees its own values of while the processor runs with
// others, and the values they have while it runs. In cr0 those VMX operation fixes, but for
// protection and paging, which a guest without them runs in a mode of its own; and cache disable
// and not write-through, which stay clear, since the host's memory types already say what the
// guest's memory may be cached as. In cr4 those VMX operation fixes and those a guest does not
// get.
uint64_t Cr0Mask;
uint64_t Cr0Fixed;
uint64_t Cr4Mask;
uint64_t Cr4Fixed;

// The model-specific registers a guest reaches without an exit, and with them those of the
// interrupt controller that a processor delivering its interrupts keeps. A set bit is an exit.
physaddr_t RegisterBitmap;
physaddr_t DeliveringRegisterBitmap;

// Lines said about guests' failures since boot, which stop at a few, since the same failure tends
// to repeat with each run.
constexpr unsigned kMostReports = 16;
std::atomic<unsigned> Reports{0};

#define VMX_REPORT(...)                                                                            \
  do {                                                                                             \
    if (Reports.fetch_add(1, std::memory_order_relaxed) < kMostReports) {                          \
      reportPrintf(__VA_ARGS__);                                                                   \
    }                                                                                              \
  } while (0)

// Interrupts off for as long as this lives, and back as they were after.
class InterruptsOff : private boost::noncopyable {
public:
  InterruptsOff() { asm volatile("pushfq; popq %0; cli" : "=r"(flags_)::"memory"); }
  ~InterruptsOff() {
    if (flags_ & (1u << 9)) {
      asm volatile("sti" ::: "memory");
    }
  }

private:
  uint64_t flags_;
};

// The instructions of VMX operation. Each false if it failed: VMfailInvalid sets the carry flag and
// VMfailValid the zero flag.
bool vmxon(physaddr_t region) {
  bool failed;
  asm volatile("vmxon %1" : "=@ccbe"(failed) : "m"(region) : "memory");
  return !failed;
}

void vmxoff() { asm volatile("vmxoff" ::: "cc", "memory"); }

bool vmclear(physaddr_t structure) {
  bool failed;
  asm volatile("vmclear %1" : "=@ccbe"(failed) : "m"(structure) : "memory");
  return !failed;
}

bool vmptrld(physaddr_t structure) {
  bool failed;
  asm volatile("vmptrld %1" : "=@ccbe"(failed) : "m"(structure) : "memory");
  return !failed;
}

uint64_t vmread(uint64_t field) {
  uint64_t value;
  asm volatile("vmread %1, %0" : "=r"(value) : "r"(field) : "cc");
  return value;
}

void vmwrite(uint64_t field, uint64_t value) {
  bool failed;
  asm volatile("vmwrite %2, %1" : "=@ccbe"(failed) : "r"(field), "r"(value));
  if (failed) {
    VMX_REPORT("Guests: VMX refused a write of %#llx to field %#llx.",
               static_cast<unsigned long long>(value), static_cast<unsigned long long>(field));
  }
}

struct InvalidationDescriptor {
  uint64_t first;
  uint64_t second;
};

void invept(uint64_t type, uint64_t pointer) {
  InvalidationDescriptor descriptor = {pointer, 0};
  asm volatile("invept %0, %1" ::"m"(descriptor), "r"(type) : "cc", "memory");
}

void invvpid(uint64_t type, uint16_t tag) {
  InvalidationDescriptor descriptor = {tag, 0};
  asm volatile("invvpid %0, %1" ::"m"(descriptor), "r"(type) : "cc", "memory");
}

uint64_t readCr0() {
  uint64_t value;
  asm volatile("mov %%cr0, %0" : "=r"(value));
  return value;
}

uint64_t readCr3() {
  uint64_t value;
  asm volatile("mov %%cr3, %0" : "=r"(value));
  return value;
}

uint64_t readCr4() {
  uint64_t value;
  asm volatile("mov %%cr4, %0" : "=r"(value));
  return value;
}

void writeCr4(uint64_t value) { asm volatile("mov %0, %%cr4" ::"r"(value) : "memory"); }

// A control's value with the bits it must have and those wanted, or zero, with `missing` set, if a
// wanted bit is one it cannot have or a bit it must have is one this class cannot deal with.
uint32_t settleControl(uint32_t capabilities, uint32_t wanted, uint32_t unwanted, bool &missing) {
  auto capability = readMsr(capabilities);
  auto must = static_cast<uint32_t>(capability);
  auto may = static_cast<uint32_t>(capability >> 32);
  if ((wanted & ~may) || (must & unwanted)) {
    missing = true;
    return 0;
  }
  return wanted | must;
}

// Whether the processor has all it takes to deliver a guest's interrupts itself: the guest's x2APIC
// registers kept in memory, interrupts chosen and ended from there, and those another processor
// posts taken without an exit.
bool canDeliverInterrupts(bool exact) {
  auto has = [](uint32_t capabilities, uint32_t controls) {
    return (static_cast<uint32_t>(readMsr(capabilities) >> 32) & controls) == controls;
  };
  return has(exact ? kVmxTruePrimary : kVmxPrimary, kTprShadow | kSecondary) &&
         has(kVmxSecondary, kDelivering) && has(exact ? kVmxTruePin : kVmxPin, kPostInterrupts) &&
         has(exact ? kVmxTrueExit : kVmxExit, kAcknowledgeInterrupt);
}

// Whether a guest cannot stop the machine by changing the size of a page it runs code from. On
// processors from before 2020, code fetched through entries of two sizes for one address raises a
// machine check, and a guest whose code is mapped in 2 MB pages can arrange that. Those that do not
// say they are free of it are taken not to be.
bool toleratesPageSizeChanges() {
  constexpr uint32_t kHasCapabilities = 1u << 29;
  constexpr uint32_t kArchitecturalCapabilities = 0x10a;
  constexpr uint64_t kNoPageSizeMachineCheck = 1u << 6;
  return (cpuid(0).eax >= 7) && (cpuid(7, 0).edx & kHasCapabilities) &&
         (readMsr(kArchitecturalCapabilities) & kNoPageSizeMachineCheck);
}

// Reads what the boot processor's VMX has and settles what every guest runs with, or says what is
// missing.
const char *settle() {
  auto basic = readMsr(kVmxBasic);
  constexpr uint64_t kNarrowAddresses = uint64_t{1} << 48;
  constexpr uint64_t kTrueControls = uint64_t{1} << 55;
  constexpr uint64_t kAnyExceptionCode = uint64_t{1} << 56;
  constexpr unsigned kWriteBack = 6;
  Revision = basic & 0x7fffffff;
  if ((((basic >> 32) & 0x1fff) > kPageSize) || (basic & kNarrowAddresses) ||
      (((basic >> 50) & 0xf) != kWriteBack)) {
    return "the processor's VMX keeps its structures in a way this kernel does not take";
  }
  HasAnyExceptionCode = basic & kAnyExceptionCode;
  auto exact = (basic & kTrueControls) != 0;

  // Posting interrupts wants an exit for one to acknowledge it, which any guest's then does.
  DeliversInterrupts = canDeliverInterrupts(exact) && commandLineNumber("guestapic", 1);
  auto acknowledging = DeliversInterrupts ? kAcknowledgeInterrupt : 0;

  // Exits for what changes between runs are wanted at times, so the processor must let them be on
  // and off.
  bool missing = false;
  PinControls = settleControl(exact ? kVmxTruePin : kVmxPin,
                              kInterruptExiting | kNonMaskableExiting | kVirtualNonMaskable,
                              kPostInterrupts, missing);
  auto primary = settleControl(
      exact ? kVmxTruePrimary : kVmxPrimary,
      kWindowExiting | kNonMaskableWindowExiting | kTimeStampOffsetting | kHltExiting |
          kMwaitExiting | kRdpmcExiting | kTprShadow | kDebugExiting | kPortExiting |
          kRegisterBitmaps | kMonitorExiting | kSecondary,
      kWindowExiting | kNonMaskableWindowExiting | kDebugExiting | kInvlpgExiting | kRdtscExiting |
          kCr3LoadExiting | kCr3StoreExiting | kTertiary | kCr8LoadExiting | kCr8StoreExiting |
          kPortBitmaps | kMonitorTrap | kPauseExiting,
      missing);
  PrimaryControls = primary & ~(kWindowExiting | kNonMaskableWindowExiting | kDebugExiting);
  ExitControls = settleControl(exact ? kVmxTrueExit : kVmxExit,
                               kSaveDebug | kHostLongMode | kSavePat | kLoadHostPat | kSaveEfer |
                                   kLoadHostEfer | acknowledging,
                               kExitPerformance | (kAcknowledgeInterrupt ^ acknowledging), missing);
  EntryControls =
      settleControl(exact ? kVmxTrueEntry : kVmxEntry,
                    kLoadDebug | kEntryLongMode | kLoadGuestPat | kLoadGuestEfer,
                    kEntryLongMode | kEntrySmm | kEntryDualMonitor | kEntryPerformance, missing) &
      ~kEntryLongMode;
  if (missing) {
    return "the processor's VMX lacks a control guests need";
  }

  // Of the secondary controls, those not every processor has are taken if there.
  auto secondary = readMsr(kVmxSecondary);
  auto maySecondary = static_cast<uint32_t>(secondary >> 32);
  if (!(maySecondary & kExtendedPages)) {
    return "the processor has no extended page tables";
  }
  if (!(maySecondary & kUnrestricted)) {
    return "the processor cannot run guests in real mode";
  }
  auto pages = readMsr(kVmxExtendedPages);
  HasSingleContextFlush = pages & kInveptSingle;
  HasAllContextFlush = pages & kInveptAll;
  if (!(pages & kFourLevels) || !(pages & kWriteBackTables) || !(pages & kInvept) ||
      !(HasSingleContextFlush || HasAllContextFlush)) {
    return "the processor's extended page tables lack what guests need";
  }
  HasBlocks =
      (pages & kMediumPages) && toleratesPageSizeChanges() && commandLineNumber("guestlarge", 1);
  HasVirtualProcessorIds =
      (maySecondary & kVirtualProcessorIds) && (pages & kInvvpid) && (pages & kInvvpidAll);
  SecondaryControls = (static_cast<uint32_t>(secondary) | kExtendedPages | kUnrestricted |
                       (maySecondary & (kRdtscp | kWbinvdExiting | kInvpcid | kPauseLoopExiting)) |
                       (HasVirtualProcessorIds ? kVirtualProcessorIds : 0));

  auto cr0Fixed0 = readMsr(kVmxCr0Fixed0);
  Cr0Fixed = cr0Fixed0 & ~(kCr0Protection | kCr0Paging | kCr0CacheDisable | kCr0NotWriteThrough) &
             0xffffffff;
  Cr0Mask = Cr0Fixed | kCr0CacheDisable | kCr0NotWriteThrough;
  Cr4Fixed = readMsr(kVmxCr4Fixed0);
  Cr4Mask = Cr4Fixed | kCr4Vmx | kCr4Smx;

  constexpr uint32_t kRdtscpFeature = 1u << 27;
  HasTimeStampAux = cpuid(0x80000001).edx & kRdtscpFeature;
  return nullptr;
}

// Lets a guest at the system call registers, the fs and gs bases, and the base swapgs exchanges,
// which the switch moves; at the sysenter registers, which the control structure holds; and where
// the processor is `delivering` its interrupts, at those of the interrupt controller that it keeps.
physaddr_t createBitmap(bool delivering) {
  auto bitmap = allocatePage(false);
  auto *bits = static_cast<uint8_t *>(physicalAddressToVirtual(bitmap));
  memset(bits, 0xff, kPageSize);

  // A bit a register, in 1 KB for reading those at zero, then those at 0xc0000000, then the same
  // two for writing.
  constexpr uint32_t kLow[] = {kSysenterCs, kSysenterEsp, kSysenterEip};
  constexpr uint32_t kHigh[] = {0x81, 0x82, 0x84, 0x100, 0x101, 0x102};
  auto pass = [bits](size_t write, size_t range, uint32_t index) {
    bits[(write * 2 + range) * 1024 + index / 8] &= static_cast<uint8_t>(~(1u << (index % 8)));
  };
  for (size_t write = 0; write < 2; ++write) {
    for (auto index : kLow) {
      pass(write, 0, index);
    }
    for (auto index : kHigh) {
      pass(write, 1, index);
    }
  }

  if (!delivering) {
    return bitmap;
  }

  // A write of the last three does what the controller would. The other registers are GuestApic's,
  // which has to see them written, and the timer's count read.
  constexpr uint32_t kApic = 0x800;
  constexpr uint32_t kRead[] = {GuestApic::kId, GuestApic::kVersion, GuestApic::kTaskPriority,
                                GuestApic::kProcessorPriority, GuestApic::kLogicalDestination};
  constexpr uint32_t kReadSets[] = {GuestApic::kInService, GuestApic::kTriggerMode,
                                    GuestApic::kRequest};
  constexpr uint32_t kWritten[] = {GuestApic::kTaskPriority, GuestApic::kEndOfInterrupt,
                                   GuestApic::kSelfInterrupt};
  for (auto reg : kRead) {
    pass(0, 0, kApic + reg);
  }
  for (auto set : kReadSets) {
    for (uint32_t i = 0; i < 8; ++i) {
      pass(0, 0, kApic + set + i);
    }
  }
  for (auto reg : kWritten) {
    pass(1, 0, kApic + reg);
  }
  return bitmap;
}

static_assert(Vmx::accessRights(0xa9b, false) == 0xa09b);
static_assert(Vmx::accessRights(0x9a, false) == 0x9b);
static_assert(Vmx::accessRights(0x89, true) == 0x8b);
static_assert(Vmx::accessRights(0x82, false) == 0x82);
static_assert(Vmx::accessRights(0, false) == 0x10000);
static_assert(Vmx::attributes(0xc093) == 0xc93);
static_assert(Vmx::attributes(0x10093) == 0x13);
static_assert(Vmx::interruption(0x80000b0dull | (uint64_t{4} << 32), true, false) == 0x80000b0d);
static_assert(Vmx::interruption(0x80000b0dull, false, false) == 0x8000030d);
static_assert(Vmx::interruption(0x80000306ull, true, false) == 0x80000306);
static_assert(Vmx::interruption(0x80000b06ull, true, false) == 0x80000306);
static_assert(Vmx::interruption(0x80000b06ull, true, true) == 0x80000b06);
static_assert(Vmx::interruption(0x80000040ull, true, false) == 0x80000040);
} // namespace

bool Vmx::Processor::turnOn() {
  auto control = readMsr(kFeatureControl);
  if (!(control & kFeatureLocked)) {
    writeMsr(kFeatureControl, control | kFeatureLocked | kFeatureOutsideSmx);
  } else if (!(control & kFeatureOutsideSmx)) {
    return false;
  }

  auto cr4 = readCr4();
  writeCr4(cr4 | kCr4Vmx);
  if (!vmxon(region)) {
    writeCr4(cr4);
    return false;
  }
  on = true;

  // Nothing cached from before is any guest's now.
  if (HasAllContextFlush) {
    invept(kAllContexts, 0);
  }
  if (HasVirtualProcessorIds) {
    invvpid(kAllContexts, 0);
  }
  ++generation;
  nextTag = 1;
  return true;
}

void Vmx::Processor::turnOff() {
  vmxoff();
  writeCr4(readCr4() & ~kCr4Vmx);
  on = false;
}

bool Vmx::hasBlocks() { return HasBlocks; }

bool Vmx::present() {
  constexpr uint32_t kVmx = 1u << 5;
  return cpuid(1).ecx & kVmx;
}

bool Vmx::initializeProcessor() {
  auto number = currentPcb()->number;
  auto *reason = (number < Processor::kMost) ? nullptr : "there are too many processors";
  if (!reason && (number == 0)) {
    reason = settle();
  }

  // VMX operation is entered once now, to know that it can be, and then whenever a guest runs.
  if (!reason) {
    auto &processor = Processor::All[number];
    processor.region = allocatePage(true);
    *static_cast<uint32_t *>(physicalAddressToVirtual(processor.region)) = Revision;
    asm volatile("sgdt %0" : "=m"(processor.gdtr));
    asm volatile("sidt %0" : "=m"(processor.idtr));
    auto control = readMsr(kFeatureControl);
    if ((control & kFeatureLocked) && !(control & kFeatureOutsideSmx)) {
      reason = "the firmware has turned VMX off";
    } else if (!processor.turnOn()) {
      reason = "the processor refused VMX operation";
    } else {
      processor.turnOff();
    }
  }

  if (reason) {
    reportPrintf("Guests: off, %s", reason);
    return false;
  }
  if (number == 0) {
    RegisterBitmap = createBitmap(false);
    if (DeliversInterrupts) {
      DeliveringRegisterBitmap = createBitmap(true);
    }
    reportPrintf("Guests: VMX, virtual processor identifiers %s, 2 MB pages %s, interrupt delivery "
                 "%s",
                 HasVirtualProcessorIds ? "on" : "off", HasBlocks ? "on" : "off",
                 DeliversInterrupts ? "on" : "off");
  }
  return true;
}

void Vmx::suspendProcessor() {
  auto number = currentPcb()->number;
  if (number >= Processor::kMost) {
    return;
  }

  InterruptsOff off;
  unloadProcessor();
  auto &processor = Processor::All[number];
  if (processor.on) {
    processor.turnOff();
  }
}

void Vmx::unloadProcessor() {
  InterruptsOff off;
  auto number = currentPcb()->number;
  if (number < Processor::kMost) {
    if (auto *loaded = Processor::All[number].loaded) {
      loaded->clear();
    }
  }
}

Vmx::Page::Page() : address_(allocatePage(true)) {}

Vmx::Page::~Page() { freePage(address_); }

uint8_t *Vmx::Page::bytes() const {
  return static_cast<uint8_t *>(physicalAddressToVirtual(address_));
}

Vmx::Vmx(const UserTables &memory, bool monitorInterrupts) : memory_(memory) {
  *reinterpret_cast<uint32_t *>(structure_.bytes()) = Revision;
  switch_.vectors = reinterpret_cast<FpuState *>(vectorsPage_.bytes());
  guestList_ = reinterpret_cast<ListEntry *>(listsPage_.bytes());
  hostList_ = reinterpret_cast<ListEntry *>(listsPage_.bytes() + kHostListOffset);
  for (unsigned i = 0; i < kListLength; ++i) {
    guestList_[i] = {kListed[i], 0, 0};
    hostList_[i] = {kListed[i], 0, readMsr(kListed[i])};
  }
  if (DeliversInterrupts && !monitorInterrupts) {
    posted_ = new (listsPage_.bytes() + kPostedOffset) PostedInterrupts{};
  }
  reset();
}

Vmx::~Vmx() {
  // Nothing loads it again: whoever held the processor has let it go.
  take();
  {
    InterruptsOff off;
    if (loadedOn_.load() == static_cast<int>(currentPcb()->number)) {
      clear();
    }
  }
}

void Vmx::take() {
  // This thread's, which an exit puts back. The swapgs base is the processor's, which run reads.
  hostFsBase_ = readMsr(kIA32FsBase);

  for (;;) {
    auto at = loadedOn_.load();
    if (at < 0) {
      return;
    }
    {
      InterruptsOff off;
      if (static_cast<unsigned>(at) == currentPcb()->number) {
        return;
      }
    }

    // Its thread is running there, or was when this looked.
    ipiCallProcessors(
        uint64_t{1} << at,
        [](void *context) {
          auto *vmx = static_cast<Vmx *>(context);
          if (Processor::All[currentPcb()->number].loaded == vmx) {
            vmx->clear();
          }
        },
        this);
  }
}

bool Vmx::here() {
  auto &processor = Processor::All[currentPcb()->number];
  return (processor.loaded == this) || load(processor);
}

bool Vmx::load(Processor &processor) {
  if (!processor.on && !processor.turnOn()) {
    VMX_REPORT("Guests: processor %u refused VMX operation.", currentPcb()->number);
    return false;
  }
  if (processor.loaded) {
    processor.loaded->clear();
  }
  if ((fresh_ && !vmclear(structure_.address())) || !vmptrld(structure_.address())) {
    VMX_REPORT("Guests: VMX refused a guest's control structure.");
    return false;
  }

  processor.loaded = this;
  loadedOn_.store(static_cast<int>(currentPcb()->number));
  if (fresh_) {
    writeControls();
    fresh_ = false;
  }
  writeHost(processor);
  return true;
}

void Vmx::clear() {
  vmclear(structure_.address());
  switch_.launched = 0;
  Processor::All[currentPcb()->number].loaded = nullptr;
  loadedOn_.store(-1);
}

void Vmx::writeControls() {
  // Page tables of four levels, in write-back memory.
  constexpr uint64_t kTableFormat = 6 | (3u << 3);

  vmwrite(kLinkPointer, ~uint64_t{0});
  vmwrite(kPinControls, PinControls | (posted_ ? kPostInterrupts : 0));
  primary_ = PrimaryControls | kDebugExiting;
  vmwrite(kPrimaryControls, primary_);
  vmwrite(kSecondaryControls, SecondaryControls | (posted_ ? kDelivering : 0));
  if (SecondaryControls & kPauseLoopExiting) {
    // In cycles, as KVM has them: pauses no further apart than the first are one loop, which exits
    // once it has run for the second, some microseconds.
    vmwrite(kPauseGap, 128);
    vmwrite(kPauseWindow, 4096);
  }
  vmwrite(kExitControls, ExitControls);
  vmwrite(kEntryControls, EntryControls);
  vmwrite(kExceptionBitmap, (1u << GuestEvent::kDebug) | (1u << GuestEvent::kAlignmentCheck) |
                                (1u << GuestEvent::kMachineCheck));
  vmwrite(kRegisterBitmap, posted_ ? DeliveringRegisterBitmap : RegisterBitmap);
  vmwrite(kApicPage, apicPage_.address());
  vmwrite(kTaskPriorityThreshold, 0);
  if (posted_) {
    vmwrite(kPostedVector, kGuestVector);
    vmwrite(kPostedDescriptor, listsPage_.address() + kPostedOffset);

    // Four fields of 64 vectors each, none of which the guest leaves to end.
    for (unsigned i = 0; i < 4; ++i) {
      vmwrite(kEndExitBitmap + i * 2, 0);
    }
  }
  vmwrite(kEntryLoadList, listsPage_.address());
  vmwrite(kEntryLoadCount, kListLength);
  vmwrite(kExitStoreList, listsPage_.address());
  vmwrite(kExitStoreCount, kListLength);
  vmwrite(kExitLoadList, listsPage_.address() + kHostListOffset);
  vmwrite(kExitLoadCount, kListLength);
  vmwrite(kExtendedPagePointer, memory_.root | kTableFormat);
  vmwrite(kCr0Mask, Cr0Mask);
  vmwrite(kCr4Mask, Cr4Mask);
  vmwrite(kGuestDebugControl, 0);
  vmwrite(kGuestActivity, 0);
  vmwrite(kGuestPendingDebug, 0);
  vmwrite(kGuestInterruptibility, 0);
}

void Vmx::writeHost(Processor &processor) {
  hostCr3_ = readCr3();
  hostCr4_ = readCr4();
  writtenFsBase_ = hostFsBase_;
  vmwrite(kHostCr0, readCr0());
  vmwrite(kHostCr3, hostCr3_);
  vmwrite(kHostCr4, hostCr4_);

  // The data segments are put back by the switch.
  vmwrite(kHostCsSelector, kKernelCodeSelector);
  vmwrite(kHostSsSelector, kKernelDataSelector);
  vmwrite(kHostTrSelector, kTssSelector);
  vmwrite(kHostEsSelector, kNullSelector);
  vmwrite(kHostDsSelector, kNullSelector);
  vmwrite(kHostFsSelector, kNullSelector);
  vmwrite(kHostGsSelector, kNullSelector);
  vmwrite(kHostFsBase, hostFsBase_);
  vmwrite(kHostGsBase, readMsr(kGsBase));
  vmwrite(kHostTrBase, reinterpret_cast<uint64_t>(currentPcb()->tss));
  vmwrite(kHostGdtrBase, processor.gdtr.base);
  vmwrite(kHostIdtrBase, processor.idtr.base);
  vmwrite(kHostSysenterCs, readMsr(kSysenterCs));
  vmwrite(kHostSysenterEsp, readMsr(kSysenterEsp));
  vmwrite(kHostSysenterEip, readMsr(kSysenterEip));
  vmwrite(kHostPat, readMsr(kIA32Pat));
  vmwrite(kHostEfer, readMsr(kEfer));
  vmwrite(kHostRip, reinterpret_cast<uint64_t>(&vmxExit));
}

void Vmx::refreshHost() {
  // The address space's tag can change while the structure stays loaded, and cr4 with it.
  auto cr3 = readCr3();
  if (cr3 != hostCr3_) {
    vmwrite(kHostCr3, cr3);
    hostCr3_ = cr3;
  }
  auto cr4 = readCr4();
  if (cr4 != hostCr4_) {
    vmwrite(kHostCr4, cr4);
    hostCr4_ = cr4;
  }
  if (hostFsBase_ != writtenFsBase_) {
    vmwrite(kHostFsBase, hostFsBase_);
    writtenFsBase_ = hostFsBase_;
  }
}

void Vmx::reset() {
  switch_.registers = {};
  switch_.registers.rip = 0xfff0;
  switch_.registers.rflags = 2;
  switch_.xcr0 = 1;
  switch_.cr2 = 0;
  event_ = 0;
  blocking_ = 0;
  blockingChanged_ = true;
  closeWindow();
  nonMaskableWindow_ = false;
  setTaskClass(0);
  cstar_ = 0;
  memset(debug_, 0, sizeof(debug_));
  debugOn_ = false;
  resetGuestVectors(*switch_.vectors);

  InterruptsOff off;
  if (here()) {
    vmwrite(kGuestPendingDebug, 0);
    vmwrite(kGuestActivity, 0);
    for (unsigned i = 0; i < kListLength; ++i) {
      guestList_[i].value = 0;
    }
  }
  [[maybe_unused]] auto written = writeSystem(guestResetState());
}

void Vmx::chooseTags(Processor &processor) {
  auto memoryGeneration = memory_.tag.generation.load();
  auto moved = processor_ != &processor;

  if (HasVirtualProcessorIds && (moved || (tagGeneration_ != processor.generation))) {
    if (processor.nextTag > kMostTags) {
      ++processor.generation;
      processor.nextTag = 1;
      invvpid(kAllContexts, 0);
    }
    vmwrite(kVirtualProcessorId, processor.nextTag++);
    tagGeneration_ = processor.generation;
  }

  // What this processor holds of the guest's memory is tagged by its tables' address, which another
  // guest's may have had, and is from before the memory last changed, or from before this guest
  // last ran elsewhere and its memory changed meanwhile.
  if (moved || (memoryGeneration_ != memoryGeneration)) {
    if (HasSingleContextFlush) {
      invept(kSingleContext, memory_.root | 6 | (3u << 3));
    } else {
      invept(kAllContexts, 0);
    }
    memoryGeneration_ = memoryGeneration;
  }
  processor_ = &processor;
}

bool Vmx::lendInterrupts(GuestApic &apic) {
  if (!posted_) {
    return false;
  }

  // One raised before the announcement is cleared is in what is lent, and one raised after is
  // announced again, to this processor, which the guest processor is already said to run on.
  posted_->clearAnnounced();
  interruptStatus_ = apic.lend(apicPage_.bytes());
  return true;
}

bool Vmx::takeBackInterrupts(GuestApic &apic) {
  if (posted_) {
    apic.takeBack(apicPage_.bytes());
  }
  return posted_;
}

uint8_t Vmx::taskClass() const {
  return (GuestApic::registerOn(apicPage_.bytes(), GuestApic::kTaskPriority) >> 4) & 0xf;
}

void Vmx::setTaskClass(uint8_t level) {
  GuestApic::registerOn(apicPage_.bytes(), GuestApic::kTaskPriority) = uint32_t{level} << 4;
}

void Vmx::allowInterrupts() {
  if (auto interrupt = std::exchange(acknowledged_, 0)) {
    vmxTakeInterrupt(Idt[interrupt & 0xff].handler());
  } else {
    asm volatile("sti" ::: "memory");
  }
}

void Vmx::prepareEntry() {
  auto primary = PrimaryControls | (debugOn_ ? 0 : kDebugExiting) | (window_ ? kWindowExiting : 0) |
                 (nonMaskableWindow_ ? kNonMaskableWindowExiting : 0);
  auto &registers = switch_.registers;

  if (event_) {
    auto type = event_ & GuestEvent::kTypeMask;

    // Entry delivers an external interrupt only to a guest that would take it.
    if ((type == GuestEvent::kInterrupt) && !interruptsOn()) {
      primary |= kWindowExiting;
    } else {
      if (((type == GuestEvent::kInterrupt) || (type == GuestEvent::kNonMaskable)) &&
          interruptShadow()) {
        blocking_ &= ~(kBlockingSti | kBlockingMovSs);
        blockingChanged_ = true;
      }
      // Entry holds back others itself as it delivers one, and takes none that is held back.
      if ((type == GuestEvent::kNonMaskable) && nonMaskableBlocked()) {
        setNonMaskableBlocked(false);
      }
      auto protectedMode = HasAnyExceptionCode || (type != GuestEvent::kException) ||
                           (vmread(kGuestCr0) & kCr0Protection);
      auto information = interruption(event_, protectedMode, HasAnyExceptionCode);
      vmwrite(kEntryInterruption, information);
      if (information & GuestEvent::kCodeValid) {
        vmwrite(kEntryExceptionCode, event_ >> 32);
      }
      event_ = 0;
    }
  }

  if (posted_) {
    vmwrite(kGuestInterruptStatus, interruptStatus_);
  } else if (auto threshold = std::min(windowPriority_, taskClass()); threshold != threshold_) {
    // Entry refuses one above the task priority.
    vmwrite(kTaskPriorityThreshold, threshold);
    threshold_ = threshold;
  }

  if (primary != primary_) {
    vmwrite(kPrimaryControls, primary);
    primary_ = primary;
  }

  // Blocking by sti needs interrupts on, and not both kinds at once. With either, a single step is
  // pending if the trap flag is set.
  if (interruptShadow()) {
    if ((blocking_ & kBlockingMovSs) || !interruptsOn()) {
      auto blocking = (blocking_ & ~kBlockingSti) | kBlockingMovSs;
      blockingChanged_ |= blocking != blocking_;
      blocking_ = blocking;
    }
    auto pending = vmread(kGuestPendingDebug);
    auto step = (registers.rflags & kTrapFlag) ? kPendingStep : 0;
    if ((pending & kPendingStep) != step) {
      vmwrite(kGuestPendingDebug, (pending & ~kPendingStep) | step);
    }
  }
  if (blockingChanged_) {
    vmwrite(kGuestInterruptibility, blocking_);
    blockingChanged_ = false;
  }
}

GuestExit Vmx::run(uint64_t timeStampOffset) {
  auto *block = currentPcb();
  auto &processor = Processor::All[block->number];
  if (!here()) {
    return {GuestExit::Kind::kInvalidState};
  }

  // Named before chooseTags reads how often the memory's translations were invalidated; see
  // processorsUsing in paging.cpp.
  block->guestTables.store(memory_.root);
  chooseTags(processor);
  refreshHost();

  auto &registers = switch_.registers;
  vmwrite(kGuestRsp, registers.rsp);
  vmwrite(kGuestRip, registers.rip);
  vmwrite(kGuestRflags, registers.rflags);
  vmwrite(kTimeStampOffset, timeStampOffset);
  prepareEntry();

  // Ring three's gs base, which the exit puts back, is this processor's own control block
  // (init.cpp). Read anywhere else, it could be the block of a processor the thread has since left.
  hostList_[kKernelGsBaseEntry].value = readMsr(kKernelGsBase);

  if (timeStampAux_) {
    writeMsr(kTimeStampAux, timeStampAux_);
  }
  if (debugOn_) {
    loadDebugRegisters();
  }

  auto entered = vmxSwitch(&switch_);

  // Exit leaves the descriptor tables' limits at their largest, and the task register's at the
  // TSS's header, which loses the I/O permission bitmap after it until the next ltr.
  asm volatile("lgdt %0" ::"m"(processor.gdtr));
  asm volatile("lidt %0" ::"m"(processor.idtr));
  block->taskLimitCut = true;
  if (block->ioPortRangeCount) {
    reloadTaskRegister();
  }

  if (debugOn_) {
    saveDebugRegisters();
  }
  if (timeStampAux_) {
    // Zero is the host's, and what rdtscp gives every program.
    writeMsr(kTimeStampAux, 0);
  }
  block->guestTables.store(0);

  if (!entered) {
    VMX_REPORT("Guests: VMX refused to enter a guest (error %u).",
               static_cast<unsigned>(vmread(kInstructionError)));
    reset();
    return {GuestExit::Kind::kInvalidState};
  }

  exitReason_ = static_cast<uint32_t>(vmread(kExitReason));
  auto failed = (exitReason_ & kEntryFailed) != 0;
  if (!failed) {
    switch_.launched = 1;
  }
  registers.rsp = vmread(kGuestRsp);
  registers.rip = vmread(kGuestRip);
  registers.rflags = vmread(kGuestRflags);
  blocking_ = static_cast<uint32_t>(vmread(kGuestInterruptibility));
  blockingChanged_ = false;
  exitLength_ = static_cast<uint32_t>(vmread(kExitInstructionLength));
  if (!failed) {
    keepInterruptedEvent();
  }
  return classify();
}

void Vmx::keepInterruptedEvent() {
  auto information = vmread(kVectoringInformation) & 0x80000fff;
  if (!(information & GuestEvent::kValid)) {
    // An iret lets non-maskable interrupts in before it is done, and is to run again.
    constexpr uint64_t kUnblocked = 1u << 12;
    auto reason = exitReason_ & 0xffff;
    uint64_t cause = 0;
    if (reason == kExitPageViolation) {
      cause = vmread(kExitQualification);
    } else if (reason == kExitException) {
      cause = vmread(kExitInterruption);
    }
    if (cause & kUnblocked) {
      setNonMaskableBlocked(true);
    }
    return;
  }

  auto event = information;
  if (information & GuestEvent::kCodeValid) {
    event |= vmread(kVectoringCode) << 32;
  }
  if (GuestEvent::kept(event)) {
    event_ = event;
  }
}

GuestExit Vmx::classify() {
  GuestExit exit;
  switch (exitReason_ & 0xffff) {
  case kExitException:
    return exception();

  case kExitInterrupt:
    // The host's, and taken once interrupts are on. If the exit took it from the controller,
    // turning them on would not bring it.
    if (ExitControls & kAcknowledgeInterrupt) {
      acknowledged_ = static_cast<uint32_t>(vmread(kExitInterruption));
    }
    return exit;

  case kExitInit:
  case kExitStartup:
  case kExitPortManagement:
  case kExitManagement:
  case kExitWindow:
  case kExitNonMaskableWindow:
  case kExitTaskPriority:
    // The host's, and taken once interrupts are on; or a window is open.
    return exit;

  case kExitTripleFault:
    reset();
    exit.kind = GuestExit::Kind::kShutdown;
    return exit;

  case kExitTaskSwitch:
    return refuse("switched tasks, which guests cannot do on Intel processors");

  case kExitCpuid:
    exit.kind = GuestExit::Kind::kIdentity;
    return exit;

  case kExitHlt:
    exit.kind = GuestExit::Kind::kHalt;
    return exit;

  case kExitPause:
    exit.kind = GuestExit::Kind::kSpin;
    return exit;

  case kExitInvd:
  case kExitWbinvd:
    // The processor keeps its caches coherent with everything a guest can reach.
    skipInstruction();
    return exit;

  case kExitRdpmc:
    raiseException(GuestEvent::kGeneralProtection, 0);
    return exit;

  case kExitControlRegister:
    return controlRegister();

  case kExitDebugRegister:
    // Carried out again, with the registers the guest's.
    enableDebugRegisters();
    return exit;

  case kExitPort: {
    auto qualification = vmread(kExitQualification);
    exit.kind = GuestExit::Kind::kPort;
    exit.size = static_cast<uint8_t>((qualification & 7) + 1);
    exit.port = static_cast<uint16_t>(qualification >> 16);
    exit.access = ((qualification & (1u << 3)) ? 0 : kVcpuAccessWrite) |
                  ((qualification & (1u << 4)) ? kVcpuAccessString : 0) |
                  ((qualification & (1u << 5)) ? kVcpuAccessRepeat : 0);
    return exit;
  }

  case kExitReadRegister:
    exit.kind = GuestExit::Kind::kModelRegister;
    return exit;

  case kExitWriteRegister:
    exit.kind = GuestExit::Kind::kModelRegister;
    exit.access = kVcpuAccessWrite;
    return exit;

  case kExitInvalidState:
    // As the guest's monitor asked, perhaps. The qualification says little more.
    DbgPrintf("Guests: VMX refused a guest's registers (%llu)",
              static_cast<unsigned long long>(vmread(kExitQualification)));
    reset();
    exit.kind = GuestExit::Kind::kInvalidState;
    return exit;

  case kExitRegisterLoading:
    return refuse("could not have a model-specific register loaded");

  case kExitMachineCheck:
    // The entry failed, and the guest runs again once the host has the machine check.
    asm volatile("int $0x12" ::: "memory");
    return exit;

  case kExitPageViolation: {
    auto qualification = vmread(kExitQualification);
    constexpr uint64_t kWrite = 1u << 1;
    constexpr uint64_t kFetch = 1u << 2;
    constexpr uint64_t kLinear = 1u << 7;
    constexpr uint64_t kTranslated = 1u << 8;
    exit.kind = GuestExit::Kind::kMemory;
    exit.address = vmread(kGuestPhysicalAddress);
    exit.access =
        ((qualification & kWrite) ? kVcpuAccessWrite : 0) |
        ((qualification & kFetch) ? kVcpuAccessFetch : 0) |
        (((qualification & kLinear) && !(qualification & kTranslated)) ? kVcpuAccessPageTable : 0);
    return exit;
  }

  case kExitPageMisconfiguration:
    VMX_REPORT("Guests: VMX found a page table entry it cannot use at %#llx.",
               static_cast<unsigned long long>(vmread(kGuestPhysicalAddress)));
    return refuse("reached memory through a page table entry VMX cannot use");

  case kExitXsetbv:
    exit.kind = GuestExit::Kind::kXsetbv;
    return exit;

  case kExitApicWrite:
    // Of those the guest may write, only the self interrupt register's does this, once written.
    exit.kind = GuestExit::Kind::kIllegalVector;
    return exit;

  case kExitVmcall:
    exit.kind = GuestExit::Kind::kCall;
    return exit;

  case kExitGetsec:
  case kExitMwait:
  case kExitMonitor:
  case kExitInvept:
  case kExitInvvpid:
  case kExitVmfunc:
    // Instructions of VMX and SMX, and the monitor and mwait pair, none of which a guest has.
    raiseException(GuestEvent::kInvalidOpcode);
    return exit;

  default:
    if (((exitReason_ & 0xffff) >= kExitVmclear) && ((exitReason_ & 0xffff) <= kExitVmxon)) {
      raiseException(GuestEvent::kInvalidOpcode);
      return exit;
    }
    VMX_REPORT("Guests: VMX stopped a guest for reason %u.", exitReason_);
    return refuse("stopped for a reason this kernel does not expect");
  }
}

GuestExit Vmx::exception() {
  auto information = static_cast<uint32_t>(vmread(kExitInterruption));
  auto vector = static_cast<uint8_t>(information);
  auto type = information & GuestEvent::kTypeMask;

  // The host's, which it takes now. The guest goes on.
  if (type == GuestEvent::kNonMaskable) {
    asm volatile("int $2" ::: "memory");
    return {};
  }
  if (vector == GuestEvent::kMachineCheck) {
    asm volatile("int $0x12" ::: "memory");
    return {};
  }

  // The guest is to have these after all, in place of an event whose delivery raised them, as the
  // processor does. They exit because delivering either can raise it again, without end, in a guest
  // arranged so, and no interrupt gets in between.
  event_ = 0;
  if (vector == GuestEvent::kAlignmentCheck) {
    raiseException(vector, 0);
    return {};
  }
  if (vector != GuestEvent::kDebug) {
    return refuse("raised an exception this kernel does not expect to exit for");
  }

  // int1 is delivered after it, as the processor would have.
  if (type == kPrivilegedSoftwareException) {
    switch_.registers.rip += exitLength_;
    raiseException(vector);
    return {};
  }

  // The exit leaves dr6 as it was and says why in the qualification, where bits dr6 clears to
  // report are set.
  auto reported = vmread(kExitQualification) & kDebugReported;
  dr6_ &= ~uint64_t{0xf};
  dr6_ |= kDr6ActiveLow;
  dr6_ |= reported;
  dr6_ ^= reported & kDr6ActiveLow;
  dr6_ &= ~kDr6Enabled;

  // Set in dr7 by whoever debugs the debugger, and cleared on the way to a handler.
  vmwrite(kGuestDr7, vmread(kGuestDr7) & ~kDr7GeneralDetect);
  raiseException(vector);
  return {};
}

GuestExit Vmx::controlRegister() {
  auto qualification = vmread(kExitQualification);
  auto number = qualification & 0xf;
  auto kind = (qualification >> 4) & 3;
  constexpr uint64_t kWrite = 0;

  if ((kind == kWrite) && (number == 0)) {
    // The guest changes a bit it sees its own value of. Checked as the instruction does, and then
    // carried out again with that value, where the processor does the rest.
    auto value = general((qualification >> 8) & 0xf);
    if ((value >> 32) || ((value & kCr0Paging) && !(value & kCr0Protection)) ||
        ((value & kCr0NotWriteThrough) && !(value & kCr0CacheDisable))) {
      raiseException(GuestEvent::kGeneralProtection, 0);
    } else {
      vmwrite(kCr0Shadow, value);
    }
    return {};
  }

  if ((kind == kWrite) && (number == 4)) {
    // It set one of the bits it may not have.
    raiseException(GuestEvent::kGeneralProtection, 0);
    return {};
  }

  VMX_REPORT("Guests: VMX stopped a guest for control register access %#llx.",
             static_cast<unsigned long long>(qualification));
  return refuse("reached a control register in a way this kernel does not expect");
}

GuestExit Vmx::refuse(const char *what) {
  VMX_REPORT("Guests: a guest %s.", what);
  reset();
  return {GuestExit::Kind::kInvalidState};
}

uint64_t &Vmx::general(unsigned number) {
  auto &registers = switch_.registers;
  uint64_t *const all[] = {
      &registers.rax, &registers.rcx, &registers.rdx, &registers.rbx,
      &registers.rsp, &registers.rbp, &registers.rsi, &registers.rdi,
      &registers.r8,  &registers.r9,  &registers.r10, &registers.r11,
      &registers.r12, &registers.r13, &registers.r14, &registers.r15,
  };
  return *all[number & 0xf];
}

void Vmx::setRegisters(const VcpuGeneralState &state) {
  constexpr uint64_t kFlags = 0x3f7fd5;
  constexpr uint64_t kAlwaysSet = 2;

  // What holds interrupts back for one instruction is over once that instruction is.
  if (state.rip != switch_.registers.rip) {
    blocking_ &= ~(kBlockingSti | kBlockingMovSs);
    blockingChanged_ = true;
  }
  switch_.registers = state;
  switch_.registers.rflags = (state.rflags & kFlags) | kAlwaysSet;
}

void Vmx::setInterruptShadow(bool on) {
  blocking_ &= ~(kBlockingSti | kBlockingMovSs);
  if (on) {
    blocking_ |= interruptsOn() ? kBlockingSti : kBlockingMovSs;
  }
  blockingChanged_ = true;
}

void Vmx::skipInstruction() {
  switch_.registers.rip = nextInstruction();
  if (interruptShadow()) {
    blocking_ &= ~(kBlockingSti | kBlockingMovSs);
    blockingChanged_ = true;
  }
}

namespace {
// Each segment register's fields, in VcpuSystemState.
struct SegmentFields {
  VcpuSegment VcpuSystemState::*segment;
  Vmx::Field selector;
  Vmx::Field limit;
  Vmx::Field access;
  Vmx::Field base;
};

constexpr SegmentFields kSegments[] = {
    {&VcpuSystemState::es, Vmx::kGuestEsSelector, Vmx::kGuestEsLimit, Vmx::kGuestEsAccess,
     Vmx::kGuestEsBase},
    {&VcpuSystemState::cs, Vmx::kGuestCsSelector, Vmx::kGuestCsLimit, Vmx::kGuestCsAccess,
     Vmx::kGuestCsBase},
    {&VcpuSystemState::ss, Vmx::kGuestSsSelector, Vmx::kGuestSsLimit, Vmx::kGuestSsAccess,
     Vmx::kGuestSsBase},
    {&VcpuSystemState::ds, Vmx::kGuestDsSelector, Vmx::kGuestDsLimit, Vmx::kGuestDsAccess,
     Vmx::kGuestDsBase},
    {&VcpuSystemState::fs, Vmx::kGuestFsSelector, Vmx::kGuestFsLimit, Vmx::kGuestFsAccess,
     Vmx::kGuestFsBase},
    {&VcpuSystemState::gs, Vmx::kGuestGsSelector, Vmx::kGuestGsLimit, Vmx::kGuestGsAccess,
     Vmx::kGuestGsBase},
    {&VcpuSystemState::ldtr, Vmx::kGuestLdtrSelector, Vmx::kGuestLdtrLimit, Vmx::kGuestLdtrAccess,
     Vmx::kGuestLdtrBase},
    {&VcpuSystemState::tr, Vmx::kGuestTrSelector, Vmx::kGuestTrLimit, Vmx::kGuestTrAccess,
     Vmx::kGuestTrBase},
};
} // namespace

void Vmx::readSystem(VcpuSystemState &state) {
  state = {};
  InterruptsOff off;
  if (!here()) {
    return;
  }

  for (const auto &fields : kSegments) {
    auto &segment = state.*fields.segment;
    segment.selector = static_cast<uint16_t>(vmread(fields.selector));
    segment.attributes = attributes(static_cast<uint32_t>(vmread(fields.access)));
    segment.limit = static_cast<uint32_t>(vmread(fields.limit));
    segment.base = vmread(fields.base);
  }
  state.gdtr = {0, 0, static_cast<uint32_t>(vmread(kGuestGdtrLimit)), vmread(kGuestGdtrBase)};
  state.idtr = {0, 0, static_cast<uint32_t>(vmread(kGuestIdtrLimit)), vmread(kGuestIdtrBase)};

  state.cr0 = (vmread(kGuestCr0) & ~Cr0Mask) | (vmread(kCr0Shadow) & Cr0Mask);
  state.cr2 = switch_.cr2;
  state.cr3 = vmread(kGuestCr3);
  state.cr4 = (vmread(kGuestCr4) & ~Cr4Mask) | (vmread(kCr4Shadow) & Cr4Mask);
  state.efer = vmread(kGuestEfer);
  state.xcr0 = switch_.xcr0;
  state.pat = vmread(kGuestPat);
  memcpy(state.dr, debug_, sizeof(state.dr));
  state.dr6 = dr6_;
  state.dr7 = vmread(kGuestDr7);
  state.star = guestList_[kStarEntry].value;
  state.lstar = guestList_[kLstarEntry].value;
  state.cstar = cstar_;
  state.sfmask = guestList_[kSfmaskEntry].value;
  state.kernelGsBase = guestList_[kKernelGsBaseEntry].value;
  state.sysenterCs = vmread(kGuestSysenterCs);
  state.sysenterEsp = vmread(kGuestSysenterEsp);
  state.sysenterEip = vmread(kGuestSysenterEip);
  state.timeStampCounterAux = timeStampAux_;

  // Undefined otherwise.
  if ((state.cr0 & kCr0Paging) && (state.cr4 & kCr4Pae) && !(state.efer & kEferLongModeActive)) {
    for (unsigned i = 0; i < 4; ++i) {
      state.pageDirectoryPointers[i] = vmread(kGuestDirectoryPointer + i * 2);
    }
  }
}

bool Vmx::writeSystem(const VcpuSystemState &state) {
  // Entry checks the rest, and refuses a guest whose registers do not fit together. What the
  // switch loads and this class keeps are not its to check, and of cr4, that the guest has none of
  // the bits it may not.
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
      (state.cr0 >> 32) || (state.cr4 & Cr4Mask) || (state.dr6 >> 32) || (state.dr7 >> 32) ||
      (state.sfmask >> 32) || (state.timeStampCounterAux >> 32) ||
      (state.timeStampCounterAux && !HasTimeStampAux)) {
    return false;
  }

  InterruptsOff off;
  if (!here()) {
    return false;
  }

  for (const auto &fields : kSegments) {
    const auto &segment = state.*fields.segment;
    vmwrite(fields.selector, segment.selector);
    vmwrite(fields.access, accessRights(segment.attributes, fields.access == kGuestTrAccess));
    vmwrite(fields.limit, segment.limit);
    vmwrite(fields.base, segment.base);
  }
  vmwrite(kGuestGdtrLimit, state.gdtr.limit & 0xffff);
  vmwrite(kGuestGdtrBase, state.gdtr.base);
  vmwrite(kGuestIdtrLimit, state.idtr.limit & 0xffff);
  vmwrite(kGuestIdtrBase, state.idtr.base);

  vmwrite(kGuestCr0, (state.cr0 & ~Cr0Mask) | Cr0Fixed);
  vmwrite(kCr0Shadow, state.cr0);
  switch_.cr2 = state.cr2;
  vmwrite(kGuestCr3, state.cr3);
  vmwrite(kGuestCr4, state.cr4 | Cr4Fixed);
  vmwrite(kCr4Shadow, state.cr4);
  vmwrite(kGuestEfer, state.efer);
  vmwrite(kEntryControls,
          EntryControls | ((state.efer & kEferLongModeActive) ? kEntryLongMode : 0));
  switch_.xcr0 = state.xcr0;
  vmwrite(kGuestPat, state.pat);
  memcpy(debug_, state.dr, sizeof(debug_));
  dr6_ = state.dr6;
  vmwrite(kGuestDr7, state.dr7);
  if (state.dr7 & kBreakpointsOn) {
    enableDebugRegisters();
  }
  guestList_[kStarEntry].value = state.star;
  guestList_[kLstarEntry].value = state.lstar;
  guestList_[kSfmaskEntry].value = state.sfmask;
  guestList_[kKernelGsBaseEntry].value = state.kernelGsBase;
  cstar_ = state.cstar;
  vmwrite(kGuestSysenterCs, state.sysenterCs);
  vmwrite(kGuestSysenterEsp, state.sysenterEsp);
  vmwrite(kGuestSysenterEip, state.sysenterEip);
  timeStampAux_ = state.timeStampCounterAux;
  for (unsigned i = 0; i < 4; ++i) {
    vmwrite(kGuestDirectoryPointer + i * 2, state.pageDirectoryPointers[i]);
  }
  return true;
}

bool Vmx::setXcr0(uint64_t value) {
  if (!isXcr0(value)) {
    return false;
  }
  switch_.xcr0 = value;
  return true;
}

bool Vmx::setPat(uint64_t value) {
  InterruptsOff off;
  if (!isPageAttributes(value) || !here()) {
    return false;
  }
  vmwrite(kGuestPat, value);
  return true;
}

uint64_t Vmx::pat() {
  InterruptsOff off;
  return here() ? vmread(kGuestPat) : 0;
}

bool Vmx::setEfer(uint64_t value) {
  // The processor keeps the active bit itself, and takes a write of what was read.
  constexpr uint64_t kWritable = kEferSyscall | kEferLongMode | kEferNoExecute;

  InterruptsOff off;
  if (!here()) {
    return false;
  }
  auto current = vmread(kGuestEfer);
  auto changed = (value ^ current) & ~kEferLongModeActive;
  if ((changed & ~kWritable) || ((changed & kEferLongMode) && (vmread(kGuestCr0) & kCr0Paging))) {
    return false;
  }
  vmwrite(kGuestEfer, current ^ changed);
  return true;
}

uint64_t Vmx::efer() {
  InterruptsOff off;
  return here() ? vmread(kGuestEfer) : 0;
}

bool Vmx::setTimeStampAux(uint64_t value) {
  if ((value >> 32) || (value && !HasTimeStampAux)) {
    return false;
  }
  timeStampAux_ = value;
  return true;
}

bool Vmx::setCstar(uint64_t value) {
  if (!isCanonical(value)) {
    return false;
  }
  cstar_ = value;
  return true;
}

bool Vmx::privileged() {
  constexpr unsigned kPrivilegeShift = 5;
  InterruptsOff off;
  return here() && !((vmread(kGuestSsAccess) >> kPrivilegeShift) & 3);
}

void Vmx::enableDebugRegisters() { debugOn_ = true; }

void Vmx::loadDebugRegisters() {
  asm volatile("mov %0, %%dr0" ::"r"(debug_[0]));
  asm volatile("mov %0, %%dr1" ::"r"(debug_[1]));
  asm volatile("mov %0, %%dr2" ::"r"(debug_[2]));
  asm volatile("mov %0, %%dr3" ::"r"(debug_[3]));
  asm volatile("mov %0, %%dr6" ::"r"(dr6_));
}

void Vmx::saveDebugRegisters() {
  // Exit has already put dr7 back as the host has it.
  asm volatile("mov %%dr0, %0" : "=r"(debug_[0]));
  asm volatile("mov %%dr1, %0" : "=r"(debug_[1]));
  asm volatile("mov %%dr2, %0" : "=r"(debug_[2]));
  asm volatile("mov %%dr3, %0" : "=r"(debug_[3]));
  asm volatile("mov %%dr6, %0" : "=r"(dr6_));
  asm volatile("mov %0, %%dr6" ::"r"(kGuestInitialDr6));

  if (!(vmread(kGuestDr7) & kBreakpointsOn)) {
    debugOn_ = false;
  }
}
} // namespace desktop::kernel
