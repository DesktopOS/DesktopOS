/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Minidumps
 *   Desktop Crash Reporter
 **********************************************************/
#include "minidump.h"
#include <algorithm>
#include <cstring>
#include <string>

// The structures are written field by field at their offsets rather than declared, since they are
// packed to four bytes where C++ would pad, and the layouts are the format's, not the system's.
// llvm/BinaryFormat/Minidump.h and lldb's RegisterContextMinidump_*.h, in external/llvm-project,
// are the references they were checked against.
namespace desktop::crashreporter {
namespace {

constexpr uint32_t kSignature = 0x504d444d; // "MDMP"
constexpr uint32_t kVersion = 0xa793;

constexpr uint32_t kThreadListStream = 3;
constexpr uint32_t kModuleListStream = 4;
constexpr uint32_t kMemoryListStream = 5;
constexpr uint32_t kExceptionStream = 6;
constexpr uint32_t kSystemInfoStream = 7;
constexpr uint32_t kMiscInfoStream = 15;

// Breakpad's generic Unix, which lldb reads as an operating system it does not know.
constexpr uint32_t kPlatformUnix = 0x8000;

// A module's CodeView record holding an ELF build ID, as Breakpad writes it: "BpEL" and the bytes.
constexpr uint32_t kBuildIdSignature = 0x4270454c;

// MINIDUMP_MISC_INFO's first form, with the process ID.
constexpr uint32_t kMiscInfoSize = 24;
constexpr uint32_t kMiscProcessId = 1;

#if defined(__x86_64__)
constexpr uint16_t kProcessor = 9; // AMD64

// Windows' CONTEXT for x86-64, with the control, integer and floating point parts.
constexpr size_t kContextSize = 0x4d0;
constexpr uint32_t kContextFlags = 0x00100000 | 0x1 | 0x2 | 0x8;
#elif defined(__aarch64__)
constexpr uint16_t kProcessor = 0x8003; // Breakpad's ARM64, with the context lldb reads

// Breakpad's first ARM64 context: flags, x0-x30 and sp, pc, cpsr, fpsr, fpcr and v0-v31, packed.
constexpr size_t kContextSize = 8 + 33 * 8 + 3 * 4 + 32 * 16;
constexpr uint64_t kContextFlags = 0x80000000 | 0x2 | 0x4;
#endif

class Writer {
public:
  // Where the next byte goes, after padding to `align`.
  uint32_t align(size_t align) {
    bytes_.resize((bytes_.size() + align - 1) / align * align);
    return static_cast<uint32_t>(bytes_.size());
  }

  uint32_t append(const void *data, size_t size, size_t alignment = 4) {
    auto at = align(alignment);
    const auto *from = static_cast<const uint8_t *>(data);
    bytes_.insert(bytes_.end(), from, from + size);
    return at;
  }

  uint32_t reserve(size_t size, size_t alignment = 4) {
    auto at = align(alignment);
    bytes_.resize(bytes_.size() + size);
    return at;
  }

  template <typename T> void put(uint32_t at, T value) {
    memcpy(bytes_.data() + at, &value, sizeof(value));
  }

  void put(uint32_t at, const void *data, size_t size) { memcpy(bytes_.data() + at, data, size); }

  // A MINIDUMP_STRING: its length in bytes and then UTF-16, with a terminating zero the length
  // leaves out. Names are ASCII in practice; anything else is written as it is byte by byte.
  uint32_t string(const std::string &text) {
    auto at = reserve(4 + 2 * (text.size() + 1));
    put<uint32_t>(at, static_cast<uint32_t>(2 * text.size()));
    for (size_t index = 0; index < text.size(); ++index) {
      put<uint16_t>(static_cast<uint32_t>(at + 4 + 2 * index), static_cast<uint8_t>(text[index]));
    }
    return at;
  }

