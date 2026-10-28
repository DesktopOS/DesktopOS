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
#include <cstring>
#include <string>
#include <vector>

// Where processes are placed: what the kernel places without being given an address starts at a
// random point in each process and stays below the half of the arena kept for images. See
// library/address-randomization-proposal.md.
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

  return failures;
}

// The child half: everything to check was placed before it ran.
int placementChild(const char *mode) {
  if (!strcmp(mode, "exit")) {
    return 0;
  }

  desktop::base::logError("No placement mode named %s.", mode);
  return 1;
}
