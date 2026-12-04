/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reports what of the GPU is powered
 *   Desktop Applications
 **********************************************************/
#include <algorithm>
#include <base/process.h>
#include <base/stats.h>
#include <ctype.h>
#include <gpu/native.h>
#include <map>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <time.h>
#include <utility>
#include <vector>

namespace {

constexpr unsigned kSamplesPerSecond = 10;
// More rings and programs than these are not told apart.
constexpr size_t kMostRings = 8;
constexpr size_t kMostIdle = 128;
constexpr size_t kMostWork = 64;
// Where each of desktop_gpu_ring_idle's lengths ends, as printed.
constexpr const char *kLengthNames[DESKTOP_GPU_IDLE_LENGTHS] = {
    "under 0.1 ms", "0.5", "1", "2", "5", "10", "20", "longer"};
// The ring the per-second lines describe in full, as the driver names it.
constexpr const char *kGraphicsRing = "graphics ring";

// A program as the driver names it, without its directory, or "the driver" for its own work.
std::string programName(const char *application) {
  if (!*application) {
    return "the driver";
  }
  const char *slash = strrchr(application, '/');
  return slash && slash[1] ? slash + 1 : application;
}

// One ring's accounting in a sample, by program.
struct Ring {
  desktop_gpu_ring_state state = {};
  std::map<std::pair<std::string, std::string>, desktop_gpu_ring_idle> idle;
  std::map<std::string, desktop_gpu_ring_work> work;

  // The stretches it sat empty, and the work it ran, in all.
  uint64_t idleMicroseconds() const {
    uint64_t total = 0;
    for (const auto &[programs, times] : idle) {
      total += times.microseconds;
    }
    return total;
  }
  uint64_t idleCount() const {
    uint64_t total = 0;
    for (const auto &[programs, times] : idle) {
      total += times.count;
    }
    return total;
  }
  uint64_t workMicroseconds() const {
    uint64_t total = 0;
    for (const auto &[application, times] : work) {
      total += times.microseconds;
    }
    return total;
  }
  uint64_t submissions() const {
    uint64_t total = 0;
    for (const auto &[application, times] : work) {
      total += times.submissions;
    }
    return total;
  }
};

// One sample: the driver's, with each ring's accounting, in the driver's order.
struct Reading {
  desktop_gpu_power_reading sample = {};
  std::vector<Ring> rings;
  // When it was taken, in microseconds on the monotonic clock.
  uint64_t taken = 0;

