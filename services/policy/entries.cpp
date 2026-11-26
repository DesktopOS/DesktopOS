/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Launch entries applications keep for themselves
 *   Desktop Policy Service
 **********************************************************/
#include "entries.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace desktop::policy {
namespace {

size_t keptBy(const std::vector<loader::KeptEntry> &entries, std::string_view application) {
  return static_cast<size_t>(std::ranges::count_if(
      entries, [&](const loader::KeptEntry &entry) { return entry.application == application; }));
}
} // namespace

bool Entries::load(std::string_view text) {
  entries_.clear();
  std::vector<loader::KeptEntry> read;
  std::vector<std::string> problems;
  if (!loader::parseKeptEntries(text, read, problems)) {
    return false;
  }
  for (auto &entry : read) {
    std::string replaced;
    (void)add(std::move(entry), replaced);
  }
  return true;
}

std::string Entries::save() const { return loader::formatKeptEntries(entries_); }

Entries::Added Entries::add(loader::KeptEntry entry, std::string &replaced) {
  replaced.clear();
  for (auto &kept : entries_) {
    if ((kept.application == entry.application) && (kept.id == entry.id)) {
      replaced = std::move(kept.launch.icon);
      kept = std::move(entry);
      return Added::kReplaced;
    }
  }
  if (keptBy(entries_, entry.application) >= kPerApplication) {
    return Added::kFull;
  }
  entries_.push_back(std::move(entry));
  return Added::kAdded;
}

bool Entries::forget(std::string_view application, std::string_view id, std::string &icon) {
  auto found = std::ranges::find_if(entries_, [&](const loader::KeptEntry &entry) {
    return (entry.application == application) && (entry.id == id);
  });
  if (found == entries_.end()) {
    return false;
  }
  icon = std::move(found->launch.icon);
  entries_.erase(found);
  return true;
}

std::vector<loader::KeptEntry> Entries::of(std::string_view application) const {
  std::vector<loader::KeptEntry> found;
  std::ranges::copy_if(entries_, std::back_inserter(found), [&](const loader::KeptEntry &entry) {
    return entry.application == application;
  });
  return found;
}

bool Entries::uses(std::string_view icon) const {
  return !icon.empty() && std::ranges::any_of(entries_, [&](const loader::KeptEntry &entry) {
    return entry.launch.icon == icon;
  });
}
} // namespace desktop::policy
