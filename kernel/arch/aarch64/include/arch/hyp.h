/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The kernel's part at EL2
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <arch/context.h>
#include <cstddef>
#include <cstdint>
#include <desktop/types.h>
#include <kernel/memory.h>

// The kernel runs at EL1 whether or not it was entered at EL2, and keeps a small part at EL2 when
// it was: the switch between itself and a guest (hyp.S), and the few instructions only EL2 may run.
// That part runs with EL2's own translation, an identity map of memory, so everything it reads is
// named by its physical address. See kernel/guests.md#aarch64.

namespace desktop::kernel {

// The calls EL1 makes into EL2 with `hvc #0`, by the number in x0.
enum class HypCall : uint64_t {
  // Turns on EL2's translation and installs its vectors: x1 to x9 are TTBR0_EL2, TCR_EL2, MAIR_EL2,
  // SCTLR_EL2, VBAR_EL2, TPIDR_EL2 (this processor's HypProcessor), SP_EL2, VTCR_EL2 and HCR_EL2.
  // Only the stub start.S installs takes this, once on each processor.
  kInitialize = 0,

  // Runs the guest whose HypGuest x1 is, until it exits. Returns the HypExit in x0.
  kRun = 1,

  // Invalidates the translations of the guest whose VTTBR_EL2 x1 is, on every processor: the first
  // x2 pages of this processor's HypProcessor::pages, or everything if x2 is zero.
  kInvalidate = 2,

  // Returns in x0 to x3 the registers EL1 cannot read: ICH_VTR_EL2, MDCR_EL2, HCR_EL2 and
  // CNTHCTL_EL2.
  kDescribe = 3,

  // Turns on stage 2 translation for the kernel and its programs: x1 and x2 are VTCR_EL2 and
  // VTTBR_EL2. Only the stub takes this, once on each processor where HostExtensionsFixed.
  kIdentity = 4,
};

// Why the guest stopped: the vector EL2 took.
enum class HypExit : uint64_t {
  kSynchronous = 0,
  kInterrupt = 1,
  kFastInterrupt = 2,
  kError = 3,
};

// The EL1 registers a guest and the host each have their own of, in the order hyp.S saves them.
struct HypSystemRegisters {
  uint64_t sctlr;
  uint64_t cpacr;
  uint64_t ttbr0;
  uint64_t ttbr1;
  uint64_t tcr;
  uint64_t esr;
  uint64_t afsr0;
  uint64_t afsr1;
  uint64_t far;
  uint64_t mair;
  uint64_t amair;
  uint64_t vbar;
  uint64_t contextidr;
  uint64_t tpidr;
  uint64_t tpidrEl0;
  uint64_t tpidrroEl0;
  uint64_t par;
  uint64_t cntkctl;
  uint64_t csselr;
  uint64_t mdscr;
  uint64_t spEl0;
  uint64_t spEl1;
  uint64_t elr;
  uint64_t spsr;

  // The pointer authentication keys, A instruction, B instruction, A data, B data and generic, low
  // half first. Switched only on a processor that has them.
  uint64_t keys[10];
};

// The GIC's virtual CPU interface, which hyp.S loads for a guest and saves after it.
struct HypInterface {
  uint64_t control;
  uint64_t machine;
  uint64_t lists[16];
  uint64_t activePriorities[2][4];

  // Read after the guest, and not loaded: the maintenance interrupt's causes, the empty list
  // registers, and those whose interrupt the guest ended.
  uint64_t maintenance;
  uint64_t empty;
  uint64_t ended;
};

// One guest processor as EL2 runs it: in a page of its own, so that its physical address reaches
// all of it. The kernel fills it in before kRun and reads it after.
struct HypGuest {
  uint64_t x[31];
  uint64_t pc;
  uint64_t pstate;

  // HCR_EL2, VTTBR_EL2, MDCR_EL2, CPTR_EL2 and CNTHCTL_EL2 while the guest runs, and CNTVOFF_EL2,
  // VMPIDR_EL2 and VPIDR_EL2, which it reads.
  uint64_t hcr;
  uint64_t vttbr;
  uint64_t mdcr;
  uint64_t cptr;
  uint64_t cnthctl;
  uint64_t counterOffset;
  uint64_t affinity;
  uint64_t identity;

  // HypFlush bits for this entry, which EL2 clears.
  uint64_t flush;

  // The virtual timer's control and compare value.
  uint64_t timerControl;
  uint64_t timerCompare;

  HypSystemRegisters system;
  HypInterface interface;

