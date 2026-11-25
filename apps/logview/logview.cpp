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
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <unistd.h>

namespace {

constexpr useconds_t kPollMicroseconds = 100 * 1000;

int usage(int status) {
  auto *output = status ? stderr : stdout;
  fprintf(output, "usage: logview [-w | -p | --hang soft|hard|stack]\n");
  fprintf(output, "  Print the retained system log and exit.\n");
  fprintf(output, "  -w  follow new output\n");
  fprintf(output, "  -p  print what the last boot kept instead, which a PC still has after\n");
  fprintf(output, "      a warm reset, such as a crash or a hang the watchdog ended, and\n");
  fprintf(output, "      after a panic, the end of it from firmware variables\n");
  fprintf(output, "  --hang soft|hard|stack\n");
  fprintf(output, "      stop the machine, to check a panic's report reaches the next boot:\n");
  fprintf(output, "      hang a processor at dispatch level or with interrupts masked, or\n");
  fprintf(output, "      overflow a kernel stack. Only with debughang=1 on the command line\n");
  return status;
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
    fprintf(stderr, "logview: the last boot's log does not change, so -w and -p do not combine.\n");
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
