/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   FAT32 as a file system format
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "fat.h"

#include <filesystem/format.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace desktop::filesystem {

// FAT32 in the terms library/filesystem uses.
//
// All decoding is in fat.cpp, which does no reading; this file reads and does no decoding. That
// keeps the awaits in one file and the byte layout in another, so a second format is a second file
// of the same shape rather than a copy of everything above it.
//
// A file's inode is its first cluster, which its directory record holds and its chain starts from.
// A zero-length file has no first cluster, so inode zero; all such files share a cache entry, which
// costs one unread page of zeros.
//
// Operations that modify the volume run one at a time (see changing_), and each writes a block of
// the allocation table once however many of its entries it changes. See services/storage.md, FAT,
// for the order of those writes and what a crash between them leaves.
class FatFormat : public Format {
public:
  const char *name() const override { return "FAT32"; }

  base::Async<bool> probe(Reader &reader) override;
  const std::string &label() const override { return label_; }
  const std::string &identifier() const override { return identifier_; }
  Inode root() const override { return geometry_.rootCluster; }

  base::Async<SystemCallError> list(Reader &reader, Inode directory,
                                    std::vector<Entry> &into) override;
  base::Async<bool> space(Reader &reader, Space &into) override;
  base::Async<Extent> extent(Reader &reader, Inode file, uint64_t offset) override;
  // Nothing but this volume changes what a file holds, so a reader going through one in order is
  // always read ahead: in fewer, larger device reads, the next while it reads the last, which a
  // USB stick or memory card, slow to answer each, gains most from.
  uint64_t readAhead(Inode) const override { return 4 * 1024 * 1024; }

  base::Async<bool> allocate(Reader &reader, const Place &file, uint64_t offset, uint64_t length,
                             uint64_t modified, Entry &into) override;
  base::Async<SystemCallError> truncate(Reader &reader, const Place &file, uint64_t size,
                                        uint64_t modified, Entry &into) override;
  base::Async<SystemCallError> setMode(Reader &reader, const Place &place, uint16_t mode,
                                       Entry &into) override;
  base::Async<SystemCallError> setModified(Reader &reader, const Place &place, uint64_t modified,
                                           Entry &into) override;
  base::Async<SystemCallError> create(Reader &reader, Inode directory, const std::string &name,
                                      bool isDirectory, uint16_t mode, uint64_t modified,
                                      Entry &into) override;
  base::Async<SystemCallError> remove(Reader &reader, Inode directory,
                                      const std::string &name) override;
  base::Async<SystemCallError> orphan(Reader &reader, Inode directory, const std::string &name,
                                      Inode &into) override;
  base::Async<bool> release(Reader &reader, Inode orphan) override;
  bool moves() const override { return true; }
  base::Async<SystemCallError> rename(Reader &reader, Inode directory, const std::string &name,
                                      Inode into, const std::string &to, bool replace,
                                      Entry &renamed, Inode &displaced) override;

  // Changed in the root directory's label record, which is made or deleted as it has to be, and in
  // the boot block's copy. See Format::setLabel.
  base::Async<SystemCallError> setLabel(Reader &reader, const std::string &label,
                                        uint64_t when) override;

  // Writes the free-cluster hints, which modifications only change in memory.
  base::Async<bool> commit(Reader &reader) override;

private:
  // The clusters an object occupies, in order.
  //
  // Shared rather than referenced: callers hold the result across disk reads, and this service
  // handles several requests at once, so a chain the cache dropped or replaced during a read would
  // disappear from under its reader. Shared ownership keeps it alive while in use; forgetting it
  // only stops the cache from returning it.
  using Chain = std::shared_ptr<const std::vector<uint32_t>>;

  // Allocation table blocks an operation is changing, by the first FAT copy's block number.
  // Entries are changed here and the changed blocks written together by writeTable. Ordered, so
  // consecutive blocks go to the device in one transfer.
  struct TableBlock {
    std::vector<uint8_t> bytes;
    bool changed = false;
  };
  using TableEdit = std::map<uint64_t, TableBlock>;

  // One directory entry found by name: the records it occupies and their contents.
  struct Located {
    fat::Entry entry;
    bool found = false;
  };

  // Reads a directory's records, up to its end, through `scanner`.
  base::Async<bool> scan(Reader &reader, Inode directory, fat::Scanner &scanner,
                         std::vector<fat::Entry> &into);

  // Reads a directory and finds one name, recording where its records are. Uses the same scan as
  // list(), repeated rather than cached, since a listing is a snapshot and the caller is about to
  // change it.
  base::Async<Located> locate(Reader &reader, Inode directory, const std::string &name);

  // A file orphan() removed the records of. Its clusters stay allocated until release(), and its
  // first cluster, length and time are kept here, since there is no record to keep them in.
  //
  // Nothing on the volume records one, so a volume stopped with one leaves its clusters marked used
  // and reachable from nothing, which a checker such as fsck.fat reclaims.
  struct Orphan {
    uint32_t cluster = 0;
    uint64_t size = 0;
    uint64_t modified = 0;
  };

  // Orphans by inode. An orphan's inode is a number from orphansMade_ with kOrphanInode set rather
  // than its first cluster, which a file with no clusters lacks and which changes when it gains
  // one. The bit is above every cluster number.
  std::map<Inode, Orphan> orphans_;
  uint64_t orphansMade_ = 0;
  static constexpr Inode kOrphanInode = Inode{1} << 63;

  // The first cluster a file's inode stands for: itself, or an orphan's, or none for an orphan
  // already released.
  uint32_t clusterOf(Inode file) const;