  // What EL2 found on the guest's way out: ESR_EL2, FAR_EL2 and HPFAR_EL2.
  uint64_t syndrome;
  uint64_t faultAddress;
  uint64_t faultPage;

  // 16-byte aligned for stp of q registers.
  alignas(16) FpuState fpu;
};

static_assert(sizeof(HypGuest) <= kPageSize);
static_assert(offsetof(HypGuest, fpu) % 16 == 0);

// HypGuest::flush.
constexpr uint64_t kHypFlushGuest = 1 << 0; // this guest's translations, on this processor
constexpr uint64_t kHypFlushAll = 1 << 1;   // every guest's, on this processor

// What one processor's EL2 part keeps, in a page of its own whose physical address is TPIDR_EL2.
struct HypProcessor {
  // The HypGuest being run, or zero while the host runs.
  physaddr_t guest;

  // What the processor has: list registers, priority bits' active priority registers, and pointer
  // authentication.
  uint64_t lists;
  uint64_t priorityRegisters;
  uint64_t keys;

  // The host's EL2 controls, put back after each guest.
  uint64_t hcr;
  uint64_t mdcr;
  uint64_t cptr;
  uint64_t cnthctl;
  uint64_t affinity;
  uint64_t identity;

  // The host's x18 to x30 and where it called from.
  uint64_t x[13];
  uint64_t elr;
  uint64_t spsr;

  HypSystemRegisters system;
  alignas(16) FpuState fpu;

  // Guest physical addresses for kInvalidate, each shifted right by 12.
  static constexpr size_t kMostPages = 192;
  uint64_t pages[kMostPages];
};

// EL2's stack is the rest of the page, down from its end.
constexpr size_t kHypStackBytes = 512;
static_assert(sizeof(HypProcessor) <= kPageSize - kHypStackBytes);
static_assert(offsetof(HypProcessor, fpu) % 16 == 0);

// hyp.S. The stub's vectors are what start.S installs at EL2; HypCall::kInitialize replaces them
// with hypVectors.
extern "C" char hypStubVectors[];
extern "C" char hypVectors[];

// Whether the kernel left its stub at EL2: it was entered there, on a processor that can turn VHE
// off. Written by start.S.
extern "C" uint8_t HypervisorPresent;

// Whether it was entered at EL2 on a processor that keeps VHE on, as Apple's do: only the stub is
// there. Written by start.S.
extern "C" uint8_t HostExtensionsFixed;

// What a call returns in x0 to x3.
struct HypResult {
  uint64_t x[4];
};

// The call itself, with x1 and x2. Clobbers what a function call may. Panics if EL2 took an
// exception it had no use for.
HypResult hypCall(HypCall call, uint64_t first = 0, uint64_t second = 0);

// Sets up EL2 on this processor, the boot processor first. Does nothing without it.
void initializeHypervisor();

// This processor's part in running guests, once its part of the interrupt controller is set up: the
// interrupts that bring a guest out, the virtual CPU interface's maintenance interrupt and the
// guest's timer's. guest.cpp.
void initializeGuestProcessor();

// What EL2 says about this machine, once initializeHypervisor has run on the boot processor.
struct HypDescription {
  // Whether there is an EL2 the kernel can run guests from.
  bool present;

  // List registers, and active priority registers of each group.
  unsigned lists;
  unsigned priorityRegisters;

  // Guest physical address bits, and whether VMIDs have 16 bits rather than 8.
  unsigned addressBits;
  bool wideVmids;

  // Whether guests' memory is mapped in 2 MB blocks, which every processor can.
  bool blocks;

  // Whether there are pointer authentication keys to switch.
  bool keys;

  // VTCR_EL2, which every processor has.
  uint64_t vtcr;

  // The level a guest's translation starts at: 0, or 1 below 40 bits.
  unsigned startLevel;

  // HCR_EL2, MDCR_EL2, CPTR_EL2 and CNTHCTL_EL2 as the host runs.
  uint64_t hcr;
  uint64_t mdcr;
  uint64_t cptr;
  uint64_t cnthctl;
};

const HypDescription &hypDescription();

// This processor's HypProcessor.
HypProcessor &hypProcessor();

struct UserTables;

// The VTTBR_EL2 a guest's tables (UserTables::guest) are run with: the table EL2 starts from, and
// the guest's VMID, which is given here the first time. Zero if every VMID is taken. paging.cpp,
// with the rest of what knows the tables' layout.
uint64_t guestTranslation(UserTables &tables);
} // namespace desktop::kernel
