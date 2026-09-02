/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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

// The boot archive as a directory tree.
//
// The archive is the one file system that is already in memory: the kernel hands it over as a
// pageset and <desktop/boot_archive.h> is a view over it that owns nothing. So nothing here reads,
// waits or allocates a buffer -- opening a file is finding an index and reading one is a memcpy out
// of a mapping that was made once at mount.
//
// **The archive has no directories.** Its entries are a flat table of absolute paths, and
// BootArchive::filesIn yields only the immediate *files* of a directory -- a subdirectory is never
// yielded, because there is no record of one to yield. filesIn("/Desktop") therefore returns
// nothing at all. That is what this file exists to fix: it walks the table once and builds the tree
// the paths imply, so that everything above it can treat the archive as a file system.
namespace desktop::filesystem::archive {

// One name in one directory. Deliberately the same three fields fat::Entry carries, so that the
// listing and lookup helpers in entry.h serve both.
struct Entry {
  std::string name;
  uint64_t size = 0;
  Kind kind = Kind::kFile;

  // The archive format records no times and no attributes -- see tools/mkbootarchive.py, whose
  // entries are a path, an offset and a length. These are here because listEntries() fills them
  // for every backend, and they stay zero because zero is what "unknown" is. It holds no symbolic
  // link either, so kind is never Kind::kSymlink.
  bool executable = false;
  uint64_t modified = 0;
  bool readOnly = false;

  bool directory() const { return kind == Kind::kDirectory; }

  // Which node this names, indexing Tree::nodes for a directory and Tree::files for a file.
  size_t index = 0;

  // What stat() reports as st_ino. The two index spaces are separate -- directory 1 and file 1 are
  // different things -- so they are interleaved into one numbering rather than handed out twice,
  // and shifted off zero because zero is the value that means "unknown".
  uint64_t inode = 0;
};

// The one numbering the two index spaces above share.
inline uint64_t inodeOf(size_t index, bool directory) {
  return (static_cast<uint64_t>(index) * 2) + (directory ? 1 : 2);
}

struct Node {
  std::vector<Entry> entries;
};

struct File {
  const void *data = nullptr;
  uint64_t size = 0;

  // What stat() reports as st_ino, from the same numbering the entries use.
  uint64_t inode = 0;
};

// The tree implied by the archive's paths, rooted at `root`.
//
// `root` is an absolute archive path rather than "/" because the archive's paths were written as
// absolute *system* paths: everything in it is under /Desktop, so mounting the archive's /Desktop
// at the namespace's /Desktop makes the two agree exactly rather than nesting one inside the other.
class Tree {
public:
  // False for an archive that will not parse or a root that names nothing.
  bool build(const BootArchive &archive, std::string_view root);

  const Node &node(size_t index) const { return nodes_[index]; }
  const File &file(size_t index) const { return files_[index]; }
  static constexpr size_t kRoot = 0;

private:
  // Finds or makes the directory `name` inside node `parent`, and answers which node it is.
  size_t directory(size_t parent, std::string_view name);

  std::vector<Node> nodes_;
  std::vector<File> files_;
};
} // namespace desktop::filesystem::archive
