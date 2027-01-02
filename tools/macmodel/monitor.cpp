/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The Mac model
 *   Desktop Tools
 **********************************************************/
#include "monitor.h"

#include "dart.h"
#include "display.h"
#include "hdmi.h"
#include "input.h"
#include "pcie.h"
#include "power.h"
#include "powerchip.h"
#include "processors.h"
#include "smc.h"
#include "sound.h"
#include "storage.h"
#include "usb.h"

// Makes QEMU's virt board look to a kernel at EL1 like an M1 Pro Mac, as far as the kernel's own
// drivers can tell. See README.md for what it models and how.
//
// This runs at EL2. The kernel's stage 2 tables leave out the addresses of the Mac's interrupt
// controller, serial port and watchdog, and of the board's hardware that is made to look different,
// so touching one arrives here and is carried out on the board's own hardware. HCR_EL2.TIDCP does
// the same for Apple's system registers.

namespace desktop::macmodel {
namespace {
// What tools/macmodel.py tells the monitor, at kParametersAddress.
struct Parameters {
  uint64_t magic;
  uint64_t memorySize;

  // The kernel image's entry and the devicetree's address, and an array of one release address for
  // each processor, all in the Mac's memory.
  uint64_t kernel;
  uint64_t devicetree;
  uint64_t releases;
  uint64_t processors;

  // The SSD's contents, after the kernel's memory.
  Disk disk;

  // The time as the run starts, in seconds since the epoch.
  uint64_t time;

  // The picture the boot loader leaves on the screen, or zero without one.
  uint64_t screen;

