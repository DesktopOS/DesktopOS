/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Guest test on aarch64
 *   Desktop Test Suite
 **********************************************************/
#include "guesttest.h"

#if defined(__aarch64__)
#include <atomic>
#include <base/handle.h>
#include <base/log.h>
#include <base/system/guest.h>
#include <base/system/pageset.h>
#include <base/system/vmar.h>
#include <chrono>
#include <functional>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <unistd.h>

// aarch64's guests, which GuestTest runs as it does x86_64's (guesttest.cpp). Each runs at EL1 with
// its translation on, mapping its memory as normal memory and the rest as a device's, with the
// GIC's CPU interface and its redistributor, which the kernel keeps, and the virtual timer.
//
// The guests' code, which runs where kCode says, starts with its exception vectors. It names its
// data by absolute address, the same in every guest: what each counts and finds is in Results.
asm(R"(
.pushsection .rodata
.p2align 11
.global guestCode, guestCodeEnd
guestCode:

.macro vector handler
    .balign 128
    b \handler
.endm
    // Only those for EL1 on its own stack are expected.
    vector guestUnexpected
    vector guestUnexpected
    vector guestUnexpected
    vector guestUnexpected
    vector guestSynchronous
    vector guestInterrupt
    vector guestUnexpected
    vector guestUnexpected
    vector guestUnexpected
    vector guestUnexpected
    vector guestUnexpected
    vector guestUnexpected
    vector guestUnexpected
    vector guestUnexpected
    vector guestUnexpected
    vector guestUnexpected
    .balign 128

// Tells the monitor, with the syndrome and where.
guestUnexpected:
    mrs x1, esr_el1
    mrs x2, elr_el1
    mov x0, #0xbad
    hvc #0
    b guestUnexpected

// Counts an undefined instruction in `opcodes`, and any other exception in `protections` with its
// syndrome, and passes over the instruction.
guestSynchronous:
    stp x0, x1, [sp, #-16]!
    mov x1, #0xa000
    mrs x0, esr_el1
    lsr x0, x0, #26
    cbnz x0, 1f
    ldr w0, [x1, #0x54]
    add w0, w0, #1
    str w0, [x1, #0x54]
    b 2f
1:  mrs x0, esr_el1
    str x0, [x1, #0x18]
    ldr w0, [x1, #0x14]
    add w0, w0, #1
    str w0, [x1, #0x14]
2:  mrs x0, elr_el1
    add x0, x0, #4
    msr elr_el1, x0
    ldp x0, x1, [sp], #16
    eret

// Counts the timer's interrupt in `timers` and stops the timer; software interrupt 1 in `replies`,
// answering with software interrupt 0 to processor 0; and any other in `interrupts`, with its ID in
// `lastInterrupt`.
guestInterrupt:
    stp x0, x1, [sp, #-16]!
    stp x2, x3, [sp, #-16]!
    mov x1, #0xa000
    mrs x0, icc_iar1_el1
    cmp x0, #1020
    b.hs 9f
    cmp x0, #27
    b.ne 1f
    msr cntv_ctl_el0, xzr
    ldr w2, [x1, #0x10]
    add w2, w2, #1
    str w2, [x1, #0x10]
    b 8f
1:  cmp x0, #1
    b.ne 2f
    ldr w2, [x1, #0x48]
    add w2, w2, #1
    str w2, [x1, #0x48]
    mov x2, #1
    msr icc_sgi1r_el1, x2
    b 8f
2:  ldr w2, [x1, #0x4c]
    add w2, w2, #1
    str w2, [x1, #0x4c]
    str w0, [x1, #0x50]
8:  msr icc_eoir1_el1, x0
9:  ldp x2, x3, [sp], #16
    ldp x0, x1, [sp], #16
    eret

// The CPU interface on and letting every priority through, and at this processor's redistributor
// every private interrupt in group 1 and the timer's and software interrupts 0 and 1 enabled.
guestSetUp:
    mrs x0, mpidr_el1
    and x0, x0, #0xff
    mov x21, #0x080a0000
    add x21, x21, x0, lsl #17
    add x21, x21, #0x10000
    mov w0, #-1
    str w0, [x21, #0x80]
    mov w0, #3
    movk w0, #0x800, lsl #16
    str w0, [x21, #0x100]
    mov x0, #0xff
    msr icc_pmr_el1, x0
    mov x0, #1
    msr icc_igrpen1_el1, x0
    isb
    ret

.global guestMain
guestMain:
    // 1 + 2 + ... + 1000.
    mov x20, #0xa000
    mov x0, #0
    mov x1, #1000
1:  add x0, x0, x1
    subs x1, x1, #1
    b.ne 1b
    str x0, [x20]

    // A page at address zero, and a vector register to find unchanged at the end.
    mov x1, #0
    ldr x0, [x1]
    str x0, [x20, #0x08]
    mov x0, #0x7788
    movk x0, #0x5566, lsl #16
    movk x0, #0x3344, lsl #32
    movk x0, #0x1122, lsl #48
    dup v7.2d, x0

    // The timer, one shot of 2 ms waited for running.
    bl guestSetUp
    mrs x19, cntfrq_el0
    mov x1, #500
    udiv x2, x19, x1
    msr cntv_tval_el0, x2
    mov x0, #1
    msr cntv_ctl_el0, x0
    msr daifclr, #2
2:  ldr w0, [x20, #0x10]
    cbz w0, 2b

    // And one of 5 ms, waited for in wfi.
    mov x1, #200
    udiv x2, x19, x1
    msr cntv_tval_el0, x2
    mov x0, #1
    msr cntv_ctl_el0, x0
3:  msr daifset, #2
    ldr w0, [x20, #0x10]
    cmp w0, #2
    b.hs 4f
    wfi
    msr daifclr, #2
    b 3b
4:  msr daifclr, #2

    // A device's registers.
    mov x1, #0x10000000
.global guestDeviceRead
guestDeviceRead:
    ldr w0, [x1]
    add w0, w0, #1
.global guestDeviceWrite
guestDeviceWrite:
    str w0, [x1, #4]
.global guestDeviceSigned
guestDeviceSigned:
    ldrsh x2, [x1, #8]
    str x2, [x20, #0x58]

    // PSCI's version, from the monitor.
    mov x0, #0x84000000
    hvc #0
    str x0, [x20, #0x38]

    // A system register the monitor has, and one it has not.
    mrs x0, actlr_el1
    str x0, [x20, #0x20]
    msr pmcr_el0, x0

    // An instruction no guest has.
    smc #0

    mov x0, v7.d[1]
    str x0, [x20, #0x28]
    isb
    mrs x0, cntvct_el0
    str x0, [x20, #0x30]

    // PSCI's SYSTEM_OFF.
    mov x0, #8
    movk x0, #0x8400, lsl #16
    hvc #0
    b .

// Counts for as long as it runs, taking interrupts.
.global guestSpin
guestSpin:
    mov x20, #0xa000
    bl guestSetUp
    msr daifclr, #2
1:  ldr x0, [x20, #0x40]
    add x0, x0, #1
    str x0, [x20, #0x40]
    b 1b

// Waits for interrupts.
.global guestAnswer
guestAnswer:
    mov x20, #0xa000
    bl guestSetUp
    msr daifclr, #2
1:  wfi
    b 1b

// Processor 0's half: a hundred round trips to processor 1, then PSCI's CPU_ON for it, and
// SYSTEM_OFF.
.global guestAsk
guestAsk:
    mov x20, #0xa000
    bl guestSetUp
    mov x19, #0
1:  add x19, x19, #1
    mov x0, #2
    movk x0, #0x100, lsl #16
    msr icc_sgi1r_el1, x0
2:  msr daifset, #2
    ldr w0, [x20, #0x4c]
    cmp w0, w19
    b.hs 3f
    wfi
    msr daifclr, #2
    b 2b
3:  msr daifclr, #2
    cmp x19, #100
    b.lo 1b
    mov x0, #3
    movk x0, #0xc400, lsl #16
    mov x1, #1
    mov x2, #0x10000
    mov x3, #0
    hvc #0
    mov x0, #8
    movk x0, #0x8400, lsl #16
    hvc #0
    b .

// Reads, then writes, the page at 2 MB until either leaves the guest.
.global guestRead
guestRead:
    mov x20, #0xa000
    mov x1, #0x200000
1:  ldr x0, [x1]
    ldr x2, [x20, #0x40]
    add x2, x2, #1
    str x2, [x20, #0x40]
    b 1b
.global guestWrite
guestWrite:
    mov x20, #0xa000
    mov x1, #0x200000
1:  str x0, [x1]
    ldr x2, [x20, #0x40]
    add x2, x2, #1
    str x2, [x20, #0x40]
    b 1b

// Adds up the first byte of each page from 4 MB to 8 MB, leaving a one in each, and starts again
// once the monitor has looked (checkLargePages).
.global guestPages
guestPages:
    hvc #0
    mov x20, #0xa000
    mov x1, #0x400000
    mov x2, #0
    mov w4, #1
1:  ldrb w3, [x1]
    add x2, x2, x3
    strb w4, [x1]
    add x1, x1, #4096
    cmp x1, #0x800, lsl #12
    b.lo 1b
    str x2, [x20, #0x40]
    b guestPages

// Cleans and invalidates the page at 2 MB, then calls.
.global guestInvalidate
guestInvalidate:
    mov x1, #0x200000
    dc ivac, x1
    dc civac, x1
    dc cvac, x1
    hvc #0
    b .

.global guestCall
guestCall:
    hvc #0
    b guestCall

.global guestFault
guestFault:
    udf #0

// Waits until it has taken its timer's interrupt, one of 20 ms, and another, then reads the device.
.global guestSleep
guestSleep:
    mov x20, #0xa000
    bl guestSetUp
    mrs x19, cntfrq_el0
    mov x1, #50
    udiv x2, x19, x1
    msr cntv_tval_el0, x2
    mov x0, #1
    msr cntv_ctl_el0, x0
1:  msr daifset, #2
    ldr w0, [x20, #0x10]
    ldr w1, [x20, #0x4c]
    cbz w0, 2f
    cbnz w1, 3f
2:  ldr x0, [x20, #0x40]
    add x0, x0, #1
    str x0, [x20, #0x40]
    wfi
    msr daifclr, #2
    b 1b
3:  msr daifclr, #2
    mov x1, #0x10000000
    ldr w0, [x1]
    b .

guestCodeEnd:
.popsection
)");

extern "C" const uint8_t guestCode[], guestCodeEnd[], guestMain[], guestDeviceRead[],
    guestDeviceWrite[], guestDeviceSigned[], guestSpin[], guestAnswer[], guestAsk[], guestRead[],
    guestWrite[], guestInvalidate[], guestCall[], guestFault[], guestSleep[], guestPages[];

namespace {
using namespace desktop;
using namespace desktop::guest_test;
using namespace std::chrono_literals;

// Where things are in every guest's memory. Its first 16 MB are mapped as normal memory and the
// rest of the first gigabyte as a device's, in 2 MB blocks, though only the first 2 MB are
// memory, but for guests made with more.
constexpr size_t kMemory = 2 << 20;
constexpr uint64_t kTables = 0x1000;
constexpr uint64_t kStack = 0x9000;
constexpr uint64_t kResults = 0xa000;
constexpr uint64_t kCode = 0x10000;
constexpr uint64_t kExtra = 0x200000;
constexpr uint64_t kNowhere = 0x400000;
constexpr uint64_t kRedistributors = 0x080a0000;
constexpr uint64_t kDevice = 0x10000000;

// The EL1 registers the guests start with: translation and both caches on, a 39-bit address space
// with 4 KB pages, normal memory in MAIR_EL1's first attribute and a device's in its second, and
// floating point not trapped.
constexpr uint64_t kSctlr = 0x30d00800 | (1 << 0) | (1 << 2) | (1 << 12);
constexpr uint64_t kTcr = 25 | (1 << 8) | (1 << 10) | (3 << 12) | (1 << 23) | (uint64_t{1} << 32);
constexpr uint64_t kMair = 0xff;
constexpr uint64_t kCpacr = 3 << 20;

// EL1 on its own stack, with every exception masked.
constexpr uint64_t kPstate = 0x3c5;

// Their calls, PSCI's: VERSION, CPU_ON and SYSTEM_OFF.
constexpr uint64_t kVersion = 0x84000000;
constexpr uint64_t kProcessorOn = 0xc4000003;
constexpr uint64_t kSystemOff = 0x84000008;
constexpr uint64_t kUnexpected = 0xbad;

// What a shared interrupt from the monitor is.
constexpr uint32_t kDeviceInterrupt = 40;

constexpr uint64_t kZeroPage = 0x5a5a1234;

constexpr uint32_t encoding(unsigned op0, unsigned op1, unsigned crn, unsigned crm, unsigned op2) {
  return (op0 << 14) | (op1 << 11) | (crn << 7) | (crm << 3) | op2;
}

// At kResults, as the code above writes it.
struct Results {
  uint64_t sum;
  uint64_t zeroPage;
  volatile uint32_t timers;
  uint32_t protections;
  uint64_t syndrome;
  uint64_t systemRegister;
  uint64_t vector;
  uint64_t time;
  uint64_t call;
  volatile uint64_t count;
  volatile uint32_t replies;
  volatile uint32_t interrupts;
  uint32_t lastInterrupt;
  uint32_t opcodes;
  uint64_t signExtended;
};
static_assert(offsetof(Results, timers) == 0x10);
static_assert(offsetof(Results, syndrome) == 0x18);
static_assert(offsetof(Results, call) == 0x38);
static_assert(offsetof(Results, count) == 0x40);
static_assert(offsetof(Results, opcodes) == 0x54);
static_assert(offsetof(Results, signExtended) == 0x58);

uint64_t at(const uint8_t *code) { return kCode + static_cast<uint64_t>(code - guestCode); }

// A guest, its memory as this program sees it, and the memory's handle.
struct Machine {
  GuestHandle guest;
  VmarHandle memory;
  PagesetHandle pages;
  uint8_t *bytes = nullptr;
  uintptr_t mapped = 0;
  VmarHandle window;

  explicit Machine(size_t size = kMemory) {
    if (!expect("guestCreate", createGuest(guest, memory)) ||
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

  // The translation tables, and the code.
  void build() {
    constexpr uint64_t kTable = 3;
    constexpr uint64_t kBlock = 1 | (1 << 10);
    constexpr uint64_t kNormal = (0 << 2) | (3 << 8);
    constexpr uint64_t kDeviceMemory = (1 << 2) | (uint64_t{3} << 53);
    in<uint64_t>(0) = kZeroPage;
    in<uint64_t>(kTables) = (kTables + 0x1000) | kTable;
    for (uint64_t i = 0; i < 512; ++i) {
      in<uint64_t>(kTables + 0x1000 + i * 8) =
          (i << 21) | kBlock | ((i < 8) ? kNormal : kDeviceMemory);
    }
    memcpy(bytes + kCode, guestCode, static_cast<size_t>(guestCodeEnd - guestCode));
  }
};

// A processor, at EL1 at `code`.
struct Processor {
  VcpuHandle vcpu;
  VcpuExit exit = {};

  Processor(Machine &machine, uint32_t number, const uint8_t *code) {
    if (!expect("vcpuCreate", base::vcpuCreate(machine.guest, number, &vcpu))) {
      return;
    }

    VcpuSystemState system = {};
    expect("reading the system state", read(VcpuStateKind::kSystem, system));
    system.sctlr = kSctlr;
    system.tcr = kTcr;
    system.mair = kMair;
    system.ttbr0 = kTables;
    system.vbar = kCode;
    system.cpacr = kCpacr;
    system.spEl1 = kStack - number * 0x800;
    system.redistributors = kRedistributors;
    expect("writing the system state", write(VcpuStateKind::kSystem, system));

    VcpuGeneralState general = {};
    general.pc = at(code);
    general.pstate = kPstate;
    expect("writing the general state", write(VcpuStateKind::kGeneral, general));
  }

  ~Processor() { (void)base::handleClose(vcpu); }

  template <typename T> SystemCallError read(VcpuStateKind kind, T &state) {
    return base::vcpuReadState(vcpu, kind, &state, sizeof(state));
  }
  template <typename T> SystemCallError write(VcpuStateKind kind, const T &state) {
    return base::vcpuWriteState(vcpu, kind, &state, sizeof(state));
  }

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
    if ((exit.reason == VcpuExitReason::kHypervisorCall) && (exit.registers.x[0] == kUnexpected)) {
      base::logError("Guests: %s: the guest took exception %#llx at %#llx.", what,
                     static_cast<unsigned long long>(exit.registers.x[1]),
                     static_cast<unsigned long long>(exit.registers.x[2]));
      ++failures;
      return false;
    }
    if (exit.reason != reason) {
      base::logError("Guests: %s: stopped for %u, not %u, at %#llx, address %#llx.", what,
                     static_cast<unsigned>(exit.reason), static_cast<unsigned>(reason),
                     static_cast<unsigned long long>(exit.registers.pc),
                     static_cast<unsigned long long>(exit.address));
      ++failures;
      return false;
    }
    return true;
  }

  void finish(uint64_t next) {
    exit.registers.pc = next;
    exit.changes = kVcpuRegisters;
  }
  void finish() { finish(exit.nextInstruction); }
};

// Computes, takes a timer interrupt running and another waiting, touches a device, calls the
// monitor and uses system registers, the monitor's part of each between.
void testGuest() {
  Machine machine;
  Processor processor(machine, 0, guestMain);
  if (failures) {
    return;
  }
  auto &exit = processor.exit;
  auto &registers = exit.registers;

  if (!processor.runTo("the device's read", VcpuExitReason::kMemoryAccess)) {
    return;
  }
  auto &results = machine.results();
  check("the guest did not add up", results.sum == 500500);
  check("the guest did not find its page at address zero", results.zeroPage == kZeroPage);
  check("the guest did not take two timer interrupts", results.timers == 2);
  check("the read is not of the device",
        (exit.address == kDevice) && !exit.access && (exit.error == SystemCallError::kFault));
  check("the read is not where it should be", registers.pc == at(guestDeviceRead));
  check("the read is not described",
        (exit.size == 4) && (exit.target == 0) && (exit.nextInstruction == registers.pc + 4));
  registers.x[0] = 0x1000;
  processor.finish();

  if (!processor.runTo("the device's write", VcpuExitReason::kMemoryAccess)) {
    return;
  }
  check("the write is not of the device",
        (exit.address == kDevice + 4) && (exit.access == kVcpuAccessWrite) && (exit.size == 4));
  check("the write is not of what was read, plus one",
        (exit.target == 0) && (registers.x[0] == 0x1001) && (registers.pc == at(guestDeviceWrite)));
  processor.finish();

  if (!processor.runTo("the device's signed read", VcpuExitReason::kMemoryAccess)) {
    return;
  }
  check("the signed read is not described",
        (exit.address == kDevice + 8) && (exit.size == 2) && (exit.target == 2) &&
            (exit.access == (kVcpuAccessSignExtend | kVcpuAccessWide)) &&
            (registers.pc == at(guestDeviceSigned)));
  registers.x[2] = 0xffffffffffff8000;
  processor.finish();

  if (!processor.runTo("a call", VcpuExitReason::kHypervisorCall)) {
    return;
  }
  check("the call is wrong",
        (registers.x[0] == kVersion) && (exit.nextInstruction == registers.pc));
  registers.x[0] = 0x10001;
  exit.changes = kVcpuRegisters;

  if (!processor.runTo("ACTLR_EL1", VcpuExitReason::kReadRegister)) {
    return;
  }
  check("the register read is wrong",
        (exit.address == encoding(3, 0, 1, 0, 1)) && (exit.target == 0));
  registers.x[0] = 0x99;
  processor.finish();

  if (!processor.runTo("PMCR_EL0", VcpuExitReason::kWriteRegister)) {
    return;
  }
  check("the register written is wrong", (exit.address == encoding(3, 3, 9, 12, 0)) &&
                                             (exit.target == 0) && (registers.x[0] == 0x99));
  exit.changes = kVcpuException | kVcpuExceptionCode;
  exit.exception = 0x18;
  exit.exceptionCode = 0x1234;

  if (!processor.runTo("the last call", VcpuExitReason::kHypervisorCall)) {
    return;
  }
  check("the last call is wrong", registers.x[0] == kSystemOff);
  check("the guest did not get the device's value", results.signExtended == 0xffffffffffff8000);
  check("the guest did not get the call's result", results.call == 0x10001);
  check("the guest did not get the register", results.systemRegister == 0x99);
  check("the guest did not take the monitor's exception once", results.protections == 1);
  check("the monitor's exception is wrong",
        results.syndrome == ((uint64_t{0x18} << 26) | (1 << 25) | 0x1234));
  check("the guest did not take one for smc", results.opcodes == 1);
  check("the guest lost a vector register", results.vector == 0x1122334455667788);

  // Time starts with the guest.
  VcpuSystemState system = {};
  expect("reading the system state", processor.read(VcpuStateKind::kSystem, system));
  check("the guest's time did not go on", system.counter > results.time);
  testCountOffset(processor, system);
  check("the guest's time did not start with it", results.time < uint64_t{1} << 40);
}

// Leaves a guest from another thread: by kicks, while it runs, before it runs and while it waits;
// and by interrupts, which it takes without its monitor hearing of them.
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
      expect("vcpuInterrupt", base::vcpuInterrupt(processor.vcpu, kDeviceInterrupt, 0x80));
      if (!waitFor("an interrupt was not taken", [&] { return results.interrupts >= sent; })) {
        break;
      }
    }
    expect("vcpuKick", base::vcpuKick(processor.vcpu));
  });
  processor.runTo("a kick while running", VcpuExitReason::kKicked);
  other.join();
  check("the guest took another number of interrupts", results.interrupts == 100);
  check("the guest took another interrupt", results.lastInterrupt == kDeviceInterrupt);

  expect("a private interrupt", base::vcpuInterrupt(processor.vcpu, 31, 0),
         SystemCallError::kInvalid);
  expect("an interrupt past the last", base::vcpuInterrupt(processor.vcpu, 1020, 0),
         SystemCallError::kInvalid);
  expect("a priority past the last", base::vcpuInterrupt(processor.vcpu, kDeviceInterrupt, 256),
         SystemCallError::kInvalid);

  processor.finish(at(guestAnswer));
  other = std::thread([&] {
    for (uint32_t sent = 101; sent <= 200; ++sent) {
      expect("vcpuInterrupt", base::vcpuInterrupt(processor.vcpu, kDeviceInterrupt, 0x80));
      if (!waitFor("an interrupt was not taken", [&] { return results.interrupts >= sent; })) {
        break;
      }
    }
    std::this_thread::sleep_for(10ms);
    expect("vcpuKick", base::vcpuKick(processor.vcpu));
  });
  processor.runTo("a kick while waiting", VcpuExitReason::kKicked);
  other.join();
  check("the waiting guest took another number of interrupts", results.interrupts == 200);

  // Still waiting after the kick.
  auto waiting = processor.exit.registers.pc;
  expect("vcpuKick", base::vcpuKick(processor.vcpu));
  if (processor.runTo("running a waiting guest", VcpuExitReason::kKicked)) {
    check("a waiting guest went on", processor.exit.registers.pc == waiting);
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

  if (first.runTo("starting a processor", VcpuExitReason::kHypervisorCall)) {
    check("the call is wrong",
          (first.exit.registers.x[0] == kProcessorOn) && (first.exit.registers.x[1] == 1));
    check("the processors did not answer each other",
          (machine.results().replies == 100) && (machine.results().interrupts == 100));
    if (first.runTo("going on after it", VcpuExitReason::kHypervisorCall)) {
      check("the last call is wrong", first.exit.registers.x[0] == kSystemOff);
    }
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
    check("the read is wrong", (processor.exit.address == kExtra) &&
                                   (processor.exit.access == kVcpuAccessWide) &&
                                   (processor.exit.error == SystemCallError::kFault));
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

  // Cache maintenance of it, which needs no write, and of an invalidation, which faults at stage 2
  // without one.
  processor.finish(at(guestInvalidate));
  processor.runTo("cache maintenance of a read-only page", VcpuExitReason::kHypervisorCall);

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

  // As it comes: at EL1 with everything masked, its translation off, at address zero.
  VcpuGeneralState general = {};
  VcpuSystemState system = {};
  expect("reading the general state",
         base::vcpuReadState(reset, VcpuStateKind::kGeneral, &general, sizeof(general)));
  expect("reading the system state",
         base::vcpuReadState(reset, VcpuStateKind::kSystem, &system, sizeof(system)));
  check("a reset processor does not start where one does",
        !general.pc && (general.pstate == kPstate) && !(system.sctlr & 1) &&
            !system.redistributors);
  general.pc = kNowhere;
  expect("writing the general state",
         base::vcpuWriteState(reset, VcpuStateKind::kGeneral, &general, sizeof(general)));
  VcpuExit exit = {};
  expect("vcpuRun", base::vcpuRun(reset, &exit));
  check("a reset processor does not read its instructions from memory",
        (exit.reason == VcpuExitReason::kMemoryAccess) && (exit.address == kNowhere) &&
            (exit.access & kVcpuAccessFetch));
  (void)base::handleClose(reset);

  Processor processor(machine, 0, guestFault);
  expect("reading the general state", processor.read(VcpuStateKind::kGeneral, general));
  auto changed = general;
  changed.pstate = 0x9;
  expect("EL2", processor.write(VcpuStateKind::kGeneral, changed), SystemCallError::kInvalid);
  changed.pstate = 0x10;
  expect("AArch32", processor.write(VcpuStateKind::kGeneral, changed), SystemCallError::kInvalid);

  expect("reading the system state", processor.read(VcpuStateKind::kSystem, system));
  auto changedSystem = system;
  changedSystem.redistributors = kRedistributors + 0x1000;
  expect("redistributors not on a boundary", processor.write(VcpuStateKind::kSystem, changedSystem),
         SystemCallError::kInvalid);
  changedSystem.redistributors = uint64_t{1} << 48;
  expect("redistributors past the guest's addresses",
         processor.write(VcpuStateKind::kSystem, changedSystem), SystemCallError::kInvalid);
  expect("a state of the wrong size",
         base::vcpuReadState(processor.vcpu, VcpuStateKind::kGeneral, &system, sizeof(system)),
         SystemCallError::kInvalid);

  VcpuVectorState vector = {};
  expect("reading the vector state", processor.read(VcpuStateKind::kVector, vector));
  memset(&vector.q, 0x3c, sizeof(vector.q));
  expect("writing the vector state", processor.write(VcpuStateKind::kVector, vector));
  VcpuVectorState read = {};
  expect("reading the vector state", processor.read(VcpuStateKind::kVector, read));
  check("the vector state did not read back", !memcmp(&read.q, &vector.q, sizeof(read.q)));

  // A stolen time record, which reads back, and one off a 64-byte boundary, which is refused. The
  // record is the test's own: the kernel writes it but the guest here does not read it.
  alignas(64) static uint64_t record[8];
  VcpuParavirtualState shared = {reinterpret_cast<uint64_t>(&record[1]), 0, 0, 0};
  expect("a stolen time record off a boundary",
         processor.write(VcpuStateKind::kParavirtual, shared), SystemCallError::kInvalid);
  shared.stolenTime = reinterpret_cast<uint64_t>(record);
  shared.flags = 1;
  expect("a flag there is none of", processor.write(VcpuStateKind::kParavirtual, shared),
         SystemCallError::kInvalid);
  shared.flags = 0;
  expect("writing the paravirtual state", processor.write(VcpuStateKind::kParavirtual, shared));
  VcpuParavirtualState readShared = {};
  expect("reading the paravirtual state", processor.read(VcpuStateKind::kParavirtual, readShared));
  check("the paravirtual state did not read back", readShared.stolenTime == shared.stolenTime);
  shared.stolenTime = 0;
  expect("turning stolen time off", processor.write(VcpuStateKind::kParavirtual, shared));

  processor.exit.changes = kVcpuException;
  processor.exit.exception = 64;
  expect("an exception class past the last", base::vcpuRun(processor.vcpu, &processor.exit),
         SystemCallError::kInvalid);

  // Vectors where nothing is: the undefined instruction is taken, and its handler is not there.
  changedSystem = system;
  changedSystem.vbar = kNowhere;
  expect("writing the system state", processor.write(VcpuStateKind::kSystem, changedSystem));
  processor.exit = {};
  if (processor.runTo("vectors where nothing is", VcpuExitReason::kMemoryAccess)) {
    check("the handler's address is wrong", (processor.exit.address == kNowhere + 0x200) &&
                                                (processor.exit.access & kVcpuAccessFetch));
    expect("reading the system state", processor.read(VcpuStateKind::kSystem, system));
    check("the exception is not the undefined instruction",
          (system.esr >> 26 == 0) && (system.elr == at(guestFault)));
  }
}

// A waiting processor, with an interrupt raised and its timer counting, read and written into a
// copy of its guest, where it takes both.
void testMove() {
  Machine machine;
  Processor processor(machine, 0, guestSleep);
  if (failures) {
    return;
  }

  std::thread other([&] {
    waitFor("the guest did not wait", [&] { return machine.results().count != 0; });
    expect("vcpuKick", base::vcpuKick(processor.vcpu));
  });
  auto kicked = processor.runTo("a kick while waiting", VcpuExitReason::kKicked);
  other.join();
  if (!kicked ||
      !expect("vcpuInterrupt", base::vcpuInterrupt(processor.vcpu, kDeviceInterrupt, 0x80))) {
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
  check("the raised interrupt is not in the state",
        (interrupts.pending[0] & (uint64_t{1} << kDeviceInterrupt)) &&
            (interrupts.priorities[kDeviceInterrupt] == 0x80));
  check("the timer's interrupt is not enabled in the state", interrupts.enabled & (1u << 27));
  check("the timer is not in the state",
        (system.timerControl & 1) && (system.timerCompare > system.counter));

  auto refused = interrupts;
  refused.flags |= 1u << 7;
  expect("a flag there is none of", processor.write(VcpuStateKind::kInterrupts, refused),
         SystemCallError::kInvalid);
  refused = interrupts;
  refused.pending[15] = uint64_t{1} << 63;
  expect("an interrupt past the last", processor.write(VcpuStateKind::kInterrupts, refused),
         SystemCallError::kInvalid);
  refused = interrupts;
  refused.lists[0] = (uint64_t{1} << 62) | 1020;
  expect("a list register with no interrupt", processor.write(VcpuStateKind::kInterrupts, refused),
         SystemCallError::kInvalid);
  refused = interrupts;
  refused.lists[0] = (uint64_t{1} << 62) | (uint64_t{1} << 61) | kDeviceInterrupt;
  expect("a list register for a physical interrupt",
         processor.write(VcpuStateKind::kInterrupts, refused), SystemCallError::kInvalid);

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

  // A guest that lost either interrupt waits for good, and is kicked out of it.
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
    auto &results = copy.results();
    check("the moved guest did not take both interrupts",
          (results.timers == 1) && (results.interrupts == 1) &&
              (results.lastInterrupt == kDeviceInterrupt));
    check("the moved guest's read is wrong", moved.exit.address == kDevice);
  }
}

// How long a return to the monitor and back takes, which the console is told.
void measure() {
  Machine machine;
  Processor processor(machine, 0, guestCall);
  if (failures) {
    return;
  }

  constexpr int kExits = 20000;
  auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < kExits; ++i) {
    if (!processor.runTo("hvc", VcpuExitReason::kHypervisorCall)) {
      return;
    }
  }
  auto took = std::chrono::steady_clock::now() - start;
  base::logInfo("Guests: an exit to the monitor and back takes %lld ns.",
                static_cast<long long>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(took).count() / kExits));
}
} // namespace

int main(int argc, char **argv) {
  GuestHandle guest;
  VmarHandle memory;
  expect("guestCreate with no right",
         base::guestCreate(SystemHandle(), kCurrentProcess, 0, &guest, &memory),
         SystemCallError::kBadFile);
  auto error = createGuest(guest, memory);
  if (error == SystemCallError::kNoCall) {
    base::logInfo("Guests: this machine runs none.");
    return failures;
  }
  if (!expect("guestCreate", error)) {
    return failures;
  }
  (void)base::handleClose(guest);
  (void)base::handleClose(memory);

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
  checkLargePages<Machine, Processor>(guestPages, VcpuExitReason::kHypervisorCall);
  testState();
  testMove();
  measure();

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
