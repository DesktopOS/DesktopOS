/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 **********************************************************/
#include <atomic>
#include <base/log.h>
#include <base/trace.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <vector>

// How descriptor operations from several threads of one process scale: the same work from one
// thread and from four, each on descriptors and names of its own, so nothing they share but the C
// library's descriptor table could make them wait for each other. See
// services/files.md#libc-descriptors-and-concurrency.
namespace desktop::descriptors_test {
namespace {

constexpr const char *kRoot = "/tmp/descriptor-benchmark";
constexpr int kThreads = 4;
constexpr size_t kFileSize = 256 * 1024;
constexpr size_t kReadSize = 16 * 1024;
constexpr size_t kWriteSize = 512;

// How long each measurement runs. Long enough for thread start-up to be noise under TCG, short
// enough that the suite does not notice.
constexpr uint64_t kMeasureMicroseconds = 200 * 1000;

uint64_t now() {
  timespec time = {};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return static_cast<uint64_t>(time.tv_sec) * 1000000 + static_cast<uint64_t>(time.tv_nsec) / 1000;
}

std::string fileFor(int thread) { return std::string(kRoot) + "/file" + std::to_string(thread); }

// One workload: what each thread opens beforehand, and one operation, which returns false on
// failure.
struct Workload {
  const char *name;
  const char *trace;
  int (*prepare)(int thread);
  bool (*operate)(int descriptor, int thread, char *buffer);
};

int openFile(int thread) { return open(fileFor(thread).c_str(), O_RDONLY); }

// A read of a regular file, which is a copy out of its mapped pages and no message.
bool readFile(int descriptor, int, char *buffer) {
  auto got = read(descriptor, buffer, kReadSize);
  if (got == 0) {
    return lseek(descriptor, 0, SEEK_SET) == 0;
  }
  return got > 0;
}

int openNothing(int) { return -1; }

// A walk to a name: a message per component to the namespace and the file system.
bool statFile(int, int thread, char *) {
  struct stat about = {};
  return stat(fileFor(thread).c_str(), &about) == 0;
}

int openNull(int) { return open("/dev/null", O_WRONLY); }

// A write to a device, which is one Stream message to the device file system.
bool writeDevice(int descriptor, int, char *buffer) {
  return write(descriptor, buffer, kWriteSize) == static_cast<ssize_t>(kWriteSize);
}

const Workload kWorkloads[] = {
    {"file reads", "descriptorFileReadsScaling", openFile, readFile},
    {"stats", "descriptorStatsScaling", openNothing, statFile},
    {"device writes", "descriptorDeviceWritesScaling", openNull, writeDevice},
};

// Runs `workload` on `threads` threads at once for kMeasureMicroseconds, and returns how many
// operations completed per second, or zero if any failed.
uint64_t measure(const Workload &workload, int threads) {
  std::atomic<int> ready{0};
  std::atomic<bool> go{false};
  std::atomic<bool> failed{false};
  std::atomic<uint64_t> operations{0};
  std::atomic<uint64_t> deadline{0};

  std::vector<std::thread> running;
  for (int thread = 0; thread < threads; ++thread) {
    running.emplace_back([&, thread] {
      auto descriptor = workload.prepare(thread);
      std::vector<char> buffer(kReadSize, 'd');

      ready.fetch_add(1);
      while (!go.load(std::memory_order_acquire)) {
        sched_yield();
      }

      uint64_t done = 0;
      auto until = deadline.load(std::memory_order_acquire);
      while (now() < until) {
        if (!workload.operate(descriptor, thread, buffer.data())) {
          desktop::base::logError("Descriptor benchmark: an operation of %s failed with errno %d.",
                                  workload.name, errno);
          failed.store(true);
          break;
        }
        ++done;
      }

      operations.fetch_add(done);
      if (descriptor >= 0) {
        close(descriptor);
      }
    });
  }

  while (ready.load() != threads) {
    sched_yield();
  }
  auto started = now();
  deadline.store(started + kMeasureMicroseconds, std::memory_order_release);
  go.store(true, std::memory_order_release);
  for (auto &thread : running) {
    thread.join();
  }
  auto took = now() - started;

  if (failed.load() || !took) {
    return 0;
  }
  return operations.load() * 1000000 / took;
}

bool makeFiles() {
  if ((mkdir(kRoot, 0755) != 0) && (errno != EEXIST)) {
    desktop::base::logError("Descriptor benchmark: making %s failed with errno %d.", kRoot, errno);
    return false;
  }

  std::vector<char> contents(kFileSize, 'f');
  for (int thread = 0; thread < kThreads; ++thread) {
    auto descriptor = open(fileFor(thread).c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (descriptor < 0) {
      desktop::base::logError("Descriptor benchmark: creating a file failed with errno %d.", errno);
      return false;
    }
    auto wrote = write(descriptor, contents.data(), contents.size());
    close(descriptor);
    if (wrote != static_cast<ssize_t>(contents.size())) {
      desktop::base::logError("Descriptor benchmark: filling a file failed with errno %d.", errno);
      return false;
    }
  }
  return true;
}

void removeFiles() {
  for (int thread = 0; thread < kThreads; ++thread) {
    (void)unlink(fileFor(thread).c_str());
  }
  (void)rmdir(kRoot);
}
} // namespace
} // namespace desktop::descriptors_test

int benchmarkDescriptors() {
  using namespace desktop::descriptors_test;

  if (!makeFiles()) {
    removeFiles();
    return 1;
  }

  int failures = 0;
  for (const auto &workload : kWorkloads) {
    auto alone = measure(workload, 1);
    auto together = measure(workload, kThreads);
    if (!alone || !together) {
      ++failures;
      continue;
    }

    // Scaling in hundredths: 400 would be four threads doing four times the work of one.
    auto scaling = together * 100 / alone;

    // logInfo, as for the RPC benchmark, so this reaches the captured console at any level.
    desktop::base::logInfo("Descriptor benchmark: %s, %llu per second from one thread, %llu from "
                           "%d (%llu.%02llux).",
                           workload.name, static_cast<unsigned long long>(alone),
                           static_cast<unsigned long long>(together), kThreads,
                           static_cast<unsigned long long>(scaling / 100),
                           static_cast<unsigned long long>(scaling % 100));
    desktop::base::traceCounter(desktop::TraceCategory::kApp, workload.trace, scaling);
  }
  desktop::base::traceFlush();

  removeFiles();
  return failures;
}
