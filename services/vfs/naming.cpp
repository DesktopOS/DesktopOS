/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Mount point naming
 *   Desktop Core Program
 **********************************************************/
#include "naming.h"

#include <filesystem/name.h>

namespace desktop::vfs {
namespace {

bool isTaken(const std::vector<std::string> &taken, std::string_view name) {
  for (const auto &already : taken) {
    if (filesystem::sameName(already, name)) {
      return true;
    }
  }

  return false;
}
} // namespace

std::string baseName(std::string_view label) {
  // Trimmed because a label is eleven bytes of a fixed field and what is in it is whatever was
  // written there; a name made of spaces is not a name.
  while (!label.empty() && (label.front() == ' ')) {
    label.remove_prefix(1);
  }

  while (!label.empty() && (label.back() == ' ')) {
    label.remove_suffix(1);
  }

  // A label carrying a path separator would name two directories rather than one, and there is no
  // escaping to fall back on: a mount point is one component.
  std::string wanted;
  for (auto character : label) {
    wanted.push_back((character == '/') ? '_' : character);
  }

  if (wanted.empty()) {
    wanted = kUntitled;
  }

  return wanted;
}

std::string mountPointName(std::string_view label, std::string_view qualifier, bool shared,
                           const std::vector<std::string> &taken) {
  auto wanted = baseName(label);
  if ((!shared || qualifier.empty()) && !isTaken(taken, wanted)) {
    return wanted;
  }

  // From two, because the first of them has no number. There is no ceiling worth having: the loop
  // ends when a name is free, and one always is.
  if (!qualifier.empty()) {
    auto qualified = wanted + " (" + std::string(qualifier) + ")";
    if (!isTaken(taken, qualified)) {
      return qualified;
    }

    for (unsigned suffix = 2;; ++suffix) {
      auto candidate = wanted + " (" + std::string(qualifier) + " " + std::to_string(suffix) + ")";
      if (!isTaken(taken, candidate)) {
        return candidate;
      }
    }
  }

  for (unsigned suffix = 2;; ++suffix) {
    auto candidate = wanted + " (" + std::to_string(suffix) + ")";
    if (!isTaken(taken, candidate)) {
      return candidate;
    }
  }
}
} // namespace desktop::vfs
