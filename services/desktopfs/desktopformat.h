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

// desktopfs I/O adapter for library/filesystem; desktopfs.cpp handles decoding.
// Inodes are stable object numbers used as cache keys. Writes use copy-on-write
// blocks and publish a new root through a checkpoint. See services/storage.md.
//
// Page fills run concurrently (Volume::State::serve spawns each one), so any call here can be
// interleaved with another at every co_await. State shared between calls -- objects_, leaf_ and an
// Object's block list -- is changed only after the last await of whatever computes it.
class DesktopFormat : public Format {
public:
  const char *name() const override { return "desktopfs"; }

  base::Async<bool> probe(Reader &reader) override;
  const std::string &label() const override { return label_; }
  const std::string &identifier() const override { return identifier_; }
  Inode root() const override { return desktopfs::kObjectRoot; }

  // A sealed volume, which is one nothing may write to. See the note on Format::readOnly.
  bool readOnly() const override { return superblock_.sealed(); }

  base::Async<bool> list(Reader &reader, Inode directory, std::vector<Entry> &into) override;
  base::Async<Extent> extent(Reader &reader, Inode file, uint64_t offset) override;
  base::Async<bool> readLink(Reader &reader, Inode link, std::string &into) override;
  base::Async<bool> fetch(Reader &reader, Inode file, uint64_t offset, uint64_t length,
                          uint8_t *into) override;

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
  base::Async<bool> wrote(Reader &reader, Inode file, uint64_t offset, const uint8_t *bytes,
                          uint64_t length) override;
  base::Async<bool> commit(Reader &reader) override;
  base::Async<bool> space(Reader &reader, Space &into) override;

  base::Async<bool> snapshot(Reader &reader, const std::string &name, uint64_t when) override;
  base::Async<bool> listSnapshots(Reader &reader, std::vector<std::string> &into) override;
  base::Async<bool> forgetSnapshot(Reader &reader, const std::string &name) override;

private:
  // One object as this holds it: what its header says, and where its data blocks are.
  //
  // The block list is read in only when something is about to change the object, because a reader
  // answers out of the leaf below and a file nobody writes to should not cost sixteen bytes a block
  // to have been looked at.
  struct Object {
    desktopfs::ObjectHeader header;
    std::vector<desktopfs::Pointer> blocks;
    bool loaded = false;
    bool dirty = false;

    // For a compressed object: how long each chunk is stored as, and where the first one begins.
    // Read once, because every fetch of the file needs it and it is the same table every time.
    std::vector<uint32_t> chunks;
    uint64_t chunksAt = 0;
    bool chunksLoaded = false;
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

  // Everything of an object's bytes, loading its block list on the way. Only used for things known
  // to be small -- a directory, a symlink target -- because a file's bytes are the page cache's
  // business and never this one's.
  base::Async<bool> readBytes(Reader &reader, Inode number, Object &object,
                              std::vector<uint8_t> &into);

  // Where the leaf node covering `index` is, and the pointers in it. Kept because a run of a file
  // is answered out of one leaf and the next question is usually about the next run of the same
  // file.
  base::Async<bool> leafFor(Reader &reader, const desktopfs::ObjectHeader &header, Inode object,
                            uint64_t index);

  // The object at a number, read in if this is the first time it was asked for. Null for one the
  // volume does not hold.
  base::Async<Object *> objectAt(Reader &reader, Inode number);

  // Makes sure an object's block list is in memory, which is what changing it needs.
  base::Async<bool> load(Reader &reader, Inode number, Object &object);

  // A directory's records, decoded. Answered out of what this holds, so a directory changed and not
  // yet committed reads as it will be.
  base::Async<bool> records(Reader &reader, Inode directory, std::vector<desktopfs::Record> &into);

  // Writes a directory's records back into the object, which is where create, remove and rename all
  // end up.
  base::Async<bool> setRecords(Reader &reader, Inode directory,
                               const std::vector<desktopfs::Record> &from);

  // One block nothing is using, marked used. Zero when the volume is full.
  //
  // A block this transaction freed is not among them: the previous checkpoint still points at it,
  // so handing it out now and then failing to commit would leave that checkpoint reading somebody
  // else's bytes. They become allocatable when the commit has completed and not before.
  uint64_t take();

  // Gives one back, when the commit that replaces it has been written.
  void give(uint64_t block);

  // Allocates `count` blocks without writing them, which is what the two objects whose contents
  // depend on the allocation itself need -- see commit().
  bool reserve(uint64_t count, std::vector<uint64_t> &into);

  // Writes one block and answers with the pointer to it.
  base::Async<bool> writeBlock(Reader &reader, uint64_t block, const uint8_t *bytes,
                               desktopfs::Pointer &into);

  // Builds the tree over an object's data blocks, into node blocks taken as it goes, and answers
  // with the depth and the root.
  base::Async<bool> buildTree(Reader &reader, const std::vector<desktopfs::Pointer> &data,
                              uint32_t &levels, desktopfs::Pointer &root);

  // The same, into node blocks reserved beforehand: what an object whose contents describe the
  // allocation cannot do any other way.
  base::Async<bool> buildTreeInto(Reader &reader, const std::vector<desktopfs::Pointer> &data,
                                  const std::vector<uint64_t> &nodes, uint32_t &levels,
                                  desktopfs::Pointer &root);

  // How many node blocks a tree over that many data blocks costs, and how deep it is.
  static uint64_t nodesFor(uint64_t blocks, uint32_t &levels);

  // Gives an object's old blocks back and forgets them, which is the second half of every change:
  // what a copy-on-write replaces is freed only once the thing that replaced it is written.
  void release(const std::vector<desktopfs::Pointer> &blocks);

