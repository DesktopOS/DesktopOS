/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
#include <ctime>
#include <map>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#include <vector>

// What the machine is doing now.
//
// A redraw loop and not a curses program. There is no terminfo here, and the console understands
// enough of CSI -- see services/console/escape.cpp -- that clearing the screen and going home is
// two escapes. Anything beyond that is a library this does not need.
//
// **Every share is a delta taken here.** The service holds no state, so what it reports is a total
// since boot; a share of the machine is the difference between two of those over the time between
// them, and the client is the only place that has both.
namespace {

constexpr unsigned kDefaultDelayMilliseconds = 1500;
constexpr int kHeaderLines = 6;

void usage() {
  printf("usage: top [-n count] [-d seconds] [-b]\n");
  printf("  -n count    redraw this many times and stop\n");
  printf("  -d seconds  wait this long between redraws, default 1.5\n");
  printf("  -b          print one plain screen and stop, which is what a pipe gets anyway\n");
  printf("Press q to quit.\n");
}

uint64_t nowMicroseconds() {
  timespec now = {};
  if (clock_gettime(CLOCK_MONOTONIC, &now)) {
    return 0;
  }

  return (static_cast<uint64_t>(now.tv_sec) * 1000000) +
         (static_cast<uint64_t>(now.tv_nsec) / 1000);
}

// The terminal, put back the way it was found.
//
// A guard rather than a pair of calls, because every path out of the loop has to restore it: a
// program that left canonical mode off would leave the shell after it reading a key at a time.
class RawTerminal {
public:
  explicit RawTerminal(bool wanted) {
    if (!wanted || tcgetattr(STDIN_FILENO, &saved_)) {
      return;
    }

    auto raw = saved_;
    // Each cast separately: the constants are signed, so combining them first is a bitwise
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

// How many rows there are to fill, or zero when nothing says.
unsigned rowsOfTerminal() {
  winsize size = {};
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) || !size.ws_row) {
    return 0;
  }

  return size.ws_row;
}

// Whether a key was pressed and it was q, or -- when the input is a terminal -- whether that
// terminal has ended. A terminal that has gone reads as the end of its input, and leaving on that
// is what stops the next screen being drawn at a console window somebody has closed. A redirected
// input that is merely empty is not a reason to leave, so this asks only of a terminal.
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
};

void draw(const desktop::stats::Snapshot &now, const Sample &before, uint64_t elapsed,
          unsigned rows) {
  using namespace desktop::stats::text;
  auto processors = now.processors.size();
  auto summary = summarise(now.memory);

  printf("up %s, %zu processor%s, %zu process%s\n", formatDuration(now.upMicroseconds).c_str(),
         processors, (processors == 1) ? "" : "s", now.processes.size(),
         (now.processes.size() == 1) ? "" : "es");

  // Per processor, over the interval rather than since boot, which is the number that changes when
  // something starts running.
  printf("cpu ");
  for (size_t index = 0; index < processors; ++index) {
    auto idle = now.processors[index].idleMicroseconds;
    auto wasIdle = (index < before.idleMicroseconds.size()) ? before.idleMicroseconds[index] : idle;

    // Busy is what the interval was less what it spent idle, so the idle counter is the one
    // subtracted -- there is no busy counter anywhere, deliberately.
    auto idled = (idle > wasIdle) ? (idle - wasIdle) : 0;
    auto busy = (elapsed > idled) ? (elapsed - idled) : 0;
    printf(" %zu:%s", index, formatPercent(busy, elapsed ? elapsed : 1).c_str());
  }
  printf("\n");

  printf("memory %s total, %s used, %s free, %s cached (%s)\n",
         formatBytes(summary.totalBytes).c_str(), formatBytes(summary.usedBytes).c_str(),
         formatBytes(summary.freeBytes).c_str(), formatBytes(summary.cachedBytes).c_str(),
         pressureName(now.memory.pressure));
  printf("\n");

  // Busiest first, which is what somebody looking at this wants at the top of it.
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

  printf("%6s %6s %4s %7s %10s %10s  %s\n", "PID", "PPID", "THR", "CPU", "RESIDENT", "TIME",
         "NAME");

  // One row per line there is room for. Zero rows means nothing said how tall the screen is, which
  // is what a pipe answers, and then everything is printed.
  auto room = rows ? (rows - kHeaderLines) : now.processes.size();
  size_t printed = 0;

  for (const auto *process : ordered) {
    if (printed++ >= room) {
      break;
    }

    auto found = before.processorMicroseconds.find(process->id);
    auto was = (found == before.processorMicroseconds.end()) ? process->processorMicroseconds
                                                             : found->second;

    printf("%6llu %6llu %4u %7s %10s %10s  %s\n", static_cast<unsigned long long>(process->id),
           static_cast<unsigned long long>(process->parentId), process->threads,
           formatShare(was, process->processorMicroseconds, elapsed, processors).c_str(),
           formatBytes(process->residentPages * now.memory.pageSize).c_str(),
           formatDuration(process->processorMicroseconds).c_str(), process->name.c_str());
  }
}

Sample sampleOf(const desktop::stats::Snapshot &from, uint64_t taken) {
  Sample sample;
  sample.taken = taken;

  for (const auto &process : from.processes) {
    sample.processorMicroseconds[process.id] = process.processorMicroseconds;
  }

  for (const auto &processor : from.processors) {
    sample.idleMicroseconds.push_back(processor.idleMicroseconds);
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
      usage();
      return 0;
    } else {
      fprintf(stderr, "top: %s is not an option.\n", argv[argument]);
      usage();
      return 1;
    }
  }

  // A pipe gets one plain screen, because a redraw loop into something that is not a screen is a
  // file full of escape sequences nobody asked for. Saying -b asks for the same thing on a
  // terminal.
  auto interactive = !batch && isatty(STDOUT_FILENO);
  if (!interactive && !limit) {
    limit = 1;
  }

  // Whether the end of the input means anything, which it does only when the input is a terminal.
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
                                    .allocator = false})) {
      fprintf(stderr, "top: could not read the machine.\n");
      return 1;
    }

    auto taken = nowMicroseconds();
    auto elapsed = before.taken ? (taken - before.taken) : 0;

    if (interactive) {
      // Home and clear, which is the whole of what this needs from a terminal.
      printf("\033[H\033[2J");
    }

    draw(now, before, elapsed, interactive ? rowsOfTerminal() : 0);
    fflush(stdout);

    // The terminal can go while this is running -- somebody closes the console window -- and then
    // there is nothing left to draw on. A redraw loop that ignored that would go on sampling the
    // machine forever with nowhere to put the answer.
    if (ferror(stdout)) {
      return 1;
    }

    before = sampleOf(now, taken);
    if (limit && (++drawn >= limit)) {
      break;
    }

    // Woken by a keystroke or by the delay, whichever comes first, so that q is answered at once
    // rather than at the end of the interval.
    if (interactive) {
      pollfd waiting = {.fd = STDIN_FILENO, .events = POLLIN, .revents = 0};
      if ((poll(&waiting, 1, static_cast<int>(delay)) < 0) && (errno != EINTR)) {
        // A stream that cannot say whether it has input is one that has gone, and it says so at
        // once: waiting on it again is what would turn the delay into a busy loop.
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
