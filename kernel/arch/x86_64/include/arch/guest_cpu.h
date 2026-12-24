/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What AMD's and Intel's virtualization extensions share
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/context.h>
#include <atomic>
#include <base/system/guest.h>
#include <cstdint>

// A guest processor runs under one of two extensions: AMD's SVM (arch/svm.h) or Intel's VMX
// (arch/vmx.h). Each class holds the guest's registers in its own processor's form and turns its
// exits into a GuestExit, and guest.cpp runs either. See kernel/guests.md.

namespace desktop::kernel {

class GuestApic;

// The extension guests run under, which the boot processor chooses by what it has. kNone if it has
// neither, or any processor lacks what the chosen one needs.
enum class GuestExtension : uint8_t { kNone, kSvm, kVmx };
GuestExtension guestExtension();

// Each processor's part: as it starts, before it loses power to a suspend, and after.
void initializeGuests();
void suspendGuests();
void resumeGuests();

// The kernel's mapping of a byte of the running process's memory, or null if the process could not
// store there without a fault. For a monitor's thread with interrupts off, and good until they are
// on: whoever takes the page away first changes its entry, and then interrupts every processor that
// has the address space loaded and waits for it, before anything else uses the frame. Walked
// without a lock, which a thread waiting so may hold.
uint8_t *monitorByte(uint64_t address);

// Why a guest processor stopped, for guest.cpp. The extension's class has already dealt with the
// rest: interrupts and machine checks that are the host's, a window opening, the guest's first use
// of its debug registers, exceptions it gives back to the guest, and instructions that only fault
// or that do nothing.
struct GuestExit {
  enum class Kind : uint8_t {
    // The guest goes on.
    kNone,
    // A guest-physical address with no page, or one whose page refused the access: `address`, and
    // `access` in kVcpuAccess flags.
    kMemory,
    // An in, out, ins or outs: `port`, `size` and `access`.
    kPort,
    // A rdmsr, or a wrmsr with kVcpuAccessWrite in `access`.
    kModelRegister,
    kIdentity,
    kHalt,
    // A vmmcall or vmcall, whichever the processor has.
    kCall,
    // The guest has run pause over and over, close together: it spins, waiting for another of its
    // processors. Only from a processor that counts them itself.
    kSpin,
    kXsetbv,
    // The guest sent itself an interrupt with a vector exceptions have, which its interrupt
    // controller is to report. Only from a processor that delivers interrupts itself, and that has
    // finished the instruction.
    kIllegalVector,
    // The guest's exception could not be delivered, nor the double fault that followed. The class
    // has reset the processor.
    kShutdown,
    // The processor refused to enter the guest with the registers it has. Reset as well.
    kInvalidState,
  };

  Kind kind = Kind::kNone;
  uint8_t size = 0;
  uint16_t port = 0;
  uint32_t access = 0;
  uint64_t address = 0;
};

// Interrupts raised for a guest processor while a processor that delivers them itself runs it, in
// the form of Intel's posted-interrupt descriptor. Whoever raises one sets its bit, then announces
// it, and interrupts the processor with kGuestVector if it was the first to. The processor then
// takes all there are, without an exit, and clears the announcement first.
struct alignas(64) PostedInterrupts {
  std::atomic<uint32_t> raised[8];
  std::atomic<uint32_t> announced;
  uint32_t reserved[7];

  // Whether this was the first since the processor last looked.
  bool announce() { return !(announced.fetch_or(1) & 1); }
  void clearAnnounced() { announced.fetch_and(~1u); }
};
static_assert(sizeof(PostedInterrupts) == 64);

// An event to deliver to a guest, in VcpuInterruptState::event's form: AMD's event injection field,
// whose low 32 bits Intel's interruption information shares. The vector is in bits 0 to 7, the type
// in bits 8 to 10, whether an error code goes with it in bit 11, validity in bit 31, and the code
// in bits 32 to 63.
struct GuestEvent {
  static constexpr uint64_t kTypeMask = 7u << 8;
  static constexpr uint64_t kInterrupt = 0;
  static constexpr uint64_t kNonMaskable = 2u << 8;
  static constexpr uint64_t kException = 3u << 8;
  static constexpr uint64_t kCodeValid = 1u << 11;
  static constexpr uint64_t kValid = 1u << 31;