  // Everything the walk of an object's tree touched, so that a tree being replaced can be given
  // back along with the data it named.
  base::Async<bool> collectNodes(Reader &reader, const desktopfs::ObjectHeader &header,
                                 std::vector<uint64_t> &into);

  // Every snapshot the volume holds, read out of the table the checkpoint names.
  base::Async<bool> readSnapshots(Reader &reader, std::vector<desktopfs::Snapshot> &into);

  // And writing them back, which is what taking one and forgetting one both end in.
  base::Async<bool> writeSnapshots(Reader &reader, const std::vector<desktopfs::Snapshot> &from);

  // Reads every block the volume is using and says whether they are what it was sealed with.
  base::Async<bool> verifySeal(Reader &reader);

  // Marks every block any live root can reach, and makes the free map say so.
  //
  // What replaces the incremental accounting once a snapshot exists: a block this transaction
  // stopped using may still be a snapshot's, and there is no way to know which without looking.
  // Reference counts are the other answer and are the part of btrfs that has been hardest to make
  // correct; this is O(the volume) and runs when a snapshot is dropped.
  base::Async<bool> sweep(Reader &reader);

  // A run of bytes out of what an object's tree holds, which is not the same as a run of the file
  // when the file is compressed.
  base::Async<bool> readStream(Reader &reader, Inode number, Object &object, uint64_t at,
                               uint64_t length, uint8_t *into);

  // The table at the front of a compressed object, read once and kept.
  base::Async<bool> readChunks(Reader &reader, Inode number, Object &object);

  // Everything one root can reach: the object table, every object in it, and their trees.
  base::Async<bool> markFrom(Reader &reader, const desktopfs::ObjectHeader &table,
                             std::vector<uint8_t> &marks);

  // Reads the object table once and records every cleared slot in it, which is what lets a number
  // freed by an earlier mount be given out again. Done here rather than by scanning on demand
  // because the table is one run of blocks and a slot is sixty-four bytes of it.
  base::Async<bool> readFreeObjects(Reader &reader);

  // An object number nothing is using: the lowest that was given back, or a new one past the end
  // of the table.
  Inode takeObject();

  // Puts a newly made object at a number. A number that was given back earlier in this session
  // still has its cleared entry here, and objectAt answers with the first entry it finds for a
  // number -- so the entry is replaced rather than added beside.
  void install(Inode number, std::unique_ptr<Object> made);

  // Gives one back. The number may be handed out again in this same transaction: the checkpoint
  // being replaced describes it through its own copy of the table, and the blocks it named are
  // withheld by give() until the commit that stops that checkpoint being the one a mount takes.
  void giveObject(Inode number);

  // What the directory entry for a name says, filled the way the library expects it.
  base::Async<bool> describe(Reader &reader, Inode object, const std::string &name, Entry &into);

  // How many device blocks make one of this format's, and where one of this format's is.
  uint32_t perBlock_ = 0;
  uint64_t deviceBlock(uint64_t block) const { return block * perBlock_; }

  desktopfs::Superblock superblock_;
  desktopfs::Checkpoint checkpoint_;
  std::string label_;
  std::string identifier_;

  // The objects this has looked at, kept as they are read. A volume's headers are a few bytes each
  // and every extent() asks for one, so re-reading the table's tree per page would be the cost of
  // the read path -- and once something is written, this is also where the change lives until it is
  // committed.
  //
  // Held by pointer so that the addresses stay put: a caller holds one across a disk read, and a
  // vector that grew would move it out from under them -- which is the reason FatFormat's chains
  // are shared rather than pointed into.
  std::vector<std::pair<Inode, std::unique_ptr<Object>>> objects_;

  // The volume's free-space map, whole, and where allocation looks next. A bit per block: two
  // kilobytes for a sixty-four megabyte volume, so holding all of it costs less than reading a page
  // of it would.
  std::vector<uint8_t> freeMap_;
  uint64_t cursor_ = 0;

  // Blocks this transaction stopped using, still marked in the map until the commit that stops the
  // previous checkpoint pointing at them.
  std::vector<uint64_t> pendingFree_;

  // Whether there is anything to commit, and what the next object number is.
  //
  // The table is a dense array indexed by number and is rewritten whole by every commit, so a
  // number that is never given back is a block every later commit pays for. Removal frees the
  // number as well as the blocks, and commit trims any run of free numbers off the end.
  bool dirty_ = false;
  uint64_t nextObject_ = 0;

  // Numbers below nextObject_ whose slots are cleared, largest first -- so the back is the lowest
  // and the front is what a trim at commit can take off the end.
  std::vector<Inode> freeObjects_;

  // How many snapshots the volume holds. While there is one, nothing is given back: a block this
  // transaction stopped using may be the snapshot's, and telling the two apart is the sweep's job
  // rather than a guess this can make one block at a time.
  size_t snapshots_ = 0;

  // Set while a sweep is running, and what was taken while it ran. A sweep reads a great deal and
  // so yields a great deal, and a block handed out in one of those gaps is not in what the sweep
  // marked -- so it is remembered here and put back afterwards.
  bool sweeping_ = false;
  std::vector<uint64_t> sweptAllocations_;

  // The last leaf walked to, and what it was a leaf of. One entry, because sequential reading of a
  // file asks about one leaf for a megabyte at a time and anything else is served by the walk.
  Inode leafObject_ = desktopfs::kObjectNone;
  uint64_t leafFirst_ = 0;
  uint64_t leafCount_ = 0;
  std::vector<desktopfs::Pointer> leaf_;

  // Bumped by every commit, so that a leafFor that was reading across one does not keep what it
  // read from the tree the commit replaced.
  uint64_t leafGeneration_ = 0;
};
} // namespace desktop::filesystem
