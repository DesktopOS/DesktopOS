/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Machine check banks
 *   Desktop Kernel Core Component
 **********************************************************/
#include <algorithm>
#include <arch/apic.h>
#include <arch/context.h>
#include <arch/cpuid.h>
#include <arch/machine_check.h>
#include <arch/msr.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <kernel/kernel.h>
#include <kernel/processor.h>

// See kernel/watchdog.md#machine-checks.
namespace desktop::kernel {
namespace {

// CPUID 1 EDX: the machine check exception and the architecture's banks.
constexpr uint32_t kLeaf1Mce = 1u << 7;
constexpr uint32_t kLeaf1Mca = 1u << 14;

// CPUID 0x80000007 EBX: AMD's scalable machine check architecture, whose banks have a register
// naming the unit each belongs to, and a syndrome.
constexpr uint32_t kLeaf80000007Smca = 1u << 3;

// MCG_CAP: the bank count in its low byte, and whether there is an MCG_CTL, whose bits turn on what
// the processor as a whole reports.
constexpr uint32_t kMcgCap = 0x179;
constexpr uint64_t kMcgCapControl = 1u << 8;
constexpr uint32_t kMcgControl = 0x17b;

// MCG_STATUS: whether the processor could carry on from the exception's frame (bit 0), whether the
// frame is where the error was (bit 1), and that an exception is being handled (bit 2), during
// which another shuts the processor down.
constexpr uint32_t kMcgStatus = 0x17a;

// The architectural banks, four registers each from 0x400: control, status, address, misc.
constexpr uint32_t kBankControl = 0x400;
constexpr uint32_t kBankStatus = 0x401;
constexpr uint32_t kBankAddress = 0x402;
constexpr uint32_t kBankMisc = 0x403;
constexpr uint32_t kBankStride = 4;

// The scalable ones, sixteen each from 0xc0002000; status and address alias the ones above.
constexpr uint32_t kSmcaControl = 0xc0002000;
constexpr uint32_t kSmcaStatus = 0xc0002001;
constexpr uint32_t kSmcaAddress = 0xc0002002;
constexpr uint32_t kSmcaMisc = 0xc0002003;
constexpr uint32_t kSmcaIpid = 0xc0002005;
constexpr uint32_t kSmcaSyndrome = 0xc0002006;
constexpr uint32_t kSmcaDeferredStatus = 0xc0002008;
constexpr uint32_t kSmcaDeferredAddress = 0xc0002009;
constexpr uint32_t kSmcaStride = 0x10;

constexpr uint64_t kStatusValid = uint64_t{1} << 63;
constexpr uint64_t kStatusOverflow = uint64_t{1} << 62;
constexpr uint64_t kStatusUncorrected = uint64_t{1} << 61;
constexpr uint64_t kStatusContextCorrupt = uint64_t{1} << 57;
constexpr uint64_t kStatusDeferred = uint64_t{1} << 44;

// The unit a scalable bank belongs to, from its IPID's hardware ID and type, as Linux's
// smca_hwid_mcatypes names them.
const char *unitOf(uint64_t ipid) {
  auto hardware = static_cast<unsigned>((ipid >> 32) & 0xfff);
  auto type = static_cast<unsigned>(ipid >> 48);
  switch (hardware) {
  case 0xb0:
    switch (type) {
    case 0:
      return "load-store";
    case 1:
      return "instruction fetch";
    case 2:
      return "L2 cache";
    case 3:
      return "decode";
    case 5:
      return "execution";
    case 6:
      return "floating point";
    case 7:
      return "L3 cache";
    }
    return "core";
  case 0x2e:
    return (type == 1) ? "data fabric I/O" : "data fabric";
  case 0x96:
    return "memory controller";
  case 0x05:
    return "parameter block";
  case 0xff:
    return "security processor";
  case 0x01:
    return "system management unit";
  case 0x18:
    return "I/O hub";
  case 0x46:
    return "PCI Express";
  case 0xa8:
    return "SATA";
  case 0xaa:
    return "USB";
  }
  return "unknown unit";
}

// An error a bank holds.
struct BankError {
  unsigned bank;

