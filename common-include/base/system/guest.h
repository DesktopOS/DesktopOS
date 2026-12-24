/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guest system calls
 *   Desktop Kernel Core Component
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <base/system/thread.h>
#include <stddef.h>
#include <stdint.h>

// Virtual machines. The kernel runs a guest's processors, fills in its memory, and keeps each
// processor's local interrupt controller and timer: on x86_64 the local APIC, and on aarch64 the
// GIC's CPU interface and redistributor and the generic timer. Everything else a guest does returns
// to the program running it, its monitor. See kernel/guests.md.
namespace desktop {

// A guest's processors are numbered below this.
inline constexpr uint32_t kGuestMostVcpus = 64;

// guestCreate's options.
//
// kGuestMonitorInterrupts: the monitor keeps the processors' interrupt controllers and timers, as
// one that emulates a whole PC does, and the kernel keeps none. The controller's registers (the
// model-specific registers 0x1b, 0x6e0 and 0x800 to 0x8ff) are the monitor's, a halt always returns
// to it, and it delivers interrupts through VcpuExit: see kVcpuInterrupt. x86_64 only.
inline constexpr uint32_t kGuestMonitorInterrupts = 1u << 0;

// What vcpuReadState and vcpuWriteState transfer.
enum class VcpuStateKind : uint32_t {
  // VcpuGeneralState.
  kGeneral = 0,
  // VcpuSystemState.
  kSystem = 1,
  // VcpuVectorState.
  kVector = 2,
  // VcpuParavirtualState.
  kParavirtual = 3,
  // VcpuInterruptState.
  kInterrupts = 4,
};

// Why vcpuRun returned. The registers are in the exit record whatever the reason. The instruction
// that caused it has not run unless the reason says so, and the monitor finishes it: see
// VcpuExit::nextInstruction.
enum class VcpuExitReason : uint32_t {
  // vcpuKick was called, or the thread is to stop. Nothing happened in the guest; run it again.
  kKicked = 0,

  // The guest touched a physical address where its VMAR has nothing, or made an access the mapping
  // there forbids: a device. `address`, `access` and `error` say which, and the instruction has not
  // run. Its bytes are in `instruction` if the processor supplied them.
  //
  // On aarch64 the processor describes most loads and stores instead: then `size` is the bytes
  // moved, `target` the register they go to or come from, `access` says whether a load extends
  // their sign and fills a whole X register, and `nextInstruction` is set. Without a description,
  // such as for a load or store of a pair, it is zero.
  kMemoryAccess = 1,

  // The guest used an I/O port: `port`, `size` and `access`. For an `in`, the monitor puts the
  // value in rax; for an `out`, rax has it. With kVcpuAccessString the instruction is ins or outs,
  // whose data is in the guest's memory.
  kPortAccess = 2,

  // The guest ran cpuid, with the leaf in eax and the subleaf in ecx. The monitor puts the answer
  // in rax, rbx, rcx and rdx.
  kProcessorIdentity = 3,

  // The guest read or wrote a model-specific register the kernel does not keep, named by ecx. The
  // value is in edx:eax, for the monitor to read or fill in.
  //
  // On aarch64, a system register: `address` is its encoding, op0, op1, CRn, CRm and op2 from bit
  // 14 down, as in S<op0>_<op1>_C<n>_C<m>_<op2>, and `target` is the general register a read puts
  // the value in or a write takes it from, 31 being the zero register.
  kReadRegister = 4,
  kWriteRegister = 5,

  // The guest halted with its interrupts off, so nothing the kernel knows of will wake it. With
  // them on, a halt blocks inside vcpuRun, unless the guest has kGuestMonitorInterrupts. The
  // instruction is finished, and running the guest again goes on after it. Not on aarch64, where
  // wfi blocks inside vcpuRun whatever is masked, as it waits for an interrupt that would be taken
  // were it not.
  kHalted = 6,

  // The guest stopped on an error it could not handle: a triple fault. Its registers are as after a
  // reset. x86_64 only.
  kShutdown = 7,

  // The guest sent an interrupt that is not an ordinary one, such as those that start a processor.
  // `interruptCommand` is what it wrote to the interrupt command register. The instruction is
  // finished. x86_64 only.
  kInterruptCommand = 8,

  // The processor refused the guest's registers, such as a control register with a reserved bit set
  // through vcpuWriteState, and ran nothing. They are as after a reset. x86_64 only.
  kInvalidState = 9,

  // The guest called its hypervisor with hvc, as PSCI and the other SMC Calling Convention services
  // are called. The arguments are in its registers, and the instruction is finished. aarch64 only.
  kHypervisorCall = 10,

