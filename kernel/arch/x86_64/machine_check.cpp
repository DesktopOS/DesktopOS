/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Machine check banks
 *   Desktop Kernel Core Component
 **********************************************************/
#include <arch/machine_check.h>
#include <arch/msr.h>
#include <cstdint>
#include <cstdio>
#include <kernel/kernel.h>
#include <kernel/processor.h>

// See kernel/watchdog.md#machine-checks.
namespace desktop::kernel {
namespace {

struct CpuidRegisters {
  uint32_t eax, ebx, ecx, edx;
};

CpuidRegisters cpuid(uint32_t leaf) {
  CpuidRegisters registers;
  asm volatile("cpuid"
               : "=a"(registers.eax), "=b"(registers.ebx), "=c"(registers.ecx), "=d"(registers.edx)
               : "a"(leaf), "c"(0));
  return registers;
}

// CPUID 1 EDX: the machine check exception and the architecture's banks.
constexpr uint32_t kLeaf1Mce = 1u << 7;
constexpr uint32_t kLeaf1Mca = 1u << 14;

// CPUID 0x80000007 EBX: AMD's scalable machine check architecture, whose banks have a register
// naming the unit each belongs to, and a syndrome.
constexpr uint32_t kLeaf80000007Smca = 1u << 3;

// MCG_CAP: the bank count in its low byte.
constexpr uint32_t kMcgCap = 0x179;

// The architectural banks, four registers each from 0x400: control, status, address, misc.
constexpr uint32_t kBankStatus = 0x401;
constexpr uint32_t kBankAddress = 0x402;
constexpr uint32_t kBankMisc = 0x403;
constexpr uint32_t kBankStride = 4;

// The scalable ones, sixteen each from 0xc0002000; status and address alias the ones above.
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

void report(unsigned processor, unsigned bank, const char *kind, uint64_t status, uint64_t address,
            uint64_t misc, uint64_t ipid, uint64_t syndrome, bool scalable) {
  char line[400];
  snprintf(
      line, sizeof(line),
      "Machine check on processor %u, bank %u%s%s%s: %s%s%s%sstatus %016llx (error code %04llx, "
      "extended %02llx), address %016llx, misc %016llx%s",
      processor, bank, scalable ? " (" : "", scalable ? unitOf(ipid) : "", scalable ? ")" : "",
      kind, (status & kStatusUncorrected) ? "uncorrected, " : "",
      (status & kStatusContextCorrupt) ? "context corrupt, " : "",
      (status & kStatusOverflow) ? "overflowed, " : "", static_cast<unsigned long long>(status),
      static_cast<unsigned long long>(status & 0xffff),
      static_cast<unsigned long long>((status >> 16) & 0x3f),
      static_cast<unsigned long long>(address), static_cast<unsigned long long>(misc),
      scalable ? "" : ".\n");
  if (scalable) {
    auto used = __builtin_strlen(line);
    snprintf(line + used, sizeof(line) - used, ", IPID %016llx, syndrome %016llx.\n",
             static_cast<unsigned long long>(ipid), static_cast<unsigned long long>(syndrome));
  }
  printf("%s", line);
}
} // namespace

void reportMachineChecks() {
  auto features = cpuid(1).edx;
  if ((features & (kLeaf1Mce | kLeaf1Mca)) != (kLeaf1Mce | kLeaf1Mca)) {
    return;
  }

  auto scalable =
      (cpuid(0x80000000).eax >= 0x80000007) && (cpuid(0x80000007).ebx & kLeaf80000007Smca);
  auto banks = static_cast<unsigned>(readMsr(kMcgCap) & 0xff);
  auto processor = currentPcb()->number;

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
        report(processor, bank, (status & kStatusDeferred) ? "deferred, " : "", status,
               readMsr(kSmcaAddress + at), readMsr(kSmcaMisc + at), ipid, syndrome, true);
        writeMsr(kSmcaStatus + at, 0);
      }
      if (deferred & kStatusValid) {
        report(processor, bank, "deferred record, ", deferred, readMsr(kSmcaDeferredAddress + at),
               0, ipid, syndrome, true);
        writeMsr(kSmcaDeferredStatus + at, 0);
      }
      continue;
    }

    auto at = bank * kBankStride;
    auto status = readMsr(kBankStatus + at);
    if (!(status & kStatusValid)) {
      continue;
    }
    report(processor, bank, "", status, readMsr(kBankAddress + at), readMsr(kBankMisc + at), 0, 0,
           false);
    writeMsr(kBankStatus + at, 0);
  }
}
} // namespace desktop::kernel
