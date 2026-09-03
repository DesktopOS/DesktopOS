/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   FAT32 as a file system format
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "fat.h"

#include <filesystem/format.h>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace desktop::filesystem {

// FAT32, said in the terms library/filesystem asks for.
//
// The decoding is all in fat.cpp and does no reading; this does the reading and no decoding. That
// split is what keeps the awaits in one file and the byte layout in the other, and it is the reason
// a second format is a second file of the same shape rather than a second copy of everything above
// it.
//
// A file's inode here is its first cluster, which is what a directory record holds and what the
// chain is walked from. A file of no length is written with no first cluster and so has inode zero;
// every one of them shares a cache entry, which costs a page of zeroes nobody reads.
class FatFormat : public Format {
public:
  const char *name() const override { return "FAT32"; }

  base::Async<bool> probe(Reader &reader) override;
  const std::string &label() const override { return label_; }
  const std::string &identifier() const override { return identifier_; }
  Inode root() const override { return geometry_.rootCluster; }

  base::Async<bool> list(Reader &reader, Inode directory, std::vector<Entry> &into) override;
  base::Async<bool> space(Reader &reader, Space &into) override;
  base::Async<Extent> extent(Reader &reader, Inode file, uint64_t offset) override;

  base::Async<bool> allocate(Reader &reader, Inode directory, const std::string &name,
                             uint64_t offset, uint64_t length, uint64_t modified,
                             Entry &into) override;
  base::Async<bool> truncate(Reader &reader, Inode directory, const std::string &name,
                             uint64_t size, uint64_t modified, Entry &into) override;
  base::Async<bool> setModified(Reader &reader, Inode directory, const std::string &name,
                                uint64_t modified, Entry &into) override;
  base::Async<bool> create(Reader &reader, Inode directory, const std::string &name,
                           bool isDirectory, uint64_t modified, Entry &into) override;
  base::Async<bool> remove(Reader &reader, Inode directory, const std::string &name) override;
  base::Async<bool> rename(Reader &reader, Inode directory, const std::string &name,
                           const std::string &to, Entry &into) override;

private:
  // The clusters something occupies, in order.
  //
  // **Shared rather than pointed at.** Every caller here holds what it got back across a disk read,
  // and this service answers several requests at once -- so a chain the cache dropped or replaced
  // while somebody was reading it would be a chain that went away under them. A reference keeps it
  // alive for exactly as long as anybody is still using it, and forgetting one only means the cache
  // stops handing it out.
  using Chain = std::shared_ptr<const std::vector<uint32_t>>;

  // One record of a directory, found by name: which records it occupies and what it says.
  struct Located {
    fat::Entry entry;
    bool found = false;
  };

  // Reads a directory and finds one name in it, keeping where its records are. The scan is the same
  // one list() does, and it is done again rather than cached because a listing is a snapshot and
  // this is about to change what it saw.
  base::Async<Located> locate(Reader &reader, Inode directory, const std::string &name);

  // Reads, changes and writes back the run of records at `first`, a block at a time. `edit` is
  // handed each record of the run in turn.
  base::Async<bool> editRecords(Reader &reader, Chain chain, uint32_t first, uint32_t count,
                                const std::function<void(uint8_t *, uint32_t)> &edit);

  // The entry at a cluster, and writing one. Reading is what a chain walk does; writing mirrors the
  // change to every copy of the table, because a volume carries more than one so that a torn write
  // can be recovered from and that only works if every write reaches all of them.
  base::Async<bool> setEntry(Reader &reader, uint32_t cluster, uint32_t value);

  // How many clusters the table says are free, counted once and kept.
  //
  // Scanned lazily rather than at mount, because df is the only caller and a mount that never gets
  // asked should not pay for it. Kept afterwards and maintained as clusters move, so the scan
  // happens once per mount at most.
  base::Async<bool> countFree(Reader &reader);
  uint64_t freeClusters_ = 0;
  bool countedFree_ = false;

  // A cluster nothing is using, taken and marked as the end of a chain. Zero when the volume is
  // full.
  base::Async<uint32_t> takeCluster(Reader &reader);

  // Gives a run of clusters back, starting at `from` and following the chain to its end.
  base::Async<bool> freeChain(Reader &reader, uint32_t from);

  // Makes a file's chain at least `clusters` long, extending it from wherever it ends. `first` is
  // its first cluster on the way in and on the way out, which is not the same number for a file
  // that had none.
  base::Async<bool> extendChain(Reader &reader, uint32_t &first, size_t clusters);

  // The two records every subdirectory begins with, naming itself and its parent. Nothing here
  // reads them -- a directory handle is the capability and there is nothing for ".." to mean -- but
  // a directory without them is one every other system calls corrupt.
  base::Async<bool> makeDotRecords(Reader &reader, uint32_t cluster, Inode parent,
                                   uint64_t modified);

  // Writes the free-cluster hints back, when the volume carries any. A wrong hint costs a search
  // that starts in the wrong place and nothing else, so a failure here is not a failure to write.
  base::Async<bool> saveHints(Reader &reader);

  // A short name nothing in `directory` already answers to, and the long records that go with it
  // when the name is not one a short record can carry on its own.
  base::Async<bool> nameFor(Reader &reader, Inode directory, const std::string &name,
                            fat::Name &into);

  // Where a name's records will go: a run of `count` free records in `directory`, growing it by a
  // cluster when there is nowhere they fit. Answers with the record index, or the directory's own
  // length when it could not be grown.
  base::Async<bool> makeRoom(Reader &reader, Inode directory, unsigned count, uint32_t &first);

  // The chain a file or directory occupies, walked once and kept. Forgotten when it changes,
  // because what it describes has moved.
  base::Async<Chain> chainOf(Reader &reader, Inode file);
  void forgetChain(Inode file);

  fat::Geometry geometry_;
  std::string label_;
  std::string identifier_;
  std::vector<std::pair<Inode, Chain>> chains_;

  // What the volume last said about its free space, and whether anything has changed it since.
  fat::FreeHints hints_;
  bool hintsRead_ = false;
  bool hintsDirty_ = false;
};
} // namespace desktop::filesystem
