/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Crash records
 *   Desktop Crash Reporter
 **********************************************************/
#pragma once
#include <base/system/exception.h>
#include <base/system/thread.h>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// What the crash reporter keeps of a crash: what it captured from the stopped process, and what it
// worked out from that. See services/crashreporter.md.
namespace desktop::crashreporter {

// A loaded object: a reservation the Loader labelled with the object's name and load bias.
struct Module {
  // The label, a soname or the name the object was opened by.
  std::string name;

  // Where the file is, as lldb-server names it: the program's from the Loader, a soname's in
  // /Desktop/Libraries, and any other name as it is.
  std::string path;
  uint64_t start = 0;
  uint64_t size = 0;
  uint64_t base = 0;
  std::vector<uint8_t> buildId;
};

// One frame of a thread's stack. `module` is empty for an address in no object, and `function` for
// one the object's symbols do not name.
struct Frame {
  uint64_t pc = 0;
  std::string module;
  uint64_t offset = 0;
  std::string function;
  uint64_t functionOffset = 0;
};

struct Thread {
  uint64_t id = 0;
  std::string name;

  // Whether its registers could be read: a thread still on its way to stopping cannot be.
  bool stopped = false;
  ThreadGeneralState general{};
  ThreadVectorState vector{};
  bool hasVector = false;
  std::vector<Frame> frames;
};

// A range of the process's memory, as it was: each thread's stack from its stack pointer up.
struct Memory {
  uint64_t address = 0;
  std::vector<uint8_t> bytes;
};

// What the guarded heap knows of a fault in it (library/guarded-allocation.md): what the access
// was, and where the memory was allocated and, if it has been, freed.
struct GuardedFault {
  std::string error;
  uint64_t address = 0;
  uint64_t size = 0;
  uint64_t allocatingThread = 0;
  std::vector<Frame> allocated;
  bool freed = false;
  uint64_t freeingThread = 0;
  std::vector<Frame> freedAt;
};

struct Crash {
  // Numbered from 1 by the service as crashes arrive.
  uint64_t identifier = 0;

  std::string program;
  std::string path;
  uint64_t session = 0;
  bool service = false;

  // Launched by a running process of the same application, which answers for its ending; see
  // CrashReporter.crashed.
  bool helper = false;

  // When it was received, in seconds since 1970 UTC.
  int64_t time = 0;
  ExceptionReport report{};

  std::vector<Thread> threads;
  std::vector<Module> modules;
  std::vector<Memory> memory;

  // Set for a fault in the guarded heap.
  std::optional<GuardedFault> guarded;

  // Where the text report and the minidump were written, empty for one that was not.
  std::string text;
  std::string dump;
};

// The stack pointer, frame pointer and program counter of a thread's general state.
uint64_t programCounter(const ThreadGeneralState &state);
uint64_t stackPointer(const ThreadGeneralState &state);
uint64_t framePointer(const ThreadGeneralState &state);

// The module holding `address`, or null.
const Module *moduleAt(const std::vector<Module> &modules, uint64_t address);

// What happened, as a sentence's middle: "a page fault writing 0x0, where nothing is mapped".
std::string describe(const ExceptionReport &report);

// The same for a crash, which says what the guarded heap saw if it saw it: "a use after free of a
// 64 byte allocation at 0x12000, a page fault writing 0x12000".
std::string whatHappened(const Crash &crash);

// The signal a POSIX system raises for the exception, as a minidump of a Linux process records it.
uint32_t signalOf(const ExceptionReport &report);

// One frame as the log and the text report write it: its number, the program counter, where it is
// and the function, as `#1 0x10001a2f0 in Shell+0xa2f0 main+0x40`.
std::string describe(const Frame &frame, size_t number);

// The lines the log and the text report give a crash: what happened, then each thread and its
// frames, at most `framesOfRaiser` for the thread that raised the exception and `framesOfOthers`
// for the rest.
std::vector<std::string> describe(const Crash &crash, size_t framesOfRaiser, size_t framesOfOthers);

// A file name for the crash's text report and minidump, without the extension, named for when it
// happened, the program and the process: `2026-11-02-101500-Shell-42`.
std::string fileStem(const Crash &crash);

// Whether the crash whose files fileStem named `stem` happened before the one it named `other`: by
// the second in their names, then by process ID, which the kernel gives out in increasing order
// within a boot. A suite of tests crashes many children in one second, and as text a process 10079
// would sort before a process 9862 started just before it.
bool happenedBefore(const std::string &stem, const std::string &other);
} // namespace desktop::crashreporter
