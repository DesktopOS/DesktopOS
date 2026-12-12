/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   top
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <algorithm>
#include <base/process.h>
#include <base/stats.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <vector>

// Shows what the machine is doing.
//
// A redraw loop, not a curses program. There is no terminfo, and the terminal understands enough
// CSI (see services/terminal/escape.cpp) that clearing the screen and homing the cursor takes two
// escapes.
//
// Every share is computed here as a delta. The service is stateless, so it reports totals since
// boot; a share is the difference between two totals over the time between them, and only the
// client has both.
namespace {

constexpr unsigned kDefaultDelayMilliseconds = 1500;
constexpr int kHeaderLines = 7;

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: top [-n count] [-d seconds] [-b]\n");
  fprintf(out, "  -n count    redraw this many times and stop\n");
  fprintf(out, "  -d seconds  wait this long between redraws, default 1.5\n");
  fprintf(out, "  -b          print one plain screen and stop (the default when output is not a "
               "terminal)\n");
  fprintf(out, "Press q to quit.\n");
  fprintf(out, "CPU usage: 100%% is one processor; processes can exceed 100%%.\n");
  return status;
}

// Restores the terminal's original mode.
//
// A guard rather than paired calls, since every exit path must restore it: leaving canonical mode
// off would leave the next shell reading one key at a time.
class RawTerminal {
public:
  explicit RawTerminal(bool wanted) {
    if (!wanted || tcgetattr(STDIN_FILENO, &saved_)) {
      return;
    }

    auto raw = saved_;
    // Each cast separately: the constants are signed, so combining them first would be a bitwise
    // operation on signed operands.
    raw.c_lflag &= ~(static_cast<tcflag_t>(ICANON) | static_cast<tcflag_t>(ECHO));
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;

    if (!tcsetattr(STDIN_FILENO, TCSANOW, &raw)) {
      held_ = true;
    }
  }

  ~RawTerminal() {
    if (held_) {
      tcsetattr(STDIN_FILENO, TCSANOW, &saved_);
    }
  }

  RawTerminal(const RawTerminal &) = delete;
  RawTerminal &operator=(const RawTerminal &) = delete;

private:
  termios saved_ = {};
  bool held_ = false;
};

// The number of rows available, or zero if unknown.
unsigned rowsOfTerminal() {
  winsize size = {};
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) || !size.ws_row) {
    return 0;
  }

  return size.ws_row;
}

