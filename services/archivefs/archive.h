/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Boot archive
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <desktop/boot_archive.h>
#include <filesystem/format.h>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <string_view>
#include <vector>

// Builds a directory tree from the boot archive's flat table of absolute paths.
// File data is already mapped; reads need no device I/O.
namespace desktop::filesystem::archive {

// The mode of everything in the archive. See services/files.md#permissions.
constexpr uint16_t kArchiveMode = 0555;

// One directory entry. The same three fields as fat::Entry, so the listing and lookup helpers in
// entry.h serve both.
struct Entry {
  std::string name;
  uint64_t size = 0;
  Kind kind = Kind::kFile;

  // The archive records no times or attributes (see tools/mkbootarchive.py; its entries are a path,
  // an offset and a length), and has no symbolic links, so kind is never Kind::kSymlink. These
  // exist because listEntries() fills them for every backend. The time stays zero, meaning unknown,
  // and the mode is what the archive allows: anything may be read and run, and nothing written.
  uint16_t mode = kArchiveMode;
  uint64_t modified = 0;

  bool directory() const { return kind == Kind::kDirectory; }
  bool writable() const { return false; }

  // The node this names: an index into Tree::nodes for a directory, Tree::files for a file.
  size_t index = 0;

  // What stat() reports as st_ino. Directory and file indices are separate spaces (directory 1 and
  // file 1 differ), so they are interleaved into one numbering, offset from zero since zero means
  // unknown.
  uint64_t inode = 0;

  // The archive holds a file's bytes as they are, so they take its length.
  uint64_t allocated = 0;
};

// The combined numbering for the two index spaces above.
inline uint64_t inodeOf(size_t index, bool directory) {
  return (static_cast<uint64_t>(index) * 2) + (directory ? 1 : 2);
}

struct Node {
  std::vector<Entry> entries;
};

struct File {
  const void *data = nullptr;
  uint64_t size = 0;

  // What stat() reports as st_ino, from the same numbering as the entries.
  uint64_t inode = 0;
};

// The tree implied by the archive's paths, rooted at `root`.
//
// `root` is an absolute archive path rather than "/" because the archive's paths are absolute
// system paths: everything is under /Desktop, so mounting the archive's /Desktop at the namespace's
// /Desktop makes them match rather than nesting one inside the other.
class Tree {
public:
  // False if the archive fails to parse or the root does not exist.
  bool build(const BootArchive &archive, std::string_view root);

  const Node &node(size_t index) const { return nodes_[index]; }
  const File &file(size_t index) const { return files_[index]; }
  static constexpr size_t kRoot = 0;

private:
  // Finds or creates the directory `name` in node `parent` and returns its node.
  size_t directory(size_t parent, std::string_view name);

  std::vector<Node> nodes_;
  std::vector<File> files_;
};
} // namespace desktop::filesystem::archive
