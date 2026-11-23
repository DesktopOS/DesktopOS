/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <base/event.h>
#include <base/files.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/pipe.h>
#include <base/process.h>
#include <base/vmar.h>
#include <cerrno>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

// Pipes between processes, which share one ring with no service between them, and how fast bytes
// move through them: between two threads of this process, through a child that copies its standard
// input to its standard output, and through a shell pipeline of two such children. See
// services/files.md#pipes.
namespace desktop::pipes_test {
namespace {

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("Pipes: %s (errno %d).", message, errno);
      ++failures;
    }
    return okay;
  }
};

// How many records each writer child writes, each kRecord bytes of its own letter.
constexpr int kRecords = 64;
constexpr size_t kRecord = 4096;

char *const kEnvironment[] = {const_cast<char *>("PATH=/Desktop/Tools:/Desktop/Apps"), nullptr};

// Starts `arguments` with `input` and `output` as its standard input and output, or this process's
// own where -1. Returns the child's process ID, or -1.
pid_t start(const char *const arguments[], int input, int output) {
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  if (input >= 0) {
    posix_spawn_file_actions_adddup2(&actions, input, 0);
  }
  if (output >= 0) {
    posix_spawn_file_actions_adddup2(&actions, output, 1);
  }
  pid_t child = -1;
  auto error = posix_spawnp(&child, arguments[0], &actions, nullptr,
                            const_cast<char *const *>(arguments), kEnvironment);
  posix_spawn_file_actions_destroy(&actions);
  return error ? -1 : child;
}

bool exitedCleanly(pid_t child) {
  int status = 0;
  return (child > 0) && (waitpid(child, &status, 0) == child) && WIFEXITED(status) &&
         !WEXITSTATUS(status);
}

// Two children write records to one pipe at once. Each record is no larger than PIPE_BUF, so it
// arrives whole, never split around the other child's, and the read end sees its end only once
// both have exited.
void interleaves(Checks &checks) {
  int ends[2];
  if (!checks.check(pipe(ends) == 0, "no pipe")) {
    return;
  }

  const char *first[] = {desktop::base::programPath(), "--pipe-writer=a", nullptr};
  const char *second[] = {desktop::base::programPath(), "--pipe-writer=b", nullptr};
  auto one = start(first, -1, ends[1]);
  auto two = start(second, -1, ends[1]);
  close(ends[1]);
  checks.check((one > 0) && (two > 0), "starting the writers failed");

  std::string bytes;
  char buffer[3000];
  ssize_t got;
  while ((got = read(ends[0], buffer, sizeof(buffer))) > 0) {
    bytes.append(buffer, static_cast<size_t>(got));
  }
  checks.check(!got, "reading what the writers wrote failed");
  close(ends[0]);
  checks.check(exitedCleanly(one) && exitedCleanly(two), "a writer failed");

  int counts[2] = {0, 0};
  bool whole = (bytes.size() == 2 * kRecords * kRecord);
  for (size_t at = 0; whole && (at < bytes.size()); at += kRecord) {
    auto letter = bytes[at];
    whole = ((letter == 'a') || (letter == 'b')) &&
            (bytes.find_first_not_of(letter, at) >= at + kRecord);
    if (whole) {
      ++counts[letter - 'a'];
    }
  }
  checks.check(whole && (counts[0] == kRecords) && (counts[1] == kRecords),
               "the writers' records were split or lost");
}

// A child's end closing is seen here: the read end hangs up once the writer has exited, and a write
// fails with EPIPE once the only reader has.
void endsWithChild(Checks &checks) {
  int ends[2];
  if (!checks.check(pipe(ends) == 0, "no pipe")) {
    return;
  }

  const char *echo[] = {"toybox", "echo", "from-a-child", nullptr};
  auto child = start(echo, -1, ends[1]);
  close(ends[1]);
  checks.check(exitedCleanly(child), "the writing child failed");

  int bytes = 0;
  checks.check((ioctl(ends[0], FIONREAD, &bytes) == 0) && (bytes == 13),
               "FIONREAD did not count what the child wrote");
  pollfd watched{ends[0], POLLIN, 0};
  checks.check((poll(&watched, 1, 1000) == 1) && (watched.revents & POLLIN) &&
                   (watched.revents & POLLHUP),
               "the read end was not readable and hung up after its writer exited");
  char buffer[64] = {};
  checks.check((read(ends[0], buffer, sizeof(buffer)) == 13) && !strcmp(buffer, "from-a-child\n"),
               "the child's line did not arrive");
  checks.check(read(ends[0], buffer, sizeof(buffer)) == 0, "no end of file after the child exited");
  close(ends[0]);

  if (!checks.check(pipe(ends) == 0, "no second pipe")) {
    return;
  }
  const char *done[] = {"toybox", "true", nullptr};
  child = start(done, ends[0], -1);
  close(ends[0]);
  checks.check(exitedCleanly(child), "the reading child failed");

  // SIGPIPE's default would end this program, so it is ignored for the write, which is then told.
  // useZsh sees the default end a pipeline stage with 141.
  struct sigaction ignored{};
  struct sigaction previous{};
  ignored.sa_handler = SIG_IGN;
  sigaction(SIGPIPE, &ignored, &previous);
  errno = 0;
  checks.check((write(ends[1], "x", 1) == -1) && (errno == EPIPE),
               "a write with no reader left did not fail with EPIPE");
  sigaction(SIGPIPE, &previous, nullptr);
  watched = {ends[1], POLLOUT, 0};
  checks.check((poll(&watched, 1, 1000) == 1) && (watched.revents & POLLHUP),
               "the write end did not hang up after its reader exited");
  close(ends[1]);
}

