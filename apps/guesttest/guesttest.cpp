/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guest test
 *   Desktop Test Suite
 **********************************************************/
#include "guesttest.h"
#include <algorithm>
#include <base/handle.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/guest.h>
#include <base/system/pageset.h>
#include <base/system/vmar.h>
#include <stdlib.h>
#include <string.h>
#include <vms.rpc.h>

// Runs small guests, as a monitor would: one that computes, takes its timer's interrupts, touches a
// device and halts, then others for each thing a monitor counts on. A program of its own because it
// ends with a guest running. Its exit code is how many checks failed. See kernel/guests.md. This
// file has what is common and x86_64's guests, and aarch64.cpp aarch64's.
//
// With `random` first, it runs guests of random code instead (fuzzing.md#guests):
//
//   GuestTest random [--seed N] [--guests N] [--steps N]
namespace desktop::guest_test {

SystemCallError createGuest(GuestHandle &guest, VmarHandle &memory, uint32_t options) {
  ProcessHandle payer;
  auto error = base::handleDuplicate(kCurrentProcess,
                                     ProcessRights::kCharge | ProcessRights::kTransfer, &payer);
  if (error != SystemCallError::kSuccess) {
    return error;
  }

  auto opened = base::openService("vms.guests");
  if (!opened.ok()) {
    (void)base::handleClose(payer);
    return opened.status();
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Guests::kInterfaceId);
  rpc::Guests::Client service(transport);
  auto request = service.createRequest();
  request.handles.payer = base::Process(payer);
  request.setOptions(options);
  auto answer = request.send().wait();
  if (!answer.ok()) {
    return answer.status();
  }

  error = static_cast<SystemCallError>(answer.results().getStatus());
  if (error == SystemCallError::kSuccess) {
    guest = GuestHandle(static_cast<uint64_t>(answer.handles.guest.release()));
    memory = answer.handles.memory.release();
  }
  return error;
}
} // namespace desktop::guest_test

#if defined(__x86_64__)
#include <atomic>
#include <chrono>
#include <cpuid.h>
#include <functional>
#include <stdint.h>
#include <thread>
#include <unistd.h>
#include <vector>

