/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   battery
 *   Desktop Power Utilities
 **********************************************************/
#include <base/power.h>
#include <base/process.h>
#include <base/stats.h>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <optional>
#include <string_view>
#include <vector>

// Shows each battery's charge and what holds the machine awake, and with --sample measures the
// machine's draw over a period.
//
// A sample reports up to three figures. The mean of the firmware's present rate follows changes
// quickly but is whatever average the fuel gauge keeps, and some firmware never reports it while
// discharging. The drop in remaining energy over the whole period is the gauge's own count of what
// was used, but the gauge reports in coarse steps, so the drop between the first and last step seen
// is more accurate once there are several. See services/power.md.
//
// With --package it reads the processor's energy counters instead, which give the package's power
// within a second, on AC as well as battery. The package is the processor alone, not the display,
// memory, storage or radios; where the processor also counts its cores together, its GPU, the
// memory or the platform (the whole machine as its power supply sees it), those get columns too.
// See kernel/energy.md.
namespace {
using desktop::power::Battery;

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: battery [--package] [--sample SECONDS] [--every SECONDS]\n");
  fprintf(out, "  Shows each battery's charge and the rate it is charging or discharging at, and\n"
               "  what keeps the machine or the screen awake.\n");
  fprintf(out, "  --package         the processor's power from its energy counters, and the\n"
               "                    cores', GPU's, memory's and machine's where it counts them\n");
  fprintf(out,
          "  --sample SECONDS  read for this long, one line per reading, then the average draw\n");
  fprintf(out, "  --every SECONDS   time between readings while sampling (default 10; 1 with\n"
               "                    --package, which reads once unless sampling)\n");
  return status;
}

// The firmware states figures in mWh, or in mAh with a voltage to convert them by.
std::optional<double> milliwatts(const Battery &battery, uint32_t figure) {
  if (battery.milliwattHours) {
    return figure;
  }
  if (!battery.voltage) {
    return std::nullopt;
  }
  return static_cast<double>(figure) * battery.voltage / 1000;
}

double now() {
  timespec time{};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_nsec) / 1e9;
}

void pause(double seconds) {
  timespec time{};
  time.tv_sec = static_cast<time_t>(seconds);
  time.tv_nsec = static_cast<long>((seconds - static_cast<double>(time.tv_sec)) * 1e9);
  while (nanosleep(&time, &time) != 0) {
  }
}

const char *state(const Battery &battery) {
  if (battery.charging) {
    return "charging";
  }
  if (battery.discharging) {
    return "discharging";
  }
  return "idle";
}

// What keeps the machine or the screen awake, and for how long; nothing when nothing does.
void showHolders(const std::vector<desktop::power::Holder> &holders) {
  auto at = static_cast<uint64_t>(now() * 1e6);
  for (const auto &holder : holders) {
    auto minutes = (at > holder.since ? at - holder.since : 0) / 60'000'000;
    printf("%s (%llu min)\n", desktop::power::describe(holder).c_str(),
           static_cast<unsigned long long>(minutes));
  }
}

void show(const desktop::power::Status &status) {
  printf("AC adapter: %s\n", !status.acPresent ? "none" : (status.acOnline ? "online" : "offline"));

  for (const auto &battery : status.batteries) {
    if (!battery.installed) {
      printf("%s: empty\n", battery.path.c_str());
      continue;
    }

    printf("%s: %s %s, %s", battery.path.c_str(), battery.model.c_str(), battery.serial.c_str(),
           state(battery));
    if (battery.percent != 255) {
      printf(", %u%%", battery.percent);
    }
    printf("\n");

    const char *unit = battery.milliwattHours ? "mWh" : "mAh";
    printf("  remaining %u %s of %u (design %u)", battery.remaining, unit, battery.lastFull,
           battery.designCapacity);
    if (battery.voltage) {
      printf(", %.3f V", battery.voltage / 1000.0);
    }
    if (battery.cycles) {
      printf(", %u cycle%s", battery.cycles, (battery.cycles == 1) ? "" : "s");
    }
    printf("\n");

    if (auto rate = milliwatts(battery, battery.rate); rate && battery.rate) {
      printf("  rate %.2f W", *rate / 1000);
      if (battery.seconds) {
        printf(", %u:%02u remaining", battery.seconds / 3600, (battery.seconds / 60) % 60);
      }
      printf("\n");
    } else {
      printf("  rate unknown\n");
    }
  }
}

