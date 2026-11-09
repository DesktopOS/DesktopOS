/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Capturing a crashed process
 *   Desktop Crash Reporter
 **********************************************************/
#include "capture.h"
#include "frames.h"
#include "gwp_asan/common.h"
#include "gwp_asan/crash_handler.h"
#include <algorithm>
#include <base/guardedheap.h>
#include <base/system/process.h>
#include <base/system/thread.h>
#include <cstring>
#include <fcntl.h>
#include <iterator>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace desktop::crashreporter {
namespace {

using SystemCallError = desktop::SystemCallError;

// How much of each stack is kept: the raising thread's deepest, and every stack's together bounded,
// which bounds the minidump. A frame walk past what is kept reads the process directly.
constexpr uint64_t kRaiserStackBytes = 256 * 1024;
constexpr uint64_t kOtherStackBytes = 64 * 1024;
constexpr uint64_t kStackBytesInAll = 8 * 1024 * 1024;

// The deepest walk, for a chain that loops or a stack that deep.
constexpr size_t kMaxFrames = 256;

// What the System V x86-64 ABI lets a function keep below its stack pointer, which a leaf
// function's locals may be in. AAPCS64 has none.
#if defined(__x86_64__)
constexpr uint64_t kRedZone = 128;
#else
constexpr uint64_t kRedZone = 0;
#endif

// The labels base::allocate and the Loader give memory that holds data rather than an object; see
// library/loader.md#locating-a-fault.
bool isData(const std::string &label) {
  return label.empty() || (label == "stack") || (label == "thread-stacks") || (label == "heap") ||
         (label == kGuardedHeapLabel);
}

// The longest prefix of [address, address + size) the process lets this read, which is all of
// it or none for a range within one page.
size_t readMemory(ProcessHandle process, uint64_t address, void *buffer, size_t size) {
  auto copied = size;
  if (base::processReadMemory(process, address, buffer, &copied) != SystemCallError::kSuccess) {
    return 0;
  }
  return copied;
}

std::vector<RegionEntry> regionsOf(ProcessHandle process) {
  std::vector<RegionEntry> regions;
  for (uintptr_t after = 0;;) {
    RegionEntry batch[kMaxRegionBatch];
    size_t count = kMaxRegionBatch;
    if (base::processRegions(process, after, batch, &count) != SystemCallError::kSuccess) {
      break;
    }
    regions.insert(regions.end(), batch, batch + count);
    if (count < kMaxRegionBatch) {
      break;
    }
    after = batch[count - 1].start + batch[count - 1].size;
  }
  return regions;
}

std::vector<ThreadListEntry> threadsOf(uint64_t processId) {
  std::vector<ThreadListEntry> threads;
  for (uint64_t after = 0;;) {
    ThreadListEntry batch[kMaxProcessListBatch];
    size_t count = kMaxProcessListBatch;
    if (base::threadList(processId, after, batch, &count) != SystemCallError::kSuccess) {
      break;
    }
    threads.insert(threads.end(), batch, batch + count);
    if (count < kMaxProcessListBatch) {
      break;
    }
    // Inclusive, so the next batch starts one past the last.
    after = batch[count - 1].id + 1;
  }
  return threads;
}

// The top of the reservation holding `address`, or `address` itself if none does.
uint64_t regionEnd(const std::vector<RegionEntry> &regions, uint64_t address) {
  for (const auto &region : regions) {
    if ((address >= region.start) && (address - region.start < region.size)) {
      return region.start + region.size;
    }
  }
  return address;
}

// A file of an object's, read with pread, as SymbolTable and buildIdOf read one.
std::optional<ByteReader> openObject(const std::string &path) {
  auto descriptor = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (descriptor < 0) {
    return std::nullopt;
  }
  auto file = std::shared_ptr<int>(new int(descriptor), [](int *opened) {
    close(*opened);
    delete opened;
  });
  return ByteReader([file](uint64_t offset, void *buffer, size_t size) {
    auto *into = static_cast<uint8_t *>(buffer);
    while (size) {
      auto got = pread(*file, into, size, static_cast<off_t>(offset));
      if (got <= 0) {
        return false;
      }
      into += got;
      offset += static_cast<uint64_t>(got);
      size -= static_cast<size_t>(got);
    }
    return true;
  });
}

bool exists(const std::string &path) {
  struct stat status{};
  return stat(path.c_str(), &status) == 0;
}

// Where a library's file is: one the Loader found by soname, in the program's bundle's Libraries
// if it has that file, and in /Desktop/Libraries otherwise; any other name is the path it was
// opened by. See library/loader.md#application-bundles.
std::string libraryPath(const Crash &crash, const std::string &label) {
  if (label.find('/') != std::string::npos) {
    return label;
  }
  auto slash = crash.path.rfind('/');
  if (slash != std::string::npos) {
    auto bundled = crash.path.substr(0, slash) + "/Libraries/" + label;
    if (exists(bundled)) {
      return bundled;
    }
  }
  return "/Desktop/Libraries/" + label;
}
} // namespace

