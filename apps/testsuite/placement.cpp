/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include "children.h"

#include <base/commandline.h>
#include <base/log.h>
#include <base/system/process.h>
#include <base/system/vmar.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <vector>

// Where processes are placed: what the kernel places without being given an address starts at a
// random point in each process and stays below the half of the arena kept for images, and each
// program and library file is at the same address in every process that loads it, in that half.
// See library/address-randomization-proposal.md.
namespace desktop::placement_test {
namespace {

std::vector<RegionEntry> regionsOf(ProcessHandle process) {
  std::vector<RegionEntry> regions;
  RegionEntry entries[kMaxRegionBatch];
  uintptr_t after = 0;
  for (;;) {
    size_t count = kMaxRegionBatch;
    if (base::processRegions(process, after, entries, &count) != SystemCallError::kSuccess) {
      return {};
    }

    regions.insert(regions.end(), entries, entries + count);
    if (count < kMaxRegionBatch) {
      return regions;
    }
    after = entries[count - 1].start + entries[count - 1].size;
  }
}

const RegionEntry *labelled(const std::vector<RegionEntry> &regions, const char *label) {
  for (const auto &region : regions) {
    if (!strcmp(region.label, label)) {
      return &region;
    }
  }

  return nullptr;
}

// A child's labelled reservations, read while it is suspended before its first instruction: the
// Loader has placed its objects and stack, and nothing of its own has run.
int regionsOfChild(std::vector<RegionEntry> &into) {
  ChildOptions options;
  options.debug = true;
  return runTestSuiteChild("--placement=exit", 0, options, [&](LaunchedChild &child) {
    into = regionsOf(child.process);
    if (into.empty()) {
      base::logError("Placement: the child's regions could not be listed.");
      return 1;
    }
    return 0;
  });
}
} // namespace
} // namespace desktop::placement_test

int usePlacement() {
  using namespace desktop;
  using namespace desktop::placement_test;

  std::vector<RegionEntry> first;
  std::vector<RegionEntry> second;
  auto failures = regionsOfChild(first) + regionsOfChild(second);
  if (failures) {
    return failures;
  }

  auto firstStack = labelled(first, "stack");
  auto secondStack = labelled(second, "stack");
  if (!firstStack || !secondStack) {
    base::logError("Placement: a child has no stack among its regions.");
    return 1;
  }

  // The Loader reserves the first thread's stack without an address, so it is wherever the kernel's
  // automatic placement put it: below the image half, and somewhere else in each process unless
  // the boot option asks for the same layout every time.
  for (const auto *stack : {firstStack, secondStack}) {
    if (stack->start + stack->size > kUserImageStart) {
      base::logError("Placement: a stack at %llx is in the image half.",
                     static_cast<unsigned long long>(stack->start));
      ++failures;
    }
  }

  auto randomized = base::commandLineOption("aslr") != "0";
  if (randomized && (firstStack->start == secondStack->start)) {
    base::logError("Placement: two processes have their stacks at %llx.",
                   static_cast<unsigned long long>(firstStack->start));
    ++failures;
  }
  if (!randomized && (firstStack->start != secondStack->start)) {
    base::logError("Placement: with aslr=0, two processes have their stacks at %llx and %llx.",
                   static_cast<unsigned long long>(firstStack->start),
                   static_cast<unsigned long long>(secondStack->start));
    ++failures;
  }

  // The program and its libraries are where the Loader keeps each file, in the image half: the
  // same in both children and in the suite, which runs the same program.
  auto mine = regionsOf(kCurrentProcess);
  for (const char *name : {"TestSuite", "libbase.so", "libc++.so", "libbase-cpp.so"}) {
    auto here = labelled(mine, name);
    auto there = labelled(first, name);
    auto again = labelled(second, name);
    if (!here || !there || !again) {
      base::logError("Placement: %s is missing from a process's regions.", name);
      ++failures;
      continue;
    }

    if ((here->start != there->start) || (here->start != again->start)) {
      base::logError("Placement: %s is at %llx here but at %llx and %llx in two children.", name,
                     static_cast<unsigned long long>(here->start),
                     static_cast<unsigned long long>(there->start),
                     static_cast<unsigned long long>(again->start));
      ++failures;
    }

    if (here->start < kUserImageStart) {
      base::logError("Placement: %s is at %llx, below the image half.", name,
                     static_cast<unsigned long long>(here->start));
      ++failures;
    }
  }

  // An object whose addresses a process already holds is placed elsewhere for that process alone,
  // and works there. The suite opened the test plugin earlier, by soname and by path, so its base
  // is fixed. Both objects are labelled with its soname, and the one opened first is at the base.
  const RegionEntry *plugin = nullptr;
  for (const auto &region : mine) {
    if (!strcmp(region.label, "libtestplugin.so") && (region.start >= kUserImageStart)) {
      plugin = &region;
    }
  }
  if (!plugin) {
    base::logError("Placement: the suite has no libtestplugin.so at its file's base.");
    return failures + 1;
  }

  char argument[64];
  snprintf(argument, sizeof(argument), "--placement=collide:%llx",
           static_cast<unsigned long long>(plugin->start));
  failures += runTestSuiteChild(argument, 0, {}, {});

  return failures;
}

// The child half. `exit` has nothing to do, since everything to check was placed before it ran;
// `collide:<address>` holds the page at the address before opening the test plugin, whose base it
// is, and checks the plugin works where it was placed instead.
int placementChild(const char *mode) {
  using namespace desktop;
  using namespace desktop::placement_test;

  if (!strcmp(mode, "exit")) {
    return 0;
  }

  if (!strncmp(mode, "collide:", 8)) {
    constexpr size_t kPageSize = 0x1000;
    uintptr_t taken = strtoull(mode + 8, nullptr, 16);
    auto start = taken;
    VmarHandle held;
    if (base::vmarReserve(kCurrentAddressSpace, kPageSize, 0, &start, &held) !=
        SystemCallError::kSuccess) {
      base::logError("Placement: the plugin's first page at %llx could not be held.",
                     static_cast<unsigned long long>(taken));
      return 2;
    }

    auto plugin = dlopen("libtestplugin.so", RTLD_NOW);
    auto answer = plugin ? reinterpret_cast<int (*)()>(dlsym(plugin, "pluginAnswer")) : nullptr;
    if (!answer || (answer() != 42)) {
      base::logError("Placement: the plugin did not open or answer with its addresses taken.");
      return 3;
    }

    auto placed = labelled(regionsOf(kCurrentProcess), "libtestplugin.so");
    if (!placed || (placed->start == taken)) {
      base::logError("Placement: the plugin was not placed elsewhere.");
      return 4;
    }
    return 0;
  }

  desktop::base::logError("No placement mode named %s.", mode);
  return 1;
}
