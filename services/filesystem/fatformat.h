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
  base::Async<Extent> extent(Reader &reader, Inode file, uint64_t offset) override;

private:
  // The clusters a file occupies, in order, walked once and kept.
  //
  // What that costs is four bytes per cluster of a file anything has opened, which at this volume's
  // cluster size is a megabyte of chain for every half gigabyte of file -- the trade to revisit
  // when there is a file that large, and the reason for the ceiling rather than a loop that trusts
  // the table. Kept rather than walked again because extent() is asked once per run of a read, and
  // a walk from the start each time would make reading a file quadratic in its length.
  base::Async<const std::vector<uint32_t> *> chainOf(Reader &reader, Inode file);

  fat::Geometry geometry_;
  std::string label_;
  std::string identifier_;
  std::vector<std::pair<Inode, std::vector<uint32_t>>> chains_;
};
} // namespace desktop::filesystem