// The guests' code, which runs where kCode says. It names its data by absolute address, the same in
// every guest: what each counts and finds is in Results.
asm(R"(
.pushsection .rodata
.intel_syntax noprefix
.code64
.global guestCode, guestCodeEnd
guestCode:

.global guestMain
guestMain:
    # 1 + 2 + ... + 1000.
    xor eax, eax
    mov ecx, 1000
.Lsum:
    add rax, rcx
    dec rcx
    jnz .Lsum
    mov qword ptr [0xa000], rax

    # A page at address zero, and a vector register to find unchanged at the end.
    mov rax, qword ptr [0]
    mov qword ptr [0xa008], rax
    mov rax, 0x1122334455667788
    vmovq xmm7, rax
    vinserti128 ymm7, ymm7, xmm7, 1

    # The local APIC on, its timer at a divisor of one and one shot of 2 ms, waited for running.
    xor edx, edx
    mov ecx, 0x80f
    mov eax, 0x1ff
    wrmsr
    mov ecx, 0x83e
    mov eax, 0xb
    wrmsr
    mov ecx, 0x832
    mov eax, 0x40
    wrmsr
    mov ecx, 0x838
    mov eax, 2000000
    wrmsr
    sti
.Lspin:
    pause
    cmp dword ptr [0xa010], 1
    jb .Lspin

    # And one of 5 ms, waited for halted.
    mov eax, 5000000
    wrmsr
.Lhalt:
    cli
    cmp dword ptr [0xa010], 2
    jae .Lwoken
    sti
    hlt
    jmp .Lhalt
.Lwoken:
    sti

    # A device's registers, then ports.
.global guestDeviceRead
guestDeviceRead:
    mov eax, dword ptr [0x10000000]
    inc eax
.global guestDeviceWrite
guestDeviceWrite:
    mov dword ptr [0x10000004], eax
    mov dx, 0x3f8
    mov al, 0x68
    out dx, al
    xor eax, eax
    in al, 0x60
    mov dword ptr [0xa018], eax

    mov eax, 0x40000000
    xor ecx, ecx
    cpuid
    mov dword ptr [0xa01c], ebx

    # A model-specific register the monitor has, and one it has not.
    mov ecx, 0x1234
    rdmsr
    mov dword ptr [0xa020], eax
    mov ecx, 0x1235
    wrmsr

    # An instruction no guest has.
    vmmcall

    vextracti128 xmm6, ymm7, 1
    vmovq rax, xmm6
    mov qword ptr [0xa028], rax
    rdtsc
    shl rdx, 32
    or rax, rdx
    mov qword ptr [0xa030], rax
    cli
    hlt

# Counts interrupts by vector 0x40.
.global guestTimer
guestTimer:
    push rax
    push rcx
    push rdx
    inc dword ptr [0xa010]
    mov ecx, 0x80b
    xor eax, eax
    xor edx, edx
    wrmsr
    pop rdx
    pop rcx
    pop rax
    iretq

# Counts a general protection exception and passes over the two bytes of wrmsr.
.global guestProtection
guestProtection:
    inc dword ptr [0xa014]
    add rsp, 8
    add qword ptr [rsp], 2
    iretq

# Counts an invalid opcode and passes over the three bytes of vmmcall.
.global guestOpcode
guestOpcode:
    inc dword ptr [0xa038]
    add qword ptr [rsp], 3
    iretq

# Counts for as long as it runs, taking interrupts.
.global guestSpin
guestSpin:
    xor edx, edx
    mov ecx, 0x80f
    mov eax, 0x1ff
    wrmsr
    sti
.Lcount:
    inc qword ptr [0xa040]
    jmp .Lcount

# Waits for interrupts, then sends one to processor 0, for as many as it gets.
.global guestAnswer
guestAnswer:
    xor edx, edx
    mov ecx, 0x80f
    mov eax, 0x1ff
    wrmsr
    sti
.Lwait:
    hlt
    jmp .Lwait

.global guestReply
guestReply:
    push rax
    push rcx
    push rdx
    inc dword ptr [0xa048]
    mov ecx, 0x830
    mov eax, 0x40
    xor edx, edx
    wrmsr
    mov ecx, 0x80b
    xor eax, eax
    wrmsr
    pop rdx
    pop rcx
    pop rax
    iretq

# Processor 0's half: a hundred round trips to processor 1, then an interrupt that would start it.
.global guestAsk
guestAsk:
    xor edx, edx
    mov ecx, 0x80f
    mov eax, 0x1ff
    wrmsr
    xor ebx, ebx
.Lask:
    inc ebx
    mov ecx, 0x830
    mov eax, 0x41
    mov edx, 1
    wrmsr
.Lanswer:
    cli
    cmp dword ptr [0xa010], ebx
    jae .Lanswered
    sti
    hlt
    jmp .Lanswer
.Lanswered:
    sti
    cmp ebx, 100
    jb .Lask
    mov eax, 0x608
    mov edx, 1
    wrmsr
    cli
    hlt

# Reads, then writes, the page at 2 MB until either leaves the guest.
.global guestRead
guestRead:
    mov rax, qword ptr [0x200000]
    inc qword ptr [0xa040]
    jmp guestRead
.global guestWrite
guestWrite:
    mov qword ptr [0x200000], rax
    inc qword ptr [0xa040]
    jmp guestWrite

.global guestIdentity
guestIdentity:
    cpuid
    jmp guestIdentity

.global guestFault
guestFault:
    ud2

# Halts until it has taken two interrupts by vector 0x40, its timer's one of 200 ms among them, then
# reads the device.
.global guestSleep
guestSleep:
    xor edx, edx
    mov ecx, 0x80f
    mov eax, 0x1ff
    wrmsr
    mov ecx, 0x83e
    mov eax, 0xb
    wrmsr
    mov ecx, 0x832
    mov eax, 0x40
    wrmsr
    mov ecx, 0x838
    mov eax, 200000000
    wrmsr
.Lsleep:
    cli
    cmp dword ptr [0xa010], 2
    jae .Lslept
    inc qword ptr [0xa040]
    sti
    hlt
    jmp .Lsleep
.Lslept:
    sti
    mov eax, dword ptr [0x10000000]
    cli
    hlt

# KVM's hypercall, which testParavirtual makes vmcall on Intel's processors.
.global guestCall
guestCall:
    vmmcall
    ret

# A call there is none of; an interrupt by vector 0x40 to processors 0 and 1, one by 0x41 to 1 and 3,
# which there is none of, and one that is no interrupt. Then takes its own and halts.
.global guestCalls
guestCalls:
    xor edx, edx
    mov ecx, 0x80f
    mov eax, 0x1ff
    wrmsr
    mov eax, 99
    call guestCall
    mov qword ptr [0xa050], rax
    mov eax, 10
    mov ebx, 3
    xor ecx, ecx
    xor edx, edx
    mov esi, 0x40
    call guestCall
    mov qword ptr [0xa058], rax
    mov eax, 10
    mov ebx, 5
    mov edx, 1
    mov esi, 0x41
    call guestCall
    mov qword ptr [0xa060], rax
    mov eax, 10
    mov esi, 0x40040
    call guestCall
    mov qword ptr [0xa068], rax
    sti
    nop
    cli
    hlt

# Reads 2 MB on for as long as it runs, saying what it read.
.global guestWatch
guestWatch:
    mov rax, qword ptr [0x200000]
    mov qword ptr [0xa050], rax
    inc qword ptr [0xa040]
    jmp guestWatch

# Counts interrupts by vector 0x42, and those of them it ends by clearing the byte at 0xb040. Reads
# the device before it ends one if the number at 0xa058 is not zero.
.global guestEnd
guestEnd:
    push rax
    push rcx
    push rdx
    inc dword ptr [0xa010]
    cmp qword ptr [0xa058], 0
    je .Lend
    mov eax, dword ptr [0x10000000]
.Lend:
    btr dword ptr [0xb040], 0
    jnc .Lwrite
    inc qword ptr [0xa050]
    jmp .Lended
.Lwrite:
    mov ecx, 0x80b
    xor eax, eax
    xor edx, edx
    wrmsr
.Lended:
    pop rdx
    pop rcx
    pop rax
    iretq

# Holds an interrupt by vector 0x43 back with its task priority, says what its interrupt controller
# shows, and lets it through by cr8, or by the controller's register if the number at 0xa058 is not
# zero. Then makes the controller note an error, writes it two values it refuses, and reads what it
# never changes.
.global guestPriority
guestPriority:
    xor edx, edx
    mov ecx, 0x80f
    mov eax, 0x1ff
    wrmsr
    sti
    mov ecx, 0x808
    mov eax, 0x53
    wrmsr
    mov ecx, 0x83f
    mov eax, 0x43
    wrmsr
    mov rax, cr8
    mov dword ptr [0xa080], eax
    mov ecx, 0x822
    rdmsr
    mov dword ptr [0xa084], eax
    mov ecx, 0x80a
    rdmsr
    mov dword ptr [0xa088], eax
    xor eax, eax
    cmp qword ptr [0xa058], 0
    jne .Lregister
    mov cr8, rax
    jmp .Llowered
.Lregister:
    mov ecx, 0x808
    xor edx, edx
    wrmsr
.Llowered:
    nop
    mov ecx, 0x83f
    mov eax, 3
    xor edx, edx
    wrmsr
    mov ecx, 0x828
    xor eax, eax
    wrmsr
    rdmsr
    mov dword ptr [0xa08c], eax
    mov ecx, 0x80b
    mov eax, 1
    wrmsr
    mov ecx, 0x808
    mov eax, 0x100
    wrmsr
    mov ecx, 0x802
    rdmsr
    mov dword ptr [0xa090], eax
    mov ecx, 0x803
    rdmsr
    mov dword ptr [0xa094], eax
    mov ecx, 0x80d
    rdmsr
    mov dword ptr [0xa098], eax
    cli
    hlt

# Vector 0x43: says what the controller shows now, and sends one of the same class, by vector 0x40,
# which waits for the end of this one whatever the interrupt flag is.
.global guestHeld
guestHeld:
    push rax
    push rcx
    push rdx
    mov ecx, 0x812
    rdmsr
    mov dword ptr [0xa09c], eax
    mov ecx, 0x80a
    rdmsr
    mov dword ptr [0xa0a0], eax
    mov ecx, 0x83f
    mov eax, 0x40
    xor edx, edx
    wrmsr
    sti
    nop
    mov eax, dword ptr [0xa010]
    mov dword ptr [0xa0a4], eax
    cli
    mov ecx, 0x80b
    xor eax, eax
    wrmsr
    pop rdx
    pop rcx
    pop rax
    iretq

# Adds up the first byte of each page from 4 MB to 8 MB, leaving a one in each, and starts again
# once the monitor has looked (checkLargePages).
.global guestPages
guestPages:
    cpuid
    mov esi, 0x400000
    xor ebx, ebx
.Lpage:
    movzx eax, byte ptr [rsi]
    add rbx, rax
    mov byte ptr [rsi], 1
    add rsi, 4096
    cmp rsi, 0x800000
    jb .Lpage
    mov qword ptr [0xa040], rbx
    jmp guestPages

# The next three are measured, each between two cpuids. The first they run, before anything else of
# their own, is for the monitor to give them their numbers in registers.
#
# Writes to each page from r14 to r15, then makes r13 reads, each of an address that follows from
# the one before, at most r12 past r14.
.global guestWalk
guestWalk:
    cpuid
    mov rsi, r14
.Ltouch:
    mov byte ptr [rsi], 1
    add rsi, 4096
    cmp rsi, r15
    jb .Ltouch
    cpuid
    mov eax, 1
.Lwalk:
    imul rax, rax, 1664525
    add rax, 1013904223
    mov rbx, rax
    shr rbx, 16
    and rbx, r12
    movzx ecx, byte ptr [r14 + rbx]
    add rax, rcx
    dec r13
    jnz .Lwalk
    cpuid
    jmp guestWalk

# Interrupts itself by vector 0x40, r12 times.
.global guestSelf
guestSelf:
    xor edx, edx
    mov ecx, 0x80f
    mov eax, 0x1ff
    wrmsr
    sti
    cpuid
.Lself:
    mov ecx, 0x83f
    mov eax, 0x40
    xor edx, edx
    wrmsr
    dec r12
    jnz .Lself
    cpuid
    jmp guestSelf

# Interrupts processor 1, which interrupts it back, r12 times. Neither halts.
.global guestPing
guestPing:
    xor edx, edx
    mov ecx, 0x80f
    mov eax, 0x1ff
    wrmsr
    sti
    cpuid
    xor ebx, ebx
.Lping:
    inc ebx
    mov ecx, 0x830
    mov eax, 0x41
    mov edx, 1
    wrmsr
.Lpong:
    cmp dword ptr [0xa010], ebx
    jb .Lpong
    cmp rbx, r12
    jb .Lping
    cpuid
    jmp guestPing

# For a monitor that keeps the interrupt controller, whose registers the first two are. Between the
# cpuids it is asked to say when an interrupt would be taken: with interrupts on after a while off,
# and, if the number at 0xa058 is zero, with the task priority below 4. The one after is for a
# non-maskable interrupt.
.global guestMonitored
guestMonitored:
    mov ecx, 0x1b
    rdmsr
    mov ecx, 0x80b
    xor eax, eax
    xor edx, edx
    wrmsr
    sti
    hlt
    cli
    cpuid
    nop
    sti
    nop
.global guestMonitoredOpen
guestMonitoredOpen:
    cpuid
    cmp qword ptr [0xa058], 0
    jne .Lunchanged
    mov eax, 5
    mov cr8, rax
    cpuid
    mov eax, 4
    mov cr8, rax
    mov eax, 3
    mov cr8, rax
.global guestMonitoredLowered
guestMonitoredLowered:
    nop
.Lunchanged:
    cpuid
    nop
    cli
    hlt

# Counts interrupts by vector 0x44, which end as they are taken.
.global guestCounted
guestCounted:
    inc dword ptr [0xa010]
    iretq

# Counts non-maskable interrupts, and calls the monitor in the middle of each.
.global guestNonMaskable
guestNonMaskable:
    push rax
    push rbx
    push rcx
    push rdx
    inc dword ptr [0xa048]
    cpuid
    pop rdx
    pop rcx
    pop rbx
    pop rax
.global guestNonMaskableEnd
guestNonMaskableEnd:
    iretq

.code32
.global guestLegacy
guestLegacy:
    inc dword ptr [0xa010]
    cli
    hlt

.code16
.global guestReal
guestReal:
    mov ax, 0x1234
    mov word ptr [0xa04c], ax
    cli
    hlt

# As a PC's firmware: from the reset vector, a jump to here, which waits for interrupts by vector 8.
.global guestFirmware
guestFirmware:
    xor ax, ax
    mov ds, ax
    mov ss, ax
    mov sp, 0x9000
    sti
.Ltick:
    hlt
    jmp .Ltick
.global guestTick
guestTick:
    inc word ptr [0xa04c]
    iret
.code64

guestCodeEnd:
.att_syntax prefix
.popsection
)");

extern "C" const uint8_t guestCode[], guestCodeEnd[], guestMain[], guestDeviceRead[],
    guestDeviceWrite[], guestTimer[], guestProtection[], guestOpcode[], guestSpin[], guestAnswer[],
    guestReply[], guestAsk[], guestRead[], guestWrite[], guestIdentity[], guestFault[], guestReal[],
    guestSleep[], guestCall[], guestCalls[], guestWatch[], guestEnd[], guestPages[], guestWalk[],
    guestSelf[], guestPing[], guestPriority[], guestHeld[], guestMonitored[], guestMonitoredOpen[],
    guestMonitoredLowered[], guestCounted[], guestNonMaskable[], guestNonMaskableEnd[],
    guestLegacy[], guestFirmware[], guestTick[];