  // The ring the driver calls `name`, or an empty one if it has none.
  const Ring &ring(const char *name) const {
    static const Ring none;
    for (const auto &each : rings) {
      if (!strcmp(each.state.name, name)) {
        return each;
      }
    }
    return none;
  }
};

uint64_t monotonicMicroseconds() {
  timespec now = {};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<uint64_t>(now.tv_sec) * 1000000 + static_cast<uint64_t>(now.tv_nsec) / 1000;
}

bool read(desktop_gpu *gpu, Reading &reading) {
  std::vector<desktop_gpu_ring_state> rings(kMostRings);
  std::vector<desktop_gpu_ring_idle> idle(kMostIdle);
  std::vector<desktop_gpu_ring_work> work(kMostWork);
  reading = {};
  reading.sample.rings = rings.data();
  reading.sample.ring_capacity = rings.size();
  reading.sample.idle = idle.data();
  reading.sample.idle_capacity = idle.size();
  reading.sample.work = work.data();
  reading.sample.work_capacity = work.size();
  if (desktop_gpu_power_sample(gpu, &reading.sample) < 0) {
    return false;
  }
  reading.taken = monotonicMicroseconds();
  for (size_t index = 0; index < std::min(reading.sample.ring_count, rings.size()); ++index) {
    reading.rings.push_back({rings[index], {}, {}});
  }
  for (size_t index = 0; index < std::min(reading.sample.idle_count, idle.size()); ++index) {
    if (idle[index].ring < reading.rings.size()) {
      reading.rings[idle[index].ring].idle[{idle[index].before, idle[index].after}] = idle[index];
    }
  }
  for (size_t index = 0; index < std::min(reading.sample.work_count, work.size()); ++index) {
    if (work[index].ring < reading.rings.size()) {
      reading.rings[work[index].ring].work[work[index].application] = work[index];
    }
  }
  reading.sample.rings = nullptr;
  reading.sample.idle = nullptr;
  reading.sample.work = nullptr;
  return true;
}

// A ring's idle time between two readings: what ended between them, less what of it came before
// the first, plus what of a stretch still going came before the second.
uint64_t idleBetween(const Ring &first, const Ring &second) {
  auto ended = second.idleMicroseconds() - first.idleMicroseconds();
  return ended - std::min(ended, first.state.idle_now) + second.state.idle_now;
}

// What the rings other than the graphics ring ran between two readings, as "; video decode ring:
// 60 submissions, mean 10.52 ms, busy 63%", for each that ran anything.
std::string otherRings(const Reading &first, const Reading &second) {
  std::string text;
  auto elapsed = second.taken - first.taken;
  for (const auto &ring : second.rings) {
    if (!strcmp(ring.state.name, kGraphicsRing)) {
      continue;
    }
    const auto &before = first.ring(ring.state.name);
    auto submissions = ring.submissions() - before.submissions();
    if (!submissions) {
      continue;
    }
    auto microseconds = ring.workMicroseconds() - before.workMicroseconds();
    char part[160];
    snprintf(part, sizeof(part), "; %s: %llu submissions, mean %.2f ms, busy %llu%%",
             ring.state.name, static_cast<unsigned long long>(submissions),
             static_cast<double>(microseconds) / 1000.0 / static_cast<double>(submissions),
             static_cast<unsigned long long>(elapsed ? microseconds * 100 / elapsed : 0));
    text += part;
  }
  return text;
}

// The clocks and load over a stretch of samples.
struct Summary {
  unsigned count = 0;
  unsigned graphicsLow = ~0u, graphicsHigh = 0;
  uint64_t graphicsSum = 0;
  unsigned fabricLow = ~0u, fabricHigh = 0;
  uint64_t fabricSum = 0;
  uint64_t busySum = 0;
  unsigned busyCount = 0;
  unsigned on = 0;
  unsigned queued = 0;
  unsigned queuedMost = 0;

  void add(const desktop_gpu_power_reading &sample, uint32_t pending) {
    ++count;
    graphicsLow = std::min(graphicsLow, sample.graphics_mhz);
    graphicsHigh = std::max(graphicsHigh, sample.graphics_mhz);
    graphicsSum += sample.graphics_mhz;
    fabricLow = std::min(fabricLow, sample.fabric_mhz);
    fabricHigh = std::max(fabricHigh, sample.fabric_mhz);
    fabricSum += sample.fabric_mhz;
    if (sample.busy >= 0) {
      busySum += static_cast<uint64_t>(sample.busy);
      ++busyCount;
    }
    on += sample.graphics_on ? 1 : 0;
    queued += pending ? 1 : 0;
    queuedMost = std::max(queuedMost, pending);
  }

