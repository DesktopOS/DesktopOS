/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Crash records
 *   Desktop Crash Reporter
 **********************************************************/
#include "frames.h"
#include "item.h"
#include "minidump.h"
#include "record.h"
#include "symbols.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <map>

// The crash reporter's walk, symbol tables, wording and minidumps on the build machine, over memory
// and objects made here. The in-system test (`crash reporter` in apps/testsuite) covers them on a
// real crash.
namespace {
using namespace desktop;
using namespace desktop::crashreporter;

int failures = 0;

void check(bool okay, const char *what) {
  if (!okay) {
    printf("check failed: %s\n", what);
    ++failures;
  }
}

// A stack of words at their addresses.
struct Stack {
  std::map<uint64_t, uint64_t> words;

  void record(uint64_t at, uint64_t caller, uint64_t returnAddress) {
    words[at] = caller;
    words[at + 8] = returnAddress;
  }

  WordReader reader() const {
    return [this](uint64_t address, uint64_t &value) {
      auto found = words.find(address);
      if (found == words.end()) {
        return false;
      }
      value = found->second;
      return true;
    };
  }
};

void checkWalk() {
  Stack stack;
  stack.record(0x7000, 0x7040, 0x1111);
  stack.record(0x7040, 0x7100, 0x2222);
  stack.record(0x7100, 0, 0x3333);
  auto frames = walkFrames(0xaaaa, 0x7000, 0x6ff0, stack.reader(), 64);
  check(frames == std::vector<uint64_t>{0xaaaa, 0x1111, 0x2222, 0x3333},
        "the walk follows the records to the chain's end");

  frames = walkFrames(0xaaaa, 0x7000, 0x6ff0, stack.reader(), 2);
  check(frames == std::vector<uint64_t>{0xaaaa, 0x1111}, "the walk stops at its limit");

  frames = walkFrames(0xaaaa, 0x7000, 0x7010, stack.reader(), 64);
  check(frames == std::vector<uint64_t>{0xaaaa}, "a record below the stack pointer is not one");

  Stack looping;
  looping.record(0x7000, 0x7040, 0x1111);
  looping.record(0x7040, 0x7000, 0x2222);
  frames = walkFrames(0xaaaa, 0x7000, 0x6ff0, looping.reader(), 64);
  check(frames == std::vector<uint64_t>{0xaaaa, 0x1111, 0x2222},
        "a record that does not climb ends the walk");

  Stack far;
  far.record(0x7000, 0x7000 + 2 * kMaxFrameBytes, 0x1111);
  far.record(0x7000 + 2 * kMaxFrameBytes, 0, 0x2222);
  frames = walkFrames(0xaaaa, 0x7000, 0x6ff0, far.reader(), 64);
  check(frames.size() == 2, "a record implausibly far above the last ends the walk");

  frames = walkFrames(0xaaaa, 0x7004, 0x6ff0, stack.reader(), 64);
  check(frames.size() == 1, "a misaligned frame pointer ends the walk");
}

// A little ELF object in memory: a header, a note segment holding a build ID, and section headers
// for a symbol table and its strings.
struct Object {
  std::vector<uint8_t> bytes;

  template <typename T> void put(size_t at, const T &value) {
    if (bytes.size() < at + sizeof(value)) {
      bytes.resize(at + sizeof(value));
    }
    memcpy(bytes.data() + at, &value, sizeof(value));
  }