  // A file being changed, as allocate(), truncate() and setModified() find it: its record, or the
  // orphan its inode names. `entry` holds what either says, and for a record where it is.
  struct Target {
    fat::Entry entry;
    Orphan *orphan = nullptr;
    bool found = false;
  };

  base::Async<Target> target(Reader &reader, const Place &place);

  // Writes a file's first cluster, length and time into its record, where target() found it.
  base::Async<bool> writeRecord(Reader &reader, const Place &place, const Target &found,
                                uint32_t first, uint64_t size, uint64_t modified);

  // What allocate() and truncate() report, with the inode the file is known by afterwards.
  Entry entryOf(const Place &place, const Target &found, uint32_t first, uint64_t size,
                uint64_t modified) const;

  // The bytes the clusters holding `size` bytes of a file take. FAT has no holes.
  uint64_t clustersOf(uint64_t size) const {
    uint64_t perCluster = geometry_.bytesPerCluster();
    return (size + perCluster - 1) / perCluster * perCluster;
  }

  // Reads, modifies and writes back the run of records at `first`, a block at a time, passing each
  // record to `edit`.
  base::Async<bool> editRecords(Reader &reader, Chain chain, uint32_t first, uint32_t count,
                                const std::function<void(uint8_t *, uint32_t)> &edit);

  // Reads and writes FAT entries. Writes go to every FAT copy, since volumes keep several so torn
  // writes can be recovered, which only works if every write reaches all of them.
  base::Async<bool> setEntry(Reader &reader, uint32_t cluster, uint32_t value);

  // A table block in `edit`, read into it if it is not there yet. Null if the read failed.
  base::Async<TableBlock *> tableBlock(Reader &reader, TableEdit &edit, uint64_t block);

  // Writes the changed blocks of `edit` to every FAT copy, with `last` (if it changed) after all
  // the others: the one whose change makes the rest reachable.
  base::Async<bool> writeTable(Reader &reader, TableEdit &edit, uint64_t last);

  // Writes the listed blocks of `edit`, given in ascending order, to every FAT copy, each run of
  // consecutive blocks in one transfer.
  base::Async<bool> writeTableBlocks(Reader &reader, TableEdit &edit,
                                     const std::vector<uint64_t> &blocks);

  // The number of free clusters according to the FAT, counted once and cached.
  //
  // Counted on first request rather than at mount, since only df and allocation ask, and maintained
  // as clusters are allocated and freed, so the scan happens at most once per mount. Allocation
  // checks it first, so a request the volume cannot satisfy changes nothing.
  base::Async<bool> countFree(Reader &reader);
  uint64_t freeClusters_ = 0;
  bool countedFree_ = false;

  // Takes `count` unused clusters, cleared, as a chain of their own, and makes `after` (the last
  // cluster of an existing chain, or zero for none) point to the first of them. `taken` receives
  // them in order. Fails without changing the volume when it has fewer than `count` free.
  base::Async<bool> appendClusters(Reader &reader, uint32_t after, size_t count,
                                   std::vector<uint32_t> &taken);

  // Frees the chain starting at `from`.
  base::Async<bool> freeChain(Reader &reader, uint32_t from);

  // Extends a file's chain to at least `clusters` long. `first` is the file's first cluster on
  // entry and exit; the two differ for a file that had none.
  base::Async<bool> extendChain(Reader &reader, uint32_t &first, size_t clusters);

  // The two records every subdirectory starts with, naming itself and its parent. Nothing here
  // reads them (a directory handle is the capability, so ".." has no meaning), but other systems
  // consider a directory without them corrupt.
  base::Async<bool> makeDotRecords(Reader &reader, uint32_t cluster, Inode parent,
                                   uint64_t modified);

  // Reads the free-cluster hints, once. True even for a volume without them, which has nothing to
  // read; the hints are advisory.
  base::Async<bool> readHints(Reader &reader);

  // Writes the free-cluster hints back, if the volume has any. A wrong hint only affects where the
  // next search starts, so failure here does not fail the write.
  base::Async<bool> saveHints(Reader &reader);

  // A short name no entry in `directory` uses, plus the long records needed when the name cannot be
  // stored as a short name alone.
  base::Async<bool> nameFor(Reader &reader, Inode directory, const std::string &name,
                            fat::Name &into);

  // Where a name's records will go: a run of `count` free records in `directory`, growing it by as
  // many clusters as the run needs past its end. `first` receives the run's record index; false if
  // there is no room and the directory could not grow.
  base::Async<bool> makeRoom(Reader &reader, Inode directory, unsigned count, uint32_t &first);

  // The chain a file or directory occupies, walked once and cached. Kept up to date as it grows
  // and shrinks, and dropped when the object goes.
  base::Async<Chain> chainOf(Reader &reader, Inode file);
  void forgetChain(Inode file);

  // The cached chain of `file`, to change in place: the cache's own vector when nothing else holds
  // it, otherwise a copy that replaces it, so a holder's chain does not change under it. Null when
  // the chain is not cached.
  std::vector<uint32_t> *changeChain(Inode file);

  // Serializes the operations that modify the volume. They read the table, decide, and write, with
  // awaits in between, so two at once would take the same free cluster or the same free records.
  // Created on first use, since the executor comes with the reader.
  base::AsyncMutex &changing(Reader &reader);
  std::optional<base::AsyncMutex> changing_;

  fat::Geometry geometry_;
  std::string label_;
  bool labelRead_ = false;
  std::string identifier_;
  std::vector<std::pair<Inode, std::shared_ptr<std::vector<uint32_t>>>> chains_;

  // The volume's last reported free space, and whether it has changed since.
  fat::FreeHints hints_;
  bool hintsRead_ = false;
  bool hintsDirty_ = false;
};
} // namespace desktop::filesystem