// The machine's total draw and remaining energy across installed batteries. The rate is absent if
// any battery that is charging or discharging reports its rate as unknown, as some firmware always
// does while discharging.
struct Totals {
  std::optional<double> rate;
  double remaining = 0;
};

// Nothing if no installed battery can state its remaining energy in mWh.
std::optional<Totals> total(const desktop::power::Status &status) {
  Totals totals;
  double rate = 0;
  bool rateKnown = true;
  bool any = false;
  for (const auto &battery : status.batteries) {
    if (!battery.installed) {
      continue;
    }
    auto remaining = milliwatts(battery, battery.remaining);
    if (!remaining) {
      return std::nullopt;
    }
    totals.remaining += *remaining;
    any = true;

    // Zero is how an unknown rate arrives; it is only a real zero for a battery doing neither.
    auto moving = battery.charging || battery.discharging;
    auto batteryRate = milliwatts(battery, battery.rate);
    if (!batteryRate || (moving && !battery.rate)) {
      rateKnown = false;
      continue;
    }
    // Charging is not draw. The rate's sign comes from the state bits, not the figure.
    rate += battery.charging ? -*batteryRate : *batteryRate;
  }
  if (!any) {
    return std::nullopt;
  }
  if (rateKnown) {
    totals.rate = rate;
  }
  return totals;
}

// When the remaining energy changed, and to what.
struct Change {
  double at = 0;
  double remaining = 0;
};

int sample(double duration, double every) {
  desktop::power::Status status;
  if (!desktop::power::readStatus(status)) {
    fprintf(stderr, "battery: no power service.\n");
    return 1;
  }
  if (status.acOnline) {
    fprintf(stderr, "battery: the AC adapter is online, so the batteries are not supplying the "
                    "machine; unplug it to measure draw.\n");
  }

  auto first = total(status);
  if (!first) {
    fprintf(stderr, "battery: no battery reports its remaining energy in mWh.\n");
    return 1;
  }

  printf("%8s %8s %12s\n", "seconds", "watts", "remaining");
  auto start = now();
  auto elapsed = 0.0;
  double rates = 0;
  int rated = 0;
  int readings = 0;
  auto last = *first;
  std::optional<Change> firstChange;
  std::optional<Change> lastChange;

  while (true) {
    if (last.rate) {
      printf("%8.0f %8.2f %8.0f mWh\n", elapsed, *last.rate / 1000, last.remaining);
      rates += *last.rate;
      ++rated;
    } else {
      printf("%8.0f %8s %8.0f mWh\n", elapsed, "unknown", last.remaining);
    }
    fflush(stdout);
    ++readings;

    if (elapsed + every > duration) {
      break;
    }
    pause(start + elapsed + every - now());
    elapsed = now() - start;

    status = {};
    if (!desktop::power::readStatus(status)) {
      fprintf(stderr, "battery: the power service stopped answering.\n");
      return 1;
    }
    auto reading = total(status);
    if (!reading) {
      fprintf(stderr, "battery: a battery stopped reporting its figures.\n");
      return 1;
    }
    // Only drops are steps. The gauge also makes small upward corrections, which mark no step
    // boundary; one 17 mWh rise on the HP laptop moved the start of the span by 140 s.
    if (reading->remaining < last.remaining) {
      lastChange = Change{elapsed, reading->remaining};
      if (!firstChange) {
        firstChange = lastChange;
      }
    }
    last = *reading;
  }

  if (rated) {
    printf("mean rate     %.2f W over %d of %d readings\n", rates / rated / 1000, rated, readings);
  } else {
    printf("mean rate     unknown: the firmware reports no rate\n");
  }

  if (elapsed > 0) {
    auto used = first->remaining - last.remaining;
    printf("energy used   %.0f mWh in %.0f s: %.2f W\n", used, elapsed, used / elapsed * 3.6);
  }

  // The gauge reports in steps, so the span above starts and ends partway through one. Between the
  // first and last step it counts whole steps, which is the better figure once there are several.
  if (firstChange && (lastChange->at > firstChange->at)) {
    auto used = firstChange->remaining - lastChange->remaining;
    auto span = lastChange->at - firstChange->at;
    printf("between steps %.0f mWh in %.0f s: %.2f W\n", used, span, used / span * 3.6);
  } else {
    printf("between steps fewer than two steps; sample for longer\n");
  }
  return 0;
}

// The microjoules between two readings, in watts over the seconds between them.
double watts(uint64_t before, uint64_t after, double seconds) {
  return static_cast<double>(after - before) / 1e6 / seconds;
}