  uint32_t size() const { return static_cast<uint32_t>(bytes_.size()); }
  std::vector<uint8_t> take() { return std::move(bytes_); }

private:
  std::vector<uint8_t> bytes_;
};

struct Location {
  uint32_t size = 0;
  uint32_t at = 0;
};

// The thread's registers in the context layout of the minidump's processor.
Location context(Writer &out, const Thread &thread) {
  auto at = out.reserve(kContextSize, 16);
  const auto &state = thread.general;
#if defined(__x86_64__)
  out.put<uint32_t>(at + 0x30, kContextFlags);
  out.put<uint32_t>(at + 0x44, static_cast<uint32_t>(state.rflags));
  const uint64_t integers[] = {state.rax, state.rcx, state.rdx, state.rbx, state.rsp, state.rbp,
                               state.rsi, state.rdi, state.r8,  state.r9,  state.r10, state.r11,
                               state.r12, state.r13, state.r14, state.r15, state.rip};
  out.put(at + 0x78, integers, sizeof(integers));

  // The floating point part is FXSAVE's layout, which ThreadVectorState begins with.
  if (thread.hasVector) {
    out.put<uint32_t>(at + 0x34, thread.vector.mxcsr);
    out.put(at + 0x100, &thread.vector, offsetof(ThreadVectorState, ymmHigh));
  }
#elif defined(__aarch64__)
  out.put<uint64_t>(at, kContextFlags);
  out.put(at + 8, state.x, sizeof(state.x));
  out.put<uint64_t>(at + 8 + 31 * 8, state.sp);
  out.put<uint64_t>(at + 8 + 32 * 8, state.pc);
  out.put<uint32_t>(at + 8 + 33 * 8, static_cast<uint32_t>(state.pstate));
  if (thread.hasVector) {
    out.put<uint32_t>(at + 8 + 33 * 8 + 4, thread.vector.fpsr);
    out.put<uint32_t>(at + 8 + 33 * 8 + 8, thread.vector.fpcr);
    out.put(at + 8 + 33 * 8 + 12, thread.vector.q, sizeof(thread.vector.q));
  }
#endif
  return {static_cast<uint32_t>(kContextSize), at};
}

// The captured range holding `address`, or null.
const Memory *rangeAt(const Crash &crash, uint64_t address) {
  for (const auto &range : crash.memory) {
    if ((address >= range.address) && (address - range.address < range.bytes.size())) {
      return &range;
    }
  }
  return nullptr;
}
} // namespace

std::vector<uint8_t> minidump(const Crash &crash) {
  Writer out;

  // The header and the directory first, filled in last.
  constexpr uint32_t kStreams = 6;
  auto header = out.reserve(32);
  auto directory = out.reserve(12 * kStreams);
  uint32_t streams = 0;
  auto stream = [&](uint32_t type, uint32_t at, uint32_t size) {
    auto entry = directory + 12 * streams++;
    out.put<uint32_t>(entry, type);
    out.put<uint32_t>(entry + 4, size);
    out.put<uint32_t>(entry + 8, at);
  };

  // The memory first, so each thread's stack descriptor can point into it.
  std::vector<Location> memory;
  for (const auto &range : crash.memory) {
    memory.push_back({static_cast<uint32_t>(range.bytes.size()),
                      out.append(range.bytes.data(), range.bytes.size(), 16)});
  }
  auto memoryList = out.reserve(4 + 16 * crash.memory.size());
  out.put<uint32_t>(memoryList, static_cast<uint32_t>(crash.memory.size()));
  for (size_t index = 0; index < crash.memory.size(); ++index) {
    auto entry = static_cast<uint32_t>(memoryList + 4 + 16 * index);
    out.put<uint64_t>(entry, crash.memory[index].address);
    out.put<uint32_t>(entry + 8, memory[index].size);
    out.put<uint32_t>(entry + 12, memory[index].at);
  }
  stream(kMemoryListStream, memoryList, out.size() - memoryList);

  // Only stopped threads, since a running one's registers could not be read.
  std::vector<const Thread *> stopped;
  for (const auto &thread : crash.threads) {
    if (thread.stopped) {
      stopped.push_back(&thread);
    }
  }
  std::vector<Location> contexts;
  Location raiser;
  for (const auto *thread : stopped) {
    contexts.push_back(context(out, *thread));
    if (thread->id == crash.report.threadId) {
      raiser = contexts.back();
    }
  }
  auto threadList = out.reserve(4 + 48 * stopped.size());
  out.put<uint32_t>(threadList, static_cast<uint32_t>(stopped.size()));
  for (size_t index = 0; index < stopped.size(); ++index) {
    const auto &thread = *stopped[index];
    auto entry = static_cast<uint32_t>(threadList + 4 + 48 * index);
    out.put<uint32_t>(entry, static_cast<uint32_t>(thread.id));
    out.put<uint32_t>(entry + 4, 1);
    out.put<uint64_t>(entry + 16, thread.general.threadPointer);

    auto sp = stackPointer(thread.general);
    if (const auto *stack = rangeAt(crash, sp)) {
      auto which = static_cast<size_t>(stack - crash.memory.data());
      out.put<uint64_t>(entry + 24, stack->address);
      out.put<uint32_t>(entry + 32, memory[which].size);
      out.put<uint32_t>(entry + 36, memory[which].at);
    }
    out.put<uint32_t>(entry + 40, contexts[index].size);
    out.put<uint32_t>(entry + 44, contexts[index].at);
  }
  stream(kThreadListStream, threadList, out.size() - threadList);

  // Each object by its path, which a debugger finds its file by, and its build ID, which says
  // whether the file it found is the one that ran.
  std::vector<uint32_t> names;
  std::vector<Location> records;
  for (const auto &module : crash.modules) {
    names.push_back(out.string(module.path.empty() ? module.name : module.path));
    Location record;
    if (!module.buildId.empty()) {
      record.at = out.reserve(4 + module.buildId.size());
      record.size = static_cast<uint32_t>(4 + module.buildId.size());
      out.put<uint32_t>(record.at, kBuildIdSignature);
      out.put(record.at + 4, module.buildId.data(), module.buildId.size());
    }
    records.push_back(record);
  }
  auto moduleList = out.reserve(4 + 108 * crash.modules.size());
  out.put<uint32_t>(moduleList, static_cast<uint32_t>(crash.modules.size()));
  for (size_t index = 0; index < crash.modules.size(); ++index) {
    const auto &module = crash.modules[index];
    auto entry = static_cast<uint32_t>(moduleList + 4 + 108 * index);
    out.put<uint64_t>(entry, module.start);
    out.put<uint32_t>(entry + 8,
                      static_cast<uint32_t>(std::min<uint64_t>(module.size, UINT32_MAX)));
    out.put<uint32_t>(entry + 20, names[index]);
    out.put<uint32_t>(entry + 76, records[index].size);
    out.put<uint32_t>(entry + 80, records[index].at);
  }
  stream(kModuleListStream, moduleList, out.size() - moduleList);

  // The exception: the signal a POSIX system raises for it, where it was, and the report's own
  // fields after, for a reader that knows them.
  auto exception = out.reserve(168);
  out.put<uint32_t>(exception, static_cast<uint32_t>(crash.report.threadId));
  out.put<uint32_t>(exception + 8, signalOf(crash.report));
  auto faulted = (crash.report.type == ExceptionType::kPageFault) ||
                 ((crash.report.type == ExceptionType::kAlignment) && crash.report.address);
  out.put<uint64_t>(exception + 24, faulted ? crash.report.address : crash.report.pc);
  const uint64_t parameters[] = {
      static_cast<uint64_t>(crash.report.type),
      static_cast<uint64_t>(crash.report.access),
      crash.report.pc,
      crash.report.address,
      crash.report.syndrome,
      static_cast<uint64_t>(static_cast<int64_t>(crash.report.pagerError)),
      crash.report.code,
      crash.report.data[0],
      crash.report.data[1],
      crash.report.flags};
  out.put<uint32_t>(exception + 32, sizeof(parameters) / sizeof(parameters[0]));
  out.put(exception + 40, parameters, sizeof(parameters));
  out.put<uint32_t>(exception + 160, raiser.size);
  out.put<uint32_t>(exception + 164, raiser.at);
  stream(kExceptionStream, exception, 168);

  auto version = out.string("DesktopOS");
  auto system = out.reserve(56);
  out.put<uint16_t>(system, kProcessor);
  out.put<uint32_t>(system + 20, kPlatformUnix);
  out.put<uint32_t>(system + 24, version);
  stream(kSystemInfoStream, system, 56);

  auto misc = out.reserve(kMiscInfoSize);
  out.put<uint32_t>(misc, kMiscInfoSize);
  out.put<uint32_t>(misc + 4, kMiscProcessId);
  out.put<uint32_t>(misc + 8, static_cast<uint32_t>(crash.report.processId));
  out.put<uint32_t>(misc + 12, static_cast<uint32_t>(crash.time));
  stream(kMiscInfoStream, misc, kMiscInfoSize);

  out.put<uint32_t>(header, kSignature);
  out.put<uint32_t>(header + 4, kVersion);
  out.put<uint32_t>(header + 8, streams);
  out.put<uint32_t>(header + 12, directory);
  out.put<uint32_t>(header + 20, static_cast<uint32_t>(crash.time));
  return out.take();
}
} // namespace desktop::crashreporter
