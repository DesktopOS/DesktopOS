/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   desktopfs as a file system format
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "desktopfs.h"

#include <filesystem/format.h>
#include <stdint.h>
#include <string>
#include <vector>

namespace desktop::filesystem {

// desktopfs, said in the terms library/filesystem asks for.
//
// The decoding is all in desktopfs.cpp and does no reading; this does the reading and no decoding,
// which is the split fat.h states and the reason a second format is a second file of this shape
// rather than a second copy of everything above it.
//
// An inode here is an object number, which is what a directory record holds and what the object
// table is indexed by. It is stable for the life of the object, which is what the cache in
// library/filesystem keys on.
//
// Read only so far. The write half is a transaction and a checkpoint -- see the phases at the end
// of services/storage.md -- and the refusing defaults on Format are what says so until then.
class DesktopFormat : public Format {
public:
  const char *name() const override { return "desktopfs"; }

  base::Async<bool> probe(Reader &reader) override;
  const std::string &label() const override { return label_; }
  const std::string &identifier() const override { return identifier_; }
  Inode root() const override { return desktopfs::kObjectRoot; }

  base::Async<bool> list(Reader &reader, Inode directory, std::vector<Entry> &into) override;
  base::Async<Extent> extent(Reader &reader, Inode file, uint64_t offset) override;
  base::Async<bool> readLink(Reader &reader, Inode link, std::string &into) override;

private:
  // What one object header lookup answers with. `found` is false for an object number this volume
  // does not hold, which a caller has to be able to tell from one whose header is all zeroes.
  struct Found {
    desktopfs::ObjectHeader header;
    bool found = false;
  };

  // Reads one filesystem block and checks it against the hash the pointer carried.
  //
  // Every read on this volume goes through here, which is what makes the tree a Merkle tree in
  // practice rather than only on paper: a block that does not match what named it is not returned,
  // so a walk cannot descend into whatever a bad sector holds.
  base::Async<bool> readBlock(Reader &reader, const desktopfs::Pointer &pointer, uint8_t *into);

  // The pointer to the data block at `index` of an object, walking the object's tree. A pointer
  // naming block zero is a hole.
  base::Async<bool> pointerAt(Reader &reader, const desktopfs::ObjectHeader &header, uint64_t index,
                              desktopfs::Pointer &into);

  // The whole of an object's bytes. Only used for things known to be small -- a directory, a
  // symlink target, an object table -- because a file's bytes are the page cache's business and
  // never this one's.
  base::Async<bool> readObject(Reader &reader, const desktopfs::ObjectHeader &header,
                               std::vector<uint8_t> &into);

  // The header of an object, out of the object table, remembered afterwards.
  base::Async<Found> headerOf(Reader &reader, Inode object);

  // Where the leaf node covering `index` is, and the pointers in it. Kept because a run of a file
  // is answered out of one leaf and the next question is usually about the next run of the same
  // file.
  base::Async<bool> leafFor(Reader &reader, const desktopfs::ObjectHeader &header, Inode object,
                            uint64_t index);

  // How many device blocks make one of this format's, and where one of this format's is.
  uint32_t perBlock_ = 0;
  uint64_t deviceBlock(uint64_t block) const { return block * perBlock_; }

  desktopfs::Superblock superblock_;
  desktopfs::Checkpoint checkpoint_;
  std::string label_;
  std::string identifier_;

  // The object table's headers, kept as they are read. A volume's headers are a few bytes each and
  // every extent() asks for one, so re-reading the table's tree per page would be the cost of the
  // read path.
  std::vector<std::pair<Inode, desktopfs::ObjectHeader>> headers_;

  // The last leaf walked to, and what it was a leaf of. One entry, because sequential reading of a
  // file asks about one leaf for a megabyte at a time and anything else is served by the walk.
  Inode leafObject_ = desktopfs::kObjectNone;
  uint64_t leafFirst_ = 0;
  uint64_t leafCount_ = 0;
  std::vector<desktopfs::Pointer> leaf_;
};
} // namespace desktop::filesystem