  // Whether a monitor is in the HDMI port.
  uint64_t monitor;
};
constexpr uint64_t kParametersMagic = 0x4c45444f4d43414d; // "MACMODEL"
constexpr uint64_t kParametersAddress = 0x43fff000;

constexpr uint64_t kMemoryBase = uint64_t{1} << 40;
constexpr uint64_t kGigabyte = uint64_t{1} << 30;
constexpr uint64_t kMaxProcessors = 10;

// The board's hardware.
constexpr uint64_t kDistributor = 0x08000000;
constexpr uint64_t kMessageFrame = 0x08020000;
constexpr uint64_t kRedistributors = 0x080a0000;
constexpr uint64_t kRedistributorStride = 0x20000;
constexpr uint64_t kBoardSerial = 0x09000000;
constexpr uint64_t kBoardIommu = 0x09050000;
constexpr uint64_t kBoardIommuSecondPage = kBoardIommu + 0x10000;

// The Mac's.
constexpr uint64_t kInterruptController = 0x28e100000;
constexpr uint64_t kInterruptControllerSize = 0xc000;
constexpr uint64_t kInterruptEvent = 0x28e10c000;
constexpr uint64_t kWatchdog = 0x2922b0000;
constexpr uint64_t kSerial = 0x39b200000;

uint32_t read32(uint64_t address) { return *reinterpret_cast<volatile uint32_t *>(address); }
uint64_t read64(uint64_t address) { return *reinterpret_cast<volatile uint64_t *>(address); }
void write32(uint64_t address, uint32_t value) {
  *reinterpret_cast<volatile uint32_t *>(address) = value;
}
void write64(uint64_t address, uint64_t value) {
  *reinterpret_cast<volatile uint64_t *>(address) = value;
}

void put(char c) {
  while (read32(kBoardSerial + 0x18) & (1 << 5)) {
  }
  write32(kBoardSerial, static_cast<uint8_t>(c));
}

} // namespace

void print(const char *text) {
  for (; *text; ++text) {
    put(*text);
  }
}

namespace {

void printHex(uint64_t value) {
  for (int shift = 60; shift >= 0; shift -= 4) {
    put("0123456789abcdef"[(value >> shift) & 0xf]);
  }
}

uint64_t secureCall(uint64_t function, uint64_t first = 0, uint64_t second = 0,
                    uint64_t third = 0) {
  register uint64_t x0 asm("x0") = function;
  register uint64_t x1 asm("x1") = first;
  register uint64_t x2 asm("x2") = second;
  register uint64_t x3 asm("x3") = third;
  asm volatile("smc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
  return x0;
}

} // namespace

[[noreturn]] void reset() {
  secureCall(0x84000009);
  for (;;) {
  }
}

[[noreturn]] void turnOff() {
  secureCall(0x84000008);
  for (;;) {
  }
}

uint64_t nanoseconds() {
  constexpr uint64_t kSecond = 1000000000;
  asm volatile("isb");
  auto ticks = READ_REGISTER("cntpct_el0");
  auto rate = READ_REGISTER("cntfrq_el0");
  return ticks / rate * kSecond + ticks % rate * kSecond / rate;
}

void copy(void *to, const void *from, uint64_t size) {
  auto *into = static_cast<uint8_t *>(to);
  auto *out = static_cast<const uint8_t *>(from);
  for (; size >= 8 && !((reinterpret_cast<uint64_t>(into) | reinterpret_cast<uint64_t>(out)) & 7);
       size -= 8, into += 8, out += 8) {
    *reinterpret_cast<uint64_t *>(into) = *reinterpret_cast<const uint64_t *>(out);
  }
  while (size--) {
    *into++ = *out++;
  }
}

void clear(void *from, uint64_t size) {
  for (auto *at = static_cast<volatile uint8_t *>(from); size--;) {
    *at++ = 0;
  }
}

// What the compiler calls to copy a structure.
extern "C" void *memcpy(void *to, const void *from, size_t size) {
  copy(to, from, size);
  return to;
}

// What it calls to clear one.
extern "C" void *memset(void *to, int value, size_t size) {
  for (auto *at = static_cast<volatile uint8_t *>(to); size--;) {
    *at++ = static_cast<uint8_t>(value);
  }
  return to;
}

void checkMailWidth(uint64_t address, uint64_t mailbox, bool wide) {
  if (wide != ((address >= mailbox + 0x800) && (address < mailbox + 0x840))) {
    fail("a register read or written in another size than its own, at", address);
  }
}

[[noreturn]] void fail(const char *what, uint64_t value) {
  print("\nKERNEL PANIC: the Mac model stopped: ");
  print(what);
  print(" ");
  printHex(value);
  print(" at ");
  printHex(READ_REGISTER("elr_el2"));
  print("\n");
  turnOff();
}

namespace {
uint64_t thisProcessor() { return READ_REGISTER("tpidr_el2"); }

const Parameters &parameters() { return *reinterpret_cast<const Parameters *>(kParametersAddress); }

// An M1 Pro's processors: two E-cores, then two clusters of four P-cores.
struct Processor {
  uint64_t affinity;
  uint64_t part;
};
constexpr uint64_t kEfficiencyPart = 0x611f0240;
constexpr uint64_t kPerformancePart = 0x611f0250;
constexpr Processor kProcessors[kMaxProcessors] = {
    {0x00000, kEfficiencyPart},  {0x00001, kEfficiencyPart},  {0x10100, kPerformancePart},
    {0x10101, kPerformancePart}, {0x10102, kPerformancePart}, {0x10103, kPerformancePart},
    {0x10200, kPerformancePart}, {0x10201, kPerformancePart}, {0x10202, kPerformancePart},
    {0x10203, kPerformancePart},
};

// Processors the kernel has started, which are the ones a wired interrupt may go to.
uint32_t Started;

/**********************************************************
 *   Translation
 **********************************************************/

constexpr uint64_t kTable = 3;
constexpr uint64_t kPage = 3;
constexpr uint64_t kBlock = 1;
constexpr uint64_t kAccessed = 1 << 10;
constexpr uint64_t kInnerShareable = 3 << 8;

// EL2's own: the board's devices and RAM, and the Mac's memory. Attribute 0 is normal memory and 1
// device memory.
constexpr uint64_t kOwnMemory = kBlock | kAccessed | kInnerShareable;
constexpr uint64_t kOwnDevice = kBlock | kAccessed | (1 << 2);
alignas(4096) uint64_t OwnRoot[512];
alignas(4096) uint64_t OwnLow[512];
alignas(4096) uint64_t OwnHigh[512];

// Stage 2, which has the Mac's 42-bit physical addresses: eight level 1 tables side by side, then
// the first gigabyte in finer steps.
constexpr uint64_t kStageAccess = 3 << 6;
constexpr uint64_t kStageMemory = kAccessed | kInnerShareable | kStageAccess | (0xf << 2);
constexpr uint64_t kStageDevice = kAccessed | kStageAccess | (1 << 2);
alignas(32768) uint64_t Stage1[4096];
alignas(4096) uint64_t Stage2[512];
alignas(4096) uint64_t StageSmall[512];
alignas(4096) uint64_t StageFunctions[512];

void buildTables() {
  auto gigabytes = (parameters().memorySize + kGigabyte - 1) / kGigabyte;

  OwnRoot[0] = reinterpret_cast<uint64_t>(OwnLow) | kTable;
  OwnRoot[kMemoryBase >> 39] = reinterpret_cast<uint64_t>(OwnHigh) | kTable;
  OwnLow[0] = kOwnDevice;
  OwnLow[1] = kGigabyte | kOwnMemory;
  Stage1[0] = reinterpret_cast<uint64_t>(Stage2) | kTable;
  for (uint64_t i = 0; i < gigabytes; ++i) {
    auto address = kMemoryBase + i * kGigabyte;
    OwnHigh[i] = address | kOwnMemory;
    Stage1[address / kGigabyte] = address | kBlock | kStageMemory;
  }

  // The board's devices the Mac's tree lists: the IOMMU's queue registers, virtio, and PCIe's
  // window and configuration space.
  constexpr uint64_t kMegabytes2 = 0x200000;
  Stage2[kBoardIommuSecondPage / kMegabytes2] = reinterpret_cast<uint64_t>(StageSmall) | kTable;
  StageSmall[(kBoardIommuSecondPage / 4096) % 512] = kBoardIommuSecondPage | kPage | kStageDevice;
  Stage2[0x0a000000 / kMegabytes2] = 0x0a000000 | kBlock | kStageDevice;
  for (uint64_t address = 0x10000000; address < 0x40000000; address += kMegabytes2) {
    Stage2[address / kMegabytes2] = address | kBlock | kStageDevice;
  }

  // The configuration space of the first buses, without the controller behind the USB-C port.
  constexpr uint64_t kFunctions = 0x3f000000;
  Stage2[kFunctions / kMegabytes2] = reinterpret_cast<uint64_t>(StageFunctions) | kTable;
  for (uint64_t address = kFunctions; address < kFunctions + kMegabytes2; address += 4096) {
    StageFunctions[(address / 4096) % 512] =
        isHiddenFunction(address) ? 0 : (address | kPage | kStageDevice);
  }
}

void loadTables() {
  WRITE_REGISTER("mair_el2", 0x00ff);
  WRITE_REGISTER("tcr_el2", 0x80800000 | (3 << 16) | (3 << 12) | (1 << 10) | (1 << 8) | 22);
  WRITE_REGISTER("ttbr0_el2", reinterpret_cast<uint64_t>(OwnRoot));

  // 42-bit intermediate addresses, starting at level 1.
  WRITE_REGISTER("vtcr_el2",
                 0x80000000 | (3 << 16) | (3 << 12) | (1 << 10) | (1 << 8) | (1 << 6) | 22);
  WRITE_REGISTER("vttbr_el2", reinterpret_cast<uint64_t>(Stage1));
  asm volatile("isb\n"
               "dsb sy\n"
               "tlbi alle2\n"
               "tlbi vmalls12e1\n"
               "dsb sy\n"
               "isb");
  WRITE_REGISTER("sctlr_el2", 0x30c50830 | (1 << 0) | (1 << 2) | (1 << 12));
  asm volatile("isb");
}

/**********************************************************
 *   Interrupts
 *
 *   The board's GIC delivers to the kernel directly. What the Mac raises as a FIQ is in its group
 *   0, which it signals as one: the timers, and software interrupt 0 for the one between
 *   processors. Nothing acknowledges those, so the FIQ lasts as long as what raised it, as the
 *   Mac's does. Devices are in group 1, and reading the Mac's event register acknowledges one.
 **********************************************************/

constexpr uint32_t kOwnTimer = 26;
constexpr uint32_t kVirtualTimer = 27;
constexpr uint32_t kPhysicalTimer = 30;

// The Mac's lines, whose numbers pass 1,024 as an M1 Pro's do. The board's wired lines are from
// kWiredBase, and those its message frame raises keep the numbers the frame gives. The frame has
// the IOMMU's four lines among its own on the board, and here only those after them.
constexpr uint32_t kLineCount = 1792;
constexpr uint32_t kMaxLineCount = 4096;
constexpr uint32_t kWiredBase = 1024;
constexpr uint32_t kIommuFirst = 74;

// The first of the board's lines after its virtio transports' and before its IOMMU's, which nothing
// is wired to. The Mac's lines of those numbers are its own.
constexpr uint32_t kUnwiredFirst = 48;
constexpr uint32_t kMessageFirst = 78;
constexpr uint32_t kMessageLast = 111;

// A line of the board's nothing is wired to, which stands for every line of the Mac's that has no
// counterpart, for when software raises one.
constexpr uint32_t kSoftwareLine = 255 + 32;
constexpr uint32_t kNoLine = ~0u;

// The board's serial port, which interrupts when something arrives. The line is this program's: the
// kernel's tree does not list it.
constexpr uint32_t kSerialInterrupt = 1 + 32;

Lock ControllerLock;
uint32_t Masked[kLineCount / 32];
uint32_t Software[kLineCount / 32];

// Lines held by what the other files model, and those a message interrupt raised, each until it is
// taken.
uint32_t Levels[kLineCount / 32];
uint32_t Edges[kLineCount / 32];
uint32_t NextTarget;
bool ControllerEnabled;

uint32_t bitOf(uint32_t line) { return 1u << (line % 32); }

uint32_t boardLine(uint32_t line) {
  if ((line >= kMessageFirst) && (line <= kMessageLast)) {
    return line + 32;
  }
  auto wired = line - kWiredBase;
  if ((line < kWiredBase) || (wired >= kMessageFirst) || (wired + 32 == kSerialInterrupt) ||
      ((wired >= kUnwiredFirst) && (wired < kIommuFirst))) {
    return kNoLine;
  }
  return wired + 32;
}

uint32_t macLine(uint32_t interrupt) {
  auto wired = interrupt - 32;
  return (wired >= kMessageFirst) ? wired : wired + kWiredBase;
}

void setBoardLine(uint64_t registers, uint32_t interrupt) {
  write32(kDistributor + registers + (interrupt / 32) * 4, bitOf(interrupt));
}
constexpr uint64_t kSetEnable = 0x100;
constexpr uint64_t kClearEnable = 0x180;
constexpr uint64_t kSetPending = 0x200;
constexpr uint64_t kClearPending = 0x280;

// The controller gives a line to whichever processor it likes, so this gives each to the next one
// the kernel has started.
void routeBoardLine(uint32_t interrupt) {
  do {
    NextTarget = (NextTarget + 1) % kMaxProcessors;
  } while (!(__atomic_load_n(&Started, __ATOMIC_ACQUIRE) & (1u << NextTarget)));
  write64(kDistributor + 0x6000 + interrupt * uint64_t{8}, NextTarget);
}

// The first line raised by software or by what is modeled, and that nothing masks, that the board
// has no counterpart for.
uint32_t nextSoftwareLine() {
  for (uint32_t word = 0; word < kLineCount / 32; ++word) {
    auto raised = Software[word] | Levels[word] | Edges[word];
    for (auto lines = raised & ~Masked[word]; lines; lines &= lines - 1) {
      auto line = word * 32 + static_cast<uint32_t>(__builtin_ctz(lines));
      if (boardLine(line) == kNoLine) {
        return line;
      }
    }
  }
  return kNoLine;
}

void raiseSoftwareLines() {
  if (nextSoftwareLine() != kNoLine) {
    routeBoardLine(kSoftwareLine);
    setBoardLine(kSetPending, kSoftwareLine);
  }
}

void unmaskLine(uint32_t line) {
  Masked[line / 32] &= ~bitOf(line);
  auto interrupt = boardLine(line);
  if (interrupt == kNoLine) {
    raiseSoftwareLines();
    return;
  }

  routeBoardLine(interrupt);
  if (Software[line / 32] & bitOf(line)) {
    setBoardLine(kSetPending, interrupt);
  }
  setBoardLine(kSetEnable, interrupt);
}

void maskLine(uint32_t line) {
  Masked[line / 32] |= bitOf(line);
  if (auto interrupt = boardLine(line); interrupt != kNoLine) {
    setBoardLine(kClearEnable, interrupt);
  }
}

void raiseLine(uint32_t line) {
  Software[line / 32] |= bitOf(line);
  if (auto interrupt = boardLine(line); interrupt != kNoLine) {
    setBoardLine(kSetPending, interrupt);
  } else {
    raiseSoftwareLines();
  }
}

void withdrawLine(uint32_t line) {
  if (!(Software[line / 32] & bitOf(line))) {
    return;
  }
  Software[line / 32] &= ~bitOf(line);
  if (auto interrupt = boardLine(line); interrupt != kNoLine) {
    setBoardLine(kClearPending, interrupt);
  }
}

// What arrives on the board's serial port, a report for the modeled keyboard, touchpad or SMC. The
// interrupt is cleared first: a character that comes after the last is read raises it again.
void takeSerial() {
  write32(kBoardSerial + 0x44, 0x7ff);
  while (!(read32(kBoardSerial + 0x18) & (1 << 4))) {
    takeCharacter(static_cast<char>(read32(kBoardSerial)));
  }
}

// This program's timer, which interrupts one processor when there is sound to move. It arrives as a
// device's interrupt does, and is over by the time the kernel would read which.
uint64_t TimeKeeper = ~uint64_t{0};

void keepTime() {
  auto next = advanceSound();
  auto self = thisProcessor();
  if (!next) {
    return;
  }
  __atomic_store_n(&TimeKeeper, self, __ATOMIC_RELEASE);
  auto now = nanoseconds();
  auto wait = (next > now) ? next - now : 0;
  WRITE_REGISTER("cnthp_cval_el2",
                 READ_REGISTER("cntpct_el0") + wait * READ_REGISTER("cntfrq_el0") / 1000000000);
  WRITE_REGISTER("cnthp_ctl_el2", 1);
  asm volatile("isb");
}

void takeTimer() {
  WRITE_REGISTER("cnthp_ctl_el2", 0);
  asm volatile("isb");
  if (__atomic_load_n(&TimeKeeper, __ATOMIC_ACQUIRE) == thisProcessor()) {
    keepTime();
  }
}

uint32_t acknowledgeInterrupt() {
  // Group 0 aside for a moment: while one of its interrupts is pending, the board has nothing to
  // acknowledge in group 1.
  WRITE_REGISTER("s3_0_c12_c12_6", 0);
  asm volatile("isb");
  auto interrupt = static_cast<uint32_t>(READ_REGISTER("s3_0_c12_c12_0"));
  WRITE_REGISTER("s3_0_c12_c12_6", 1);
  asm volatile("isb");
  return interrupt;
}

// Takes the next line for this processor and masks it, as the Mac's controller does.
uint32_t readEvent() {
  auto interrupt = acknowledgeInterrupt();
  if (interrupt >= 1020) {
    return 0;
  }
  if (interrupt == kOwnTimer) {
    takeTimer();
    WRITE_REGISTER("s3_0_c12_c12_1", interrupt);
    return 0;
  }
  if (interrupt == kSerialInterrupt) {
    takeSerial();
    WRITE_REGISTER("s3_0_c12_c12_1", interrupt);
    return 0;
  }

  Region region(ControllerLock);
  auto line = (interrupt == kSoftwareLine) ? nextSoftwareLine() : macLine(interrupt);
  if (line != kNoLine) {
    maskLine(line);
    Edges[line / 32] &= ~bitOf(line);
  }
  WRITE_REGISTER("s3_0_c12_c12_1", interrupt);
  raiseSoftwareLines();
  return (line == kNoLine) ? 0 : ((1u << 16) | line);
}

constexpr uint64_t kConfiguration = 0x2000;
constexpr uint64_t kSetSoftware = kConfiguration + kMaxLineCount * 4;
constexpr uint64_t kClearSoftware = kSetSoftware + kMaxLineCount / 8;
constexpr uint64_t kSetMask = kClearSoftware + kMaxLineCount / 8;
constexpr uint64_t kClearMask = kSetMask + kMaxLineCount / 8;

uint32_t readController(uint64_t offset) {
  switch (offset) {
  case 0x00:
    return 2;
  case 0x04:
    return kLineCount;
  case 0x0c:
    return kMaxLineCount | (2u << 24);
  case 0x14:
    return ControllerEnabled;
  default:
    break;
  }

  auto word = [&](uint64_t base) { return (offset - base) / 4; };
  if ((offset >= kConfiguration) && (offset < kSetSoftware)) {
    return 0;
  }
  if ((offset >= kSetMask) && (offset < kSetMask + kLineCount / 8)) {
    return Masked[word(kSetMask)];
  }
  if ((offset >= kClearMask) && (offset < kClearMask + kLineCount / 8)) {
    return Masked[word(kClearMask)];
  }
  fail("a read of interrupt controller register", offset);
}

void writeController(uint64_t offset, uint32_t value) {
  Region region(ControllerLock);
  if (offset == 0x14) {
    ControllerEnabled = value & 1;
    write32(kDistributor, ControllerEnabled ? 0x13 : 0x11);
    return;
  }
  if ((offset >= kConfiguration) && (offset < kSetSoftware)) {
    return;
  }

  struct Bank {
    uint64_t base;
    void (*apply)(uint32_t);
  };
  constexpr Bank kBanks[] = {{kSetSoftware, raiseLine},
                             {kClearSoftware, withdrawLine},
                             {kSetMask, maskLine},
                             {kClearMask, unmaskLine}};
  for (const auto &bank : kBanks) {
    if ((offset >= bank.base) && (offset < bank.base + kLineCount / 8)) {
      auto first = static_cast<uint32_t>((offset - bank.base) * 8);
      for (uint32_t bit = 0; bit < 32; ++bit) {
        if (value & (1u << bit)) {
          bank.apply(first + bit);
        }
      }
      return;
    }
  }
  fail("a write to interrupt controller register", offset);
}

} // namespace

void setLine(uint32_t line, bool raised) {
  Region region(ControllerLock);
  if (raised) {
    Levels[line / 32] |= bitOf(line);
    raiseSoftwareLines();
  } else {
    Levels[line / 32] &= ~bitOf(line);
  }
}

void raiseEdge(uint32_t line) {
  Region region(ControllerLock);
  Edges[line / 32] |= bitOf(line);
  raiseSoftwareLines();
}

namespace {
uint64_t redistributor() {
  // The virt board has its processors' frames in order.
  return kRedistributors + thisProcessor() * kRedistributorStride;
}

void initializeInterrupts() {
  write32(kDistributor, 0x10);
  for (uint32_t word = 0; word < kLineCount / 32; ++word) {
    Masked[word] = ~0u;
  }
  for (uint32_t block = 1; block < 9; ++block) {
    write32(kDistributor + kClearEnable + block * 4, ~0u);
    write32(kDistributor + kClearPending + block * 4, ~0u);
    write32(kDistributor + 0x80 + block * 4, ~0u);
  }
  for (uint32_t interrupt = 32; interrupt < 288; interrupt += 4) {
    write32(kDistributor + 0x400 + interrupt, 0x80808080);
  }

  // The IOMMU's and messages are edges, and so is what software raises on the spare line. The rest
  // are levels. The board has nothing on the lines just before the IOMMU's.
  for (uint32_t interrupt = 32; interrupt < 288; interrupt += 16) {
    auto edge = ((interrupt + 15 >= kIommuFirst + 32) && (interrupt < kMessageLast + 32)) ||
                (interrupt + 15 == kSoftwareLine);
    write32(kDistributor + 0xc00 + interrupt / 4, edge ? 0xaaaaaaaa : 0);
  }
  write32(kDistributor, 0x11);
  setBoardLine(kSetEnable, kSoftwareLine);

  // The serial port, with its FIFOs on, interrupting for what arrives.
  write32(kBoardSerial + 0x2c, 0x70);
  write32(kBoardSerial + 0x30, 0x301);
  write32(kBoardSerial + 0x38, (1 << 4) | (1 << 6));
  setBoardLine(kSetEnable, kSerialInterrupt);
}

void initializeProcessorInterrupts() {
  auto frame = redistributor();
  write32(frame + 0x14, 0);
  while (read32(frame + 0x14) & (1 << 2)) {
  }

  auto lines = frame + 0x10000;
  write32(lines + kClearEnable, ~0u);
  write32(lines + 0x80, bitOf(kOwnTimer));
  for (uint32_t interrupt = 0; interrupt < 32; interrupt += 4) {
    write32(lines + 0x400 + interrupt, 0x40404040);
  }
  write32(lines + kSetEnable,
          bitOf(0) | bitOf(kOwnTimer) | bitOf(kVirtualTimer) | bitOf(kPhysicalTimer));

  // The GIC's system registers for this program alone.
  WRITE_REGISTER("s3_4_c12_c9_5", 7);
  asm volatile("isb");
  WRITE_REGISTER("s3_0_c4_c6_0", 0xff);
  WRITE_REGISTER("s3_0_c12_c8_3", 0);
  WRITE_REGISTER("s3_0_c12_c12_3", 0);
  WRITE_REGISTER("s3_0_c12_c12_6", 1);
  WRITE_REGISTER("s3_0_c12_c12_7", 1);
  asm volatile("isb");
}

void interruptProcessor(uint64_t affinity) {
  for (uint64_t number = 0; number < parameters().processors; ++number) {
    if (kProcessors[number].affinity == affinity) {
      WRITE_REGISTER("s3_0_c12_c11_7", 1u << number);
      asm volatile("isb");
      return;
    }
  }
  fail("an interrupt for a processor that is not there,", affinity);
}

/**********************************************************
 *   Watchdog
 *
 *   No interrupt tells this program of it, so it looks at the deadline whenever some processor
 *   brings it here. A machine none of whose processors does is not reset.
 **********************************************************/

constexpr uint64_t kWatchdogRate = 24000000;
bool WatchdogOn;
uint32_t WatchdogLimit = ~0u;
uint64_t WatchdogStart;

uint64_t watchdogCount() {
  // The start before the time, since another processor can restart the count between the two.
  auto start = __atomic_load_n(&WatchdogStart, __ATOMIC_ACQUIRE);
  asm volatile("isb");
  auto ticks = READ_REGISTER("cntpct_el0") - start;
  auto rate = READ_REGISTER("cntfrq_el0");
  return ticks / rate * kWatchdogRate + ticks % rate * kWatchdogRate / rate;
}

void checkWatchdog() {
  if (WatchdogOn && (watchdogCount() >= WatchdogLimit)) {
    if (WatchdogLimit) {
      print("\nThe Mac model's watchdog expired.\n");
    }
    reset();
  }
}

uint32_t readWatchdog(uint64_t offset) {
  switch (offset) {
  case 0x10:
    return static_cast<uint32_t>(watchdogCount());
  case 0x14:
    return WatchdogLimit;
  case 0x1c:
    return WatchdogOn ? (1 << 2) : 0;
  default:
    return 0;
  }
}

void writeWatchdog(uint64_t offset, uint32_t value) {
  switch (offset) {
  case 0x10:
    __atomic_store_n(&WatchdogStart,
                     READ_REGISTER("cntpct_el0") -
                         value * READ_REGISTER("cntfrq_el0") / kWatchdogRate,
                     __ATOMIC_RELEASE);
    break;
  case 0x14:
    WatchdogLimit = value;
    break;
  case 0x1c:
    WatchdogOn = value & (1 << 2);
    break;
  case 0x0c:
    break;
  default:
    fail("a write to watchdog register", offset);
  }
}

/**********************************************************
 *   Serial port
 **********************************************************/

uint32_t readSerial(uint64_t offset) {
  constexpr uint32_t kTransmitEmpty = (1 << 1) | (1 << 2);
  switch (offset) {
  case 0x10:
    return kTransmitEmpty;
  case 0x18:
    return (read32(kBoardSerial + 0x18) & (1 << 5)) ? (1 << 9) : 0;
  default:
    return 0;
  }
}

void writeSerial(uint64_t offset, uint32_t value) {
  if (offset == 0x20) {
    put(static_cast<char>(value));
  }
}

/**********************************************************
 *   The board's devices made to look different
 **********************************************************/

// The frame says which lines it raises, and a processor may raise one by writing there as a device
// does.
uint32_t readMessages(uint64_t offset) {
  if (offset == 0x8) {
    return ((kMessageFirst + 32) << 16) | (kMessageLast - kMessageFirst + 1);
  }
  fail("a read of message frame register", offset);
}

void writeMessages(uint64_t offset, uint32_t value) {
  if (offset != 0x40) {
    fail("a write to message frame register", offset);
  }
  write32(kMessageFrame + offset, value);
}

// The board's SMMUv3, which here maps 16 KB pages alone, as the Mac's IOMMUs do.
uint64_t readIommu(uint64_t offset, bool wide) {
  constexpr uint64_t kGranules = 0x14;
  constexpr uint32_t kOtherGranules = (1 << 4) | (1 << 6);
  if (offset == kGranules) {
    return read32(kBoardIommu + offset) & ~kOtherGranules;
  }
  return wide ? read64(kBoardIommu + offset) : read32(kBoardIommu + offset);
}

void writeIommu(uint64_t offset, uint64_t value, bool wide) {
  if (wide) {
    write64(kBoardIommu + offset, value);
  } else {
    write32(kBoardIommu + offset, static_cast<uint32_t>(value));
  }
}

/**********************************************************
 *   Traps
 **********************************************************/

void handleRegister(uint64_t *registers, uint32_t syndrome) {
  auto read = syndrome & 1;
  auto encoding = syndrome & 0x3ffc1e;
  auto target = (syndrome >> 5) & 0x1f;
  auto value = (target == 31) ? 0 : registers[target];

  auto encode = [](uint32_t op0, uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2) {
    return (op0 << 20) | (op2 << 17) | (op1 << 14) | (crn << 10) | (crm << 1);
  };
  constexpr uint32_t kSoftwareInterrupt = 1;
  auto pending = redistributor() + 0x10000 + kSetPending;

  if (encoding == encode(3, 5, 15, 0, 0)) {
    // IPI_RR_LOCAL_EL1, to a processor of this one's cluster.
    interruptProcessor((READ_REGISTER("vmpidr_el2") & 0xffff00) | (value & 0xff));
  } else if (encoding == encode(3, 5, 15, 0, 1)) {
    // IPI_RR_GLOBAL_EL1. The cluster's own number is all it takes.
    auto cluster = (value >> 16) & 0xff;
    interruptProcessor((cluster ? 0x10000 : 0) | (cluster << 8) | (value & 0xff));
  } else if (encoding == encode(3, 5, 15, 1, 1)) {
    // IPI_SR_EL1.
    if (read) {
      if (target != 31) {
        registers[target] = read32(pending) & kSoftwareInterrupt;
      }
    } else if (value & 1) {
      write32(redistributor() + 0x10000 + kClearPending, kSoftwareInterrupt);
    }
  } else if ((encoding == encode(3, 1, 15, 0, 0)) || (encoding == encode(3, 7, 15, 0, 4))) {
    // PMCR0_EL1 and UPMCR0_EL1, whose counters are not modeled and never interrupt.
    if (read && (target != 31)) {
      registers[target] = 0;
    }
  } else if (encoding == encode(3, 5, 15, 5, 0)) {
    // CYC_OVRD_EL1.
    if (!read) {
      writeWaitMode(thisProcessor(), value);
    } else if (target != 31) {
      registers[target] = readWaitMode(thisProcessor());
    }
  } else {
    fail("an access to a system register, syndrome", syndrome);
  }
}

// The chip refuses an access to its own registers through a mapping of any type but Device-nGnRnE,
// as memory that lets a write be acknowledged early is, and one to a PCI device through any but
// Device-nGnRE.
void checkMemoryType(uint64_t address, bool behindPcie) {
  auto saved = READ_REGISTER("par_el1");
  asm volatile("at s1e1r, %0\n"
               "isb" ::"r"(READ_REGISTER("far_el2")));
  auto translated = READ_REGISTER("par_el1");
  WRITE_REGISTER("par_el1", saved);
  constexpr uint64_t kAcknowledgedEarly = 0x04;
  if ((translated & 1) || ((translated >> 56) != (behindPcie ? kAcknowledgedEarly : 0))) {
    fail("a device's register mapped as another type of memory, at", address);
  }
}

void handleDevice(uint64_t *registers, uint32_t syndrome) {
  auto address =
      ((READ_REGISTER("hpfar_el2") & ~uint64_t{0xf}) << 8) | (READ_REGISTER("far_el2") & 0xfff);
  constexpr uint32_t kValid = 1 << 24;
  constexpr uint32_t kTranslationFault = 1;
  if (((syndrome >> 2) & 0xf) != kTranslationFault) {
    fail("an access refused at", address);
  }
  auto write = (syndrome >> 6) & 1;
  auto target = (syndrome >> 16) & 0x1f;
  auto whole = (target == 31) ? 0 : registers[target];
  auto value = static_cast<uint32_t>(whole);
  auto within = [&](uint64_t base, uint64_t size) {
    return (address >= base) && (address < base + size);
  };

  // Only the board's IOMMU, the mailboxes and what sets the processors' speed have registers of 64
  // bits, and only PCI's configuration space and a USB controller ones of fewer than 32.
  auto iommu = within(kBoardIommu, 0x1000);
  auto storage = isStorage(address);
  auto smc = isSmc(address);
  auto display = isDisplay(address);
  auto sound = isSound(address);
  auto pcie = isPcie(address);
  auto cluster = isCluster(address);
  auto size = 1u << ((syndrome >> 22) & 3);
  auto wide = size == 8;
  auto hidden = isHiddenFunction(address);
  if (!(syndrome & kValid) ||
      !(((size == 4) && !cluster) ||
        (wide && (iommu || storage || smc || display || sound || cluster)) ||
        (!wide && (hidden || isPcieConfiguration(address) || (isUsbHost(address) && !write))))) {
    fail("an access that is not one register's, at", address);
  }

  if (!hidden) {
    checkMemoryType(address, isPcieWindow(address));
  }
  uint64_t result = 0;
  if (iommu) {
    write ? writeIommu(address - kBoardIommu, whole, wide)
          : void(result = readIommu(address - kBoardIommu, wide));
  } else if (within(kMessageFrame, 0x1000)) {
    write ? writeMessages(address - kMessageFrame, value)
          : void(result = readMessages(address - kMessageFrame));
  } else if (within(kInterruptController, kInterruptControllerSize)) {
    write ? writeController(address - kInterruptController, value)
          : void(result = readController(address - kInterruptController));
  } else if ((address == kInterruptEvent) && !write) {
    result = readEvent();
  } else if (within(kSerial, 0x1000)) {
    write ? writeSerial(address - kSerial, value) : void(result = readSerial(address - kSerial));
  } else if (within(kWatchdog, 0x4000)) {
    write ? writeWatchdog(address - kWatchdog, value)
          : void(result = readWatchdog(address - kWatchdog));
  } else if (isDomain(address)) {
    write ? writeDomain(address, value) : void(result = readDomain(address));
  } else if (isPowerChip(address)) {
    write ? writePowerChip(address, value) : void(result = readPowerChip(address));
  } else if (isInput(address)) {
    write ? writeInput(address, value) : void(result = readInput(address));
  } else if (smc) {
    write ? writeSmc(address, whole, wide) : void(result = readSmc(address, wide));
  } else if (storage) {
    write ? writeStorage(address, whole, wide) : void(result = readStorage(address, wide));
  } else if (display) {
    write ? writeDisplay(address, whole, wide) : void(result = readDisplay(address, wide));
  } else if (sound) {
    write ? writeSound(address, whole, wide) : void(result = readSound(address, wide));
    if (write) {
      keepTime();
    }
  } else if (pcie) {
    write ? writePcie(address, size, value) : void(result = readPcie(address, size));
  } else if (cluster) {
    write ? writeCluster(address, whole) : void(result = readCluster(address));
  } else if (isPort(address)) {
    write ? writePortRegister(address, value) : void(result = readPortRegister(address));
  } else if (isUsb(address)) {
    write ? writeUsb(address, value) : void(result = readUsb(address, size));
  } else if (hidden) {
    result = ~uint32_t{0} >> (32 - 8 * size);
  } else {
    fail("an access to nothing, at", address);
  }

  if (!write && (target != 31)) {
    registers[target] = result;
  }
}
} // namespace
} // namespace desktop::macmodel

using namespace desktop::macmodel;

extern "C" {
void secondary();
[[noreturn]] void enterKernel(uint64_t entry, uint64_t argument);

void handleTrap(uint64_t *registers) {
  auto syndrome = static_cast<uint32_t>(READ_REGISTER("esr_el2"));
  switch (syndrome >> 26) {
  case 0x01:
    // WFI, which comes here only when it turns the processor's power off.
    waitWithoutPower(registers);
    break;
  case 0x18:
    handleRegister(registers, syndrome & 0x1ffffff);
    break;
  case 0x24:
    handleDevice(registers, syndrome & 0x1ffffff);
    break;
  default:
    fail("an exception, syndrome", syndrome);
  }

  WRITE_REGISTER("elr_el2", READ_REGISTER("elr_el2") + 4);
  checkWatchdog();
  checkSmc();
}

void handleUnexpected(uint64_t *) { fail("its own exception, syndrome", READ_REGISTER("esr_el2")); }

[[noreturn]] void modelMain(uint64_t number) {
  if (!number) {
    if (parameters().magic != kParametersMagic) {
      fail("no parameters at", kParametersAddress);
    }
    buildTables();
    const auto &disk = parameters().disk;
    setDisk(disk, kMemoryBase, disk.address - kMemoryBase);
    setMemory(kMemoryBase, disk.address - kMemoryBase);
    initializeSmc(parameters().time);
    initializeUsb();
    initializeDisplay(parameters().screen, parameters().monitor);
  }
  loadTables();
  if (!number) {
    initializeInterrupts();
  }
  initializeProcessorInterrupts();

  // The kernel runs at EL1, which has the timers and floating point, with stage 2 on (VM) and
  // Apple's registers, the implementation's own, trapped (TIDCP) with the calls to firmware (TSC)
  // the Mac has none of. Interrupts are EL1's.
  WRITE_REGISTER("cnthctl_el2", 3);
  WRITE_REGISTER("cntvoff_el2", 0);
  WRITE_REGISTER("cptr_el2", 0x33ff);
  WRITE_REGISTER("vpidr_el2", kProcessors[number].part);
  WRITE_REGISTER("vmpidr_el2", 0x80000000 | kProcessors[number].affinity);
  WRITE_REGISTER("hcr_el2", (uint64_t{1} << 31) | (1 << 20) | (1 << 19) | 1);
  asm volatile("isb");

  if (!number) {
    __atomic_fetch_or(&Started, 1u, __ATOMIC_RELEASE);
    for (uint64_t other = 1; other < parameters().processors; ++other) {
      secureCall(0xc4000003, other, reinterpret_cast<uint64_t>(secondary), other);
    }
    enterKernel(parameters().kernel, parameters().devicetree);
  }

  // Waits for the kernel to say where to start, as m1n1 has every other processor do.
  auto release = reinterpret_cast<volatile uint64_t *>(parameters().releases) + number;
  while (!*release) {
    asm volatile("wfe");
  }
  __atomic_fetch_or(&Started, 1u << number, __ATOMIC_RELEASE);
  enterKernel(*release, 0);
}
}