  // "graphics 200-428 MHz (mean 348), fabric 400-1200 MHz (mean 610), busy 94%, on 100%, queued
  // 90% (at most 5)", without the fabric where the driver gives no fabric clock.
  std::string describe() const {
    if (!count) {
      return "no samples";
    }
    char busy[16] = "busy unknown";
    if (busyCount) {
      snprintf(busy, sizeof(busy), "busy %llu%%",
               static_cast<unsigned long long>(busySum / busyCount));
    }
    char fabric[64] = "";
    if (fabricHigh) {
      snprintf(fabric, sizeof(fabric), ", fabric %u-%u MHz (mean %llu)", fabricLow, fabricHigh,
               static_cast<unsigned long long>(fabricSum / count));
    }
    char text[256];
    snprintf(text, sizeof(text),
             "graphics %u-%u MHz (mean %llu)%s, %s, on %u%%, queued %u%% (at most %u)", graphicsLow,
             graphicsHigh, static_cast<unsigned long long>(graphicsSum / count), fabric, busy,
             on * 100 / count, queued * 100 / count, queuedMost);
    return text;
  }
};

// The package's, cores' and, where the processor counts it, the GPU's power between two readings of
// the energy counters, as ", package 5.1 W, cores 1.2 W, graphics 2.0 W", or nothing without
// counters.
std::string power(const desktop::stats::Energy &before, const desktop::stats::Energy &after) {
  if (!before.available || !after.available || (after.upMicroseconds <= before.upMicroseconds)) {
    return {};
  }
  auto seconds = static_cast<double>(after.upMicroseconds - before.upMicroseconds) / 1e6;
  auto watts = [seconds](uint64_t from, uint64_t to) {
    return static_cast<double>(to - from) / 1e6 / seconds;
  };

  auto format = [](double watts) {
    char text[24];
    snprintf(text, sizeof(text), "%.1f W", watts);
    return std::string(text);
  };
  std::string text =
      ", package " + format(watts(before.packageMicrojoules, after.packageMicrojoules));
  if (before.coresMicrojoules && after.coresMicrojoules) {
    text += ", cores " + format(watts(*before.coresMicrojoules, *after.coresMicrojoules));
  }
  if (before.graphicsMicrojoules && after.graphicsMicrojoules) {
    text += ", graphics " + format(watts(*before.graphicsMicrojoules, *after.graphicsMicrojoules));
  }
  return text;
}

void sleepMilliseconds(long milliseconds) {
  timespec duration = {milliseconds / 1000, (milliseconds % 1000) * 1000000};
  nanosleep(&duration, nullptr);
}

// The idle stretches and work of one ring that ended between two readings, by program, if it ran
// anything, which it returns.
bool printRing(const Ring &first, const Ring &last) {
  if (last.submissions() == first.submissions()) {
    return false;
  }
  std::string name = last.state.name;
  auto title = name;
  if (!title.empty()) {
    title[0] = static_cast<char>(toupper(static_cast<unsigned char>(title[0])));
  }

  printf("%s empty, by the program whose work ran last and the one whose submission ended it:\n",
         title.c_str());
  auto any = false;
  for (const auto &[programs, times] : last.idle) {
    auto found = first.idle.find(programs);
    auto count = times.count - (found != first.idle.end() ? found->second.count : 0);
    if (!count) {
      continue;
    }
    any = true;
    auto microseconds =
        times.microseconds - (found != first.idle.end() ? found->second.microseconds : 0);
    printf("  %s -> %s: %llu, mean %.2f ms, %llu ms in all;", programName(times.before).c_str(),
           programName(times.after).c_str(), static_cast<unsigned long long>(count),
           static_cast<double>(microseconds) / 1000.0 / static_cast<double>(count),
           static_cast<unsigned long long>(microseconds / 1000));
    for (size_t bucket = 0; bucket < DESKTOP_GPU_IDLE_LENGTHS; ++bucket) {
      auto lengths =
          times.lengths[bucket] - (found != first.idle.end() ? found->second.lengths[bucket] : 0);
      printf(" %s %llu%s", kLengthNames[bucket], static_cast<unsigned long long>(lengths),
             (bucket + 1 < DESKTOP_GPU_IDLE_LENGTHS) ? "," : "\n");
    }
  }
  if (!any) {
    printf("  never\n");
  }

  printf("Work on the %s, as its driver counts it:\n", name.c_str());
  for (const auto &[application, times] : last.work) {
    auto found = first.work.find(application);
    auto submissions =
        times.submissions - (found != first.work.end() ? found->second.submissions : 0);
    if (!submissions) {
      continue;
    }
    auto microseconds =
        times.microseconds - (found != first.work.end() ? found->second.microseconds : 0);
    printf("  %s: %llu submissions, mean %.2f ms, %llu ms in all\n",
           programName(times.application).c_str(), static_cast<unsigned long long>(submissions),
           static_cast<double>(microseconds) / 1000.0 / static_cast<double>(submissions),
           static_cast<unsigned long long>(microseconds / 1000));
  }
  return true;
}

// Samples ten times a second for `seconds`, printing a line each second, and then how the clocks
// were spread and what each ring that ran anything did, by program.
int watch(desktop_gpu *gpu, unsigned seconds) {
  Reading first;
  if (!read(gpu, first)) {
    fprintf(stderr, "gpupower: the driver gives no samples.\n");
    return 1;
  }
  desktop::stats::Energy start;
  auto counted = desktop::stats::readEnergy(start) && start.available;
  auto lastEnergy = start;

  Summary whole;
  std::map<unsigned, unsigned> graphics;
  std::map<unsigned, unsigned> fabric;
  auto previous = first;
  Reading reading;
  for (unsigned second = 0; second < seconds; ++second) {
    Summary part;
    for (unsigned index = 0; index < kSamplesPerSecond; ++index) {
      sleepMilliseconds(1000 / kSamplesPerSecond);
      if (!read(gpu, reading)) {
        fprintf(stderr, "gpupower: the driver gave no sample.\n");
        return 1;
      }
      auto pending = reading.ring(kGraphicsRing).state.pending;
      part.add(reading.sample, pending);
      whole.add(reading.sample, pending);
      ++graphics[(reading.sample.graphics_mhz + 50) / 100 * 100];
      ++fabric[reading.sample.fabric_mhz];
    }

    std::string watts;
    desktop::stats::Energy energy;
    if (counted && desktop::stats::readEnergy(energy)) {
      watts = power(lastEnergy, energy);
      lastEnergy = energy;
    }
    const auto &ring = reading.ring(kGraphicsRing);
    const auto &before = previous.ring(kGraphicsRing);
    printf("%3u s: %s, idle %llu ms in %llu stretches%s%s\n", second + 1, part.describe().c_str(),
           static_cast<unsigned long long>(idleBetween(before, ring) / 1000),
           static_cast<unsigned long long>(ring.idleCount() - before.idleCount()), watts.c_str(),
           otherRings(previous, reading).c_str());
    fflush(stdout);
    previous = reading;
  }

  const auto &ring = previous.ring(kGraphicsRing);
  const auto &before = first.ring(kGraphicsRing);
  printf("All:   %s, idle %llu ms in %llu stretches%s%s\n", whole.describe().c_str(),
         static_cast<unsigned long long>(idleBetween(before, ring) / 1000),
         static_cast<unsigned long long>(ring.idleCount() - before.idleCount()),
         counted ? power(start, lastEnergy).c_str() : "", otherRings(first, previous).c_str());
  printf("Graphics clock, to the nearest 100 MHz:");
  for (auto [clock, count] : graphics) {
    printf(" %u: %u%%", clock, count * 100 / whole.count);
  }
  printf("\n");
  if (whole.fabricHigh) {
    printf("Fabric clock:");
    for (auto [clock, count] : fabric) {
      printf(" %u: %u%%", clock, count * 100 / whole.count);
    }
    printf("\n");
  }
  auto ran = false;
  for (const auto &each : previous.rings) {
    ran = printRing(first.ring(each.state.name), each) || ran;
  }
  if (!ran) {
    printf("No ring ran any work.\n");
  }
  return 0;
}
} // namespace