  // The guest would now take what the monitor asked for with kVcpuInterruptWindow or
  // kVcpuNonMaskableWindow, as `accepts` says. Nothing happened in the guest. x86_64 only.
  kInterruptWindow = 11,
};

// VcpuExit::access. Neither of the first two is a read.
inline constexpr uint32_t kVcpuAccessWrite = 1u << 0;
inline constexpr uint32_t kVcpuAccessFetch = 1u << 1;
// The access was the processor's own, to the guest's page tables.
inline constexpr uint32_t kVcpuAccessPageTable = 1u << 2;
// A port access by ins or outs, and one with a repeat prefix.
inline constexpr uint32_t kVcpuAccessString = 1u << 3;
inline constexpr uint32_t kVcpuAccessRepeat = 1u << 4;
// aarch64: a load extends the sign of what it reads, and it fills a whole X register rather than a
// W register, whose top half it clears.
inline constexpr uint32_t kVcpuAccessSignExtend = 1u << 5;
inline constexpr uint32_t kVcpuAccessWide = 1u << 6;

// VcpuExit::changes, what the monitor set before calling vcpuRun.
//
// kVcpuRegisters: take `registers` as the guest's. The monitor finishes an instruction this way: it
// puts the result in its registers and sets rip to `nextInstruction`.
inline constexpr uint32_t kVcpuRegisters = 1u << 0;
// kVcpuException: raise `exception` in the guest, with `exceptionCode` if kVcpuExceptionCode is
// given too. rip is the instruction blamed for it.
//
// On aarch64 the guest takes a synchronous exception at EL1, with ESR_EL1 giving `exception` as its
// class and `exceptionCode` as its syndrome, and FAR_EL1 `address`. pc is the instruction blamed,
// and class 0 with no syndrome is how an undefined instruction appears.
inline constexpr uint32_t kVcpuException = 1u << 1;
inline constexpr uint32_t kVcpuExceptionCode = 1u << 2;

// The rest are for a guest with kGuestMonitorInterrupts, and kInvalid for another.
//
// kVcpuInterrupt: deliver an external interrupt, by the vector `interrupt`, which may be any.
// kVcpuNonMaskable: deliver a non-maskable interrupt. Either is kInvalid if the guest would not
// take it (`accepts`), and only one of them or an exception is delivered at a time.
inline constexpr uint32_t kVcpuInterrupt = 1u << 3;
inline constexpr uint32_t kVcpuNonMaskable = 1u << 4;

// Return with kInterruptWindow as soon as the guest would take an interrupt, or a non-maskable one.
// For an interrupt, `windowPriority` is the class (the high four bits of its vector) that the task
// priority has to be below, or zero for one it does not hold back. Asked anew with each run.
inline constexpr uint32_t kVcpuInterruptWindow = 1u << 5;
inline constexpr uint32_t kVcpuNonMaskableWindow = 1u << 6;

// Take `taskPriority` as the guest's.
inline constexpr uint32_t kVcpuTaskPriority = 1u << 7;

// VcpuExit::accepts, what the guest would take if it were delivered now. Whether the task priority
// holds an interrupt back is for the monitor to look at.
inline constexpr uint32_t kVcpuAcceptsInterrupt = 1u << 0;
inline constexpr uint32_t kVcpuAcceptsNonMaskable = 1u << 1;

#if defined(__x86_64__)
struct VcpuGeneralState {
  uint64_t rax;
  uint64_t rbx;
  uint64_t rcx;
  uint64_t rdx;
  uint64_t rsi;
  uint64_t rdi;
  uint64_t rbp;
  uint64_t rsp;
  uint64_t r8;
  uint64_t r9;
  uint64_t r10;
  uint64_t r11;
  uint64_t r12;
  uint64_t r13;
  uint64_t r14;
  uint64_t r15;
  uint64_t rip;
  uint64_t rflags;
};

// A segment register with its hidden part. `attributes` holds the descriptor's access byte in bits
// 0 to 7 and its AVL, L, D/B and G bits in 8 to 11.
struct VcpuSegment {
  uint16_t selector;
  uint16_t attributes;
  uint32_t limit;
  uint64_t base;
};

struct VcpuSystemState {
  VcpuSegment cs;
  VcpuSegment ds;
  VcpuSegment es;
  VcpuSegment fs;
  VcpuSegment gs;
  VcpuSegment ss;
  VcpuSegment tr;
  VcpuSegment ldtr;

  // Only the base and limit are used.
  VcpuSegment gdtr;
  VcpuSegment idtr;

