/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   sample
 *   Desktop Tracing Utility
 **********************************************************/
#include <base/channel.h>
#include <base/executor.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/system/trace.h>
#include <base/trace.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <desktop/trace_record.h>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>

// Samples what every busy processor runs on the machine it runs on, for a few seconds, and writes
// the kernel's records to a file for tools/trace-report.py on the build machine: the kernel's
// `sample` category, switched on and off here rather than at boot, and read through the Logger
// rather than the log. See library/trace.md#sampling-a-running-system.
namespace {

// The kernel's buffers hold about fourteen seconds of one busy processor's samples.
constexpr double kDefaultSeconds = 5;
constexpr double kMostSeconds = 10;

// The categories the kernel records itself, the only ones its buffers hold.
constexpr uint64_t kKernelCategories =
    desktop::traceCategoryBit(desktop::TraceCategory::kSched) |
    desktop::traceCategoryBit(desktop::TraceCategory::kPager) |
    desktop::traceCategoryBit(desktop::TraceCategory::kCompress) |
    desktop::traceCategoryBit(desktop::TraceCategory::kPower) |
    desktop::traceCategoryBit(desktop::TraceCategory::kSample);

#if defined(__x86_64__)
constexpr const char *kArchitecture = "x86_64";
#else
constexpr const char *kArchitecture = "aarch64";
#endif

int usage(int status) {
  auto *output = status ? stderr : stdout;
  fprintf(output, "usage: sample [-t seconds] [-c categories] [-o file]\n");
  fprintf(output, "  Records what every busy processor runs, a thousand times a second, and\n");
  fprintf(output, "  writes it for tools/trace-report.py on the machine that built the system.\n");
  fprintf(output, "  -t seconds     how long, default %g, at most %g\n", kDefaultSeconds,
          kMostSeconds);
  fprintf(output, "  -c categories  kernel categories, comma-separated: sample (the default),\n");
  fprintf(output, "                 sched, pager, compress, power\n");
  fprintf(output, "  -o file        where to write, default sample.trace\n");
  return status;
}

struct Capture {
  uint64_t categories = 0;
  double seconds = kDefaultSeconds;
  FILE *output = nullptr;
  size_t bytes = 0;
  int result = 0;
};

// Takes what the kernel's buffers hold until it is all taken, writing it to the capture's file, or
// to nowhere when `output` is null.
desktop::base::Async<bool> drain(desktop::rpc::Logger::Client &logger, bool first, FILE *output,
                                 size_t &bytes) {
  for (;;) {
    auto request = logger.readTraceRequest();
    request.setFirst(first);
    first = false;
    auto answer = co_await request.send();
    if (!answer.ok()) {
      fprintf(stderr, "sample: reading the kernel's records failed (%ld).\n",
              static_cast<long>(answer.status()));
      co_return false;
    }

    auto data = answer.results().getData();
    if (!data.size()) {
      co_return true;
    }

    if (output && (fwrite(data.begin(), 1, data.size(), output) != data.size())) {
      fprintf(stderr, "sample: writing the file failed (%d).\n", errno);
      co_return false;
    }
    bytes += data.size();
  }
}

desktop::base::Task capture(desktop::base::Executor &executor, Capture &into) {
  desktop::ChannelHandle found;
  {
    auto opened = co_await desktop::base::openService(executor, "logger");
    if (opened.ok()) {
      found = opened.handles.service.release();
    } else {
      fprintf(stderr, "sample: opening Logger failed (%ld).\n", static_cast<long>(opened.status()));
    }
  }

  if (!found.isValid()) {
    into.result = 1;
    executor.stop();
    co_return;
  }

  desktop::base::Channel channel{desktop::base::ChannelRef(found)};
  desktop::base::rpc::Client transport(executor, std::move(channel),
                                       desktop::rpc::Logger::kInterfaceId);
  desktop::rpc::Logger::Client logger(transport);
  transport.start();

  // What the boot asked to be traced goes on afterward. Records already buffered, from that or an
  // earlier capture, are not this capture's, so they are taken first and dropped.
  uint64_t previous = 0;
  auto ok = desktop::base::traceControl(previous, &previous) == desktop::SystemCallError::kSuccess;
  size_t discarded = 0;
  ok = ok && (!(previous & kKernelCategories) || co_await drain(logger, false, nullptr, discarded));

  if (ok && (desktop::base::traceControl(previous | into.categories, nullptr) !=
             desktop::SystemCallError::kSuccess)) {
    fprintf(stderr, "sample: the kernel would not start recording.\n");
    ok = false;
  }

  if (ok) {
    timespec wait{static_cast<time_t>(into.seconds),
                  static_cast<long>((into.seconds - static_cast<time_t>(into.seconds)) * 1e9)};
    while (nanosleep(&wait, &wait) && (errno == EINTR)) {
    }

    (void)desktop::base::traceControl(previous, nullptr);
    ok = co_await drain(logger, true, into.output, into.bytes);
  }

  into.result = ok ? 0 : 1;
  transport.stop();
  executor.stop();
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  Capture capture;
  const char *path = "sample.trace";
  const char *categories = "sample";
  for (int index = 1; index < argc; ++index) {
    auto *option = argv[index];
    if (!std::strcmp(option, "--help") || !std::strcmp(option, "-h")) {
      return usage(0);
    }

    if ((index + 1 == argc) ||
        (std::strcmp(option, "-t") && std::strcmp(option, "-c") && std::strcmp(option, "-o"))) {
      fprintf(stderr, "sample: %s is not an option, or needs a value.\n", option);
      return usage(1);
    }

    auto *value = argv[++index];
    if (!std::strcmp(option, "-t")) {
      char *end = nullptr;
      capture.seconds = strtod(value, &end);
      if ((end == value) || *end || !(capture.seconds > 0) || (capture.seconds > kMostSeconds)) {
        fprintf(stderr, "sample: -t takes a number of seconds above 0 and at most %g.\n",
                kMostSeconds);
        return 1;
      }
    } else if (!std::strcmp(option, "-c")) {
      categories = value;
    } else {
      path = value;
    }
  }

  auto asked = desktop::base::traceParseCategories(categories);
  capture.categories = asked & kKernelCategories;
  if (!capture.categories) {
    fprintf(stderr, "sample: -c names none of the categories the kernel records.\n");
    return usage(1);
  }
  if (asked != capture.categories) {
    fprintf(stderr, "sample: programs record the other categories named, not the kernel, so "
                    "they are left out.\n");
  }

  capture.output = fopen(path, "w");
  if (!capture.output) {
    fprintf(stderr, "sample: opening %s failed (%d).\n", path, errno);
    return 1;
  }
  fprintf(capture.output, "# sample: %g s of %s on %s\n", capture.seconds, categories,
          kArchitecture);

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "sample: could not create an executor.\n");
    fclose(capture.output);
    return 1;
  }

  printf("Recording for %g s...\n", capture.seconds);
  fflush(stdout);
  executor.spawn(::capture(executor, capture));
  executor.run();
  if (fclose(capture.output)) {
    fprintf(stderr, "sample: writing %s failed (%d).\n", path, errno);
    capture.result = 1;
  }

  if (!capture.result) {
    printf("Wrote %zu KB to %s. On the machine that built this system, from its checkout:\n",
           capture.bytes / 1024, path);
    printf("  tools/trace-report.py %s --symbols build/%s --kernel "
           "build/%s/kernel/production-Kernel.dbg\n",
           path, kArchitecture, kArchitecture);
    printf("(test-Kernel.dbg for a test build; --flame for folded stacks.)\n");
  }
  return capture.result;
}
