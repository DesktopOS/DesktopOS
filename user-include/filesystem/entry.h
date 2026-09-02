/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Directory entries
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <filesystem/name.h>
#include <stdint.h>
#include <string>
#include <vector>

// What every backend's directories have in common.
//
// A backend decides what a name costs to open -- the FAT one walks a cluster chain and waits for a
// disk, the archive one indexes memory that is already mapped -- but what a directory *is* does not
// vary: a list of names, each with a size and a flag saying whether it is another directory. So
// listing one and finding a name in one are written once here, and each backend supplies only the
// part that differs.
namespace desktop::filesystem {

// How many entries one list() answers with. A message is bounded and a directory is not.
constexpr uint32_t kListBatch = 64;

// Fills a Directory::list reply from `entries`, starting at `cursor`. False when the cursor names a
// position that is not in the directory, which is the caller having invented one rather than having
// been given it.
//
// `readOnly` is the mount's answer, which every entry carries as well as its own: what a caller
// asks is whether writing would work, and a file's own mark says nothing about a volume that
// refuses everything.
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
    // Through the builder's own type rather than by naming the generated one, which is not visible
    // where this template is written. The schema's Kind and Entry's are the same three values in
    // the same order.
    listed[index].setKind(static_cast<decltype(listed[index].getKind())>(entry.kind));
    listed[index].setExecutable(entry.executable);
    listed[index].setModified(entry.modified);
    listed[index].setReadOnly(readOnly || entry.readOnly);
    listed[index].setInode(entry.inode);
  }

  results.setNext(cursor + count);
  results.setMore(cursor + count < entries.size());
  return true;
}

// A volume cannot hold two names that differ only in case -- the format forbids it, which is what
// makes matching them case insensitive in the first place -- so the first that matches is the only
// one that can.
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