// A nonblocking read end waits for nothing, and reports EAGAIN until a child writes.
void nonblocking(Checks &checks) {
  int ends[2];
  if (!checks.check(pipe2(ends, O_NONBLOCK) == 0, "no nonblocking pipe")) {
    return;
  }

  char buffer[64];
  errno = 0;
  checks.check((read(ends[0], buffer, sizeof(buffer)) == -1) && (errno == EAGAIN),
               "an empty nonblocking pipe did not say EAGAIN");

  const char *echo[] = {"toybox", "echo", "later", nullptr};
  auto child = start(echo, -1, ends[1]);
  pollfd watched{ends[0], POLLIN, 0};
  checks.check((poll(&watched, 1, 5000) == 1) && (watched.revents & POLLIN),
               "the read end did not become readable when the child wrote");
  checks.check(read(ends[0], buffer, sizeof(buffer)) == 6, "the child's line did not arrive");
  checks.check(exitedCleanly(child), "the writing child failed");
  close(ends[0]);
  close(ends[1]);
}

// The byte at `offset` of what the poll tests below send.
unsigned char patternAt(size_t offset) { return static_cast<unsigned char>((offset * 7) % 253); }

// A piece size for the poll tests: varied, from one byte up to `largest`.
size_t pieceSize(size_t piece, size_t largest) { return 1 + (piece * 389) % largest; }

// The way ssh reads its input: poll() for input, then a nonblocking read, which must find data or
// the end of file rather than EAGAIN, while another thread writes the pipe in small pieces. A
// readable bit a writer set after this thread had already drained its bytes would show here as a
// read failing after poll.
void pollThenRead(Checks &checks) {
  constexpr size_t kTotal = 1 << 20;
  int ends[2];
  if (!checks.check(pipe(ends) == 0, "no pipe to read after poll")) {
    return;
  }
  (void)fcntl(ends[0], F_SETFL, O_NONBLOCK);

  bool written = true;
  std::thread writer([&] {
    std::vector<unsigned char> buffer(1500);
    size_t done = 0;
    for (size_t piece = 0; done < kTotal; ++piece) {
      auto count = std::min(kTotal - done, pieceSize(piece, buffer.size()));
      for (size_t index = 0; index < count; ++index) {
        buffer[index] = patternAt(done + index);
      }
      if (write(ends[1], buffer.data(), count) != static_cast<ssize_t>(count)) {
        written = false;
        break;
      }
      done += count;
    }
    close(ends[1]);
  });

  std::vector<unsigned char> buffer(64 * 1024);
  size_t total = 0;
  size_t mismatches = 0;
  int stale = 0;
  bool ended = false;
  while (!ended) {
    pollfd ready{ends[0], POLLIN, 0};
    if (!checks.check((poll(&ready, 1, 10000) == 1) && (ready.revents & (POLLIN | POLLHUP)),
                      "poll did not say a pipe being written is readable")) {
      break;
    }

    auto count = read(ends[0], buffer.data(), buffer.size());
    if (count < 0) {
      if (!checks.check(errno == EAGAIN, "a read after poll failed")) {
        break;
      }
      ++stale;
      continue;
    }
    ended = !count;
    for (ssize_t index = 0; index < count; ++index) {
      mismatches +=
          buffer[static_cast<size_t>(index)] != patternAt(total + static_cast<size_t>(index));
    }
    total += static_cast<size_t>(count);
  }

  writer.join();
  close(ends[0]);
  if (stale) {
    desktop::base::logError("Pipes: %d reads after poll found nothing.", stale);
  }
  checks.check(!stale, "a read after poll found nothing");
  checks.check(written && ended && (total == kTotal) && !mismatches,
               "what was written did not all arrive through poll and read");
}

