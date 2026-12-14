/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   logview
 *   Desktop Log Utility
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/debug.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern char **environ;

namespace {

constexpr useconds_t kPollMicroseconds = 100 * 1000;

int usage(int status) {
  auto *output = status ? stderr : stdout;
  fprintf(output, "usage: logview [-w | -p | --hang soft|hard|stack | --watch [program ...]]\n");
  fprintf(output, "  Prints the system log.\n");
  fprintf(output, "  -w  keep printing new output\n");
  fprintf(output,
          "  -p  print the previous boot's log instead: all of it after a warm reset on a\n");
  fprintf(output,
          "      PC, such as a crash or a watchdog reset, or the end of a panic saved in\n");
  fprintf(output, "      firmware variables\n");
  fprintf(output, "  --hang soft|hard|stack\n");
  fprintf(output, "      hang the kernel to test that a panic's report reaches the next boot: a\n");
  fprintf(output,
          "      processor at dispatch level (soft) or with interrupts masked (hard), or a\n");
  fprintf(output, "      kernel stack overflow. Needs debughang=1 on the kernel command line.\n");
  fprintf(output, "  --watch [program ...]\n");
  fprintf(output,
          "      until stopped, run each program every 10 seconds, and have the kernel panic\n");
  fprintf(output,
          "      with what every thread was doing if a round takes over 30. Needs debughang=1.\n");
  return status;
}

// Runs `program` with no arguments and its output discarded, and waits for it to end. Empty if it
// succeeded, or else what went wrong, as the end of a sentence.
std::string runQuietly(const char *program) {
  auto null = open("/dev/null", O_RDWR | O_CLOEXEC);
  if (null < 0) {
    return std::string("could not open /dev/null: ") + strerror(errno);
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  for (int descriptor = 0; descriptor <= 2; ++descriptor) {
    posix_spawn_file_actions_adddup2(&actions, null, descriptor);
  }
  char *arguments[] = {const_cast<char *>(program), nullptr};
  pid_t child = -1;
  auto error = posix_spawnp(&child, program, &actions, nullptr, arguments, environ);
  posix_spawn_file_actions_destroy(&actions);
  close(null);
  if (error) {
    return std::string("could not start: ") + strerror(error);
  }

  int status = 0;
  while (waitpid(child, &status, 0) < 0) {
    if (errno != EINTR) {
      return std::string("could not wait for it: ") + strerror(errno);
    }
  }
  if (WIFSIGNALED(status)) {
    return "ended by signal " + std::to_string(WTERMSIG(status));
  }
  if (!WIFEXITED(status) || WEXITSTATUS(status)) {
    return "ended with status " + std::to_string(WEXITSTATUS(status));
  }
  return {};
}

// Has the kernel panic with what every thread was doing unless this calls again within 30 seconds,
// which it does every 10 once each of `programs` has run: a program waiting on a service that
// stopped holds the next call back. The kernel stops watching when this process ends.
int watchUserSpace(char **programs, int count) {
  constexpr unsigned kCallSeconds = 10;
  std::vector<bool> failed(static_cast<size_t>(count));
  for (bool first = true;; first = false) {
    for (int index = 0; index < count; ++index) {
      auto problem = runQuietly(programs[index]);
      if (!problem.empty() && !failed[static_cast<size_t>(index)]) {
        fprintf(stderr, "logview: %s %s.\n", programs[index], problem.c_str());
      }
      failed[static_cast<size_t>(index)] = !problem.empty();
    }

    auto error = desktop::base::debugHang(desktop::Hang::kWatch);
    if (error == desktop::SystemCallError::kAccessDenied) {
      fprintf(stderr, "logview: the kernel watches only when booted with debughang=1.\n");
      return 1;
    }
    if (error != desktop::SystemCallError::kSuccess) {
      fprintf(stderr, "logview: debugHang failed (%ld).\n", static_cast<long>(error));
      return 1;
    }
    if (first) {
      printf("logview: watching. If this stops for 30 seconds, the kernel panics with what each "
             "thread was doing, and logview -p prints it after the restart. Press Control-C to "
             "stop.\n");
      fflush(stdout);
    }
    sleep(kCallSeconds);
  }
}

bool writeAll(const unsigned char *data, size_t length) {
  while (length) {
    auto written = write(STDOUT_FILENO, data, length);
    if (written < 0 && errno == EINTR) {
      continue;
    }
    if (written <= 0) {
      return false;
    }

    data += written;
    length -= static_cast<size_t>(written);
  }
  return true;
}

desktop::base::Task view(desktop::base::Executor &executor, bool watch, bool previous,
                         int &result) {
  if (!desktop::base::bootstrapChannel().isValid()) {
    fprintf(stderr, "logview: no service registry is available.\n");
    result = 1;
    executor.stop();
    co_return;
  }

  desktop::ChannelHandle found;
  {
    auto opened = co_await desktop::base::openService(executor, "logger");
    if (opened.ok()) {
      found = opened.handles.service.release();
    } else {
      fprintf(stderr, "logview: opening Logger failed (%ld).\n",
              static_cast<long>(opened.status()));
    }
  }

  if (!found.isValid()) {
    result = 1;
    executor.stop();
    co_return;
  }

  desktop::base::Channel channel{desktop::base::ChannelRef(found)};
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Logger::kInterfaceId);
  desktop::rpc::Logger::Client logger(transport);
  transport.start();

  uint64_t position = 0;
  for (;;) {
    auto request = logger.readRequest();
    request.setPosition(position);
    request.setPrevious(previous);
    auto answer = co_await request.send();
    if (previous && (answer.status() == desktop::SystemCallError::kNotFound)) {
      fprintf(stderr, "logview: the last boot left no log.\n");
      result = 1;
      break;
    }
    if (!answer.ok()) {
      fprintf(stderr, "logview: reading Logger failed (%ld).\n",
              static_cast<long>(answer.status()));
      result = 1;
      break;
    }

    auto start = answer.results().getStart();
    auto data = answer.results().getData();
    if (start > position) {
      fprintf(stderr, "logview: %llu log bytes were overwritten.\n",
              static_cast<unsigned long long>(start - position));
    }
    position = start + data.size();

    if (!data.size()) {
      if (!watch) {
        break;
      }
      usleep(kPollMicroseconds);
      continue;
    }

    if (!writeAll(data.begin(), data.size())) {
      fprintf(stderr, "logview: writing output failed (%d).\n", errno);
      result = 1;
      break;
    }
  }

  transport.stop();
  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  bool watch = false;
  bool previous = false;
  for (int index = 1; index < argc; ++index) {
    if (!std::strcmp(argv[index], "--hang")) {
      auto *kind = (index + 1 < argc) ? argv[index + 1] : "";
      desktop::Hang hang;
      if (!std::strcmp(kind, "soft")) {
        hang = desktop::Hang::kDispatch;
      } else if (!std::strcmp(kind, "hard")) {
        hang = desktop::Hang::kInterrupts;
      } else if (!std::strcmp(kind, "stack")) {
        hang = desktop::Hang::kStack;
      } else {
        return usage(1);
      }

      printf("logview: stopping the machine (%s). It panics within about 20 seconds, and the "
             "watchdog resets it a minute after; then logview -p prints the panic.\n",
             kind);
      fflush(stdout);
      auto error = desktop::base::debugHang(hang);
      if (error == desktop::SystemCallError::kAccessDenied) {
        fprintf(stderr,
                "logview: the kernel hangs on request only when booted with debughang=1.\n");
        return 1;
      }
      if (error != desktop::SystemCallError::kSuccess) {
        fprintf(stderr, "logview: debugHang failed (%ld).\n", static_cast<long>(error));
        return 1;
      }
      return 0;
    }
    if (!std::strcmp(argv[index], "--watch")) {
      return watchUserSpace(argv + index + 1, argc - index - 1);
    }
    if (!std::strcmp(argv[index], "-w")) {
      watch = true;
    } else if (!std::strcmp(argv[index], "-p") || !std::strcmp(argv[index], "--previous")) {
      previous = true;
    } else if (!std::strcmp(argv[index], "--help") || !std::strcmp(argv[index], "-h")) {
      return usage(0);
    } else {
      fprintf(stderr, "logview: unknown option %s.\n", argv[index]);
      return usage(1);
    }
  }

  if (watch && previous) {
    fprintf(stderr, "logview: -w and -p cannot be combined.\n");
    return usage(1);
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "logview: could not create an executor.\n");
    return 1;
  }

  int result = 0;
  executor.spawn(view(executor, watch, previous, result));
  executor.run();
  return result;
}
