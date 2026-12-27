/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   ps
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <algorithm>
#include <base/niceness.h>
#include <base/process.h>
#include <base/stats.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <description/terminal.h>
#include <grp.h>
#include <pwd.h>
#include <string>
#include <time.h>
#include <unistd.h>
#include <vector>

// Lists running processes.
//
// Process IDs here are for display only: deliberately, nothing converts one into a handle, so this
// can report but not act. Ending a process is up to whatever holds a handle to it.
//
// -p and -o are POSIX's, for scripts. What each -o field reports on this system is in
// services/stats.md#ps.
namespace {

using desktop::stats::Process;

// What the -o fields are computed from besides the process.
struct Context {
  // Now, on the clock creation times are read from.
  uint64_t nowMicroseconds = 0;

  // Every process runs as the one user and group, as getuid() and getgid() report in each.
  std::string user;
  std::string group;
};

uint64_t age(const Process &process, const Context &context) {
  return (context.nowMicroseconds > process.createdMicroseconds)
             ? (context.nowMicroseconds - process.createdMicroseconds)
             : 0;
}

struct Field {
  const char *name;
  const char *header;

  // Numbers are aligned right and text left.
  bool numeric;
  std::string (*value)(const Process &process, const Context &context);
};

// POSIX's fields, with its names and headers, in its order.
constexpr Field kFields[] = {
    {"ruser", "RUSER", false, [](const Process &, const Context &with) { return with.user; }},
    {"user", "USER", false, [](const Process &, const Context &with) { return with.user; }},
    {"rgroup", "RGROUP", false, [](const Process &, const Context &with) { return with.group; }},
    {"group", "GROUP", false, [](const Process &, const Context &with) { return with.group; }},
    {"pid", "PID", true, [](const Process &of, const Context &) { return std::to_string(of.id); }},
    {"ppid", "PPID", true,
     [](const Process &of, const Context &) { return std::to_string(of.parentId); }},
    // Each process is its own group, as getpgid() reports.
    {"pgid", "PGID", true,
     [](const Process &of, const Context &) { return std::to_string(of.id); }},
    // Over the process's life, the one interval a single listing has.
    {"pcpu", "%CPU", true,
     [](const Process &of, const Context &with) {
       return desktop::stats::text::formatPosixShare(of.processorMicroseconds, age(of, with));
     }},
    // No virtual size is recorded.
    {"vsz", "VSZ", true, [](const Process &, const Context &) { return std::string("-"); }},
    {"nice", "NI", true,
     [](const Process &of, const Context &) {
       int nice = 0;
       return desktop::base::niceOfLevel(of.priority, nice) ? std::to_string(nice)
                                                            : std::string("-");
     }},
    {"etime", "ELAPSED", true,
     [](const Process &of, const Context &with) {
       return desktop::stats::text::formatPosixElapsed(age(of, with));
     }},
    {"time", "TIME", true,
     [](const Process &of, const Context &) {
       return desktop::stats::text::formatPosixTime(of.processorMicroseconds);
     }},
    // There are no sessions, and nothing records which terminal a process holds.
    {"tty", "TT", false, [](const Process &, const Context &) { return std::string("?"); }},
    {"comm", "COMMAND", false, [](const Process &of, const Context &) { return of.name; }},
    // Arguments are not recorded, so this is the name, as comm.
    {"args", "COMMAND", false, [](const Process &of, const Context &) { return of.name; }},
};

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: ps [-a] [-p pids] [-o fields]\n");
  fprintf(out, "       ps -t pid\n");
  fprintf(out, "  -a         include the kernel and exiting processes\n");
  fprintf(out, "  -p pids    list only these processes\n");
  fprintf(out,
          "  -o fields  write these fields instead of the usual columns; field=header names\n");
  fprintf(out, "             one's column, the header running to the end of the argument\n");
  fprintf(out, "  -t pid     list that process's threads instead\n");
  fprintf(out, "Lists are separated by commas or blanks. The fields are");
  for (const auto &field : kFields) {
    fprintf(out, " %s", field.name);
  }
  fprintf(out, ".\n");
  return status;
}

bool separates(char letter) { return (letter == ',') || (letter == ' ') || (letter == '\t'); }

bool parseId(const char *text, uint64_t &id) {
  char *end = nullptr;
  id = strtoull(text, &end, 10);
  if ((*text < '0') || (*text > '9') || *end) {
    fprintf(stderr, "ps: \"%s\" is not a process ID.\n", text);
    return false;
  }
  return true;
}

// Adds the IDs one -p argument lists.
bool addIds(const char *argument, std::vector<uint64_t> &into) {
  for (const char *at = argument; *at;) {
    if (separates(*at)) {
      ++at;
      continue;
    }

    auto length = strcspn(at, ", \t");
    uint64_t id = 0;
    if (!parseId(std::string(at, length).c_str(), id)) {
      return false;
    }
    into.push_back(id);
    at += length;
  }

  return true;
}

struct Column {
  const Field *field;
  std::string header;
};