// The other way round: poll() for room, then a nonblocking write of up to PIPE_BUF bytes, which
// must go in whole while another thread reads the pipe in small pieces. A writable bit a reader set
// after this thread had filled the room it made would show here as a write failing after poll.
void pollThenWrite(Checks &checks) {
  constexpr size_t kTotal = 1 << 20;
  int ends[2];
  if (!checks.check(pipe(ends) == 0, "no pipe to write after poll")) {
    return;
  }
  (void)fcntl(ends[1], F_SETFL, O_NONBLOCK);

  size_t total = 0;
  size_t mismatches = 0;
  bool ended = false;
  std::thread reader([&] {
    std::vector<unsigned char> buffer(1500);
    for (size_t piece = 0;; ++piece) {
      auto count = read(ends[0], buffer.data(), pieceSize(piece, buffer.size()));
      if (count <= 0) {
        ended = !count;
        break;
      }
      for (ssize_t index = 0; index < count; ++index) {
        mismatches +=
            buffer[static_cast<size_t>(index)] != patternAt(total + static_cast<size_t>(index));
      }
      total += static_cast<size_t>(count);
    }
    close(ends[0]);
  });

  std::vector<unsigned char> buffer(PIPE_BUF);
  size_t done = 0;
  int stale = 0;
  for (size_t piece = 0; done < kTotal;) {
    pollfd ready{ends[1], POLLOUT, 0};
    if (!checks.check((poll(&ready, 1, 10000) == 1) && (ready.revents & POLLOUT),
                      "poll did not say a pipe being read is writable")) {
      break;
    }

    auto count = std::min(kTotal - done, pieceSize(piece, buffer.size()));
    for (size_t index = 0; index < count; ++index) {
      buffer[index] = patternAt(done + index);
    }
    auto wrote = write(ends[1], buffer.data(), count);
    if (wrote < 0) {
      if (!checks.check(errno == EAGAIN, "a write after poll failed")) {
        break;
      }
      ++stale;
      continue;
    }
    if (!checks.check(wrote == static_cast<ssize_t>(count), "a write after poll was split")) {
      break;
    }
    done += count;
    ++piece;
  }
  close(ends[1]);

  reader.join();
  if (stale) {
    desktop::base::logError("Pipes: %d writes after poll found no room.", stale);
  }
  checks.check(!stale, "a write after poll found no room");
  checks.check(ended && (done == kTotal) && (total == kTotal) && !mismatches,
               "what was written did not all arrive through poll and write");
}

constexpr size_t kBytes = 4 * 1024 * 1024;
constexpr size_t kChunk = 64 * 1024;

uint64_t now() {
  timespec time = {};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return static_cast<uint64_t>(time.tv_sec) * 1000000 + static_cast<uint64_t>(time.tv_nsec) / 1000;
}

// Writes kBytes into `descriptor` from another thread and closes it, while this thread reads
// `from` to its end. Returns how many bytes arrived and whether every one was the byte expected.
bool pump(int descriptor, int from, size_t &arrived) {
  std::thread writer([descriptor] {
    std::vector<unsigned char> chunk(kChunk);
    size_t sent = 0;
    while (sent < kBytes) {
      for (size_t index = 0; index < chunk.size(); ++index) {
        chunk[index] = static_cast<unsigned char>((sent + index) % 251);
      }
      auto wrote = write(descriptor, chunk.data(), chunk.size());
      if (wrote <= 0) {
        break;
      }
      sent += static_cast<size_t>(wrote);
    }
    close(descriptor);
  });

  bool right = true;
  std::vector<unsigned char> buffer(kChunk);
  arrived = 0;
  for (;;) {
    auto got = read(from, buffer.data(), buffer.size());
    if (got <= 0) {
      right = right && !got;
      break;
    }
    for (ssize_t index = 0; index < got; ++index) {
      right = right && (buffer[static_cast<size_t>(index)] ==
                        static_cast<unsigned char>((arrived + static_cast<size_t>(index)) % 251));
    }
    arrived += static_cast<size_t>(got);
  }

  writer.join();
  return right && (arrived == kBytes);
}

// Through one pipe, both ends in this process.
bool inProcess(uint64_t &microseconds) {
  int ends[2];
  if (pipe(ends)) {
    return false;
  }

  auto started = now();
  size_t arrived = 0;
  auto right = pump(ends[1], ends[0], arrived);
  microseconds = now() - started;
  close(ends[0]);
  return right;
}

