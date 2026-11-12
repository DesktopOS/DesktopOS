/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   lsdev
 *   Desktop Statistics Utilities
 **********************************************************/
#include "text.h"

#include <base/process.h>
#include <base/stats.h>
#include <cstdio>
#include <cstring>
#include <vector>

// Lists devices and their drivers.
//
// Only devices a driver claimed appear, since a device is named after its driver's declared class
// ("block/0" is the first device bound as a block device). Firmware-described devices no driver
// claims have no name to list under; that gap is outside this program's scope.
namespace {

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out, "usage: lsdev [-v] [class]\n");
  fprintf(out, "  -v  also show each device's identifiers\n");
  fprintf(out,
          "With a class, shows only devices of it: block, display, keyboard, pointer, entropy.\n");
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  auto verbose = false;
  const char *deviceClass = "";

  for (int argument = 1; argument < argc; ++argument) {
    if (!strcmp(argv[argument], "-v")) {
      verbose = true;
    } else if (!strcmp(argv[argument], "-h") || !strcmp(argv[argument], "--help")) {
      return usage(0);
    } else if (argv[argument][0] == '-') {
      fprintf(stderr, "lsdev: %s is not an option.\n", argv[argument]);
      return usage(1);
    } else {
      deviceClass = argv[argument];
    }
  }

  std::vector<desktop::stats::Device> devices;
  if (!desktop::stats::readDevices(devices, deviceClass)) {
    fprintf(stderr, "lsdev: could not read the device list.\n");
    return 1;
  }

  if (devices.empty()) {
    if (*deviceClass) {
      fprintf(stderr, "lsdev: nothing of class \"%s\" is bound.\n", deviceClass);
      return 1;
    }

    printf("Nothing is bound.\n");
    return 0;
  }

  printf("%-14s %-10s %-18s %5s  %s\n", "NAME", "CLASS", "REGISTERS", "IRQ", "DRIVER");

  for (const auto &device : devices) {
    char registers[32];
    if (device.registerSize) {
      snprintf(registers, sizeof(registers), "%llx+%llx",
               static_cast<unsigned long long>(device.registerAddress),
               static_cast<unsigned long long>(device.registerSize));
    } else {
      snprintf(registers, sizeof(registers), "-");
    }

    char interrupt[16];
    if (device.hasInterrupt) {
      snprintf(interrupt, sizeof(interrupt), "%u", device.interruptNumber);
    } else {
      snprintf(interrupt, sizeof(interrupt), "-");
    }

    printf("%-14s %-10s %-18s %5s  %s\n", device.name.c_str(), device.deviceClass.c_str(),
           registers, interrupt, device.driver.c_str());

    if (verbose) {
      printf("    %s", device.firmwareName.c_str());
      for (const auto &identifier : device.identifiers) {
        printf(" %s", identifier.c_str());
      }
      printf("\n");
    }
  }

  return 0;
}