namespace {
using namespace desktop;
using namespace desktop::guest_test;
using namespace std::chrono_literals;

// Where things are in every guest's memory. The first gigabyte is mapped as it is, in 2 MB pages,
// though only the first 2 MB are memory, but for guests made with more.
constexpr size_t kMemory = 2 << 20;
constexpr uint64_t kTables = 0x1000;
constexpr uint64_t kSegments = 0x4000;
constexpr uint64_t kInterrupts = 0x5000;
constexpr uint64_t kStack = 0x9000;
constexpr uint64_t kResults = 0xa000;
constexpr uint64_t kStolenTime = 0xb000;
constexpr uint64_t kEndOfInterrupt = 0xb040;
constexpr uint64_t kCode = 0x10000;
constexpr uint64_t kDevice = 0x10000000;
constexpr uint64_t kExtra = 0x200000;

constexpr uint16_t kCodeSelector = 8;
constexpr uint16_t kDataSelector = 16;

constexpr uint64_t kZeroPage = 0x5a5a1234;

// At kResults, as the code above writes it.
struct Results {
  uint64_t sum;
  uint64_t zeroPage;
  volatile uint32_t timers;
  uint32_t protections;
  uint32_t port;
  uint32_t identity;
  uint32_t modelRegister;
  uint32_t unused;
  uint64_t vector;
  uint64_t time;
  uint32_t opcodes;
  uint32_t unused1;
  volatile uint64_t count;
  uint32_t replies;
  uint16_t real;
  uint16_t unused2;
  volatile uint64_t answers[4];
  uint64_t unused3[2];

  // What guestPriority and guestHeld read of the interrupt controller.
  struct {
    uint32_t class8, request, held, errors, id, version, logicalId, service, serving, nested;
  } controller;
};
static_assert(offsetof(Results, vector) == 0x28);
static_assert(offsetof(Results, count) == 0x40);
static_assert(offsetof(Results, real) == 0x4c);
static_assert(offsetof(Results, answers) == 0x50);
static_assert(offsetof(Results, controller) == 0x80);

uint64_t at(const uint8_t *code) { return kCode + static_cast<uint64_t>(code - guestCode); }

// A guest, its memory as this program sees it, and the memory's handle.
struct Machine {
  GuestHandle guest;
  VmarHandle memory;
  PagesetHandle pages;
  uint8_t *bytes = nullptr;
  uintptr_t mapped = 0;
  VmarHandle window;

  explicit Machine(size_t size = kMemory, uint32_t options = 0) {
    if (!expect("guestCreate", createGuest(guest, memory, options)) ||
        !expect("pagesetCreate", base::pagesetCreate(size, 0, &pages)) ||
        !expect("pagesetAlloc", base::pagesetAlloc(pages, 0, size)) ||
        !expect("mapping a guest's memory", map(0, size, MemoryPermissions::kReadWriteExecute))) {
      return;
    }

    expect("vmarReserve", base::vmarReserve(kCurrentAddressSpace, size, 0, &mapped, &window));
    VmarMapRequest request = {};
    request.vmar = window;
    request.requestedStart = mapped;
    request.size = size;
    request.protection = request.maximumProtection = MemoryPermissions::kReadWrite;
    request.cache = MemoryCache::kWriteBack;
    request.pageset = pages;
    if (!expect("mapping it here", base::vmarMap(&request, &mapped))) {
      return;
    }
    bytes = reinterpret_cast<uint8_t *>(mapped);
    build();
  }

  ~Machine() {
    (void)base::handleClose(window);
    (void)base::handleClose(pages);
    (void)base::handleClose(memory);
    (void)base::handleClose(guest);
  }

  SystemCallError map(uint64_t address, size_t size, MemoryPermissions protection,
                      uint64_t offset = 0) {
    VmarMapRequest request = {};
    request.vmar = memory;
    request.requestedStart = address;
    request.size = size;
    request.protection = request.maximumProtection = protection;
    request.cache = MemoryCache::kWriteBack;
    request.pageset = pages;
    request.pagesetOffset = offset;
    uintptr_t start = ~uintptr_t{0};
    auto error = base::vmarMap(&request, &start);
    if ((error == SystemCallError::kSuccess) && (start != address)) {
      return SystemCallError::kUnexpected;
    }
    return error;
  }

  template <typename T> T &in(uint64_t address) { return *reinterpret_cast<T *>(bytes + address); }
  Results &results() { return in<Results>(kResults); }

  // Page tables, segments, and gates for the handlers.
  void build() {
    constexpr uint64_t kTable = 3;
    constexpr uint64_t kLarge = 0x83;
    in<uint64_t>(0) = kZeroPage;
    in<uint64_t>(kTables) = (kTables + 0x1000) | kTable;
    in<uint64_t>(kTables + 0x1000) = (kTables + 0x2000) | kTable;
    for (uint64_t i = 0; i < 512; ++i) {
      in<uint64_t>(kTables + 0x2000 + i * 8) = (i << 21) | kLarge;
    }
    in<uint64_t>(kSegments + kCodeSelector) = 0x00af9b000000ffff;
    in<uint64_t>(kSegments + kDataSelector) = 0x00cf93000000ffff;
    gate(2, guestNonMaskable);
    gate(6, guestOpcode);
    gate(13, guestProtection);
    gate(0x40, guestTimer);
    gate(0x41, guestReply);
    gate(0x42, guestEnd);
    gate(0x43, guestHeld);
    gate(0x44, guestCounted);
    memcpy(bytes + kCode, guestCode, static_cast<size_t>(guestCodeEnd - guestCode));
  }

  void gate(unsigned vector, const uint8_t *handler) {
    auto address = at(handler);
    auto *entry = &in<uint64_t>(kInterrupts + vector * 16);
    entry[0] = (address & 0xffff) | (uint64_t{kCodeSelector} << 16) | (uint64_t{0x8e00} << 32) |
               ((address >> 16) << 48);
    entry[1] = address >> 32;
  }
};

// A processor, in 64-bit mode at `code`.
struct Processor {
  VcpuHandle vcpu;
  VcpuExit exit = {};

  Processor(Machine &machine, uint32_t number, const uint8_t *code) {
    if (!expect("vcpuCreate", base::vcpuCreate(machine.guest, number, &vcpu))) {
      return;
    }

    VcpuSystemState system = {};
    expect("reading the system state", read(VcpuStateKind::kSystem, system));
    system.cs = {kCodeSelector, 0xa9b, 0xffffffff, 0};
    system.ds = system.es = system.ss = {kDataSelector, 0xc93, 0xffffffff, 0};
    system.gdtr = {0, 0, 23, kSegments};
    system.idtr = {0, 0, 0xfff, kInterrupts};
    system.cr0 = 0x80010033;
    system.cr3 = kTables;
    system.cr4 = 0x40620;
    system.efer = 0xd00;
    system.xcr0 = 7;
    expect("writing the system state", write(VcpuStateKind::kSystem, system));

    VcpuGeneralState general = {};
    general.rip = at(code);
    general.rsp = kStack - number * 0x800;
    general.rflags = 2;
    expect("writing the general state", write(VcpuStateKind::kGeneral, general));
  }

  ~Processor() { (void)base::handleClose(vcpu); }

  template <typename T> SystemCallError read(VcpuStateKind kind, T &state) {
    return base::vcpuReadState(vcpu, kind, &state, sizeof(state));
  }
  template <typename T> SystemCallError write(VcpuStateKind kind, const T &state) {
    return base::vcpuWriteState(vcpu, kind, &state, sizeof(state));
  }

  // Runs until something other than a kick nobody here asked for.
  bool run() {
    if (!expect("vcpuRun", base::vcpuRun(vcpu, &exit))) {
      return false;
    }
    return check("vcpuRun left changes for the next", !exit.changes);
  }

  // Runs, and checks why it stopped.
  bool runTo(const char *what, VcpuExitReason reason) {
    if (!run()) {
      return false;
    }
    if (exit.reason != reason) {
      base::logError("Guests: %s: stopped for %u, not %u, at %#llx, address %#llx.", what,
                     static_cast<unsigned>(exit.reason), static_cast<unsigned>(reason),
                     static_cast<unsigned long long>(exit.registers.rip),
                     static_cast<unsigned long long>(exit.address));
      ++failures;
      return false;
    }
    return true;
  }