  // From the registers AMD's scalable banks keep a deferred error in besides their own.
  bool deferredRecord;
  uint64_t status;
  uint64_t address;
  uint64_t misc;
  uint64_t ipid;
  uint64_t syndrome;
};

bool hasBanks() {
  constexpr uint32_t kNeeded = kLeaf1Mce | kLeaf1Mca;
  return (cpuid(1).edx & kNeeded) == kNeeded;
}

bool hasScalableBanks() {
  return (cpuid(0x80000000).eax >= 0x80000007) && (cpuid(0x80000007).ebx & kLeaf80000007Smca);
}

unsigned bankCount() { return static_cast<unsigned>(readMsr(kMcgCap) & 0xff); }

// Calls `use` with every error this processor's banks hold, and with `clear` then clears it.
template <typename Use> void readErrors(bool scalable, bool clear, Use use) {
  auto banks = bankCount();
  for (unsigned bank = 0; bank < banks; ++bank) {
    if (scalable) {
      auto at = bank * kSmcaStride;
      auto status = readMsr(kSmcaStatus + at);
      auto deferred = readMsr(kSmcaDeferredStatus + at);
      if (!((status | deferred) & kStatusValid)) {
        continue;
      }

      auto ipid = readMsr(kSmcaIpid + at);
      auto syndrome = readMsr(kSmcaSyndrome + at);
      if (status & kStatusValid) {
        use(BankError{bank, false, status, readMsr(kSmcaAddress + at), readMsr(kSmcaMisc + at),
                      ipid, syndrome});
        if (clear) {
          writeMsr(kSmcaStatus + at, 0);
        }
      }
      if (deferred & kStatusValid) {
        use(BankError{bank, true, deferred, readMsr(kSmcaDeferredAddress + at), 0, ipid, syndrome});
        if (clear) {
          writeMsr(kSmcaDeferredStatus + at, 0);
        }
      }
      continue;
    }

    auto at = bank * kBankStride;
    auto status = readMsr(kBankStatus + at);
    if (!(status & kStatusValid)) {
      continue;
    }
    use(BankError{bank, false, status, readMsr(kBankAddress + at), readMsr(kBankMisc + at), 0, 0});
    if (clear) {
      writeMsr(kBankStatus + at, 0);
    }
  }
}

// Writes a line about `error` into `into`, and returns its length, less than `size`.
size_t describe(char *into, size_t size, unsigned processor, const BankError &error,
                bool scalable) {
  const char *kind = error.deferredRecord                             ? "deferred record, "
                     : (scalable && (error.status & kStatusDeferred)) ? "deferred, "
                                                                      : "";
  auto length = snprintf(
      into, size,
      "Machine check on processor %u, bank %u%s%s%s: %s%s%s%sstatus %016llx (error code %04llx, "
      "extended %02llx), address %016llx, misc %016llx",
      processor, error.bank, scalable ? " (" : "", scalable ? unitOf(error.ipid) : "",
      scalable ? ")" : "", kind, (error.status & kStatusUncorrected) ? "uncorrected, " : "",
      (error.status & kStatusContextCorrupt) ? "context corrupt, " : "",
      (error.status & kStatusOverflow) ? "overflowed, " : "",
      static_cast<unsigned long long>(error.status),
      static_cast<unsigned long long>(error.status & 0xffff),
      static_cast<unsigned long long>((error.status >> 16) & 0x3f),
      static_cast<unsigned long long>(error.address), static_cast<unsigned long long>(error.misc));
  auto used = std::min(static_cast<size_t>(std::max(length, 0)), size - 1);

  length = scalable ? snprintf(into + used, size - used, ", IPID %016llx, syndrome %016llx.\n",
                               static_cast<unsigned long long>(error.ipid),
                               static_cast<unsigned long long>(error.syndrome))
                    : snprintf(into + used, size - used, ".\n");
  return std::min(used + static_cast<size_t>(std::max(length, 0)), size - 1);
}

// What each processor that took a machine check exception found, for the one that reports them all.
// Its banks hold few errors at once; any past these are still in them for the next boot.
constexpr unsigned kMaxProcessors = 64;
constexpr unsigned kMaxErrors = 4;

struct CheckedProcessor {
  std::atomic<bool> ready{false};
  uint64_t globalStatus;