  ByteReader reader() const {
    return [this](uint64_t offset, void *buffer, size_t size) {
      if ((offset > bytes.size()) || (size > bytes.size() - offset)) {
        return false;
      }
      memcpy(buffer, bytes.data() + offset, size);
      return true;
    };
  }
};

struct Symbol {
  uint32_t name;
  uint8_t info;
  uint8_t other;
  uint16_t section;
  uint64_t value;
  uint64_t size;
};

Object makeObject(bool symbols) {
  Object object;
  const uint8_t ident[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1};
  object.bytes.assign(ident, ident + 16);
  object.put<uint16_t>(16, 3);     // type: shared
  object.put<uint64_t>(32, 0x40);  // program headers
  object.put<uint64_t>(40, 0x400); // section headers
  object.put<uint16_t>(54, 56);    // program header size
  object.put<uint16_t>(56, 1);     // one program header
  object.put<uint16_t>(58, 64);    // section header size
  object.put<uint16_t>(60, 4);     // four sections

  // A note segment at 0x100: "GNU" and a four-byte build ID.
  object.put<uint32_t>(0x40, 4);     // PT_NOTE
  object.put<uint64_t>(0x48, 0x100); // offset
  object.put<uint64_t>(0x60, 24);    // file size
  object.put<uint32_t>(0x100, 4);
  object.put<uint32_t>(0x104, 4);
  object.put<uint32_t>(0x108, 3); // NT_GNU_BUILD_ID
  object.put(0x10c, std::array<char, 4>{'G', 'N', 'U', 0});
  object.put(0x110, std::array<uint8_t, 4>{0xde, 0xad, 0xbe, 0xef});

  // Strings at 0x200.
  const char strings[] = "\0first\0second\0alias\0data";
  object.put(0x200, strings);

  // Symbols at 0x300: first [0x1000, 0x1020), second at 0x1100 with no size, an alias of first
  // with no size, and data, which is not a function.
  const Symbol table[] = {
      {},
      {1, 0x12, 0, 1, 0x1000, 0x20},
      {7, 0x02, 0, 1, 0x1100, 0},
      {14, 0x02, 0, 1, 0x1000, 0},
      {20, 0x11, 0, 2, 0x2000, 8},
      {1, 0x12, 0, 0, 0x3000, 0x10},
  };
  object.put(0x300, table);

  // Section headers at 0x400: null, symbols (or dynamic symbols), strings, and the note.
  auto section = [&object](size_t index, uint32_t type, uint64_t offset, uint64_t size,
                           uint32_t link) {
    auto at = 0x400 + index * 64;
    object.put<uint32_t>(at + 4, type);
    object.put<uint64_t>(at + 24, offset);
    object.put<uint64_t>(at + 32, size);
    object.put<uint32_t>(at + 40, link);
  };
  section(0, 0, 0, 0, 0);
  section(1, symbols ? 2 : 11, 0x300, sizeof(table), 2);
  section(2, 3, 0x200, sizeof(strings), 0);
  section(3, 7, 0x100, 24, 0);
  object.bytes.resize(0x400 + 4 * 64);
  return object;
}

void checkSymbols() {
  auto object = makeObject(true);
  check(buildIdOf(object.reader()) == std::vector<uint8_t>{0xde, 0xad, 0xbe, 0xef},
        "the build ID is found through the note segment");

  auto table = SymbolTable::read(object.reader());
  check(table.complete() && (table.size() == 3), "the table holds the defined functions");
  check(table.buildId() == std::vector<uint8_t>{0xde, 0xad, 0xbe, 0xef},
        "the table has the file's build ID from its note section");

  auto found = table.find(0x1010);
  check(found && (found->name == "first") && (found->offset == 0x10),
        "an offset within a sized function names it, not its sizeless alias");
  check(!table.find(0x1020), "an offset past a function's size names nothing");
  found = table.find(0x1180);
  check(found && (found->name == "second") && (found->offset == 0x80),
        "a function without a size holds what follows it");
  check(!table.find(0xfff), "an offset before every function names nothing");

  check(!SymbolTable::read(makeObject(false).reader()).complete(),
        "dynamic symbols are used where there is no symbol table");

  Object junk;
  junk.bytes.assign(64, 0);
  check(SymbolTable::read(junk.reader()).empty() && buildIdOf(junk.reader()).empty(),
        "something that is not ELF names nothing");

  // A cache gives a file's table only for the build ID the process had loaded.
  SymbolCache cache(2);
  auto opens = 0;
  auto opener = [&](const std::string &) -> std::optional<ByteReader> {
    ++opens;
    return object.reader();
  };
  check(cache.find("/a", {0xde, 0xad, 0xbe, 0xef}, opener) != nullptr, "a matching file is read");
  check((cache.find("/a", {0xde, 0xad, 0xbe, 0xef}, opener) != nullptr) && (opens == 1),
        "a kept table is not read again");
  check(cache.find("/a", {1, 2, 3}, opener) == nullptr, "a file with another build ID is refused");

  check(demangle("_ZN7desktop13crashreporter4nameEv") == "desktop::crashreporter::name()",
        "C++ names are demangled");
  check(demangle("main") == "main", "C names are left alone");
  check(demangle("_ZN7desktop12_GLOBAL__N_14nameEv.llvm.1625773247") ==
            "desktop::(anonymous namespace)::name()",
        "ThinLTO's suffix is dropped");
}

void checkWording() {
  ExceptionReport report{};
  report.type = ExceptionType::kPageFault;
  report.access = ExceptionAccess::kWrite;
  check(describe(report) == "a page fault writing 0x0, where nothing is mapped",
        "a null write is described");
  check(signalOf(report) == 11, "a page fault is SIGSEGV");

  report.type = ExceptionType::kSoftware;
  report.code = 6;
  check(describe(report) == "a software exception raising SIGABRT", "abort() is described");
  check(signalOf(report) == 6, "a raised signal is itself");

  Frame frame{.pc = 0x10001a2f0,
              .module = "Shell",
              .offset = 0xa2f0,
              .function = "main",
              .functionOffset = 0x40};
  check(describe(frame, 1) == "#1 0x10001a2f0 in Shell+0xa2f0 main+0x40", "a frame is described");
  check(describe(Frame{.pc = 0x10}, 0) == "#0 0x10 outside any object",
        "a frame outside any object says so");

  Crash crash;
  crash.time = 1793613300;
  crash.program = "/Desktop/Apps/Shell";
  crash.report.processId = 42;
  check(fileStem(crash) == "2026-11-02-095500-Shell-42", "a crash's files are named for when");

  check(happenedBefore("2026-11-02-095500-TestSuite-9862", "2026-11-02-095500-TestSuite-10079"),
        "crashes in one second are ordered by process ID as a number");
  check(!happenedBefore("2026-11-02-095500-TestSuite-10079", "2026-11-02-095500-TestSuite-9862"),
        "a later process is not before an earlier one in the same second");
  check(happenedBefore("2026-11-02-095459-Shell-99999", "2026-11-02-095500-Shell-1"),
        "crashes in different seconds are ordered by time");
  check(happenedBefore("2026-11-02-095500-Shell-42", "2026-11-02-095500-Shell-x"),
        "a name without a process ID sorts after those with one");
}
// The streams of a minidump, by type: where each is and how long.
struct Streams {
  std::map<uint32_t, std::pair<uint32_t, uint32_t>> found;
  const std::vector<uint8_t> *bytes;