// Adds the fields one -o argument names. A header given with "=" runs to the end of the argument,
// commas and blanks included, as POSIX has it, so it is always the argument's last field.
bool addColumns(const char *argument, std::vector<Column> &into) {
  for (const char *at = argument; *at;) {
    if (separates(*at)) {
      ++at;
      continue;
    }

    auto length = strcspn(at, ", \t=");
    std::string name(at, length);
    const auto *field = std::find_if(std::begin(kFields), std::end(kFields),
                                     [&](const Field &each) { return name == each.name; });
    if (field == std::end(kFields)) {
      fprintf(stderr, "ps: \"%s\" is not a field.\n", name.c_str());
      return false;
    }

    at += length;
    if (*at == '=') {
      into.push_back({field, at + 1});
      return true;
    }
    into.push_back({field, field->header});
  }

  return true;
}

// Writes the -o fields of each process, in columns as wide as their widest entry. The header line
// is left out when every header is empty, as with "-o pid=". The last column is not padded, so a
// line ends where its text does.
void writeColumns(const std::vector<Column> &columns, const std::vector<const Process *> &listed,
                  const Context &context) {
  std::vector<std::vector<std::string>> lines;
  std::vector<size_t> widths;
  std::vector<std::string> headers;
  auto headed = false;
  for (const auto &column : columns) {
    headers.push_back(column.header);
    widths.push_back(column.header.size());
    headed = headed || !column.header.empty();
  }
  if (headed) {
    lines.push_back(headers);
  }

  for (const auto *process : listed) {
    auto &line = lines.emplace_back();
    for (size_t index = 0; index < columns.size(); ++index) {
      line.push_back(columns[index].field->value(*process, context));
      widths[index] = std::max(widths[index], line.back().size());
    }
  }

  for (const auto &line : lines) {
    std::string text;
    for (size_t index = 0; index < line.size(); ++index) {
      std::string padding(widths[index] - line[index].size(), ' ');
      if (index) {
        text += ' ';
      }
      if (columns[index].field->numeric) {
        text += padding + line[index];
      } else {
        text += line[index];
        if ((index + 1) < line.size()) {
          text += padding;
        }
      }
    }
    text += '\n';
    fputs(text.c_str(), stdout);
  }
}

const char *threadStateName(desktop::stats::ThreadState state) {
  switch (state) {
  case desktop::stats::ThreadState::kStarting:
    return "starting";
  case desktop::stats::ThreadState::kReady:
    return "ready";
  case desktop::stats::ThreadState::kRunning:
    return "running";
  case desktop::stats::ThreadState::kWaiting:
    return "waiting";
  case desktop::stats::ThreadState::kEnding:
    return "ending";
  }

  return "unknown";
}

int listThreads(const char *text) {
  uint64_t id = 0;
  if (!parseId(text, id)) {
    return 1;
  }

  std::vector<desktop::stats::Thread> threads;
  if (!desktop::stats::readThreads(id, threads)) {
    fprintf(stderr, "ps: no process %llu.\n", static_cast<unsigned long long>(id));
    return 1;
  }

  printf("%8s %-9s %5s %5s %10s  %-5s  %s\n", "TID", "STATE", "PRI", "ABS", "TIME", "PAGER",
         "NAME");
  for (const auto &thread : threads) {
    printf("%8llu %-9s %5d %5u %10s  %-5s  %s\n", static_cast<unsigned long long>(thread.id),
           threadStateName(thread.state), thread.priority, thread.absolutePriority,
           desktop::stats::text::formatDuration(thread.processorMicroseconds).c_str(),
           thread.servicingPager ? "yes" : "no", thread.name.c_str());
  }

  return 0;
}