  // On the stack the exception switched the processor to, which it never leaves and nothing else
  // uses until the panic stops it with an NMI.
  TrapFrame *frame;
  unsigned errorCount;
  BankError errors[kMaxErrors];
};

CheckedProcessor Checked[kMaxProcessors];
std::atomic<bool> Reporting{false};

// Static, since the stack is small and only one processor reports.
char Report[4096];

// How long the processor that reports waits for the others' banks, in microseconds. Each needs only
// to be interrupted and read its own.
constexpr uint64_t kGatherMicroseconds = 100'000;

// "GenuineIntel", by its first four bytes in EBX.
constexpr uint32_t kIntel = 0x756e6547;

// How likely a processor's errors are to be what raised the exception, rather than what it holds
// because the exception is every processor's: one that corrupted what it was running first, then
// one that could not be corrected, then any.
unsigned severity(const CheckedProcessor &checked) {
  unsigned worst = 0;
  for (unsigned index = 0; index < checked.errorCount; ++index) {
    auto status = checked.errors[index].status;
    worst = std::max(worst, !(status & kStatusUncorrected)      ? 1u
                            : !(status & kStatusContextCorrupt) ? 2u
                                                                : 3u);
  }
  return worst;
}

// Whether a processor before `number` reported the same error, as every processor sharing a bank
// does.
bool repeated(unsigned number, const BankError &error) {
  for (unsigned other = 0; other < number; ++other) {
    const auto &checked = Checked[other];
    if (!checked.ready.load(std::memory_order_acquire)) {
      continue;
    }
    for (unsigned index = 0; index < checked.errorCount; ++index) {
      const auto &before = checked.errors[index];
      if ((before.bank == error.bank) && (before.status == error.status) &&
          (before.address == error.address) && (before.misc == error.misc) &&
          (before.ipid == error.ipid)) {
        return true;
      }
    }
  }
  return false;
}
} // namespace

void initializeMachineChecks() {
  if (!hasBanks()) {
    return;
  }

  auto scalable = hasScalableBanks();
  auto processor = currentPcb()->number;
  readErrors(scalable, true, [&](const BankError &error) {
    char line[400];
    describe(line, sizeof(line), processor, error, scalable);
    printf("%s", line);
  });

  // Every error each bank can report, as the processor manuals and Linux have it: a bit that is
  // clear leaves the errors it stands for unreported.
  constexpr uint64_t kEverything = ~uint64_t{0};
  if (readMsr(kMcgCap) & kMcgCapControl) {
    writeMsr(kMcgControl, kEverything);
  }
  auto banks = bankCount();
  for (unsigned bank = 0; bank < banks; ++bank) {
    writeMsr(scalable ? (kSmcaControl + bank * kSmcaStride) : (kBankControl + bank * kBankStride),
             kEverything);
  }

  // Not handling one, whatever the last boot was doing when it was reset.
  writeMsr(kMcgStatus, 0);

  constexpr uint64_t kCr4Mce = 1u << 6;
  uint64_t cr4;
  asm volatile("mov %%cr4, %0" : "=r"(cr4));
  asm volatile("mov %0, %%cr4" ::"r"(cr4 | kCr4Mce) : "memory");
}

void panicMachineCheck(TrapFrame *frame) {
  // The exception can arrive anywhere, including between an entry from ring three and its swapgs,
  // when gs is still the program's. So this processor is found by its APIC's ID and gs pointed at
  // its control block. Nothing goes back to what was interrupted, whose gs this would be wrong for.
  constexpr uint32_t kGsBase = 0xc0000101;
  auto apicId = localApicId();
  for (unsigned number = 0; number < NumProcessors; ++number) {
    if (pcb(static_cast<int>(number))->apicId == apicId) {
      writeMsr(kGsBase, reinterpret_cast<uint64_t>(pcb(static_cast<int>(number))));
      break;
    }
  }

  auto self = currentPcb()->number;
  if (self >= kMaxProcessors) {
    panic("Machine check exception", frame, PanicKind::kMachineCheck);
  }

  // The banks are not cleared, so where the reset that follows leaves them alone, the next boot
  // reports them as well.
  auto scalable = hasScalableBanks();
  auto &mine = Checked[self];
  mine.globalStatus = readMsr(kMcgStatus);
  mine.frame = frame;
  mine.errorCount = 0;
  readErrors(scalable, false, [&](const BankError &error) {
    if (mine.errorCount < kMaxErrors) {
      mine.errors[mine.errorCount++] = error;
    }
  });
  mine.ready.store(true, std::memory_order_release);

  // Intel raises the exception on every processor at once, and only some of them hold the error.
  // The first here reports for all of them. On AMD only the processor with the error takes it, so
  // there is nothing to wait for, and the others are stopped the sooner.
  if (Reporting.exchange(true, std::memory_order_acq_rel)) {
    haltForever();
  }

  auto processors = std::min(static_cast<unsigned>(NumProcessors), kMaxProcessors);
  auto taken = [&] {
    unsigned count = 0;
    for (unsigned number = 0; number < processors; ++number) {
      count += Checked[number].ready.load(std::memory_order_acquire) ? 1 : 0;
    }
    return count;
  };

  // With one processor there is nobody to wait for, and the clock may not be timed yet.
  if ((processors > 1) && (cpuid(0).ebx == kIntel)) {
    auto started = getMonotonicTicks();
    while ((taken() < processors) && (getMonotonicTicks() - started < kGatherMicroseconds)) {
      cpuRelax();
    }
  }

  auto worst = self;
  for (unsigned number = 0; number < processors; ++number) {
    if (Checked[number].ready.load(std::memory_order_acquire) &&
        (severity(Checked[number]) > severity(Checked[worst]))) {
      worst = number;
    }
  }

  auto length = snprintf(Report, sizeof(Report),
                         "Machine check exception on processor %u (global status %llx), taken by "
                         "%u of %u processors\n",
                         worst, static_cast<unsigned long long>(Checked[worst].globalStatus),
                         taken(), static_cast<unsigned>(NumProcessors));
  auto used = static_cast<size_t>(std::max(length, 0));
  auto first = used;
  for (unsigned number = 0; number < processors; ++number) {
    const auto &checked = Checked[number];
    if (!checked.ready.load(std::memory_order_acquire)) {
      continue;
    }
    for (unsigned index = 0; index < checked.errorCount; ++index) {
      if (!repeated(number, checked.errors[index])) {
        used +=
            describe(Report + used, sizeof(Report) - used, number, checked.errors[index], scalable);
      }
    }
  }
  if (used == first) {
    snprintf(Report + used, sizeof(Report) - used, "No bank holds an error.\n");
  }

  panic(Report, Checked[worst].frame, PanicKind::kMachineCheck, static_cast<int>(worst));
}
} // namespace desktop::kernel