// Prints what the GPU's driver says is powered, what keeps it on and how it is clocked, to tell
// what is drawing power while the processor's cores are idle (battery --package). `gpupower watch
// [seconds]` samples the clocks and load instead, for ten seconds unless told otherwise. Reads the
// first GPU the AMD or Intel driver serves, and exits with 2 where there is none, as under QEMU.
int main(int argc, char *argv[], char *[]) {
  auto *gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_AMDGPU_NATIVE);
  if (!gpu) {
    gpu = desktop_gpu_open(DESKTOP_GPU_PROTOCOL_XE_NATIVE);
  }
  if (!gpu) {
    fprintf(stderr, "gpupower: no AMD or Intel GPU is being served.\n");
    return 2;
  }

  if ((argc >= 2) && !strcmp(argv[1], "watch")) {
    auto seconds = (argc >= 3) ? strtoul(argv[2], nullptr, 10) : 10ul;
    if (!seconds || (seconds > 3600)) {
      fprintf(stderr, "gpupower: watch for 1 to 3600 seconds.\n");
      desktop_gpu_close(gpu);
      return 1;
    }
    auto result = watch(gpu, static_cast<unsigned>(seconds));
    desktop_gpu_close(gpu);
    return result;
  }
  if (argc >= 2) {
    fprintf(stderr, "usage: gpupower [watch [seconds]]\n");
    desktop_gpu_close(gpu);
    return 1;
  }

  char report[1024];
  auto length = desktop_gpu_power_report(gpu, report, sizeof(report));
  desktop_gpu_close(gpu);
  if (length < 0) {
    fprintf(stderr, "gpupower: the driver has no report to give.\n");
    return 1;
  }

  fputs(report, stdout);
  return 0;
}
