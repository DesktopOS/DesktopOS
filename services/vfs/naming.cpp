/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

std::string mountPointName(std::string_view label, const std::vector<std::string> &taken) {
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

  if (!isTaken(taken, wanted)) {
    return wanted;
  }

  // From two, because the first of them is the name without a number. There is no ceiling worth
  // having: the loop ends when a name is free, and one always is.
  for (unsigned suffix = 2;; ++suffix) {
    auto candidate = wanted + " (" + std::to_string(suffix) + ")";
    if (!isTaken(taken, candidate)) {
      return candidate;
    }
  }
}
} // namespace desktop::vfs