namespace {
// What is in the guarded heap, if the fault was in it and its allocator knows what happened. See
// library/guarded-allocation.md.
void captureGuardedFault(ProcessHandle process, const std::vector<RegionEntry> &regions,
                         Crash &crash) {
  if (crash.report.type != ExceptionType::kPageFault) {
    return;
  }

  for (const auto &region : regions) {
    std::string label(region.label, strnlen(region.label, sizeof(region.label)));
    if ((label != kGuardedHeapLabel) || (crash.report.address < region.start) ||
        (crash.report.address >= region.start + region.size)) {
      continue;
    }

    GuardedHeapHeader header{};
    gwp_asan::AllocatorState state{};
    if ((readMemory(process, region.start, &header, sizeof(header)) != sizeof(header)) ||
        (header.magic != GuardedHeapHeader::kMagic) ||
        (readMemory(process, header.state, &state, sizeof(state)) != sizeof(state))) {
      return;
    }

    auto bytes = header.slots * sizeof(gwp_asan::AllocationMetadata);
    std::vector<gwp_asan::AllocationMetadata> metadata(header.slots);
    if (readMemory(process, header.metadata, metadata.data(), bytes) != bytes) {
      return;
    }

    auto address = static_cast<uintptr_t>(crash.report.address);
    if (auto internal = __gwp_asan_get_internal_crash_address(&state, address)) {
      address = internal;
    }

    auto error = __gwp_asan_diagnose_error(&state, metadata.data(), address);
    if (error == gwp_asan::Error::UNKNOWN) {
      return;
    }
    const auto *allocation = __gwp_asan_get_metadata(&state, metadata.data(), address);
    if (!allocation) {
      return;
    }

    GuardedFault guarded;
    switch (error) {
    case gwp_asan::Error::USE_AFTER_FREE:
      guarded.error = "use after free";
      break;
    case gwp_asan::Error::DOUBLE_FREE:
      guarded.error = "double free";
      break;
    case gwp_asan::Error::INVALID_FREE:
      guarded.error = "invalid free";
      break;
    case gwp_asan::Error::BUFFER_OVERFLOW:
      guarded.error = "buffer overflow";
      break;
    case gwp_asan::Error::BUFFER_UNDERFLOW:
      guarded.error = "buffer underflow";
      break;
    default:
      guarded.error = "memory error";
      break;
    }

    guarded.address = __gwp_asan_get_allocation_address(allocation);
    guarded.size = __gwp_asan_get_allocation_size(allocation);
    guarded.allocatingThread = __gwp_asan_get_allocation_thread_id(allocation);

    uintptr_t frames[gwp_asan::AllocationMetadata::kMaxTraceLengthToCollect];
    auto count = __gwp_asan_get_allocation_trace(allocation, frames, std::size(frames));
    for (size_t index = 0; index < count; ++index) {
      guarded.allocated.push_back(Frame{.pc = frames[index]});
    }

    guarded.freed = __gwp_asan_is_deallocated(allocation);
    if (guarded.freed) {
      guarded.freeingThread = __gwp_asan_get_deallocation_thread_id(allocation);
      count = __gwp_asan_get_deallocation_trace(allocation, frames, std::size(frames));
      for (size_t index = 0; index < count; ++index) {
        guarded.freedAt.push_back(Frame{.pc = frames[index]});
      }
    }

    crash.guarded = std::move(guarded);
    return;
  }
}
} // namespace

// Leaves a guarded allocation's trace starting at the code that called the allocator, which is the
// part that says anything.
void dropAllocatorFrames(std::vector<Frame> &frames) {
  constexpr const char *kAllocatorFunctions[] = {
      "gwp_asan::", "MemoryAllocator::", "malloc",   "calloc",       "realloc",         "free",
      "memalign",   "posix_memalign",    "aligned_", "operator new", "operator delete",
  };
  auto own = [&](const Frame &frame) {
    if (frame.module != "libbase.so") {
      return false;
    }
    return std::any_of(std::begin(kAllocatorFunctions), std::end(kAllocatorFunctions),
                       [&](const char *name) { return !frame.function.rfind(name, 0); });
  };

  size_t first = 0;
  while ((first < frames.size()) && own(frames[first])) {
    ++first;
  }
  frames.erase(frames.begin(), frames.begin() + static_cast<long>(first));
}