  uint64_t cr0;
  uint64_t cr2;
  uint64_t cr3;
  uint64_t cr4;

  // Takes SCE, LME, LMA and NXE.
  uint64_t efer;

  // Takes x87, SSE and AVX; x87 is always set, and AVX needs SSE.
  uint64_t xcr0;
  uint64_t pat;

  uint64_t dr[4];
  uint64_t dr6;
  uint64_t dr7;

  uint64_t star;
  uint64_t lstar;
  uint64_t cstar;
  uint64_t sfmask;
  uint64_t kernelGsBase;
  uint64_t sysenterCs;
  uint64_t sysenterEsp;
  uint64_t sysenterEip;

  // What rdtsc reads in the guest now, which a write leaves alone, and how far that is ahead of the
  // host's count, which a write sets. The offset holds until it is next set, so processors given
  // the same one read the same time. The host's count carries on over a suspend, unlike its own
  // rdtsc.
  uint64_t timeStampCounter;
  uint64_t countOffset;

  // What rdtscp puts in ecx.
  uint64_t timeStampCounterAux;

  // The page directory pointers of 32-bit PAE paging, which the processor loaded from memory with
  // cr3. A monitor that turns such paging on by a write, or changes cr3 under it, gives them.
  // Intel's processors take them and AMD's read memory instead, so there they read as zero.
  uint64_t pageDirectoryPointers[4];
};

// What the kernel keeps of a processor's interrupts: its local APIC and the event it is in the
// middle of delivering. A monitor moving a processor to another guest, or saving it, reads this and
// writes it back last: after the system state, since the timer is kept against the time stamp
// counter, and after the general state, a write of which ends a halt. Registers are as the guest
// reads them through their model-specific registers.
//
// For a guest with kGuestMonitorInterrupts, only `flags` without kVcpuHalted, `taskPriority` and
// `event` mean anything. The rest reads as zero and is ignored.
struct VcpuInterruptState {
  // kVcpuHalted; kVcpuInterruptShadow, for the instruction after sti or a move to ss not having
  // run, so that interrupts are held back for it; and kVcpuNonMaskableBlocked, for a non-maskable
  // interrupt being handled, which holds back another until an iret.
  uint32_t flags;

  uint32_t taskPriority;
  uint32_t spurious;

  // The error status register as the guest last latched it, and the errors noted since.
  uint32_t errorStatus;
  uint32_t errors;

  // The local vector table: the timer, thermal, performance counter, LINT0, LINT1 and error
  // entries.
  uint32_t lvt[6];
  uint32_t initialCount;
  uint32_t divide;

  // Interrupts raised and not yet taken, and those being serviced, 32 vectors to a word.
  uint32_t request[8];
  uint32_t service[8];
  uint64_t command;

  // When the timer next raises its interrupt, in the guest's time stamp counter, or ~0 for never;
  // and the deadline register.
  uint64_t timerExpiry;
  uint64_t deadline;

  // An interrupt or exception the processor has begun to deliver and delivers as it next runs, in
  // the form of AMD's event injection field: the vector, the type in bits 8 to 10 (0 an external
  // interrupt, 2 a non-maskable one, 3 an exception), bit 11 if the error code in bits 32 to 63
  // is pushed, and bit 31 set. Zero for none.
  uint64_t event;
};
inline constexpr uint32_t kVcpuInterruptShadow = 1u << 1;
inline constexpr uint32_t kVcpuNonMaskableBlocked = 1u << 2;

using VcpuVectorState = ThreadVectorState;
#elif defined(__aarch64__)
// pstate is as SPSR_EL1 holds it. Writes take its condition flags, DAIF, PAN, UAO, DIT, SSBS and
// mode, which is EL0t, EL1t or EL1h.
struct VcpuGeneralState {
  uint64_t x[31];
  uint64_t pc;
  uint64_t pstate;
};

// The EL1 registers, by their names without _EL1, except the two stack pointers and those that
// are EL0's.
struct VcpuSystemState {
  uint64_t spEl0;
  uint64_t spEl1;
  uint64_t elr;
  uint64_t spsr;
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

  // The virtual timer's CNTV_CTL_EL0 and CNTV_CVAL_EL0.
  uint64_t timerControl;
  uint64_t timerCompare;

  // What CNTVCT_EL0 reads in the guest now, which a write leaves alone, and how far that is ahead
  // of the host's, which a write sets. The offset holds until it is next set, so processors given
  // the same one read the same time. The count starts from zero when the processor is made.
  uint64_t counter;
  uint64_t countOffset;