  // The vectors of exceptions raised here, or that need telling apart.
  static constexpr uint8_t kDebug = 1;
  static constexpr uint8_t kNonMaskableVector = 2;
  static constexpr uint8_t kBreakpoint = 3;
  static constexpr uint8_t kOverflow = 4;
  static constexpr uint8_t kInvalidOpcode = 6;
  static constexpr uint8_t kGeneralProtection = 13;
  static constexpr uint8_t kAlignmentCheck = 17;
  static constexpr uint8_t kMachineCheck = 18;

  // Whether a guest may be given `event`: zero, or an external interrupt, NMI or exception with no
  // reserved bit set. `anyVector` is for a guest whose monitor keeps its interrupt controller,
  // which delivers interrupts by the vectors of exceptions too, as a PC's firmware has them.
  static constexpr bool valid(uint64_t event, bool anyVector) {
    constexpr uint64_t kReserved = 0x7ffff000;
    if (!event) {
      return true;
    }
    if (!(event & kValid) || (event & kReserved)) {
      return false;
    }

    auto vector = static_cast<uint8_t>(event);
    switch (event & kTypeMask) {
    case kInterrupt:
      return (anyVector || (vector >= 16)) && !(event & kCodeValid);
    case kNonMaskable:
      return (vector == kNonMaskableVector) && !(event & kCodeValid);
    case kException:
      return (vector < 32) && (vector != kNonMaskableVector);
    default:
      return false;
    }
  }

  // Whether an event whose delivery an exit interrupted is to be delivered on the next entry. One
  // the guest's own instruction raised is raised again by the instruction, which rip still names:
  // int n, int1, int3 and into, which AMD reports as exceptions and Intel as software events.
  static constexpr bool kept(uint64_t event) {
    if (!(event & kValid)) {
      return false;
    }
    auto vector = static_cast<uint8_t>(event);
    switch (event & kTypeMask) {
    case kInterrupt:
    case kNonMaskable:
      return true;
    case kException:
      return (vector != kBreakpoint) && (vector != kOverflow);
    default:
      return false;
    }
  }
};

// Checks both extensions make of what a guest's registers may hold.

// Whether a base or an instruction's address is one: bits 47 to 63 agree.
constexpr bool isCanonical(uint64_t address) {
  return static_cast<uint64_t>(static_cast<int64_t>(address << 16) >> 16) == address;
}

// Whether every byte of a page attribute table is a memory type.
constexpr bool isPageAttributes(uint64_t value) {
  for (unsigned i = 0; i < 8; ++i) {
    auto type = (value >> (i * 8)) & 0xff;
    if ((type > 7) || (type == 2) || (type == 3)) {
      return false;
    }
  }
  return true;
}

// x87, SSE and AVX are the states a guest may have, with x87 on, and AVX only with SSE.
constexpr bool isXcr0(uint64_t value) {
  constexpr uint64_t kX87 = 1;
  constexpr uint64_t kSse = 2;
  constexpr uint64_t kAvx = 4;
  return !(value & ~(kX87 | kSse | kAvx)) && (value & kX87) && (!(value & kAvx) || (value & kSse));
}

// The registers' values at reset.
constexpr uint64_t kGuestInitialDr6 = 0xffff0ff0;
constexpr uint64_t kGuestInitialDr7 = 0x400;
constexpr uint64_t kGuestInitialPat = 0x0007040600070406;

// EFER's bits a guest may have.
constexpr uint64_t kEferSyscall = 1u << 0;
constexpr uint64_t kEferLongMode = 1u << 8;
constexpr uint64_t kEferLongModeActive = 1u << 10;
constexpr uint64_t kEferNoExecute = 1u << 11;

// The registers as a reset leaves them, but for the general ones, the time stamp counter's and the
// interrupt controller's.
inline VcpuSystemState guestResetState() {
  VcpuSystemState state = {};
  constexpr VcpuSegment kData = {0, 0x93, 0xffff, 0};
  state.cs = {0xf000, 0x9b, 0xffff, 0xffff0000};
  state.ds = state.es = state.fs = state.gs = state.ss = kData;
  state.tr = {0, 0x8b, 0xffff, 0};
  state.ldtr = {0, 0x82, 0xffff, 0};
  state.gdtr = state.idtr = {0, 0, 0xffff, 0};
  state.cr0 = 0x60000010;
  state.xcr0 = 1;
  state.pat = kGuestInitialPat;
  state.dr6 = kGuestInitialDr6;
  state.dr7 = kGuestInitialDr7;
  return state;
}

inline void resetGuestVectors(FpuState &vectors) {
  vectors = {};
  vectors.controlWord = kInitialControlWord;
  vectors.mxcsr = kInitialMxcsr;
  vectors.xstateBv = 3;
}
} // namespace desktop::kernel