// The figures an Energy reading has beyond the package, as a column name and a way to read each,
// so the columns can be chosen once from the first reading.
struct Column {
  const char *name;
  std::optional<uint64_t> desktop::stats::Energy::*figure;
};

constexpr Column kColumns[] = {
    {"cores", &desktop::stats::Energy::coresMicrojoules},
    {"graphics", &desktop::stats::Energy::graphicsMicrojoules},
    {"memory", &desktop::stats::Energy::memoryMicrojoules},
    {"platform", &desktop::stats::Energy::platformMicrojoules},
};

// Reads the energy every `every` seconds for `duration`, printing the package's power and each
// other figure's over each interval, then the means over the whole period.
int samplePackage(double duration, double every) {
  desktop::stats::Energy first;
  if (!desktop::stats::readEnergy(first)) {
    fprintf(stderr, "battery: no statistics service.\n");
    return 1;
  }
  if (!first.available) {
    fprintf(stderr, "battery: this processor has no energy counters.\n");
    return 1;
  }

  std::vector<const Column *> columns;
  printf("%8s %8s", "seconds", "package");
  for (const auto &column : kColumns) {
    if (first.*column.figure) {
      columns.push_back(&column);
      printf(" %8s", column.name);
    }
  }
  printf("\n");

  auto start = now();
  auto elapsed = 0.0;
  auto last = first;
  while (elapsed + every <= duration) {
    pause(start + elapsed + every - now());
    elapsed = now() - start;

    desktop::stats::Energy reading;
    if (!desktop::stats::readEnergy(reading) || !reading.available ||
        (reading.cores.size() != first.cores.size())) {
      fprintf(stderr, "battery: the energy counters stopped answering.\n");
      return 1;
    }

    // Against the kernel's clock rather than this loop's, which also counts the time to ask.
    auto span = static_cast<double>(reading.upMicroseconds - last.upMicroseconds) / 1e6;
    printf("%8.0f %6.2f W", elapsed,
           watts(last.packageMicrojoules, reading.packageMicrojoules, span));
    for (const auto *column : columns) {
      printf(" %6.2f W", watts((last.*column->figure).value_or(0),
                               (reading.*column->figure).value_or(0), span));
    }
    printf("\n");
    fflush(stdout);
    last = reading;
  }

  auto span = static_cast<double>(last.upMicroseconds - first.upMicroseconds) / 1e6;
  if (span <= 0) {
    return 0;
  }
  printf("package       %.1f J in %.0f s: %.2f W\n",
         static_cast<double>(last.packageMicrojoules - first.packageMicrojoules) / 1e6, span,
         watts(first.packageMicrojoules, last.packageMicrojoules, span));
  for (const auto *column : columns) {
    printf("%-13s %.2f W\n", column->name,
           watts((first.*column->figure).value_or(0), (last.*column->figure).value_or(0), span));
  }
  for (size_t index = 0; index < last.cores.size(); ++index) {
    printf("core of cpu %-2u %.2f W\n", last.cores[index].processor,
           watts(first.cores[index].microjoules, last.cores[index].microjoules, span));
  }
  return 0;
}

std::optional<double> seconds(const char *text) {
  char *end = nullptr;
  auto value = strtod(text, &end);
  if (!text[0] || *end || !(value > 0)) {
    return std::nullopt;
  }
  return value;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  std::optional<double> duration;
  std::optional<double> every;
  auto package = false;

  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];
    if (argument == "--help") {
      return usage(0);
    }
    if (argument == "--package") {
      package = true;
      continue;
    }
    if (((argument == "--sample") || (argument == "--every")) && (index + 1 < argc)) {
      auto value = seconds(argv[++index]);
      if (!value) {
        return usage(1);
      }
      if (argument == "--sample") {
        duration = value;
      } else {
        every = *value;
      }
      continue;
    }
    return usage(1);
  }

  if (package) {
    auto interval = every.value_or(1);
    return samplePackage(duration.value_or(interval), interval);
  }
  if (duration) {
    return sample(*duration, every.value_or(10));
  }

  desktop::power::Status status;
  if (!desktop::power::readStatus(status)) {
    fprintf(stderr, "battery: no power service.\n");
    return 1;
  }
  if (status.batteries.empty()) {
    printf("No battery.\n");
  } else {
    show(status);
  }
  showHolders(status.holders);
  return 0;
}