// Through `arguments`, started with one pipe as its standard input and another as its standard
// output.
bool throughChild(const char *const arguments[], uint64_t &microseconds) {
  int input[2];
  int output[2];
  if (pipe(input)) {
    return false;
  }
  if (pipe(output)) {
    close(input[0]);
    close(input[1]);
    return false;
  }

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, input[0], 0);
  posix_spawn_file_actions_adddup2(&actions, output[1], 1);
  pid_t child = -1;
  auto error = posix_spawnp(&child, arguments[0], &actions, nullptr,
                            const_cast<char *const *>(arguments), kEnvironment);
  posix_spawn_file_actions_destroy(&actions);
  close(input[0]);
  close(output[1]);
  if (error) {
    close(input[1]);
    close(output[0]);
    return false;
  }

  auto started = now();
  size_t arrived = 0;
  auto right = pump(input[1], output[0], arrived);
  microseconds = now() - started;
  close(output[0]);

  int status = 0;
  right =
      (waitpid(child, &status, 0) == child) && WIFEXITED(status) && !WEXITSTATUS(status) && right;
  if (!right) {
    desktop::base::logError("Pipe benchmark: %s passed on %zu of %zu bytes.", arguments[0], arrived,
                            kBytes);
  }
  return right;
}
// Any holder of an end can write every byte of the pages. One claiming the ring holds 2 GiB, or
// more than it has room for, leaves the others copying no more than the ring holds.
void boundsScribbledIndices(Checks &checks) {
  int ends[2];
  if (!checks.check(pipe2(ends, O_NONBLOCK) == 0, "no pipe")) {
    return;
  }
  PagesetHandle handle;
  EventHandle event;
  if (checks.check(!base::fileOperations()->ringEnd(ends[0], &handle, &event),
                   "the read end gave no pages")) {
    base::Pageset pages(handle);
    base::Event held(event);
    auto size = pages.size();
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, size);
    auto &ring = reinterpret_cast<base::PipeHeader *>(
                     mapping.map(pages, size, MemoryPermissions::kReadWrite))
                     ->ring;

    std::vector<char> buffer(1024 * 1024);
    ring.head.store(ring.tail.load() + 0x80000000u);
    auto got = read(ends[0], buffer.data(), buffer.size());
    checks.check((got > 0) && (got <= static_cast<ssize_t>(base::kPipeRingSize)),
                 "a read took more than the ring holds");

    ring.tail.store(ring.head.load() - 0x80000000u);
    checks.check((write(ends[1], buffer.data(), buffer.size()) < 0) && (errno == EAGAIN),
                 "a write found room in a ring said to be more than full");

    ring.tail.store(ring.head.load());
    char back[2] = {};
    checks.check((write(ends[1], "ok", 2) == 2) && (read(ends[0], back, 2) == 2) &&
                     !memcmp(back, "ok", 2),
                 "the pipe did not carry bytes once its indices were put right");
  }
  close(ends[0]);
  close(ends[1]);
}
} // namespace
} // namespace desktop::pipes_test

// The child half of interleaves(): writes kRecords records of `letter` to standard output.
int pipeWriterChild(const char *letter) {
  using namespace desktop::pipes_test;
  std::string record(kRecord, letter[0]);
  for (int index = 0; index < kRecords; ++index) {
    if (write(1, record.data(), record.size()) != static_cast<ssize_t>(record.size())) {
      return 1;
    }
  }
  return 0;
}

int usePipesAcrossProcesses() {
  using namespace desktop::pipes_test;
  Checks checks;
  interleaves(checks);
  endsWithChild(checks);
  nonblocking(checks);
  pollThenRead(checks);
  pollThenWrite(checks);
  boundsScribbledIndices(checks);
  return checks.failures;
}

int benchmarkPipes() {
  using namespace desktop::pipes_test;

  const char *const cat[] = {"toybox", "cat", nullptr};
  const char *const pipeline[] = {"zsh", "-fc", "toybox cat | toybox cat", nullptr};

  struct Measured {
    const char *name;
    bool ok;
    uint64_t microseconds;
  };
  Measured measured[3] = {{"within this process", false, 0},
                          {"through a child", false, 0},
                          {"through a two-stage shell pipeline", false, 0}};
  measured[0].ok = inProcess(measured[0].microseconds);
  measured[1].ok = throughChild(cat, measured[1].microseconds);
  measured[2].ok = throughChild(pipeline, measured[2].microseconds);

  int failures = 0;
  for (const auto &each : measured) {
    if (!each.ok) {
      desktop::base::logError("Pipe benchmark: %s, the bytes did not all arrive intact.",
                              each.name);
      ++failures;
      continue;
    }

    // logInfo, as for the RPC benchmark, so this reaches the captured console at any level.
    auto rate = kBytes * 1000000ull / (each.microseconds ? each.microseconds : 1) / 1024;
    desktop::base::logInfo("Pipe benchmark: %s, %zu KiB in %llu us (%llu KiB/s).", each.name,
                           kBytes / 1024, static_cast<unsigned long long>(each.microseconds),
                           static_cast<unsigned long long>(rate));
  }
  return failures;
}
