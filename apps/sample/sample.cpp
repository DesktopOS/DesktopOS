/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   sample
 *   Desktop Tracing Utility
 **********************************************************/
#include <algorithm>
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
#include <fcntl.h>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <unistd.h>

// Samples what every busy processor runs on the machine it runs on, for a few seconds, and writes
// the kernel's records to a file for tools/trace-report.py on the build machine: the kernel's
// `sample` category, switched on and off here rather than at boot, and read through the Logger
// rather than the log. See library/trace.md#sampling-a-running-system.
namespace {

constexpr double kDefaultSeconds = 5;
constexpr double kMostSeconds = 10;

// How often the buffers are read while recording. Each processor's holds 1 MiB, which a busy one
// recording scheduling as well as samples can fill in a few seconds; records it cannot hold are
// lost.
constexpr double kDrainSeconds = 1;

// The Logger answers a read with up to 48 KB of whole lines. One under half that took everything
// the buffers held when it began, so a read while recording goes on stops there rather than chasing
// what is recorded meanwhile.
constexpr size_t kPartial = 24 * 1024;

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

// What a capture of the default length with scheduling recorded comes to on a laptop with eight
// processors, so that holding it seldom reallocates.
constexpr size_t kExpectedBytes = 32 * 1024 * 1024;

// How much of the capture each write gives the file.
constexpr size_t kWriteBytes = 4 * 1024 * 1024;

struct Capture {
  uint64_t categories = 0;
  double seconds = kDefaultSeconds;

  // Everything read, held until recording has stopped and written to the file only then: writing
  // as it goes made thousands of small writes to the filesystem being measured (the C library's
  // stream buffer is 4 KB whatever setvbuf asks), which cost DesktopFs a tenth of its time in a
  // capture of a launch.
  std::string held;
  int result = 0;
};

// Takes what the kernel's buffers hold, appending it to `into`, or dropping it when `into` is null:
// until it is all taken once recording has stopped, or while it goes on (`going`), until a read
// takes less than kPartial. `first` has the kernel name the processes and threads alive first.
desktop::base::Async<bool> drain(desktop::rpc::Logger::Client &logger, bool first,
                                 std::string *into, bool going = false) {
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

    if (into) {
      into->append(reinterpret_cast<const char *>(data.begin()), data.size());
    }
    if (going && (data.size() < kPartial)) {
      co_return true;
    }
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
  ok = ok && (!(previous & kKernelCategories) || co_await drain(logger, false, nullptr));

  if (ok && (desktop::base::traceControl(previous | into.categories, nullptr) !=
             desktop::SystemCallError::kSuccess)) {
    fprintf(stderr, "sample: the kernel would not start recording.\n");
    ok = false;
  }

  if (ok) {
    // Read each second as well as at the end, so no processor's buffer fills. The first read also
    // names what is alive then, which the last cannot name if it has ended.
    auto first = true;
    for (auto left = into.seconds; ok && (left > 0);) {
      auto slice = std::min(left, kDrainSeconds);
      timespec wait{static_cast<time_t>(slice),
                    static_cast<long>((slice - static_cast<time_t>(slice)) * 1e9)};
      while (nanosleep(&wait, &wait) && (errno == EINTR)) {
      }
      left -= slice;
      if (left > 0) {
        ok = co_await drain(logger, first, &into.held, true);
        first = false;
      }
    }

    (void)desktop::base::traceControl(previous, nullptr);
    ok = ok && co_await drain(logger, true, &into.held);
  }

  into.result = ok ? 0 : 1;
  transport.stop();
  executor.stop();
}

// Writes all of `data` to `file`, a few megabytes a write.
bool writeAll(int file, const std::string &data) {
  for (size_t done = 0; done < data.size();) {
    auto written = write(file, data.data() + done, std::min(kWriteBytes, data.size() - done));
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    done += static_cast<size_t>(written);
  }
  return true;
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

  // Opened before recording, so a path that cannot be written fails at once rather than after it.
  auto output = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (output < 0) {
    fprintf(stderr, "sample: opening %s failed (%d).\n", path, errno);
    return 1;
  }

  char header[128];
  auto length = snprintf(header, sizeof(header), "# sample: %g s of %s on %s\n", capture.seconds,
                         categories, kArchitecture);
  capture.held.reserve(kExpectedBytes);
  capture.held.append(header, static_cast<size_t>(std::clamp(length, 0, int{sizeof(header) - 1})));

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "sample: could not create an executor.\n");
    close(output);
    return 1;
  }

  printf("Recording for %g s...\n", capture.seconds);
  fflush(stdout);
  executor.spawn(::capture(executor, capture));
  executor.run();
  if (!writeAll(output, capture.held) || close(output)) {
    fprintf(stderr, "sample: writing %s failed (%d).\n", path, errno);
    capture.result = 1;
  }

  if (!capture.result) {
    printf("Wrote %zu KB to %s. On the machine that built this system, from its checkout:\n",
           capture.held.size() / 1024, path);
    printf("  tools/trace-report.py %s --symbols build/%s --kernel "
           "build/%s/kernel/production-Kernel.dbg\n",
           path, kArchitecture, kArchitecture);
    printf("(test-Kernel.dbg for a test build; --flame for folded stacks.)\n");
  }
  return capture.result;
}
