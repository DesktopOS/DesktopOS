/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Calling the firmware's runtime services
 *   Desktop Kernel Core Component
 **********************************************************/
#include "runtime_services.h"

#include <atomic>
#include <cstdio>
#include <kernel/address_space.h>
#include <kernel/debug.h>
#include <kernel/kernel.h>
#include <kernel/pageset.h>
#include <kernel/process.h>
#include <kernel/processor.h>
#include <kernel/user_tables.h>
#include <optional>

// The kernel never calls SetVirtualAddressMap, so the runtime services run in physical mode, and
// reach their code, data and devices at addresses equal to the physical ones. Boot builds an
// address space whose user half maps the low 4 GB that way, with 4 KB pages over the first 2 MB,
// whose fixed-range MTRRs give its parts different memory types, and 2 MB pages above, and beyond
// 4 GB with 1 GB pages where the processor has them. Every entry selects PAT entry 0, write-back,
// so the memory types are the firmware's MTRRs', as they were when the firmware ran. The kernel's
// half is every address space's, so interrupts are taken during a call as at any other time.
namespace desktop::kernel::runtimeservices {
namespace {

// "RUNTSERV", the runtime services table's signature.
constexpr uint64_t kRuntimeSignature = 0x56524553544e5552;

constexpr uint64_t kPresent = 1;
constexpr uint64_t kWritable = 2;
constexpr uint64_t kLarge = 0x80;
constexpr uint64_t kFourGigabytes = uint64_t{1} << 32;

// The tables below the top level, in one block: the 1 GB level, four 2 MB levels for the low 4 GB,
// and the 4 KB level for its first 2 MB.
constexpr size_t kTablePages = 6;
constexpr size_t kGigabytes = 0;
constexpr size_t kLowDirectories = 1;
constexpr size_t kFirstTable = 5;

physaddr_t Runtime;
PagesetRef TablePages;
std::optional<UserTables> Tables;

// Set while a processor is in the firmware.
std::atomic<bool> Calling;

bool hasGigabytePages() {
  uint32_t eax = 0x80000000, ebx, ecx = 0, edx;
  asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
  if (eax < 0x80000001) {
    return false;
  }

  eax = 0x80000001;
  ecx = 0;
  asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
  return (edx & (1u << 26)) != 0;
}

uint64_t *table(size_t index) {
  return static_cast<uint64_t *>(
      physicalAddressToVirtual(TablePages->address() + index * kPageSize));
}

// What an EFI_STATUS has set when it is an error, and the one for a service the firmware lacks.
constexpr uint64_t kError = uint64_t{1} << 63;
constexpr uint64_t kUnsupported = kError | 3;

// The firmware's table, while its tables are loaded. Null if it is not one, which the loader's
// check of it makes unlikely.
const Services *services() {
  auto *table = reinterpret_cast<const Services *>(Runtime);
  return (table->signature == kRuntimeSignature) ? table : nullptr;
}

SystemCallError errorFor(uint64_t status) {
  switch (status) {
  case 0:
    return SystemCallError::kSuccess;
  case kError | 2:
    return SystemCallError::kInvalid;
  case kUnsupported:
    return SystemCallError::kNoCall;
  case kError | 5:
    return SystemCallError::kBufferTooSmall;
  case kError | 8:  // Write protected.
  case kError | 26: // A security violation.
    return SystemCallError::kAccessDenied;
  case kError | 9:
    return SystemCallError::kNoMemory;
  case kError | 14:
    return SystemCallError::kNotFound;
  default:
    printf("Runtime services: the firmware returned %#llx.\n",
           static_cast<unsigned long long>(status));
    return SystemCallError::kUnexpected;
  }
}

// Calls `function` with the firmware's table, at dispatch level so that this processor keeps the
// firmware's address space until it returns.
template <typename Function> SystemCallError call(const Function &function) {
  if (!Runtime) {
    return SystemCallError::kNoCall;
  }

  if (Calling.exchange(true)) {
    return SystemCallError::kBusy;
  }

  uint64_t status = kUnsupported;
  {
    InterruptProtection::Region region(Irql::kDispatch);
    switchAddressSpace(*Tables);
    if (auto *firmware = services()) {
      status = function(*firmware);
    }
    switchAddressSpace(currentProcess()->addressSpace().tables());
  }

  Calling = false;
  return errorFor(status);
}
} // namespace

void prepare(physaddr_t runtime) {
  if (!runtime) {
    return;
  }

  auto gigabytes = hasGigabytePages();
  if ((runtime >= kFourGigabytes) && !gigabytes) {
    printf("Runtime services: above 4 GB, which this processor cannot map with large pages, so the "
           "firmware is not called.\n");
    return;
  }

  try {
    TablePages = Pageset::createContiguous(kTablePages * kPageSize, kNoAddressLimit);
  } catch (...) {
    printf("Runtime services: no memory for their tables, so the firmware is not called.\n");
    return;
  }

  for (size_t index = 0; index < kTablePages; ++index) {
    auto *entries = table(index);
    for (size_t entry = 0; entry < 512; ++entry) {
      entries[entry] = 0;
    }
  }

  auto at = TablePages->address();
  auto *upper = table(kGigabytes);
  for (uint64_t gigabyte = 0; gigabyte < 512; ++gigabyte) {
    if (gigabyte < 4) {
      auto directory = kLowDirectories + gigabyte;
      upper[gigabyte] = (at + directory * kPageSize) | kPresent | kWritable;
      auto *entries = table(directory);
      for (uint64_t twoMegabytes = 0; twoMegabytes < 512; ++twoMegabytes) {
        entries[twoMegabytes] =
            ((gigabyte << 30) | (twoMegabytes << 21)) | kPresent | kWritable | kLarge;
      }
    } else if (gigabytes) {
      upper[gigabyte] = (gigabyte << 30) | kPresent | kWritable | kLarge;
    }
  }

  auto *first = table(kFirstTable);
  for (uint64_t page = 0; page < 512; ++page) {
    first[page] = (page << 12) | kPresent | kWritable;
  }
  table(kLowDirectories)[0] = (at + kFirstTable * kPageSize) | kPresent | kWritable;

  auto root = createUserAddressSpace();
  static_cast<uint64_t *>(physicalAddressToVirtual(root))[0] =
      (at + kGigabytes * kPageSize) | kPresent | kWritable;
  Tables.emplace(root, false);

  Runtime = runtime;
  DbgPrintf("Runtime services: at %#llx, mapped through %s",
            static_cast<unsigned long long>(runtime), gigabytes ? "512 GB" : "4 GB");
}

SystemCallError getVariable(const char16_t *name, const Guid &vendor, void *data, size_t &size) {
  uint64_t length = size;
  auto result = call([&](const Services &firmware) {
    return firmware.getVariable(name, &vendor, nullptr, &length, data);
  });
  size = length;
  return result;
}

SystemCallError setVariable(const char16_t *name, const Guid &vendor, const void *data,
                            size_t size) {
  return call([&](const Services &firmware) {
    return firmware.setVariable(name, &vendor, kNonVolatile, size, data);
  });
}

const Services *loadForPanic() {
  if (!Runtime || Calling) {
    return nullptr;
  }

  switchPageTables(Tables->root);
  return services();
}
} // namespace desktop::kernel::runtimeservices
