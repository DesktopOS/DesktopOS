/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Directory entries
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <filesystem/mode.h>
#include <filesystem/name.h>
#include <stdint.h>
#include <string>
#include <vector>

// Directory operations common to every backend.
//
// Backends differ in what opening a name costs (FAT walks a cluster chain and waits on a disk; the
// archive indexes mapped memory), but a directory is always a list of names, each with a size and a
// directory flag. So listing and name lookup are written once here, and backends supply the rest.
namespace desktop::filesystem {

// Entries per list() reply. Messages are bounded; directories are not.
constexpr uint32_t kListBatch = 64;

// Fills a Directory::list reply from `entries`, starting at `cursor`. False if the cursor is not a
// position in the directory, meaning the caller invented it.
//
// `readOnly` is the mount's or the channel's setting, reported with every entry alongside the
// entry's own: callers want to know whether writing would work, and a file's mode says nothing
// about a read-only volume.
template <typename Results, typename Entries>
bool listEntries(Results results, const Entries &entries, uint32_t cursor, bool readOnly = false) {
  if (cursor > entries.size()) {
    return false;
  }

  auto remaining = static_cast<uint32_t>(entries.size()) - cursor;
  auto count = remaining < kListBatch ? remaining : kListBatch;

  auto listed = results.initEntries(count);
  for (uint32_t index = 0; index < count; ++index) {
    const auto &entry = entries[cursor + index];
    listed[index].setName(entry.name.c_str());
    listed[index].setSize(entry.size);
    // Cast through the builder's type, since the generated type is not visible here. The schema's
    // Kind and Entry's have the same three values in the same order.
    listed[index].setKind(static_cast<decltype(listed[index].getKind())>(entry.kind));
    listed[index].setMode(entry.mode);
    listed[index].setModified(entry.modified);
    listed[index].setReadOnly(readOnly || !entry.writable());
    listed[index].setInode(entry.inode);
    listed[index].setAllocated(entry.allocated);
  }

  results.setNext(cursor + count);
  results.setMore(cursor + count < entries.size());
  return true;
}

// A volume cannot hold two names differing only in case (the format forbids it, which is why
// matching is case-insensitive), so the first match is the only one.
template <typename Entries>
const auto *findEntry(const Entries &entries, const char *name, bool directory) {
  for (const auto &entry : entries) {
    if ((entry.directory() == directory) && filesystem::sameName(entry.name, name)) {
      return &entry;
    }
  }

  return decltype(&entries[0]){nullptr};
}
} // namespace desktop::filesystem