void capture(ProcessHandle process, Crash &crash) {
  auto regions = regionsOf(process);
  captureGuardedFault(process, regions, crash);

  // The objects, with the build IDs their headers give where those pages can be read.
  auto program = crash.path.substr(crash.path.rfind('/') + 1);
  for (const auto &region : regions) {
    std::string label(region.label, strnlen(region.label, sizeof(region.label)));
    if (isData(label)) {
      continue;
    }

    Module module;
    module.name = label;
    module.start = region.start;
    module.size = region.size;
    module.base = region.base;
    module.path = ((label == crash.program) || (label == program)) ? crash.path : std::string();
    module.buildId = buildIdOf([process, &module](uint64_t offset, void *buffer, size_t size) {
      return (offset < module.size) &&
             (readMemory(process, module.start + offset, buffer, size) == size);
    });
    crash.modules.push_back(std::move(module));
  }

  uint64_t kept = 0;
  for (const auto &entry : threadsOf(crash.report.processId)) {
    Thread thread;
    thread.id = entry.id;
    thread.name.assign(entry.name, strnlen(entry.name, sizeof(entry.name)));

    ThreadHandle handle;
    if (base::processThread(process, entry.id, ThreadRights::kReadState, &handle) ==
        SystemCallError::kSuccess) {
      // A thread still on its way to stopping cannot be read yet.
      thread.stopped = base::threadReadState(handle, ThreadStateKind::kGeneral, &thread.general,
                                             sizeof(thread.general)) == SystemCallError::kSuccess;
      thread.hasVector =
          thread.stopped &&
          (base::threadReadState(handle, ThreadStateKind::kVector, &thread.vector,
                                 sizeof(thread.vector)) == SystemCallError::kSuccess);
      base::handleClose(handle);
    }

    if (thread.stopped) {
      // The stack from the stack pointer up, to its reservation's end or the first page that cannot
      // be read: the guard below the next thread's stack, for one in thread-stacks.
      auto sp = stackPointer(thread.general);
      auto low = sp - kRedZone;
      auto wanted = (entry.id == crash.report.threadId) ? kRaiserStackBytes : kOtherStackBytes;
      wanted = std::min({wanted, regionEnd(regions, sp) - low, kStackBytesInAll - kept});
      if ((sp >= kRedZone) && (wanted > kRedZone)) {
        Memory stack;
        stack.address = low;
        stack.bytes.resize(static_cast<size_t>(wanted));
        stack.bytes.resize(readMemory(process, low, stack.bytes.data(), stack.bytes.size()));
        if (!stack.bytes.empty()) {
          kept += stack.bytes.size();
          crash.memory.push_back(std::move(stack));
        }
      }

      auto read = [process, &crash](uint64_t address, uint64_t &value) {
        for (const auto &range : crash.memory) {
          if ((address >= range.address) &&
              (address - range.address + sizeof(value) <= range.bytes.size())) {
            memcpy(&value, range.bytes.data() + (address - range.address), sizeof(value));
            return true;
          }
        }
        return readMemory(process, address, &value, sizeof(value)) == sizeof(value);
      };
      for (auto pc : walkFrames(programCounter(thread.general), framePointer(thread.general), sp,
                                read, kMaxFrames)) {
        thread.frames.push_back({.pc = pc});
      }
    }

    crash.threads.push_back(std::move(thread));
  }
}

void name(Crash &crash, SymbolCache &symbols) {
  for (auto &module : crash.modules) {
    if (module.path.empty()) {
      module.path = libraryPath(crash, module.name);
    }
    if (module.buildId.empty()) {
      if (auto file = openObject(module.path)) {
        module.buildId = buildIdOf(*file);
      }
    }
  }

  // A return address is the instruction after the call, which can be the next function's first, so
  // the call is looked up one byte back. A thread's first frame is the program counter, and every
  // frame of a guarded allocation's traces is a return address.
  auto nameFrames = [&](std::vector<Frame> &frames, bool firstIsPc) {
    for (size_t index = 0; index < frames.size(); ++index) {
      auto &frame = frames[index];
      const auto *module = moduleAt(crash.modules, frame.pc);
      if (!module) {
        continue;
      }
      frame.module = module->name;
      frame.offset = frame.pc - module->base;

      auto back = (index || !firstIsPc) ? 1 : 0;
      auto table = symbols.find(module->path, module->buildId, openObject);
      if (!table || (frame.offset < static_cast<uint64_t>(back))) {
        continue;
      }
      if (auto found = table->find(frame.offset - back)) {
        frame.function = demangle(found->name);
        frame.functionOffset = found->offset + back;
      }
    }
  };

  for (auto &thread : crash.threads) {
    nameFrames(thread.frames, true);
  }

  if (crash.guarded) {
    nameFrames(crash.guarded->allocated, false);
    nameFrames(crash.guarded->freedAt, false);
    dropAllocatorFrames(crash.guarded->allocated);
    dropAllocatorFrames(crash.guarded->freedAt);
  }
}
} // namespace desktop::crashreporter