// Whether q was pressed, or, when input is a terminal, whether the terminal has closed. A closed
// terminal reads as end of input, and exiting then stops drawing to a closed terminal window. Empty
// redirected input is not a reason to exit, so this only applies to terminals.
bool quitRequested(bool terminalInput) {
  pollfd waiting = {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
  if (poll(&waiting, 1, 0) <= 0) {
    return false;
  }

  char key = 0;
  auto got = read(STDIN_FILENO, &key, 1);
  if (!got) {
    return terminalInput;
  }

  return (got == 1) && ((key == 'q') || (key == 'Q'));
}

struct Sample {
  uint64_t taken = 0;
  std::map<uint64_t, uint64_t> processorMicroseconds;
  std::vector<uint64_t> idleMicroseconds;
  std::vector<desktop::stats::Processor> processors;
};

void draw(const desktop::stats::Snapshot &now, const Sample &before, uint64_t elapsed,
          unsigned rows) {
  using namespace desktop::stats::text;
  auto processors = now.processors.size();
  auto summary = summarise(now.memory);

  size_t threads = 0;
  for (const auto &process : now.processes) {
    threads += process.threads;
  }

  printf("up %s, %zu processor%s, %zu process%s, %zu thread%s\n",
         formatDuration(now.upMicroseconds).c_str(), processors, (processors == 1) ? "" : "s",
         now.processes.size(), (now.processes.size() == 1) ? "" : "es", threads,
         (threads == 1) ? "" : "s");

  // Per processor, over the interval rather than since boot, so the figure responds when something
  // starts running.
  printf("cpu ");
  for (size_t index = 0; index < processors; ++index) {
    auto idle = now.processors[index].idleMicroseconds;
    auto wasIdle = (index < before.idleMicroseconds.size()) ? before.idleMicroseconds[index] : idle;

    // Busy time is the interval minus idle time, so the idle counter is subtracted; there is
    // deliberately no busy counter.
    auto idled = (idle > wasIdle) ? (idle - wasIdle) : 0;
    auto busy = (elapsed > idled) ? (elapsed - idled) : 0;
    printf(" %zu:%s", index, formatPercent(busy, elapsed ? elapsed : 1).c_str());
  }
  printf("\n");

  // Each processor's average frequency while busy over the interval, where it counts its cycles;
  // a processor that did not run shows a dash.
  auto frequencies = !now.processors.empty() && now.processors.front().referenceMegahertz;
  if (frequencies) {
    printf("mhz ");
    for (size_t index = 0; index < processors; ++index) {
      auto megahertz = (index < before.processors.size())
                           ? busyMegahertz(before.processors[index], now.processors[index])
                           : std::nullopt;
      if (megahertz) {
        printf(" %zu:%u", index, *megahertz);
      } else {
        printf(" %zu:-", index);
      }
    }
    printf("\n");
  }

  // Free includes what programs have lazily freed, which the system takes before anything else:
  // a figure of its own would wrap an 80-column line, and free shows it apart.
  printf("memory %s total, %s used, %s free, %s cached (%s)\n",
         formatBytes(summary.totalBytes).c_str(), formatBytes(summary.usedBytes).c_str(),
         formatBytes(summary.freeBytes + summary.lazyBytes).c_str(),
         formatBytes(summary.cachedBytes).c_str(), pressureName(now.memory.pressure));

  // What the kernel's row holds, broken down. The boot reservation, the rest of used that no row
  // accounts for, is left to free: it never changes, and adding it would wrap an 80-column line.
  printf("kernel %s: %s heap, %s stacks, %s tables, %s devices\n",
         formatBytes(summary.kernelBytes).c_str(), formatBytes(summary.heapBytes).c_str(),
         formatBytes(summary.stackBytes).c_str(), formatBytes(summary.tableBytes).c_str(),
         formatBytes(summary.deviceBytes).c_str());
  printf("\n");

  // Busiest first.
  std::vector<const desktop::stats::Process *> ordered;
  ordered.reserve(now.processes.size());
  for (const auto &process : now.processes) {
    ordered.push_back(&process);
  }

  auto movement = [&](const desktop::stats::Process *of) {
    auto found = before.processorMicroseconds.find(of->id);
    if (found == before.processorMicroseconds.end()) {
      return uint64_t{0};
    }

    return (of->processorMicroseconds > found->second) ? (of->processorMicroseconds - found->second)
                                                       : 0;
  };

  std::sort(ordered.begin(), ordered.end(),
            [&](const desktop::stats::Process *left, const desktop::stats::Process *right) {
              auto moved = movement(left);
              auto other = movement(right);
              return (moved != other)
                         ? (moved > other)
                         : (left->processorMicroseconds > right->processorMicroseconds);
            });

  printf("%6s %4s %7s %10s %10s %10s %10s  %s\n", "PID", "THR", "CPU", "RESIDENT", "PRIVATE",
         "OWNED", "TIME", "NAME");

  auto page = now.memory.pageSize;

  // One row per available line. Zero rows means the screen height is unknown, as for a pipe, and
  // then everything is printed.
  unsigned header = kHeaderLines + (frequencies ? 1 : 0);
  auto room = rows ? ((rows > header) ? rows - header : 0) : now.processes.size();
  size_t printed = 0;

  for (const auto *process : ordered) {
    if (printed++ >= room) {
      break;
    }

    auto found = before.processorMicroseconds.find(process->id);
    auto was = (found == before.processorMicroseconds.end()) ? process->processorMicroseconds
                                                             : found->second;

    printf("%6llu %4u %7s %10s %10s %10s %10s  %s\n", static_cast<unsigned long long>(process->id),
           process->threads, formatShare(was, process->processorMicroseconds, elapsed).c_str(),
           formatBytes(process->residentPages * page).c_str(),
           formatBytes(process->privatePages * page).c_str(),
           formatBytes(process->ownedPages * page).c_str(),
           formatDuration(process->processorMicroseconds).c_str(), process->name.c_str());
  }
}

Sample sampleOf(const desktop::stats::Snapshot &from) {
  Sample sample;
  sample.taken = from.upMicroseconds;

  for (const auto &process : from.processes) {
    sample.processorMicroseconds[process.id] = process.processorMicroseconds;
  }

  for (const auto &processor : from.processors) {
    sample.idleMicroseconds.push_back(processor.idleMicroseconds);
    sample.processors.push_back(processor);
  }

  return sample;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  long limit = 0;
  auto delay = kDefaultDelayMilliseconds;
  auto batch = false;

  for (int argument = 1; argument < argc; ++argument) {
    if (!strcmp(argv[argument], "-b")) {
      batch = true;
    } else if (!strcmp(argv[argument], "-n") && ((argument + 1) < argc)) {
      limit = strtol(argv[++argument], nullptr, 10);
    } else if (!strcmp(argv[argument], "-d") && ((argument + 1) < argc)) {
      delay = static_cast<unsigned>(strtod(argv[++argument], nullptr) * 1000);
    } else if (!strcmp(argv[argument], "-h") || !strcmp(argv[argument], "--help")) {
      return usage(0);
    } else {
      fprintf(stderr, "top: %s is not an option.\n", argv[argument]);
      return usage(1);
    }
  }

  // A pipe gets one plain screen, since a redraw loop into something that is not a screen produces
  // a file full of escape sequences. -b requests the same on a terminal.
  auto interactive = !batch && isatty(STDOUT_FILENO);
  if (!interactive && !limit) {
    limit = 1;
  }

  // A screen in one write rather than a line per write, so the terminal never has a half-drawn one
  // to present. Larger than any screen's worth of rows; the flush after each screen sends it.
  static char screen[32768];
  if (interactive) {
    setvbuf(stdout, screen, _IOFBF, sizeof(screen));
  }

  // Whether end of input is meaningful, which it is only for a terminal.
  auto terminalInput = isatty(STDIN_FILENO);

  RawTerminal raw(interactive);
  Sample before;
  long drawn = 0;

  for (;;) {
    desktop::stats::Snapshot now;
    if (!desktop::stats::read(now, {.memory = true,
                                    .processors = true,
                                    .processes = true,
                                    .mounts = false,
                                    .devices = false,
                                    .allocator = false,
                                    .guests = false})) {
      fprintf(stderr, "top: could not read machine statistics.\n");
      return 1;
    }

    // Use the timestamp read with the processor counters, so query latency does not change the
    // interval against which their idle time is measured.
    auto elapsed = (before.taken && (now.upMicroseconds > before.taken))
                       ? (now.upMicroseconds - before.taken)
                       : 0;

    if (interactive) {
      // Home and clear, all this needs from a terminal.
      printf("\033[H\033[2J");
    }

    draw(now, before, elapsed, interactive ? rowsOfTerminal() : 0);
    fflush(stdout);

    // The terminal can close while this runs (someone closes the terminal window), leaving nothing
    // to draw on. Ignoring that would sample the machine forever with nowhere to show it.
    if (ferror(stdout)) {
      return 1;
    }

    before = sampleOf(now);
    if (limit && (++drawn >= limit)) {
      break;
    }

    // Woken by a keystroke or the delay, whichever comes first, so q takes effect immediately.
    if (interactive) {
      pollfd waiting = {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
      if ((poll(&waiting, 1, static_cast<int>(delay)) < 0) && (errno != EINTR)) {
        // A stream that cannot report whether it has input has closed, and reports that
        // immediately; waiting on it again would turn the delay into a busy loop.
        return 1;
      }
      if (quitRequested(terminalInput)) {
        break;
      }
    } else {
      usleep(delay * 1000);
    }
  }

  return 0;
}
