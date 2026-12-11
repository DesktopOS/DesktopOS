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
// processor's local interrupt controller and timer; everything else a guest does returns to the
// program running it, its monitor. See kernel/guests.md.
namespace desktop {

// A guest's processors are numbered below this.
inline constexpr uint32_t kGuestMostVcpus = 64;

// What vcpuReadState and vcpuWriteState transfer.
enum class VcpuStateKind : uint32_t {
  // VcpuGeneralState.
  kGeneral = 0,
  // VcpuSystemState.
  kSystem = 1,
  // VcpuVectorState.
  kVector = 2,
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
  kMemoryAccess = 1,

  // The guest used an I/O port: `port`, `size` and `access`. For an `in`, the monitor puts the
  // value in rax; for an `out`, rax has it. With kVcpuAccessString the instruction is ins or outs,
  // whose data is in the guest's memory.
  kPortAccess = 2,

  // The guest ran cpuid, with the leaf in eax and the subleaf in ecx. The monitor puts the answer
  // in
  // rax, rbx, rcx and rdx.
  kProcessorIdentity = 3,

  // The guest read or wrote a model-specific register the kernel does not keep, named by ecx. The
  // value is in edx:eax, for the monitor to read or fill in.
  kReadRegister = 4,
  kWriteRegister = 5,

  // The guest halted with its interrupts off, so nothing the kernel knows of will wake it. With
  // them on, a halt blocks inside vcpuRun. The instruction is finished, and running the guest again
  // goes on after it.
  kHalted = 6,

  // The guest stopped on an error it could not handle: a triple fault. Its registers are as after a
  // reset.
  kShutdown = 7,

  // The guest sent an interrupt that is not an ordinary one, such as those that start a processor.
  // `interruptCommand` is what it wrote to the interrupt command register. The instruction is
  // finished.
  kInterruptCommand = 8,

  // The processor refused the guest's registers, such as a control register with a reserved bit set
  // through vcpuWriteState, and ran nothing. They are as after a reset.
  kInvalidState = 9,
};

// VcpuExit::access. Neither of the first two is a read.
inline constexpr uint32_t kVcpuAccessWrite = 1u << 0;
inline constexpr uint32_t kVcpuAccessFetch = 1u << 1;
// The access was the processor's own, to the guest's page tables.
inline constexpr uint32_t kVcpuAccessPageTable = 1u << 2;
// A port access by ins or outs, and one with a repeat prefix.
inline constexpr uint32_t kVcpuAccessString = 1u << 3;
inline constexpr uint32_t kVcpuAccessRepeat = 1u << 4;

// VcpuExit::changes, what the monitor set before calling vcpuRun.
//
// kVcpuRegisters: take `registers` as the guest's. The monitor finishes an instruction this way: it
// puts the result in its registers and sets rip to `nextInstruction`.
inline constexpr uint32_t kVcpuRegisters = 1u << 0;
// kVcpuException: raise `exception` in the guest, with `exceptionCode` if kVcpuExceptionCode is
// given too. rip is the instruction blamed for it.
inline constexpr uint32_t kVcpuException = 1u << 1;
inline constexpr uint32_t kVcpuExceptionCode = 1u << 2;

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

  // What rdtsc reads in the guest now, and what rdtscp puts in ecx.
  uint64_t timeStampCounter;
  uint64_t timeStampCounterAux;
};

using VcpuVectorState = ThreadVectorState;
#endif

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
  uint32_t exceptionCode;

  uint64_t interruptCommand;

  // Where the instruction the monitor has to finish ends. Zero for a memory access, whose length
  // the kernel does not know, and where there is none to finish.
  uint64_t nextInstruction;

#if defined(__x86_64__)
  VcpuGeneralState registers;
#endif
};
} // namespace desktop

namespace desktop::base {

// Creates a guest with no processors and no memory. `memory` receives a VMAR that is its whole
// physical address space, from zero: the monitor maps pagesets into it with vmarMap, at any time.
//
// Requires SystemRights::kMachines. kNoCall if the machine cannot run guests, because its processor
// lacks what the kernel needs or the firmware has turned it off.
//
// `payer` pays for the guest and for the tables its memory needs, and its handle needs kCharge, as
// for pagesetCharge: the monitor, when a service creates the guest for it. kPeerClosed for one that
// has exited. Running a guest needs no right but its handles.
//
// In the VMAR every mapping names its address, so a requested start of zero is address zero.
// vmarAlloc and image mappings are kInvalid, and mapping memory executable needs no kExecute on the
// pageset, since only the guest runs it. Closing the VMAR empties the guest.
SystemCall SystemCallError guestCreate(SystemHandle system, ProcessHandle payer, GuestHandle *guest,
                                       VmarHandle *memory);

// Adds a processor to a guest, for the calling thread, which is the only one that may run it.
//
// `number` is its place in the guest and the ID of its local interrupt controller. kInvalid at
// kGuestMostVcpus or above, and kExists if the guest has that processor. It starts as a processor
// does after a reset, except that its interrupt controller is already in x2APIC mode.
SystemCall SystemCallError vcpuCreate(GuestHandle guest, uint32_t number, VcpuHandle *vcpu);

// Runs a processor until something needs the monitor, and says what in `exit`.
//
// The kernel reads `changes` first, so a monitor that changed nothing sets it to zero, as the
// kernel leaves it. kInvalid from a thread other than the processor's, for changes it cannot make,
// or for an exception while the guest is still taking another event, and kBusy while another thread
// has its state. None of these runs the guest.
SystemCall SystemCallError vcpuRun(VcpuHandle vcpu, VcpuExit *exit);

// Raises an interrupt in a processor, from any thread: an edge, as a device's message is. `vector`
// is 16 to 255. One already raised and not yet taken is not raised twice, and a processor whose
// interrupt controller is off drops it.
SystemCall SystemCallError vcpuInterrupt(VcpuHandle vcpu, uint32_t vector);

// Makes the processor's vcpuRun return with kKicked, or its next one if it is not running. A guest
// that was halted still is, until an interrupt, or until its monitor sets its general registers or
// raises an exception.
SystemCall SystemCallError vcpuKick(VcpuHandle vcpu);

// Reads or replaces a processor's registers, from any thread while it is not running: kBusy
// otherwise. `size` must be the size of the kind's structure. A write with a value the processor
// cannot hold is kInvalid and changes nothing.
SystemCall SystemCallError vcpuReadState(VcpuHandle vcpu, VcpuStateKind kind, void *buffer,
                                         size_t size);
SystemCall SystemCallError vcpuWriteState(VcpuHandle vcpu, VcpuStateKind kind, const void *buffer,
                                          size_t size);
} // namespace desktop::base

// Generated wrappers require the types declared above.
#include <base/system/guest.calls.h>
