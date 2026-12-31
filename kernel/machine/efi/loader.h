/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot loader (internal)
 *   Desktop Boot Loader
 **********************************************************/
#pragma once
#include "efi.h"
#include <desktop/boot_source.h>
#include <desktop/command_line.h>
#include <desktop/framebuffer.h>
#include <desktop/ram_disk.h>
#include <stdint.h>

// What the loader's parts share: loader.cpp, which is the same on every machine, medium.cpp, where
// its files come from, and the machine's own part, pc.cpp or arm64.cpp, which places the kernel and
// tells it about the machine in the way that machine's kernel reads. See kernel/boot.md.
namespace desktop::efi {

constexpr uint64_t kPageSize = 0x1000;

constexpr uint64_t pagesFor(uint64_t bytes) { return (bytes + kPageSize - 1) / kPageSize; }

extern SystemTable *System;
extern BootServices *Boot;
extern bool BootServicesLive;

// Writes a line to the machine's debug port, where it has one. Works without boot services.
void debug(const char *text);
void debugHex(const char *label, uint64_t value);

// Adds to the loader's log, kept until writeBootLog() saves it beside the loader. A machine with no
// debug port says what it did there alone.
void record(const char *text);
void recordHex(const char *label, uint64_t value);
void recordNumber(uint64_t value);
const char *bootLog(uint64_t &size);

// Reports the failure wherever it can still be seen, and halts. Nothing the loader stops for is
// recoverable.
[[noreturn]] void fail(const char16_t *message, const char *debugMessage);

// Boot services memory. Never null.
void *allocateFor(uint64_t size);

// A RAM disk's file, read whole.
struct RamDiskFile {
  void *contents = nullptr;

  // The bytes the file has of the disk, and the whole disk, whose end is zeros.
  uint64_t imageBytes = 0;
  uint64_t diskBytes = 0;
};

// What the loader found, for the machine's part to tell the kernel.
struct Handoff {
  // The firmware's active scanout, retained after boot services. Zero base means absent.
  uint64_t framebufferBase = 0;
  uint64_t framebufferSize = 0;
  FramebufferLayout framebuffer{};

  // Where this loader was read from.
  SystemBootSource source{};

  // NUL-terminated; empty if the medium has no command line.
  char commandLine[kCommandLineCapacity]{};

  // The seed is zeros unless the status is success.
  Status randomSeedStatus = kNotFound;
  uint8_t randomSeed[32]{};
};

// The firmware's memory map, as it was when boot services ended.
struct MemoryMap {
  const uint8_t *descriptors = nullptr;
  uint64_t size = 0;
  uint64_t descriptorSize = 0;
};

// Calls `visit` with the start and end of each descriptor of a type `wanted` accepts, in ascending
// order, which UEFI does not guarantee. Selecting the next smallest start costs one pass over the
// map per descriptor and needs no memory, which cannot be allocated once boot services have ended.
template <class Wanted, class Visit>
void ascending(const MemoryMap &map, Wanted wanted, Visit visit) {
  uint64_t previous = 0;
  bool first = true;
  for (;;) {
    const MemoryDescriptor *next = nullptr;
    for (uint64_t at = 0; at < map.size; at += map.descriptorSize) {
      const auto *descriptor = reinterpret_cast<const MemoryDescriptor *>(map.descriptors + at);
      if (!wanted(descriptor->type) || !descriptor->pageCount) {
        continue;
      }

      if (!first && (descriptor->physicalStart <= previous)) {
        continue;
      }

      if (!next || (descriptor->physicalStart < next->physicalStart)) {
        next = descriptor;
      }
    }

    if (!next) {
      return;
    }

    previous = next->physicalStart;
    first = false;
    visit(next->physicalStart, next->physicalStart + next->pageCount * kPageSize);
  }
}

// Memory the kernel may use. Excludes everything the firmware still owns after boot services:
// runtime services, the ACPI tables ACPICA will read, and anything that is not RAM. Memory the
// loader allocated is included.
bool usable(MemoryType type);

// Usable memory as runs, ascending and with neighbors joined.
//
// A map with more runs than there is room for loses the smallest: booting with less memory is
// better than refusing to boot over a fragmented one. Compacting keeps the order joining depends
// on.
template <class Run> class Runs {
public:
  Runs(Run *runs, uint32_t capacity) : runs_(runs), capacity_(capacity) {}

  void append(uint64_t start, uint64_t end) {
    if (start >= end) {
      return;
    }

    if (count_) {
      auto &last = runs_[count_ - 1];
      if (last.start + last.size == start) {
        last.size += end - start;
        return;
      }
    }

    if (count_ == capacity_) {
      uint32_t smallest = 0;
      for (uint32_t i = 1; i < count_; ++i) {
        if (runs_[i].size < runs_[smallest].size) {
          smallest = i;
        }
      }

      ++dropped_;
      if (runs_[smallest].size >= end - start) {
        droppedBytes_ += end - start;
        return;
      }

      droppedBytes_ += runs_[smallest].size;
      for (uint32_t i = smallest; i + 1 < count_; ++i) {
        runs_[i] = runs_[i + 1];
      }
      --count_;
    }

    runs_[count_++] = Run{start, end - start};
  }

  uint32_t count() const { return count_; }
  uint64_t dropped() const { return dropped_; }
  uint64_t droppedBytes() const { return droppedBytes_; }

private:
  Run *runs_;
  uint32_t capacity_;
  uint32_t count_ = 0;
  uint64_t dropped_ = 0;
  uint64_t droppedBytes_ = 0;
};

// The rest is the machine's part.

// The loader's own file, which the firmware starts, and the loader of a build kept to fall back to.
extern const char16_t *const kLoaderName;

// Writes to the machine's debug port, if it has one the loader can know of.
void machineDebugPut(char c);
[[noreturn]] void machineHalt();

void copyBytes(void *to, const void *from, uint64_t size);
void fillZero(void *to, uint64_t size);

// These are called once each, in this order. The first takes the memory that has to be where it is,
// before the loader allocates anything else.
void machinePrepare();

// Places the kernel, given its file, which the caller frees.
void machineLoadKernel(const uint8_t *image, uint64_t size);

// Take a file's contents, from allocateFor(), to place them. The second is called for each disk.
void machinePlaceArchive(void *contents, uint64_t size);
void machinePlaceRamDisk(const RamDiskFile &disk);

// Describes the machine to the kernel. The last to have boot services, and to add to the log.
void machineDescribe(const Handoff &handoff);

// Enters the kernel, telling it what memory it may use. There is no console any more, so fail()
// reaches the debug port alone, and everything here must be survivable.
[[noreturn]] void machineEnter(const Handoff &handoff, const MemoryMap &map);
} // namespace desktop::efi
