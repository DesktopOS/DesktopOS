/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   battery
 *   Desktop Power Utilities
 **********************************************************/
#include <base/power.h>
#include <base/process.h>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <optional>
#include <string_view>

// Shows each battery's charge, and with --sample measures the machine's draw over a period.
//
// A sample reports two figures. The mean of the firmware's present rate follows changes quickly but
// is whatever average the fuel gauge keeps. The drop in remaining energy over the whole period is
// the gauge's own count of what was used, but its resolution is coarse, so it needs minutes to mean
// anything. See services/power.md.
namespace {
using desktop::power::Battery;

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: battery [--sample SECONDS] [--every SECONDS]\n");
  fprintf(out, "  Shows each battery's charge and the rate it is charging or discharging at.\n");
  fprintf(out,
          "  --sample SECONDS  read for this long, one line per reading, then the average draw\n");
  fprintf(out, "  --every SECONDS   time between readings while sampling (default 10)\n");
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

// The machine's total draw and remaining energy across installed batteries, or nothing if either
// cannot be stated in watts.
struct Totals {
  double rate = 0;
  double remaining = 0;
};

std::optional<Totals> total(const desktop::power::Status &status) {
  Totals totals;
  bool any = false;
  for (const auto &battery : status.batteries) {
    if (!battery.installed) {
      continue;
    }
    auto rate = milliwatts(battery, battery.rate);
    auto remaining = milliwatts(battery, battery.remaining);
    if (!rate || !remaining) {
      return std::nullopt;
    }
    // Charging is not draw. The rate's sign comes from the state bits, not the figure.
    totals.rate += battery.charging ? -*rate : *rate;
    totals.remaining += *remaining;
    any = true;
  }
  if (!any) {
    return std::nullopt;
  }
  return totals;
}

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
    fprintf(stderr, "battery: no battery reports its figures in watts.\n");
    return 1;
  }

  printf("%8s %8s %12s\n", "seconds", "watts", "remaining");
  auto start = now();
  auto elapsed = 0.0;
  double rates = 0;
  int readings = 0;
  auto last = *first;

  while (true) {
    printf("%8.0f %8.2f %8.0f mWh\n", elapsed, last.rate / 1000, last.remaining);
    fflush(stdout);
    rates += last.rate;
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
    last = *reading;
  }

  printf("mean rate     %.2f W over %d readings\n", rates / readings / 1000, readings);
  if (elapsed > 0) {
    auto used = first->remaining - last.remaining;
    printf("energy used   %.0f mWh in %.0f s: %.2f W\n", used, elapsed, used / elapsed * 3.6);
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
  double every = 10;

  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];
    if (argument == "--help") {
      return usage(0);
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

  if (duration) {
    return sample(*duration, every);
  }

  desktop::power::Status status;
  if (!desktop::power::readStatus(status)) {
    fprintf(stderr, "battery: no power service.\n");
    return 1;
  }
  if (status.batteries.empty()) {
    printf("No battery.\n");
    return 0;
  }
  show(status);
  return 0;
}