// Writes the usual columns: as a table in a Terminal that draws one, whose button types the command
// that ends the process chosen, and as text anywhere else.
void writeTable(const std::vector<const Process *> &listed, uint64_t page) {
  using namespace desktop::stats::text;

  desktop::description::Output output;
  auto &table = output.table;
  table.columns = {{.key = "name", .title = "Name"},
                   {.key = "id", .title = "ID", .alignEnd = true, .numeric = true},
                   {.key = "threads", .title = "Threads", .alignEnd = true, .numeric = true},
                   {.key = "state", .title = "State"},
                   {.key = "resident", .title = "Resident", .alignEnd = true, .numeric = true},
                   {.key = "private", .title = "Private", .alignEnd = true, .numeric = true},
                   {.key = "owned", .title = "Owned", .alignEnd = true, .numeric = true},
                   {.key = "time", .title = "Time", .alignEnd = true, .numeric = true}};
  table.commands = {{.title = "End", .command = "kill"}};
  table.count = listed.size();
  addLine(output.text, "%6s %4s %-9s %10s %10s %10s %10s  %s", "PID", "THR", "STATE", "RESIDENT",
          "PRIVATE", "OWNED", "TIME", "NAME");

  for (const auto *process : listed) {
    auto id = std::to_string(process->id);
    auto threads = std::to_string(process->threads);
    const auto *state = lifecycleName(process->state);
    auto resident = process->residentPages * page;
    auto privately = process->privatePages * page;
    auto owned = process->ownedPages * page;
    auto time = formatDuration(process->processorMicroseconds);
    addLine(output.text, "%6s %4s %-9s %10s %10s %10s %10s  %s", id.c_str(), threads.c_str(), state,
            formatBytes(resident).c_str(), formatBytes(privately).c_str(),
            formatBytes(owned).c_str(), time.c_str(), process->name.c_str());
    table.rows.push_back({.cells = {process->name, id, threads, state, formatBytes(resident),
                                    formatBytes(privately), formatBytes(owned), time},
                          .values = {std::nullopt, process->id, process->threads, std::nullopt,
                                     resident, privately, owned, process->processorMicroseconds},
                          // The kernel does not end.
                          .identity = process->system ? std::string() : id});
  }
  if (!desktop::description::describe(STDOUT_FILENO, output)) {
    fputs(output.text.c_str(), stdout);
  }
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto all = false;
  const char *threadsOf = nullptr;
  auto selecting = false;
  std::vector<uint64_t> ids;
  auto formatting = false;
  std::vector<Column> columns;

  // POSIX's option syntax: letters may share a word, as in -ap, and an option's argument is the
  // rest of its word or else the next word. There are no operands.
  for (int index = 1; index < argc; ++index) {
    const char *word = argv[index];
    if (!strcmp(word, "--help")) {
      return usage(0);
    }
    if (!strcmp(word, "--")) {
      if ((index + 1) < argc) {
        fprintf(stderr, "ps: %s is not an option.\n", argv[index + 1]);
        return usage(1);
      }
      break;
    }
    if ((word[0] != '-') || !word[1] || (word[1] == '-')) {
      fprintf(stderr, "ps: %s is not an option.\n", word);
      return usage(1);
    }

    for (const char *letter = word + 1; *letter; ++letter) {
      if (*letter == 'a') {
        all = true;
        continue;
      }
      if (*letter == 'h') {
        return usage(0);
      }
      if (!strchr("pot", *letter)) {
        fprintf(stderr, "ps: -%c is not an option.\n", *letter);
        return usage(1);
      }

      const char *value =
          letter[1] ? (letter + 1) : (((index + 1) < argc) ? argv[++index] : nullptr);
      if (!value) {
        fprintf(stderr, "ps: -%c needs an argument.\n", *letter);
        return usage(1);
      }

      if (*letter == 'p') {
        selecting = true;
        if (!addIds(value, ids)) {
          return usage(1);
        }
      } else if (*letter == 'o') {
        formatting = true;
        if (!addColumns(value, columns)) {
          return usage(1);
        }
      } else {
        threadsOf = value;
      }
      break;
    }
  }

  if (selecting && ids.empty()) {
    fprintf(stderr, "ps: -p needs a process ID.\n");
    return usage(1);
  }
  if (formatting && columns.empty()) {
    fprintf(stderr, "ps: -o needs a field.\n");
    return usage(1);
  }
  if (threadsOf) {
    if (selecting || formatting) {
      fprintf(stderr, "ps: -t lists threads, and takes neither -p nor -o.\n");
      return usage(1);
    }
    return listThreads(threadsOf);
  }

  desktop::stats::Snapshot snapshot;
  // Every field set explicitly, since all default to true: omitting one would read the mount table
  // and device list just to print processes.
  if (!desktop::stats::read(snapshot, {.memory = true,
                                       .processors = true,
                                       .performanceLevels = false,
                                       .processes = true,
                                       .mounts = false,
                                       .devices = false,
                                       .allocator = false,
                                       .network = false,
                                       .energy = false,
                                       .package = false,
                                       .gpus = false,
                                       .sensors = false,
                                       .guests = false})) {
    fprintf(stderr, "ps: could not read the process list.\n");
    return 1;
  }

  // Read after the list, so no process listed was created later.
  Context context;
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  context.nowMicroseconds =
      (static_cast<uint64_t>(now.tv_sec) * 1000000) + (static_cast<uint64_t>(now.tv_nsec) / 1000);

  const auto *user = getpwuid(getuid());
  context.user = user ? user->pw_name : std::to_string(getuid());
  const auto *group = getgrgid(getgid());
  context.group = group ? group->gr_name : std::to_string(getgid());

  std::vector<const Process *> listed;
  auto found = false;
  for (const auto &process : snapshot.processes) {
    auto named = std::find(ids.begin(), ids.end(), process.id) != ids.end();
    found = found || named;

    // The kernel and exiting processes are hidden unless asked for. Both are real, but neither is
    // what someone asking what is running means; -a shows them, and so does naming one.
    auto running = !process.system && (process.state == desktop::stats::Lifecycle::kRunning);
    if (all || (selecting ? named : running)) {
      listed.push_back(&process);
    }
  }

  if (formatting) {
    writeColumns(columns, listed, context);
  } else {
    writeTable(listed, snapshot.memory.pageSize);
  }

  // Naming only processes that do not exist fails, so `ps -p pid` answers whether one does.
  return (selecting && !found) ? 1 : 0;
}