  template <typename T> T at(uint32_t offset) const {
    T value{};
    if (offset + sizeof(T) <= bytes->size()) {
      memcpy(&value, bytes->data() + offset, sizeof(T));
    }
    return value;
  }
};

Streams streamsOf(const std::vector<uint8_t> &dump) {
  Streams streams{{}, &dump};
  auto count = streams.at<uint32_t>(8);
  auto directory = streams.at<uint32_t>(12);
  for (uint32_t index = 0; index < count; ++index) {
    auto entry = directory + 12 * index;
    streams.found[streams.at<uint32_t>(entry)] = {streams.at<uint32_t>(entry + 8),
                                                  streams.at<uint32_t>(entry + 4)};
  }
  return streams;
}

void checkMinidump() {
  Crash crash;
  crash.time = 1793613300;
  crash.program = "Shell";
  crash.report.type = ExceptionType::kPageFault;
  crash.report.access = ExceptionAccess::kWrite;
  crash.report.processId = 42;
  crash.report.threadId = 43;

  Thread raiser;
  raiser.id = 43;
  raiser.stopped = true;
#if defined(__aarch64__)
  raiser.general.pc = 0x10001a2f0;
  raiser.general.sp = 0x7000;
  raiser.general.x[29] = 0x7010;
#elif defined(__x86_64__)
  raiser.general.rip = 0x10001a2f0;
  raiser.general.rsp = 0x7000;
  raiser.general.rbp = 0x7010;
#endif
  crash.threads.push_back(raiser);
  Thread running;
  running.id = 44;
  crash.threads.push_back(running);

  crash.modules.push_back({.name = "Shell",
                           .path = "/Desktop/Apps/Shell",
                           .start = 0x100010000,
                           .size = 0x20000,
                           .base = 0x100010000,
                           .buildId = {1, 2, 3, 4}});
  crash.memory.push_back({.address = 0x7000, .bytes = std::vector<uint8_t>(64, 0xab)});

  auto dump = minidump(crash);
  auto streams = streamsOf(dump);
  check(streams.at<uint32_t>(0) == 0x504d444d, "a minidump starts with its signature");
  check(streams.found.size() == 6, "a minidump has its six streams");

  auto [threads, threadsSize] = streams.found[3];
  check(streams.at<uint32_t>(threads) == 1, "only the stopped thread is listed");
  check(streams.at<uint32_t>(threads + 4) == 43, "the thread is listed by its ID");
  check(streams.at<uint64_t>(threads + 4 + 24) == 0x7000, "its stack is the memory at its sp");
  auto context = streams.at<uint32_t>(threads + 4 + 44);
#if defined(__aarch64__)
  check(streams.at<uint64_t>(context + 8 + 32 * 8) == 0x10001a2f0, "its context has its pc");
#elif defined(__x86_64__)
  check(streams.at<uint64_t>(context + 0xf8) == 0x10001a2f0, "its context has its rip");
#endif

  auto [modules, modulesSize] = streams.found[4];
  check(streams.at<uint32_t>(modules) == 1, "the module is listed");
  auto name = streams.at<uint32_t>(modules + 4 + 20);
  check(streams.at<uint32_t>(name) == 2 * strlen("/Desktop/Apps/Shell") &&
            streams.at<uint16_t>(name + 4) == '/',
        "a module is named by its path in UTF-16");
  auto record = streams.at<uint32_t>(modules + 4 + 80);
  check(streams.at<uint32_t>(modules + 4 + 76) == 8 && streams.at<uint32_t>(record) == 0x4270454c &&
            streams.at<uint32_t>(record + 4) == 0x04030201,
        "a module's build ID is in a Breakpad CodeView record");

  auto [exception, exceptionSize] = streams.found[6];
  check(streams.at<uint32_t>(exception) == 43 && streams.at<uint32_t>(exception + 8) == 11 &&
            streams.at<uint32_t>(exception + 164) == context,
        "the exception names its thread, its signal and the thread's context");

  auto [system, systemSize] = streams.found[7];
  check(streams.at<uint32_t>(system + 20) == 0x8000, "the system is a generic Unix");

  auto [misc, miscSize] = streams.found[15];
  check(streams.at<uint32_t>(misc + 8) == 42, "the process ID is in the miscellaneous stream");
}
void checkItem() {
  check(!itemState({}).shown, "without crashes the item is not on the bar");

  auto state = itemState({{1, "Files", "17:01"}, {2, "Network", "17:02"}});
  check(state.shown && state.icon.set == "Controls.icons" && state.icon.name == "warning",
        "with crashes the item shows a warning");
  check(state.tooltip == "2 programs quit unexpectedly", "the tooltip counts the crashes");
  check(state.popup == bar::Popup::Menus && state.menus.size() == 3 &&
            state.menus[0].entries.size() == 4 &&
            state.menus[0].entries[0].identifier == "crash-2" &&
            state.menus[0].entries[0].detail == "17:02" &&
            state.menus[0].entries[1].identifier == "crash-1" &&
            state.menus[0].entries[3].identifier == "dismiss-all",
        "the menu lists the crashes newest first, then Dismiss All");
  const auto *service = state.menu("crash-2");
  check(service && service->entries.size() == 4 && service->entries[0].identifier == "details-2" &&
            service->entries[1].identifier == "debug-2" && !service->entries[1].enabled &&
            service->entries[3].identifier == "dismiss-2",
        "a crash's menu offers Details and Dismiss, and Debug only while it is held");
  check(state.status.state == window::StatusState::kFailed &&
            state.status.line == "2 programs quit unexpectedly",
        "the status counts the crashes not seen");
  state = itemState({{1, "Files", "17:01", false, true}, {2, "Network", "17:02"}});
  check(state.status.line == "Network quit unexpectedly", "the status names the crash not seen");
  state = itemState({{1, "Files", "17:01", true, true}});
  check(state.status == window::Status{}, "crashes that were seen leave no status");
  check(state.menu("crash-1")->entries[1].enabled, "a held crash offers Debug");

  state = itemState({}, GpuFailure{});
  check(state.shown && state.tooltip == "The GPU is not working" && state.menus.size() == 2 &&
            state.menus[0].entries.size() == 3 && state.menus[0].entries[0].identifier == "gpu" &&
            state.menus[0].entries[2].identifier == "dismiss-all",
        "the GPU's failure shows the item without a crash");
  check(state.status.state == window::StatusState::kFailed &&
            state.status.line == "The GPU is not working",
        "the status says the GPU failed");
  const auto *gpu = state.menu("gpu");
  check(gpu && gpu->entries.size() == 3 && gpu->entries[0].identifier == kGpuDetails &&
            gpu->entries[2].identifier == kGpuDismiss,
        "the GPU's menu offers Details and Dismiss");
  state = itemState({{1, "Files", "17:01"}}, GpuFailure{});
  check(state.menus[0].entries[0].identifier == "gpu" &&
            state.menus[0].entries[1].identifier == "crash-1" &&
            state.status.line == "The GPU is not working, and Files quit unexpectedly",
        "the GPU comes before the crashes, and the status says both");
  state = itemState({{1, "Files", "17:01"}}, GpuFailure{.seen = true});
  check(state.status.line == "Files quit unexpectedly" &&
            state.tooltip == "The GPU is not working, and Files quit unexpectedly",
        "a failure that was seen leaves the status and stays in the tooltip");
  check(itemState({}, GpuFailure{.seen = true}).status == window::Status{},
        "alone, it leaves no status");

  Named named;
  check(!parse(kGpuDetails, named) && !parse(kGpuDismiss, named),
        "the GPU's entries name no crash");
  check(parse("debug-12", named) && named.action == "debug" && named.identifier == 12,
        "an entry names its action and crash");
  check(!parse("dismiss-all", named) && !parse("details-", named), "other identifiers name none");
  check(displayName("/Desktop/Apps/Files") == "Files", "a program is shown by its own name");

  Crash crash;
  crash.identifier = 3;
  crash.program = "Files";
  crash.report.type = ExceptionType::kPageFault;
  crash.report.access = ExceptionAccess::kWrite;
  crash.report.threadId = 7;
  Thread thread;
  thread.id = 7;
  thread.frames.push_back({.pc = 0x1000, .module = "Files", .offset = 0x10, .function = "open"});
  crash.threads.push_back(thread);
  crash.text = "/User/State/CrashReporter/x.txt";
  auto form = detailsForm(crash);
  check(form.identifier == "details-3" && form.title == "Files quit unexpectedly" &&
            form.submit.empty() && form.fields.size() == 4 &&
            form.fields[0].label ==
                "It crashed with a page fault writing 0x0, where nothing is mapped." &&
            form.fields[1].label == "#0 open in Files" &&
            form.fields[2].label == "Its report is in /User/State/CrashReporter:" &&
            form.fields[3].label == "x.txt",
        "Details says what happened and where, and only closes");
}
} // namespace

int main() {
  checkWalk();
  checkSymbols();
  checkWording();
  checkMinidump();
  checkItem();
  if (failures) {
    printf("%d checks failed\n", failures);
    return 1;
  }
  return 0;
}
