/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Crash records
 *   Desktop Crash Reporter
 **********************************************************/
#include "record.h"
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace desktop::crashreporter {
namespace {

std::string hex(uint64_t value) {
  char text[24];
  snprintf(text, sizeof(text), "0x%" PRIx64, value);
  return text;
}

// The names of the signals a software exception is raised with, as abort() and raise() do.
const char *signalName(uint32_t signal) {
  static const char *const kNames[] = {
      nullptr,   "SIGHUP",  "SIGINT",    "SIGQUIT", "SIGILL",  "SIGTRAP", "SIGABRT",
      "SIGBUS",  "SIGFPE",  "SIGKILL",   "SIGUSR1", "SIGSEGV", "SIGUSR2", "SIGPIPE",
      "SIGALRM", "SIGTERM", "SIGSTKFLT", "SIGCHLD", "SIGCONT", "SIGSTOP", "SIGTSTP",
  };
  return (signal < sizeof(kNames) / sizeof(kNames[0])) ? kNames[signal] : nullptr;
}

// Where `address` is, as the kernel's fault reports say it: " in Shell+0x1a2f0".
std::string where(const std::vector<Module> &modules, uint64_t address) {
  const auto *module = moduleAt(modules, address);
  return module ? " in " + module->name + "+" + hex(address - module->base) : std::string();
}
} // namespace

uint64_t programCounter(const ThreadGeneralState &state) {
#if defined(__x86_64__)
  return state.rip;
#elif defined(__aarch64__)
  return state.pc;
#endif
}

uint64_t stackPointer(const ThreadGeneralState &state) {
#if defined(__x86_64__)
  return state.rsp;
#elif defined(__aarch64__)
  return state.sp;
#endif
}

uint64_t framePointer(const ThreadGeneralState &state) {
#if defined(__x86_64__)
  return state.rbp;
#elif defined(__aarch64__)
  return state.x[29];
#endif
}

const Module *moduleAt(const std::vector<Module> &modules, uint64_t address) {
  for (const auto &module : modules) {
    if ((address >= module.start) && (address - module.start < module.size)) {
      return &module;
    }
  }
  return nullptr;
}

std::string describe(const ExceptionReport &report) {
  switch (report.type) {
  case ExceptionType::kPageFault: {
    const char *access = "touching";
    switch (report.access) {
    case ExceptionAccess::kRead:
      access = "reading";
      break;
    case ExceptionAccess::kWrite:
      access = "writing";
      break;
    case ExceptionAccess::kFetch:
      access = "running code at";
      break;
    case ExceptionAccess::kNone:
      break;
    }
    auto text = std::string("a page fault ") + access + " " + hex(report.address);
    if (report.pagerError) {
      return text + ", a page its pager failed with error " + std::to_string(report.pagerError);
    }
    return text + ((report.flags & kExceptionMapped) ? ", which its mapping does not allow"
                                                     : ", where nothing is mapped");
  }
  case ExceptionType::kGeneral:
    return "a general protection fault";
  case ExceptionType::kUndefinedInstruction:
    return "an undefined instruction";
  case ExceptionType::kBreakpoint:
    return "a breakpoint";
  case ExceptionType::kSingleStep:
    return "a single step";
  case ExceptionType::kAlignment:
    return report.address ? "an alignment fault at " + hex(report.address) : "an alignment fault";
  case ExceptionType::kArithmetic:
    return "an arithmetic exception";
  case ExceptionType::kSoftware:
    if (const auto *name = signalName(report.code)) {
      return std::string("a software exception raising ") + name;
    }
    return "a software exception with code " + std::to_string(report.code);
  }
  return "an exception of type " + std::to_string(static_cast<uint32_t>(report.type));
}

uint32_t signalOf(const ExceptionReport &report) {
  if (report.type == ExceptionType::kSoftware) {
    return signalName(report.code) ? report.code : 0;
  }
  return static_cast<uint32_t>(exitSignal(exceptionExitCode(report)));
}

std::string describe(const Frame &frame, size_t number) {
  auto text = "#" + std::to_string(number) + " " + hex(frame.pc);
  if (frame.module.empty()) {
    return text + " outside any object";
  }
  text += " in " + frame.module + "+" + hex(frame.offset);
  if (!frame.function.empty()) {
    text += " " + frame.function + "+" + hex(frame.functionOffset);
  }
  return text;
}

std::string whatHappened(const Crash &crash) {
  if (!crash.guarded) {
    return describe(crash.report);
  }

  const auto &guarded = *crash.guarded;
  return "a " + guarded.error + " of a " + std::to_string(guarded.size) + " byte allocation at " +
         hex(guarded.address) + ", " + describe(crash.report);
}

std::vector<std::string> describe(const Crash &crash, size_t framesOfRaiser,
                                  size_t framesOfOthers) {
  std::vector<std::string> lines;
  lines.push_back(crash.program + " (process " + std::to_string(crash.report.processId) +
                  ") crashed with " + whatHappened(crash) + ".");

  // Where the memory came from, which is the point of having caught it.
  if (crash.guarded) {
    const auto &guarded = *crash.guarded;
    lines.push_back("  allocated by thread " + std::to_string(guarded.allocatingThread) + ":");
    for (size_t index = 0; index < guarded.allocated.size(); ++index) {
      lines.push_back("    " + describe(guarded.allocated[index], index));
    }
    if (guarded.freed) {
      lines.push_back("  freed by thread " + std::to_string(guarded.freeingThread) + ":");
      for (size_t index = 0; index < guarded.freedAt.size(); ++index) {
        lines.push_back("    " + describe(guarded.freedAt[index], index));
      }
    }
  }

  // Raised by a fault's handler: the C library passes on the fault's program counter and address
  // (faultBeingHandled in <base/signal.h>).
  if ((crash.report.type == ExceptionType::kSoftware) && crash.report.data[0]) {
    lines.push_back("It was raised by a handler for a fault at pc " + hex(crash.report.data[0]) +
                    where(crash.modules, crash.report.data[0]) + ", address " +
                    hex(crash.report.data[1]) + where(crash.modules, crash.report.data[1]) + ".");
  }

  for (const auto &thread : crash.threads) {
    auto raiser = thread.id == crash.report.threadId;
    auto heading = "  thread " + std::to_string(thread.id);
    if (!thread.name.empty()) {
      heading += " \"" + thread.name + "\"";
    }
    if (!thread.stopped) {
      lines.push_back(heading + ": still running");
      continue;
    }
    lines.push_back(heading + (raiser ? ", which raised it:" : ":"));

    auto limit = raiser ? framesOfRaiser : framesOfOthers;
    for (size_t index = 0; (index < thread.frames.size()) && (index < limit); ++index) {
      lines.push_back("    " + describe(thread.frames[index], index));
    }
    if (thread.frames.size() > limit) {
      lines.push_back("    and " + std::to_string(thread.frames.size() - limit) + " more");
    }
  }
  return lines;
}

std::string fileStem(const Crash &crash) {
  auto seconds = static_cast<time_t>(crash.time);
  struct tm parts{};
  gmtime_r(&seconds, &parts);
  char when[32];
  strftime(when, sizeof(when), "%Y-%m-%d-%H%M%S", &parts);

  // The program's own name, without its directory, and nothing a file name should not hold.
  auto name = crash.program.substr(crash.program.rfind('/') + 1);
  for (auto &character : name) {
    if ((character == ' ') || (character == '/') || (character < 0x20)) {
      character = '_';
    }
  }
  return std::string(when) + "-" + name + "-" + std::to_string(crash.report.processId);
}

bool happenedBefore(const std::string &stem, const std::string &other) {
  // The time is the first 17 characters, "2026-11-02-101500", and the process ID follows the last
  // dash. A name that is not fileStem's sorts as text after any of the same second.
  constexpr size_t kTimeLength = 17;
  if (auto order = stem.compare(0, kTimeLength, other, 0, kTimeLength)) {
    return order < 0;
  }
  auto processOf = [](const std::string &name) -> uint64_t {
    auto dash = name.rfind('-');
    if (dash == std::string::npos) {
      return UINT64_MAX;
    }
    char *end = nullptr;
    auto value = strtoull(name.c_str() + dash + 1, &end, 10);
    return ((end == name.c_str() + dash + 1) || *end) ? UINT64_MAX : value;
  };
  auto mine = processOf(stem);
  auto theirs = processOf(other);
  if (mine != theirs) {
    return mine < theirs;
  }
  return stem < other;
}
} // namespace desktop::crashreporter