  // Where the guest's redistributors are: 128 KB for each processor, in the order of their
  // numbers, which the kernel answers for. Zero for none, which leaves the addresses to the
  // monitor. The same on every processor.
  uint64_t redistributors;

  // The pointer authentication keys, low half first: APIAKey, APIBKey, APDAKey, APDBKey and
  // APGAKey. Kept only on a processor with pointer authentication, and zero elsewhere.
  uint64_t keys[10];
};

// What the kernel keeps of a processor's interrupts: the GIC's virtual CPU interface and the
// redistributor's state. A monitor moving a processor to another guest, or saving it, reads this
// and writes it back after the general state, a write of which ends a wait. The list registers and
// active priorities are as the processor holds them, so they move only between processors with as
// many list registers and priority bits.
struct VcpuInterruptState {
  // kVcpuHalted.
  uint32_t flags;

  // The redistributor: the private interrupts' enables, groups and configuration, a bit each, and
  // whether the processor is asleep (GICR_WAKER.ProcessorSleep).
  uint32_t enabled;
  uint32_t groups;
  uint32_t configuration;
  uint32_t asleep;
  uint8_t privatePriorities[32];

  // ICH_VMCR_EL2, ICH_LR<n>_EL2 with those past the processor's last zero, and ICH_AP0R<n>_EL2 and
  // ICH_AP1R<n>_EL2.
  uint64_t machine;
  uint64_t lists[16];
  uint64_t activePriorities[2][4];

  // Interrupts raised and not yet in a list register, a bit for each ID below 1020, 64 to a word,
  // and the priority each shared one was raised with.
  uint64_t pending[16];
  uint8_t priorities[1024];
};

using VcpuVectorState = ThreadVectorState;
#endif

// VcpuInterruptState::flags. The processor waits for an interrupt: it ran hlt with its interrupts
// on, or wfi, and has had none since.
inline constexpr uint32_t kVcpuHalted = 1u << 0;

// What the kernel shares with a guest that knows it is one, in the form the architecture's
// paravirtual interface defines: KVM's on x86_64, and Arm's paravirtualized time (DEN0057A) on
// aarch64. Each address is in the monitor's own memory, which it shares with the guest, and zero
// for none, as every field is when the processor is made. A read gives them back. Where the kernel
// can no longer store to one, it stops using it without error.
struct VcpuParavirtualState {
  // The stolen time record, 64 bytes aligned to 64, where the kernel says how long the processor's
  // thread has waited for a host processor while it had the guest to run. Before each entry to the
  // guest in which that has grown, the kernel adds it, in nanoseconds, to the time the record held
  // when this was set.
  //
  // - x86_64: KVM's steal time record, with the time at 0 and a version at 8, which is odd while
  //   the kernel writes the time. While the thread has lost its host processor with the guest to
  //   run, bit 0 of the byte at 16 is set. Another of the guest's processors that sets bit 1 then,
  //   with an atomic exchange, need not interrupt this one to have it drop its translations: it
  //   drops them before it next runs.
  // - aarch64: Arm's stolen time record, with the time at 8, written whole.
  uint64_t stolenTime;

  // x86_64: a byte, aligned to 4, that the kernel makes 1 as the guest runs with one interrupt in
  // service and none waiting. The guest then ends the interrupt by clearing bit 0 in place of
  // writing its controller's end of interrupt register. It is 0 whenever vcpuRun has returned.
  uint64_t endOfInterrupt;

  // x86_64: kVcpuCalls.
  uint32_t flags;
  uint32_t reserved;
};

// The kernel answers KVM's hypercalls, which the guest makes with vmmcall on AMD's processors and
// vmcall on Intel's. There is only KVM_HC_SEND_IPI, which interrupts several of the guest's
// processors at once. Without this the instructions are undefined.
inline constexpr uint32_t kVcpuCalls = 1u << 0;

// What the kernel and the monitor tell each other around a vcpuRun. The kernel writes all of it on
// return, with `changes` zero.
struct VcpuExit {
  VcpuExitReason reason;
  uint32_t changes;

  uint64_t address;
  uint32_t access;

  // Why a memory access was not made: kFault if nothing is mapped at the address, kAccessDenied if
  // the mapping forbids it, or what failed while its page was being produced.
  SystemCallError error;

  uint16_t port;

  // The bytes a port access moves at a time: 1, 2 or 4.
  uint8_t size;

  // How many bytes of `instruction` hold the guest's code from rip on, which can be more or less
  // than one instruction. Zero where the processor does not say, and the monitor has to read the
  // guest's memory.
  uint8_t instructionLength;
  uint8_t instruction[15];