  void finish(uint64_t next) {
    exit.registers.rip = next;
    exit.changes = kVcpuRegisters;
  }
  void finish() { finish(exit.nextInstruction); }
};

// The instructions that touch the device: an opcode, a byte each of ModRM and SIB, and an address.
constexpr uint64_t kDeviceInstruction = 7;

// Computes, takes a timer interrupt running and another halted, touches a device address and halts,
// with the monitor's part of ports, processor identity and model-specific registers between.
void testGuest() {
  Machine machine;
  Processor processor(machine, 0, guestMain);
  if (failures) {
    return;
  }
  auto &exit = processor.exit;

  // Where the processor supplies an instruction's bytes, they are the guest's.
  auto supplied = [&](const uint8_t *code) {
    return !exit.instructionLength ||
           !memcmp(exit.instruction, code,
                   std::min<size_t>(exit.instructionLength, kDeviceInstruction));
  };

  if (!processor.runTo("the device's read", VcpuExitReason::kMemoryAccess)) {
    return;
  }
  auto &results = machine.results();
  check("the guest did not add up", results.sum == 500500);
  check("the guest did not find its page at address zero", results.zeroPage == kZeroPage);
  check("the guest did not take two timer interrupts", results.timers == 2);
  check("the read is not of the device",
        (exit.address == kDevice) && !exit.access && (exit.error == SystemCallError::kFault));
  check("the read is not where it should be", exit.registers.rip == at(guestDeviceRead));
  check("the read's bytes are wrong", supplied(guestDeviceRead));
  base::logInfo("Guests: the processor supplied %u bytes of the instruction.",
                exit.instructionLength);
  exit.registers.rax = 0x1000;
  processor.finish(exit.registers.rip + kDeviceInstruction);

  if (!processor.runTo("the device's write", VcpuExitReason::kMemoryAccess)) {
    return;
  }
  check("the write is not of the device",
        (exit.address == kDevice + 4) && (exit.access == kVcpuAccessWrite));
  check("the write is not of what was read, plus one", exit.registers.rax == 0x1001);
  check("the write's bytes are wrong", supplied(guestDeviceWrite));
  processor.finish(exit.registers.rip + kDeviceInstruction);

  if (!processor.runTo("a port's output", VcpuExitReason::kPortAccess)) {
    return;
  }
  check("the output is wrong", (exit.port == 0x3f8) && (exit.size == 1) &&
                                   (exit.access == kVcpuAccessWrite) &&
                                   (static_cast<uint8_t>(exit.registers.rax) == 'h'));
  processor.finish();
  if (!processor.runTo("a port's input", VcpuExitReason::kPortAccess)) {
    return;
  }
  check("the input is wrong", (exit.port == 0x60) && (exit.size == 1) && !exit.access);
  exit.registers.rax = 0x77;
  processor.finish();

  if (!processor.runTo("cpuid", VcpuExitReason::kProcessorIdentity)) {
    return;
  }
  check("the leaf is wrong", exit.registers.rax == 0x40000000);
  exit.registers.rbx = 0x6b736544;
  processor.finish();

  if (!processor.runTo("rdmsr", VcpuExitReason::kReadRegister)) {
    return;
  }
  check("the register read is wrong", exit.registers.rcx == 0x1234);
  // Again with the upper half of rcx set, which a processor ignores. QEMU does not when it looks up
  // whether the register is the guest's (cpu_svm_check_intercept_param), and reads the host's.
  if (!isEmulated()) {
    constexpr uint64_t kUpper = uint64_t{1} << 32;
    exit.changes = kVcpuRegisters;
    exit.registers.rcx |= kUpper;
    if (!processor.runTo("rdmsr with the upper half of rcx set", VcpuExitReason::kReadRegister)) {
      return;
    }
    check("the register read is wrong", exit.registers.rcx == (kUpper | 0x1234));
  }
  exit.registers.rax = 0x99;
  processor.finish();
  if (!processor.runTo("wrmsr", VcpuExitReason::kWriteRegister)) {
    return;
  }
  check("the register written is wrong", exit.registers.rcx == 0x1235);
  exit.changes = kVcpuException | kVcpuExceptionCode;
  exit.exception = 13;
  exit.exceptionCode = 0;

  if (!processor.runTo("the last halt", VcpuExitReason::kHalted)) {
    return;
  }
  check("the guest did not get the port's input", results.port == 0x77);
  check("the guest did not get the processor's identity", results.identity == 0x6b736544);
  check("the guest did not get the register", results.modelRegister == 0x99);
  check("the guest did not take the monitor's exception once", results.protections == 1);
  check("the guest did not take one for vmmcall", results.opcodes == 1);
  check("the guest lost a vector register", results.vector == 0x1122334455667788);

  // Time starts with the guest, and both timers ran in it.
  VcpuSystemState system = {};
  expect("reading the system state", processor.read(VcpuStateKind::kSystem, system));
  check("the guest's time did not go on", system.timeStampCounter > results.time);
  check("the guest's time did not start with it", results.time < uint64_t{1} << 40);
  testCountOffset(processor, system);
}

// Leaves a guest from another thread: by kicks, while it runs, before it runs and while it is
// halted; and by interrupts, which it takes without its monitor hearing of them.
void testOtherThreads() {
  Machine machine;
  Processor processor(machine, 0, guestSpin);
  if (failures) {
    return;
  }
  auto &results = machine.results();

  expect("vcpuKick", base::vcpuKick(processor.vcpu));
  if (processor.runTo("a kick before running", VcpuExitReason::kKicked)) {
    check("a kicked guest ran", !results.count);
  }

  std::thread other([&] {
    waitFor("the guest did not start", [&] { return results.count != 0; });
    VcpuExit exit = {};
    expect("running another thread's processor", base::vcpuRun(processor.vcpu, &exit),
           SystemCallError::kInvalid);
    VcpuGeneralState general = {};
    expect("reading a running processor", processor.read(VcpuStateKind::kGeneral, general),
           SystemCallError::kBusy);
    for (uint32_t sent = 1; sent <= 100; ++sent) {
      expect("vcpuInterrupt", base::vcpuInterrupt(processor.vcpu, 0x40, 0));
      if (!waitFor("an interrupt was not taken", [&] { return results.timers >= sent; })) {
        break;
      }
    }
    expect("vcpuKick", base::vcpuKick(processor.vcpu));
  });
  processor.runTo("a kick while running", VcpuExitReason::kKicked);
  other.join();
  check("the guest took another number of interrupts", results.timers == 100);

  expect("an exception's vector", base::vcpuInterrupt(processor.vcpu, 15, 0),
         SystemCallError::kInvalid);
  expect("a vector past the last", base::vcpuInterrupt(processor.vcpu, 256, 0),
         SystemCallError::kInvalid);

  processor.finish(at(guestAnswer));
  other = std::thread([&] {
    for (uint32_t sent = 101; sent <= 200; ++sent) {
      expect("vcpuInterrupt", base::vcpuInterrupt(processor.vcpu, 0x40, 0));
      if (!waitFor("an interrupt was not taken", [&] { return results.timers >= sent; })) {
        break;
      }
    }
    std::this_thread::sleep_for(10ms);
    expect("vcpuKick", base::vcpuKick(processor.vcpu));
  });
  processor.runTo("a kick while halted", VcpuExitReason::kKicked);
  other.join();
  check("the halted guest took another number of interrupts", results.timers == 200);

  // Still halted after the kick.
  auto halted = processor.exit.registers.rip;
  expect("vcpuKick", base::vcpuKick(processor.vcpu));
  if (processor.runTo("running a halted guest", VcpuExitReason::kKicked)) {
    check("a halted guest went on", processor.exit.registers.rip == halted);
  }
}

// Two processors interrupt each other, and the first asks for the second to be started.
void testTwoProcessors() {
  Machine machine;
  Processor first(machine, 0, guestAsk);
  if (failures) {
    return;
  }

  VcpuHandle again;
  expect("a second processor 0", base::vcpuCreate(machine.guest, 0, &again),
         SystemCallError::kExists);
  expect("a processor past the last", base::vcpuCreate(machine.guest, kGuestMostVcpus, &again),
         SystemCallError::kInvalid);

  std::atomic<bool> ready = false;
  std::atomic<uint64_t> handle = 0;
  std::thread other([&] {
    Processor second(machine, 1, guestAnswer);
    handle = static_cast<uint64_t>(second.vcpu);
    ready = true;
    second.runTo("the second processor", VcpuExitReason::kKicked);
  });
  waitFor("the second processor was not created", [&] { return ready.load(); });

  // An interrupt to a processor whose controller is off is dropped, so the second goes first.
  std::this_thread::sleep_for(20ms);
  if (first.runTo("starting a processor", VcpuExitReason::kInterruptCommand)) {
    check("the command is wrong", first.exit.interruptCommand == ((uint64_t{1} << 32) | 0x608));
    check("the processors did not answer each other",
          (machine.results().replies == 100) && (machine.results().timers == 100));
    first.runTo("going on after it", VcpuExitReason::kHalted);
  }
  expect("vcpuKick", base::vcpuKick(VcpuHandle(handle)));
  other.join();
}

// Memory taken away, and made read-only, while the guest uses it: it is stopped at its next access,
// and goes on once the memory is back.
void testMemory() {
  Machine machine;
  Processor processor(machine, 0, guestRead);
  if (failures) {
    return;
  }
  auto &results = machine.results();

  VmarAllocRequest allocation = {};
  allocation.vmar = machine.memory;
  allocation.size = 0x1000;
  allocation.protection = allocation.maximumProtection = MemoryPermissions::kReadWrite;
  uintptr_t start;
  expect("memory of a guest's own", base::vmarAlloc(&allocation, &start),
         SystemCallError::kInvalid);

  if (processor.runTo("a read of nothing", VcpuExitReason::kMemoryAccess)) {
    check("the read is wrong",
          (processor.exit.address == kExtra) && (processor.exit.error == SystemCallError::kFault));
  }

  // Does `change` once the guest has used the page again.
  auto during = [&](std::function<void()> change) {
    return std::thread([&results, change] {
      auto before = results.count;
      waitFor("the guest did not use the page", [&] { return results.count >= before + 100; });
      change();
    });
  };
  for (int round = 0; round < 20; ++round) {
    expect("mapping a page", machine.map(kExtra, 0x1000, MemoryPermissions::kReadWrite));
    auto other =
        during([&] { expect("vmarFree", base::vmarFree(machine.memory, kExtra, 0x1000)); });
    auto stopped = processor.runTo("a read of a page taken away", VcpuExitReason::kMemoryAccess);
    other.join();
    if (!stopped) {
      return;
    }
  }

  expect("mapping a page", machine.map(kExtra, 0x1000, MemoryPermissions::kReadWrite));
  processor.finish(at(guestWrite));
  auto other = during([&] {
    expect("vmarProtect",
           base::vmarProtect(machine.memory, kExtra, 0x1000, MemoryPermissions::kRead));
  });
  if (processor.runTo("a write to a read-only page", VcpuExitReason::kMemoryAccess)) {
    check("the write is wrong", (processor.exit.access == kVcpuAccessWrite) &&
                                    (processor.exit.error == SystemCallError::kAccessDenied));
  }
  other.join();

  // Nothing is left once the memory is closed.
  expect("closing the memory", base::handleClose(machine.memory));
  processor.runTo("running with no memory", VcpuExitReason::kMemoryAccess);
}

// What the state calls take, and what they refuse.
void testState() {
  Machine machine;
  VcpuHandle reset;
  if (failures || !expect("vcpuCreate", base::vcpuCreate(machine.guest, 1, &reset))) {
    return;
  }

  // As it comes: in real mode, at the top of the first 4 GB.
  VcpuExit exit = {};
  expect("vcpuRun", base::vcpuRun(reset, &exit));
  check("a reset processor does not start where one does",
        (exit.reason == VcpuExitReason::kMemoryAccess) && (exit.address == 0xfffffff0) &&
            (exit.access & kVcpuAccessFetch));
  (void)base::handleClose(reset);

  Processor processor(machine, 0, guestReal);
  VcpuSystemState system = {};
  expect("reading the system state", processor.read(VcpuStateKind::kSystem, system));
  auto changed = system;
  changed.fs.base = uint64_t{1} << 63;
  expect("an address that is not one", processor.write(VcpuStateKind::kSystem, changed),
         SystemCallError::kInvalid);
  changed = system;
  changed.xcr0 = 5;
  expect("AVX without SSE", processor.write(VcpuStateKind::kSystem, changed),
         SystemCallError::kInvalid);
  expect("a state of the wrong size",
         base::vcpuReadState(processor.vcpu, VcpuStateKind::kGeneral, &system, sizeof(system)),
         SystemCallError::kInvalid);

  VcpuVectorState vector = {};
  expect("reading the vector state", processor.read(VcpuStateKind::kVector, vector));
  for (auto &byte : vector.xmm) {
    memset(&byte, 0x3c, sizeof(byte));
  }
  for (auto &byte : vector.ymmHigh) {
    memset(&byte, 0xc3, sizeof(byte));
  }
  expect("writing the vector state", processor.write(VcpuStateKind::kVector, vector));
  VcpuVectorState read = {};
  expect("reading the vector state", processor.read(VcpuStateKind::kVector, read));
  check("the vector state did not read back",
        !memcmp(&read.xmm, &vector.xmm, sizeof(read.xmm)) &&
            !memcmp(&read.ymmHigh, &vector.ymmHigh, sizeof(read.ymmHigh)));

  // What is shared with the guest reads back, and is refused off its boundaries. The memory is the
  // test's own: the kernel writes it but the guest here does not read it.
  alignas(64) static uint64_t record[16];
  const VcpuParavirtualState shared = {reinterpret_cast<uint64_t>(record),
                                       reinterpret_cast<uint64_t>(&record[8]), kVcpuCalls, 0};
  auto refuse = [&](const char *what, auto change) {
    auto wrong = shared;
    change(wrong);
    expect(what, processor.write(VcpuStateKind::kParavirtual, wrong), SystemCallError::kInvalid);
  };
  refuse("a stolen time record off a boundary", [](auto &state) { state.stolenTime += 8; });
  refuse("an end of interrupt byte off a boundary", [](auto &state) { ++state.endOfInterrupt; });
  refuse("a record in the kernel's memory", [](auto &state) { state.stolenTime = ~uint64_t{63}; });
  refuse("a byte in the kernel's memory", [](auto &state) { state.endOfInterrupt = ~uint64_t{3}; });
  refuse("a flag there is none of", [](auto &state) { state.flags |= 1u << 7; });
  refuse("a reserved field", [](auto &state) { state.reserved = 1; });
  expect("writing the paravirtual state", processor.write(VcpuStateKind::kParavirtual, shared));
  VcpuParavirtualState readShared = {};
  expect("reading the paravirtual state", processor.read(VcpuStateKind::kParavirtual, readShared));
  check("the paravirtual state did not read back", !memcmp(&readShared, &shared, sizeof(shared)));
  expect("turning it off", processor.write(VcpuStateKind::kParavirtual, VcpuParavirtualState{}));

  // Long mode without the paging it needs.
  changed = system;
  changed.cr4 = 0;
  expect("writing the system state", processor.write(VcpuStateKind::kSystem, changed));
  if (processor.runTo("registers that do not fit together", VcpuExitReason::kInvalidState)) {
    check("the refused processor is not as after a reset", processor.exit.registers.rip == 0xfff0);
  }

  changed = system;
  changed.cs = {kCode >> 4, 0x9b, 0xffff, kCode};
  changed.ds = changed.es = changed.ss = {0, 0x93, 0xffff, 0};
  changed.cr0 = 0x10;
  changed.cr4 = 0;
  changed.efer = 0;
  expect("writing the system state", processor.write(VcpuStateKind::kSystem, changed));
  processor.finish(at(guestReal) - kCode);
  if (processor.runTo("real mode", VcpuExitReason::kHalted)) {
    check("the guest did not run in real mode", machine.results().real == 0x1234);
  }

  // No gate for the exception, nor for the one that follows.
  changed = system;
  changed.idtr.limit = 0;
  expect("writing the system state", processor.write(VcpuStateKind::kSystem, changed));
  processor.finish(at(guestFault));
  if (processor.runTo("an error it cannot handle", VcpuExitReason::kShutdown)) {
    check("the processor is not as after a reset", processor.exit.registers.rip == 0xfff0);
  }
}

// A guest whose monitor keeps its interrupt controller: what returns to the monitor, what it
// delivers and is refused, and when it is told that the guest would take more.
void testMonitorInterrupts() {
  Machine machine(kMemory, kGuestMonitorInterrupts);
  Processor processor(machine, 0, guestMonitored);
  if (failures) {
    return;
  }
  auto &exit = processor.exit;
  auto &results = machine.results();
  results.answers[1] = isEmulated();

  // One whose controller the kernel keeps is not given interrupts so.
  {
    Machine other;
    Processor kept(other, 0, guestSpin);
    kept.exit.changes = kVcpuInterrupt;
    kept.exit.interrupt = 0x44;
    expect("an interrupt past the kernel's controller", base::vcpuRun(kept.vcpu, &kept.exit),
           SystemCallError::kInvalid);
  }
  expect("vcpuInterrupt", base::vcpuInterrupt(processor.vcpu, 0x44, 0), SystemCallError::kInvalid);
  expect("the kernel's calls",
         processor.write(VcpuStateKind::kParavirtual, VcpuParavirtualState{0, 0, kVcpuCalls, 0}),
         SystemCallError::kInvalid);

  if (!processor.runTo("the controller's base", VcpuExitReason::kReadRegister) ||
      !check("the register is not the base", static_cast<uint32_t>(exit.registers.rcx) == 0x1b)) {
    return;
  }
  processor.finish();
  if (!processor.runTo("an end of interrupt", VcpuExitReason::kWriteRegister) ||
      !check("the register is not the end of interrupt's",
             static_cast<uint32_t>(exit.registers.rcx) == 0x80b) ||
      !check("the guest takes interrupts with them off", exit.accepts == kVcpuAcceptsNonMaskable)) {
    return;
  }
  exit.changes = kVcpuInterrupt;
  exit.interrupt = 0x44;
  expect("an interrupt with interrupts off", base::vcpuRun(processor.vcpu, &exit),
         SystemCallError::kInvalid);
  processor.finish();
  if (!processor.runTo("a halt with interrupts on", VcpuExitReason::kHalted) ||
      !check("the halted guest takes no interrupt", exit.accepts & kVcpuAcceptsInterrupt)) {
    return;
  }

  // Taken before the next instruction.
  exit.changes = kVcpuInterrupt;
  exit.interrupt = 0x44;
  if (!processor.runTo("the first question", VcpuExitReason::kProcessorIdentity) ||
      !check("the guest did not take the interrupt", results.timers == 1)) {
    return;
  }

  // The window opens once sti has held interrupts back for an instruction.
  processor.finish();
  exit.changes |= kVcpuInterruptWindow;
  if (!processor.runTo("interrupts on again", VcpuExitReason::kInterruptWindow) ||
      !check("the window opened elsewhere", exit.registers.rip == at(guestMonitoredOpen)) ||
      !check("the window is not open", exit.accepts & kVcpuAcceptsInterrupt)) {
    return;
  }
  exit.changes = kVcpuInterrupt;
  exit.interrupt = 0x44;
  if (!processor.runTo("the second question", VcpuExitReason::kProcessorIdentity) ||
      !check("the guest did not take the second interrupt", results.timers == 2)) {
    return;
  }

  if (isEmulated()) {
    // The guest leaves the priority to its monitor, which sets one below the window's: QEMU's
    // emulator ends where a guest's own lets an interrupt through.
    exit.changes = kVcpuTaskPriority | kVcpuInterruptWindow;
    exit.taskPriority = 3;
    exit.windowPriority = 4;
    if (!processor.runTo("a lower priority", VcpuExitReason::kInterruptWindow)) {
      return;
    }
    processor.finish(at(guestMonitoredOpen) + 2);
  } else {
    processor.finish();
    if (!processor.runTo("a priority of 5", VcpuExitReason::kProcessorIdentity) ||
        !check("the priority is not the guest's", exit.taskPriority == 5)) {
      return;
    }
    processor.finish();
    exit.changes |= kVcpuInterruptWindow;
    exit.windowPriority = 4;
    if (!processor.runTo("a priority below 4", VcpuExitReason::kInterruptWindow) ||
        !check("the window opened at another priority", exit.taskPriority == 3) ||
        !check("the window opened elsewhere", exit.registers.rip == at(guestMonitoredLowered))) {
      return;
    }
  }
  if (!processor.runTo("the last question", VcpuExitReason::kProcessorIdentity) ||
      !check("the priority did not stay", exit.taskPriority == 3)) {
    return;
  }

  // A non-maskable interrupt, which holds back another until its iret, and which a state read and
  // written keeps.
  processor.finish();
  exit.changes |= kVcpuNonMaskable;
  if (!processor.runTo("a non-maskable interrupt", VcpuExitReason::kProcessorIdentity) ||
      !check("the guest did not take it", results.replies == 1) ||
      !check("the guest takes another meanwhile", !exit.accepts)) {
    return;
  }
  VcpuInterruptState interrupts = {};
  expect("reading the interrupt state", processor.read(VcpuStateKind::kInterrupts, interrupts));
  check("the state does not say it is handled", interrupts.flags == kVcpuNonMaskableBlocked);
  check("the state has another priority", interrupts.taskPriority == 0x30);
  expect("writing the interrupt state", processor.write(VcpuStateKind::kInterrupts, interrupts));
  auto refused = exit;
  refused.changes = kVcpuNonMaskable;
  expect("a second in the first", base::vcpuRun(processor.vcpu, &refused),
         SystemCallError::kInvalid);
  processor.finish();
  exit.changes |= kVcpuNonMaskableWindow;
  if (!processor.runTo("the end of the first", VcpuExitReason::kInterruptWindow) ||
      !check("the window opened before the iret", exit.registers.rip != at(guestNonMaskableEnd)) ||
      !check("the guest takes no other", exit.accepts & kVcpuAcceptsNonMaskable)) {
    return;
  }
  exit.changes = kVcpuNonMaskable;
  if (!processor.runTo("the second", VcpuExitReason::kProcessorIdentity) ||
      !check("the guest did not take the second", results.replies == 2)) {
    return;
  }
  processor.finish();
  processor.runTo("the monitored guest's last halt", VcpuExitReason::kHalted);
}

// A guest that starts as a PC does, and is given an interrupt by an exception's vector, and one
// with 32-bit PAE paging, which its monitor turns on.
void testFirmware() {
  constexpr uint64_t kTop = 0xfffff000;
  constexpr uint64_t kReset = kMemory - 0x1000;
  constexpr uint64_t kTickVector = 8;
  Machine machine(kMemory, kGuestMonitorInterrupts);
  VcpuHandle vcpu;
  if (failures || !expect("vcpuCreate", base::vcpuCreate(machine.guest, 0, &vcpu)) ||
      !expect("mapping the firmware",
              machine.map(kTop, 0x1000, MemoryPermissions::kReadWriteExecute, kReset))) {
    return;
  }

  // A far jump, whose offset and segment follow.
  auto *reset = &machine.in<uint8_t>(kReset + 0xff0);
  reset[0] = 0xea;
  auto place = [](uint8_t *into, const uint8_t *code) {
    const uint16_t far[] = {static_cast<uint16_t>(at(code) - kCode), kCode >> 4};
    memcpy(into, far, sizeof(far));
  };
  place(reset + 1, guestFirmware);
  place(&machine.in<uint8_t>(kTickVector * 4), guestTick);
  machine.results().real = 0;

  VcpuExit exit = {};
  for (uint16_t ticks = 0; ticks < 3; ++ticks) {
    expect("vcpuRun", base::vcpuRun(vcpu, &exit));
    if (!check("the firmware does not wait for an interrupt",
               (exit.reason == VcpuExitReason::kHalted) &&
                   (exit.accepts & kVcpuAcceptsInterrupt)) ||
        !check("the firmware did not take an interrupt", machine.results().real == ticks)) {
      break;
    }
    exit.changes = kVcpuInterrupt;
    exit.interrupt = kTickVector;
  }
  (void)base::handleClose(vcpu);

  constexpr uint64_t kPointers = 0x6000;
  Processor legacy(machine, 1, guestLegacy);
  machine.in<uint64_t>(kPointers) = (kTables + 0x2000) | 1;
  VcpuSystemState system = {};
  expect("reading the system state", legacy.read(VcpuStateKind::kSystem, system));
  system.cs.attributes = 0xc9b;
  system.cr3 = kPointers;
  system.efer = 0;
  system.pageDirectoryPointers[0] = machine.in<uint64_t>(kPointers);
  expect("writing the system state", legacy.write(VcpuStateKind::kSystem, system));
  if (legacy.runTo("32-bit paging", VcpuExitReason::kHalted)) {
    check("the guest did not run with 32-bit paging", machine.results().timers == 1);
  }
}

// A halted processor, with an interrupt raised and its timer counting, read and written into a copy
// of its guest, where it takes both.
void testMove() {
  Machine machine;
  Processor processor(machine, 0, guestSleep);
  if (failures) {
    return;
  }

  std::thread other([&] {
    waitFor("the guest did not halt", [&] { return machine.results().count != 0; });
    expect("vcpuKick", base::vcpuKick(processor.vcpu));
  });
  auto kicked = processor.runTo("a kick while halted", VcpuExitReason::kKicked);
  other.join();
  if (!kicked || !expect("vcpuInterrupt", base::vcpuInterrupt(processor.vcpu, 0x40, 0))) {
    return;
  }

  VcpuSystemState system = {};
  VcpuGeneralState general = {};
  VcpuVectorState vector = {};
  VcpuInterruptState interrupts = {};
  if (!expect("reading the system state", processor.read(VcpuStateKind::kSystem, system)) ||
      !expect("reading the general state", processor.read(VcpuStateKind::kGeneral, general)) ||
      !expect("reading the vector state", processor.read(VcpuStateKind::kVector, vector)) ||
      !expect("reading the interrupt state",
              processor.read(VcpuStateKind::kInterrupts, interrupts))) {
    return;
  }
  check("the raised interrupt is not in the state", interrupts.request[2] & 1);
  check("the timer is not in the state", (interrupts.initialCount == 200000000) &&
                                             (interrupts.timerExpiry != ~uint64_t{0}) &&
                                             (interrupts.timerExpiry > system.timeStampCounter));
  check("the timer's entry is not in the state", interrupts.lvt[0] == 0x40);

  auto refused = interrupts;
  refused.flags |= 1u << 7;
  expect("a flag there is none of", processor.write(VcpuStateKind::kInterrupts, refused),
         SystemCallError::kInvalid);
  refused = interrupts;
  refused.request[0] = 1u << 5;
  expect("an exception's vector raised", processor.write(VcpuStateKind::kInterrupts, refused),
         SystemCallError::kInvalid);
  refused = interrupts;
  refused.event = (uint64_t{1} << 31) | (3u << 8) | 2;
  expect("an NMI as an exception", processor.write(VcpuStateKind::kInterrupts, refused),
         SystemCallError::kInvalid);

  Machine copy;
  memcpy(copy.bytes, machine.bytes, kMemory);
  Processor moved(copy, 0, guestSleep);
  if (failures ||
      !expect("writing the system state", moved.write(VcpuStateKind::kSystem, system)) ||
      !expect("writing the general state", moved.write(VcpuStateKind::kGeneral, general)) ||
      !expect("writing the vector state", moved.write(VcpuStateKind::kVector, vector)) ||
      !expect("writing the interrupt state", moved.write(VcpuStateKind::kInterrupts, interrupts))) {
    return;
  }
  VcpuInterruptState written = {};
  expect("reading the interrupt state", moved.read(VcpuStateKind::kInterrupts, written));
  check("the interrupt state did not read back", !memcmp(&written, &interrupts, sizeof(written)));

  // A guest that lost either interrupt halts for good, and is kicked out of it.
  std::atomic<bool> done = false;
  other = std::thread([&] {
    auto deadline = std::chrono::steady_clock::now() + 10s;
    while (!done && (std::chrono::steady_clock::now() < deadline)) {
      std::this_thread::sleep_for(1ms);
    }
    if (!done) {
      expect("vcpuKick", base::vcpuKick(moved.vcpu));
    }
  });
  auto read = moved.runTo("the moved guest's read", VcpuExitReason::kMemoryAccess);
  done = true;
  other.join();
  if (read) {
    check("the moved guest did not take both interrupts", copy.results().timers == 2);
    check("the moved guest's read is wrong", moved.exit.address == kDevice);
  }
}

// Whether guests run under Intel's VMX, not AMD's SVM.
bool hasVmx() {
  unsigned a = 0, b = 0, c = 0, d = 0;
  return __get_cpuid(1, &a, &b, &c, &d) && (c & (1u << 5));
}

// Shares what VcpuParavirtualState has with a processor: its records in the guest's memory, and
// KVM's calls, by the instruction this processor has.
void share(Machine &machine, Processor &processor) {
  if (hasVmx()) {
    machine.in<uint8_t>(at(guestCall) + 2) = 0xc1;
  }
  VcpuParavirtualState shared = {};
  shared.stolenTime = reinterpret_cast<uint64_t>(machine.bytes + kStolenTime);
  shared.endOfInterrupt = reinterpret_cast<uint64_t>(machine.bytes + kEndOfInterrupt);
  shared.flags = kVcpuCalls;
  expect("writing the paravirtual state", processor.write(VcpuStateKind::kParavirtual, shared));
}

// What the calls answer, and which processors they interrupt.
void testCalls() {
  Machine machine;
  Processor processor(machine, 0, guestCalls);
  Processor second(machine, 1, guestSpin);
  if (failures) {
    return;
  }
  share(machine, processor);

  // The second has its interrupt controller on by then, and keeps what it is sent.
  auto &results = machine.results();
  std::thread other([&] {
    waitFor("the second processor did not start", [&] { return results.count != 0; });
    expect("vcpuKick", base::vcpuKick(second.vcpu));
  });
  auto started = second.runTo("a kick while running", VcpuExitReason::kKicked);
  other.join();
  if (!started || !processor.runTo("the calls", VcpuExitReason::kHalted)) {
    return;
  }
  check("an unknown call was not refused", static_cast<int64_t>(results.answers[0]) == -1000);
  check("an interrupt did not reach two processors", results.answers[1] == 2);
  check("an interrupt did not reach one processor", results.answers[2] == 1);
  check("a wrong interrupt was not refused", static_cast<int64_t>(results.answers[3]) == -22);
  check("the interrupt was not taken once", results.timers == 1);
  VcpuInterruptState interrupts = {};
  expect("reading the interrupt state", second.read(VcpuStateKind::kInterrupts, interrupts));
  check("the second processor was sent others", interrupts.request[2] == 3);
}

// With more threads than processors, the guest loses its processor, and its record says so. Its
// translations are dropped before it runs again if it is asked then.
void testPreemption() {
  Machine machine;
  Processor processor(machine, 0, guestWatch);
  if (failures) {
    return;
  }
  // An hour, which no wait here is as long as.
  constexpr uint64_t kStolen = 3'600'000'000'000;
  auto &results = machine.results();
  auto *record = &machine.in<std::atomic<uint64_t>>(kStolenTime);
  auto *lost = &machine.in<std::atomic<uint8_t>>(kStolenTime + 16);
  *record = kStolen;
  expect("mapping a page", machine.map(kExtra, 0x1000, MemoryPermissions::kReadWrite));
  share(machine, processor);

  std::atomic<bool> done = false;
  std::vector<std::thread> busy;
  for (unsigned i = 0; i < std::thread::hardware_concurrency() * 2; ++i) {
    busy.emplace_back([&] {
      while (!done) {
      }
    });
  }
  std::thread other([&] {
    waitFor("the guest did not read the page", [&] { return results.answers[0] == kZeroPage; });
    // The guest's tables have another page there from here on.
    constexpr uint64_t kPageTable = 0xd000;
    constexpr uint64_t kOther = 0xe000;
    machine.in<uint64_t>(kOther) = 0x77;
    machine.in<uint64_t>(kPageTable) = kOther | 3;
    machine.in<std::atomic<uint64_t>>(kTables + 0x2008) = kPageTable | 3;
    waitFor("the guest's processor was not said to be lost", [&] {
      uint8_t expected = 1;
      return lost->compare_exchange_strong(expected, 3);
    });
    waitFor("the guest's translations were not dropped",
            [&] { return results.answers[0] == 0x77; });
    waitFor("the guest was not said to run again", [&] { return !(*lost & 2); });
    waitFor("no time was stolen from the guest", [&] { return *record > kStolen; });
    expect("vcpuKick", base::vcpuKick(processor.vcpu));
  });
  processor.runTo("a kick while running", VcpuExitReason::kKicked);
  other.join();
  done = true;
  for (auto &thread : busy) {
    thread.join();
  }
  check("the guest's stolen time did not go on from what it was", *record < kStolen * 2);
}

// What a guest sees of its interrupt controller, whether the processor keeps that or the kernel.
void testController() {
  Machine machine;
  Processor processor(machine, 17, guestPriority);
  if (failures) {
    return;
  }

  // QEMU ends if a guest lets an interrupt through by cr8 (helper_write_crN).
  machine.results().answers[1] = isEmulated();
  if (!processor.runTo("the controller's last halt", VcpuExitReason::kHalted)) {
    return;
  }

  auto &results = machine.results();
  auto &seen = results.controller;
  check("cr8 is not the task priority's class", seen.class8 == 5);
  check("an interrupt held back is not raised", seen.request == 1u << 3);
  check("the priority is not the task's", seen.held == 0x53);
  check("the interrupt let through is not in service", seen.service == 1u << 3);
  check("the priority is not that of what is in service", seen.serving == 0x40);
  check("an interrupt did not wait for the end of one of its class", !seen.nested);
  check("it was not taken then", results.timers == 1);
  check("a vector of an exception's is no error", seen.errors == 1u << 5);
  check("the controller took a value it refuses", results.protections == 2);
  check("the controller has another ID",
        (seen.id == 17) && (seen.logicalId == ((1u << 16) | (1u << 1))));
  check("the controller is of another version", seen.version == 0x50014);

  VcpuInterruptState interrupts = {};
  expect("reading the interrupt state", processor.read(VcpuStateKind::kInterrupts, interrupts));
  check("the guest's task priority was lost", !interrupts.taskPriority);
  check("an interrupt is left",
        std::all_of(std::begin(interrupts.service), std::end(interrupts.service),
                    [](uint32_t bits) { return !bits; }) &&
            std::all_of(std::begin(interrupts.request), std::end(interrupts.request),
                        [](uint32_t bits) { return !bits; }));
}

// Interrupts the guest ends in memory, where it is told it may.
void testEnd() {
  Machine machine;
  Processor processor(machine, 0, guestSpin);
  if (failures) {
    return;
  }
  share(machine, processor);

  // The offer is taken back as the guest leaves, so the guest does not take it once another
  // interrupt waits for the end of this one.
  auto &results = machine.results();
  results.answers[1] = 1;
  std::thread other([&] {
    waitFor("the guest did not start", [&] { return results.count != 0; });
    expect("vcpuInterrupt", base::vcpuInterrupt(processor.vcpu, 0x42, 0));
  });
  auto serving =
      processor.runTo("a read while serving an interrupt", VcpuExitReason::kMemoryAccess);
  other.join();
  if (!serving) {
    return;
  }
  check("the offer was left", !machine.in<uint32_t>(kEndOfInterrupt));
  expect("vcpuInterrupt", base::vcpuInterrupt(processor.vcpu, 0x42, 0));
  processor.finish(processor.exit.registers.rip + kDeviceInstruction);
  if (!processor.runTo("another such read", VcpuExitReason::kMemoryAccess)) {
    return;
  }
  check("the guest ended an interrupt another waited for in memory", !results.answers[0]);
  results.answers[1] = 0;
  results.timers = 0;
  processor.finish(processor.exit.registers.rip + kDeviceInstruction);

  other = std::thread([&] {
    for (uint32_t sent = 1; sent <= 100; ++sent) {
      expect("vcpuInterrupt", base::vcpuInterrupt(processor.vcpu, 0x42, 0));
      if (!waitFor("an interrupt was not taken", [&] { return results.timers >= sent; })) {
        break;
      }
    }
    std::this_thread::sleep_for(10ms);
    expect("vcpuKick", base::vcpuKick(processor.vcpu));
  });
  processor.runTo("a kick while running", VcpuExitReason::kKicked);
  other.join();
  check("the guest took another number of interrupts", results.timers == 100);
  // An Intel processor may end them itself (kernel/guests.md#delivery-by-the-processor), and is
  // then offered none.
  if (!results.answers[0] && hasVmx()) {
    base::logInfo("Guests: the processor delivers interrupts.");
  } else {
    check("the guest ended no interrupt in memory", results.answers[0] != 0);
  }
  VcpuInterruptState interrupts = {};
  expect("reading the interrupt state", processor.read(VcpuStateKind::kInterrupts, interrupts));
  check("an interrupt was not ended",
        std::all_of(std::begin(interrupts.service), std::end(interrupts.service),
                    [](uint32_t bits) { return !bits; }));
}

// How long things take, which the console is told.
class Stopwatch {
public:
  // What passed since this was made or last asked, in nanoseconds for each of `count`.
  long long each(uint64_t count) {
    auto now = std::chrono::steady_clock::now();
    auto took = std::chrono::duration_cast<std::chrono::nanoseconds>(now - start_).count();
    start_ = now;
    return took / static_cast<long long>(count);
  }

private:
  std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
};

// A return to the monitor and back.
void measureExits() {
  Machine machine;
  Processor processor(machine, 0, guestIdentity);
  if (failures) {
    return;
  }

  constexpr int kExits = 20000;
  Stopwatch watch;
  for (int i = 0; i < kExits; ++i) {
    if (!processor.runTo("cpuid", VcpuExitReason::kProcessorIdentity)) {
      return;
    }
    processor.finish();
  }
  base::logInfo("Guests: an exit to the monitor and back takes %lld ns.", watch.each(kExits));
}

// Memory first used, and memory read all over, where most reads need an address translated.
void measureMemory() {
  constexpr uint64_t kFirst = 4 << 20;
  constexpr uint64_t kSize = 256 << 20;
  constexpr uint64_t kReads = 4'000'000;
  Machine machine(kFirst + kSize);
  Processor processor(machine, 0, guestWalk);
  if (failures || !processor.runTo("the start", VcpuExitReason::kProcessorIdentity)) {
    return;
  }
  auto &registers = processor.exit.registers;
  registers.r12 = kSize - 1;
  registers.r13 = kReads;
  registers.r14 = kFirst;
  registers.r15 = kFirst + kSize;
  processor.finish();

  Stopwatch watch;
  if (!processor.runTo("touching memory", VcpuExitReason::kProcessorIdentity)) {
    return;
  }
  auto touch = watch.each(kSize >> 20);
  processor.finish();
  if (processor.runTo("reading memory", VcpuExitReason::kProcessorIdentity)) {
    base::logInfo("Guests: the first use of 1 MB takes %lld us, and a read anywhere in %llu MB "
                  "%lld ns.",
                  touch / 1000, static_cast<unsigned long long>(kSize >> 20), watch.each(kReads));
  }
}

// Interrupts a processor sends itself, and round trips between two that run.
void measureInterrupts() {
  constexpr uint64_t kInterrupts = 20000;
  {
    Machine machine;
    Processor processor(machine, 0, guestSelf);
    if (failures || !processor.runTo("the start", VcpuExitReason::kProcessorIdentity)) {
      return;
    }
    processor.exit.registers.r12 = kInterrupts;
    processor.finish();
    Stopwatch watch;
    if (!processor.runTo("interrupting itself", VcpuExitReason::kProcessorIdentity)) {
      return;
    }
    auto took = watch.each(kInterrupts);
    if (check("a guest took another number of its own interrupts",
              machine.results().timers == kInterrupts)) {
      base::logInfo("Guests: an interrupt a processor sends itself takes %lld ns.", took);
    }
  }

  if (std::thread::hardware_concurrency() < 2) {
    return;
  }
  Machine machine;
  Processor first(machine, 0, guestPing);
  if (failures) {
    return;
  }
  std::atomic<uint64_t> handle = 0;
  std::thread other([&] {
    Processor second(machine, 1, guestSpin);
    handle = static_cast<uint64_t>(second.vcpu);
    second.runTo("the second processor", VcpuExitReason::kKicked);
  });
  waitFor("the second processor did not run", [&] { return machine.results().count != 0; });
  if (first.runTo("the start", VcpuExitReason::kProcessorIdentity)) {
    first.exit.registers.r12 = kInterrupts;
    first.finish();
    Stopwatch watch;
    if (first.runTo("interrupting another", VcpuExitReason::kProcessorIdentity)) {
      base::logInfo("Guests: an interrupt to another processor and one back take %lld ns.",
                    watch.each(kInterrupts));
    }
  }
  expect("vcpuKick", base::vcpuKick(VcpuHandle(handle)));
  other.join();
}

// Whether the processor could run guests, whatever the firmware and kernel make of it: one with
// VMX, or with SVM and nested paging.
bool capable() {
  unsigned a, b, c, d;
  return hasVmx() || (__get_cpuid(0x80000001, &a, &b, &c, &d) && (c & (1u << 2)) &&
                      __get_cpuid(0x8000000a, &a, &b, &c, &d) && (d & 1));
}
} // namespace

bool desktop::guest_test::isEmulated() {
  unsigned a = 0, b = 0, c = 0, d = 0;
  __cpuid(1, a, b, c, d);
  if (!(c & (1u << 31))) {
    return false;
  }
  __cpuid(0x40000000, a, b, c, d);
  unsigned vendor[] = {b, c, d};
  return !memcmp(vendor, "TCGTCGTCGTCG", sizeof(vendor));
}

int main(int argc, char **argv) {
  GuestHandle guest;
  VmarHandle memory;
  expect("guestCreate with no right",
         base::guestCreate(SystemHandle(), kCurrentProcess, 0, &guest, &memory),
         SystemCallError::kBadFile);
  auto error = createGuest(guest, memory);
  if ((error == SystemCallError::kNoCall) && !capable()) {
    base::logInfo("Guests: this processor runs none.");
    return failures;
  }
  if (!expect("guestCreate", error)) {
    return failures;
  }
  (void)base::handleClose(guest);
  (void)base::handleClose(memory);

  // Any of QEMU's processors that loads x87 state rewrites the flags that say whether processor 0
  // runs a guest, and not atomically (cpu_clear_ignne). Now and then processor 0 then enters or
  // leaves a guest in part. One processor has no other to do it.
  if (isEmulated() && (std::thread::hardware_concurrency() > 1)) {
    base::logInfo("Guests: skipped. QEMU runs them reliably only with smp=1 on the command line.");
    return failures;
  }

  if ((argc > 1) && !strcmp(argv[1], "random")) {
    uint64_t seed = 1, guests = 20, steps = 200;
    for (int at = 2; at + 1 < argc; at += 2) {
      auto *into = !strcmp(argv[at], "--seed")     ? &seed
                   : !strcmp(argv[at], "--guests") ? &guests
                   : !strcmp(argv[at], "--steps")  ? &steps
                                                   : nullptr;
      if (into) {
        *into = strtoull(argv[at + 1], nullptr, 0);
      }
    }
    return std::min(runRandomGuests(seed, guests, steps), 255);
  }

  testGuest();
  testOtherThreads();
  testTwoProcessors();
  testMemory();
  checkLargePages<Machine, Processor>(guestPages, VcpuExitReason::kProcessorIdentity);
  testState();
  testMonitorInterrupts();
  testFirmware();
  testMove();
  testCalls();
  testPreemption();
  testController();
  testEnd();
  measureExits();
  measureMemory();
  measureInterrupts();

  // A process ends with a guest running, which nothing but its thread's end would stop.
  std::atomic<uint64_t> *count = nullptr;
  std::thread([&count] {
    static Machine machine;
    static Processor processor(machine, 0, guestSpin);
    __atomic_store_n(&count,
                     reinterpret_cast<std::atomic<uint64_t> *>(machine.bytes + kResults +
                                                               offsetof(Results, count)),
                     __ATOMIC_RELEASE);
    processor.run();
  }).detach();
  waitFor("the last guest did not start",
          [&] { return __atomic_load_n(&count, __ATOMIC_ACQUIRE) && count->load(); });
  _exit(failures);
}

#endif