  uint8_t exception;

  // For a guest with kGuestMonitorInterrupts: the vector to deliver, the class to wait for the task
  // priority to fall below, and the task priority's class, 0 to 15, as cr8 holds it. The kernel
  // fills in the last, and `accepts` with kVcpuAccepts flags.
  uint8_t interrupt;
  uint8_t windowPriority;
  uint8_t taskPriority;
  uint32_t accepts;

  uint32_t exceptionCode;

  uint64_t interruptCommand;

  // Where the instruction the monitor has to finish ends. Zero for a memory access, whose length
  // the kernel does not know, and where there is none to finish.
  uint64_t nextInstruction;

  // aarch64: the general register an access names; see kMemoryAccess and kReadRegister.
  uint8_t target;

  VcpuGeneralState registers;
};
} // namespace desktop

namespace desktop::base {

// Creates a guest with no processors and no memory. `memory` receives a VMAR that is its whole
// physical address space, from zero: the monitor maps pagesets into it with vmarMap, at any time.
//
// Requires SystemRights::kVms. kNoCall if the machine cannot run guests, because its processor
// lacks what the kernel needs or the firmware has turned it off.
//
// `payer` pays for the guest and for the tables its memory needs, and its handle needs kCharge, as
// for pagesetCharge: the monitor, when a service creates the guest for it. kPeerClosed for one that
// has exited. Running a guest needs no right but its handles.
//
// `options` is zero or kGuestMonitorInterrupts. kInvalid for one the architecture does not have.
//
// In the VMAR every mapping names its address, so a requested start of zero is address zero.
// vmarAlloc and image mappings are kInvalid, and mapping memory executable needs no kExecute on the
// pageset, since only the guest runs it. Closing the VMAR empties the guest.
SystemCall SystemCallError guestCreate(SystemHandle system, ProcessHandle payer, uint32_t options,
                                       GuestHandle *guest, VmarHandle *memory);

// Adds a processor to a guest, for the calling thread, which is the only one that may run it.
//
// `number` is its place in the guest and the ID of its local interrupt controller. kInvalid at
// kGuestMostVcpus or above, and kExists if the guest has that processor. It starts as a processor
// does after a reset, except that an interrupt controller the kernel keeps is already in x2APIC
// mode.
//
// On aarch64 it starts at EL1h with every exception masked and its translation off, and the number
// is its affinity: MPIDR_EL1 has the number modulo 16 in Aff0 and the rest in Aff1.
SystemCall SystemCallError vcpuCreate(GuestHandle guest, uint32_t number, VcpuHandle *vcpu);

// Runs a processor until something needs the monitor, and says what in `exit`.
//
// The kernel reads `changes` first, so a monitor that changed nothing sets it to zero, as the
// kernel leaves it. kInvalid from a thread other than the processor's, for changes it cannot make,
// for an exception while the guest is still taking another event, or for an interrupt it would not
// take, and kBusy while another thread has its state. None of these runs the guest, though the
// registers and task priority given with a refused event have been taken.
SystemCall SystemCallError vcpuRun(VcpuHandle vcpu, VcpuExit *exit);

// Raises an interrupt in a processor, from any thread: an edge, as a device's message is. `vector`
// is 16 to 255. One already raised and not yet taken is not raised twice, and a processor whose
// interrupt controller is off drops it. kInvalid for a guest with kGuestMonitorInterrupts.
//
// On aarch64 `vector` is a shared peripheral interrupt's ID, 32 to 1019, which the monitor's
// distributor routes, and `priority` the priority it gives it. x86_64 takes the priority from the
// vector and ignores `priority`.
SystemCall SystemCallError vcpuInterrupt(VcpuHandle vcpu, uint32_t vector, uint32_t priority);

// Makes the processor's vcpuRun return with kKicked, or its next one if it is not running. A guest
// that was halted still is, until an interrupt, or until its monitor sets its general registers or
// raises an exception.
SystemCall SystemCallError vcpuKick(VcpuHandle vcpu);

// Reads or replaces a processor's state, from any thread while it is not running: kBusy
// otherwise. `size` must be the size of the kind's structure. A write with a value the processor
// cannot hold is kInvalid and changes nothing.
SystemCall SystemCallError vcpuReadState(VcpuHandle vcpu, VcpuStateKind kind, void *buffer,
                                         size_t size);
SystemCall SystemCallError vcpuWriteState(VcpuHandle vcpu, VcpuStateKind kind, const void *buffer,
                                          size_t size);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/guest.calls.h>
