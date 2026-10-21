/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs as a file system format
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "desktopfs.h"

#include <filesystem/format.h>
#include <optional>
#include <stdint.h>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace desktop::filesystem {

// desktopfs I/O adapter for library/filesystem; desktopfs.cpp handles decoding. Inodes are stable
// object numbers used as cache keys. Writes use copy-on-write blocks and publish a new root through
// a checkpoint. See services/storage.md.
//
// Page fills run concurrently (Volume::State::serve spawns each one), so any call here can
// interleave with another at every co_await. State shared between calls (objects_, leaf_ and an
// Object's block list) is changed only after the last await of whatever computes it. Commits are
// the exception: one commit interleaved with another would publish a mix of both, so they hold
// committing_. Nothing else waits for a commit, so a commit takes what it publishes before its
// first await; see Transaction. Changes to directory records are serialized too; see naming_.
//
// Running out of space is not final while this transaction has freed blocks, since a commit makes
// them usable. So allocation commits and retries, and the blocks a commit needs are kept back from
// everything else; see obtain().
class DesktopFormat : public Format {
public:
  const char *name() const override { return "desktopfs"; }

  base::Async<bool> probe(Reader &reader) override;
  const std::string &label() const override { return label_; }
  const std::string &identifier() const override { return identifier_; }
  Inode root() const override { return desktopfs::kObjectRoot; }

  // A sealed volume's digest is checked here rather than at probe. See Format::verify.
  base::Async<bool> verify(Reader &reader) override;
  std::string seal() const override;

  // A sealed volume, which nothing may write. See Format::readOnly.
  bool readOnly() const override { return superblock_.sealed(); }

  base::Async<bool> list(Reader &reader, Inode directory, std::vector<Entry> &into) override;
  base::Async<Extent> extent(Reader &reader, Inode file, uint64_t offset, ExtentUse use) override;
  bool links() const override { return true; }
  base::Async<bool> readLink(Reader &reader, Inode link, std::string &into) override;
  base::Async<bool> fetch(Reader &reader, Inode file, uint64_t offset, uint64_t length,
                          uint8_t *into) override;

  base::Async<bool> allocate(Reader &reader, const Place &file, uint64_t offset, uint64_t length,
                             uint64_t modified, Entry &into) override;
  base::Async<bool> truncate(Reader &reader, const Place &file, uint64_t size, uint64_t modified,
                             Entry &into) override;
  base::Async<bool> setModified(Reader &reader, const Place &target, uint64_t modified,
                                Entry &into) override;
  base::Async<bool> create(Reader &reader, Inode directory, const std::string &name,
                           bool isDirectory, uint64_t modified, Entry &into) override;
  base::Async<bool> createLink(Reader &reader, Inode directory, const std::string &name,
                               const std::string &target, uint64_t modified, Entry &into) override;
  base::Async<bool> remove(Reader &reader, Inode directory, const std::string &name) override;
  base::Async<bool> orphan(Reader &reader, Inode directory, const std::string &name,
                           Inode &into) override;
  base::Async<bool> release(Reader &reader, Inode orphan) override;
  bool moves() const override { return true; }
  bool replaces() const override { return true; }
  base::Async<bool> rename(Reader &reader, Inode directory, const std::string &name, Inode into,
                           const std::string &to, bool replace, Entry &renamed,
                           Inode &displaced) override;
  base::Async<bool> wrote(Reader &reader, Inode file, uint64_t offset, const uint8_t *bytes,
                          uint64_t length, bool settled) override;
  base::Async<bool> commit(Reader &reader) override;
  base::Async<bool> space(Reader &reader, Space &into) override;
  base::Async<bool> discardFree(Reader &reader) override;

  base::Async<bool> snapshot(Reader &reader, const std::string &name, uint64_t when) override;
  base::Async<bool> listSnapshots(Reader &reader, std::vector<std::string> &into) override;
  base::Async<bool> forgetSnapshot(Reader &reader, const std::string &name) override;

private:
  // One object: its header, and where its data blocks are.
  //
  // The block list is loaded only when the object is about to change, since readers use the leaf
  // cache below, and a file that is only read should not cost 16 bytes per block of memory.
  struct Object {
    desktopfs::ObjectHeader header;
    std::vector<desktopfs::Pointer> blocks;
    bool loaded = false;

    // Changed since the commit that last took it. A commit clears this when it starts, not when it
    // finishes, so a change made while it is writing stays marked for the next one.
    bool dirty = false;

    // Taken by the commit in progress, which will publish what it held when that commit started
    // and free the tree it replaces. See remove().
    bool publishing = false;

    // Whether a directory record names it. False only while create() writes the record, which a
    // commit then waits for: publishing the object first would leave it reachable from nothing on
    // a volume stopped before the next commit.
    bool named = true;

    // A file whose record orphan() removed while the library still uses it. Kept loaded and
    // changed (`dirty`) until release(), and published by every commit that takes it as a cleared
    // slot with its data blocks free, so a volume stopped meanwhile has no trace of it but its
    // tree's nodes, which no root reaches and a sweep takes back. See services/storage.md.
    bool orphaned = false;

    // Tells this object from a later one given the same number, which a commit in progress must not
    // install its tree in. See install().
    uint64_t identity = 0;

    // Data blocks allocate() replaced whose replacements are not settled, by index, each with the
    // pointer a commit publishes in place of the one in `blocks`. A replacement may still be
    // written in place, so publishing it would let a later write change a block a durable
    // checkpoint names. The replaced block is held until wrote() reports the replacement settled.
    std::unordered_map<uint64_t, desktopfs::Pointer> unsettled;

    // Indices whose block allocate() took but nothing has written yet. The block holds whatever
    // the volume last put there, so the file's bytes are still those of the pointer it replaced,
    // which `unsettled` holds: every index here is there too. Reads go to that pointer, and
    // writeback to the new block. See contents().
    std::unordered_set<uint64_t> unwritten;

    // For a compressed object: each chunk's stored length, and where the first begins. Read once,
    // since every fetch needs it.
    std::vector<uint32_t> chunks;
    uint64_t chunksAt = 0;
    bool chunksLoaded = false;
  };

  // Reads one block and checks it against the hash its pointer carried.
  //
  // Every read on this volume goes through here, which makes the tree a Merkle tree in practice: a
  // block that does not match its pointer is not returned, so a walk never descends into a bad
  // sector's contents.
  base::Async<bool> readBlock(Reader &reader, const desktopfs::Pointer &pointer, uint8_t *into);

  // The pointer to data block `index` of an object, walking its tree. A pointer to block zero is a
  // hole.
  base::Async<bool> pointerAt(Reader &reader, const desktopfs::ObjectHeader &header, uint64_t index,
                              desktopfs::Pointer &into);

  // All of an object's bytes, loading its block list. Only for objects known to be small
  // (directories, symlink targets); file contents belong to the page cache.
  base::Async<bool> readBytes(Reader &reader, Inode number, Object &object,
                              std::vector<uint8_t> &into);

  // The leaf node covering `index`, and its pointers. Cached because a run of a file is served from
  // one leaf, and the next request is usually for the next run of the same file.
  base::Async<bool> leafFor(Reader &reader, const desktopfs::ObjectHeader &header, Inode object,
                            uint64_t index);

  // The object with a given number, loaded on first request. Null if the volume does not have it.
  base::Async<Object *> objectAt(Reader &reader, Inode number);

  // Loads an object's block list, which changing it requires.
  base::Async<bool> load(Reader &reader, Inode number, Object &object);

  // A directory's decoded records, from this session's copy, so an uncommitted change reads as it
  // will be committed.
  base::Async<bool> records(Reader &reader, Inode directory, std::vector<desktopfs::Record> &into);

  // Writes a directory's records back into its object; create, remove and rename all end here.
  // `freeing` is takeData's.
  base::Async<bool> setRecords(Reader &reader, Inode directory,
                               const std::vector<desktopfs::Record> &from, bool freeing = false);

  // A directory's records packed into blocks, as setRecords writes them. False if a name cannot fit
  // in a block.
  static bool packRecords(const std::vector<desktopfs::Record> &from,
                          std::vector<std::vector<uint8_t>> &into);

  // Replaces all of a small object's contents with new blocks and frees the ones it had: a
  // directory's packed records, or a link's target. `size` is the byte length recorded, which the
  // blocks cover. `freeing` is takeData's.
  base::Async<bool> setContents(Reader &reader, Object &object,
                                const std::vector<std::vector<uint8_t>> &blocks, uint64_t size,
                                bool freeing);

  // The two halves of setContents, for a change to two objects that a commit must take together,
  // as a move between directories is: the first writes new blocks and returns them, changing
  // nothing, and the second installs them without awaiting. Blocks written and then not installed
  // go back with untake().
  base::Async<bool> writeContents(Reader &reader, const Object &object,
                                  const std::vector<std::vector<uint8_t>> &blocks, bool freeing,
                                  std::vector<desktopfs::Pointer> &written);
  void installContents(Object &object, std::vector<desktopfs::Pointer> written, uint64_t size);

  // Names a new object in a directory: create() and createLink(). A link's target is its contents.
  base::Async<bool> make(Reader &reader, Inode directory, const std::string &name, uint16_t type,
                         const std::string &target, uint64_t modified, Entry &into);

  // Allocates and marks one unused block. Zero when the volume is full.
  //
  // Blocks this transaction freed are excluded: the previous checkpoint still references them, so
  // reusing one and then failing to commit would leave that checkpoint reading other data. They
  // become allocatable only after the commit completes.
  //
  // Only commit allocates with this directly. Everything else uses obtain(), which leaves what a
  // commit needs.
  uint64_t take();

  // Returns a block take() handed out that nothing references yet, as when a write using it failed.
  void untake(uint64_t block);

  // A block for data or a directory, the change to `changing`, leaving enough free for the commit
  // that publishes it. Zero if that would not leave enough.
  //
  // `freeing` is for a change that frees space once committed (a removal), which may use a margin
  // kept for it: otherwise a full volume could not remove anything, since rewriting the directory
  // takes a block.
  uint64_t takeData(const Object *changing, bool freeing);

  // takeData, committing first when nothing is left. A commit is what makes the blocks this
  // transaction freed reusable, and with a snapshot held it is followed by a sweep, which is the
  // only way blocks older than the snapshot are freed then. Zero if the volume is full even so.
  base::Async<uint64_t> obtain(Reader &reader, const Object *changing, bool freeing);

  // The blocks a commit could allocate if it ran now and `changing` had one more block: a tree for
  // each changed object, and the object table and free map with their trees. Kept back by
  // takeData.
  uint64_t commitNeeds(const Object *changing, bool freeing) const;

  // The part of commitNeeds that does not depend on which objects changed.
  uint64_t commitBase(bool freeing) const;

  // Discards the free blocks in [first, end), a piece at a time. False if the device failed one.
  base::Async<bool> discardWithin(Reader &reader, uint64_t first, uint64_t end);

  // One object as a commit publishes it: as it was when the commit started, with unsettled blocks
  // replaced by what they replaced.
  struct Publication {
    Inode number = 0;
    uint64_t identity = 0;
    desktopfs::ObjectHeader header;
    std::vector<desktopfs::Pointer> blocks;

    // Blocks the object held that the publication does not name: the unsettled replacements.
    std::vector<uint64_t> unnamed;

    // Whether the tree is built again. An object changed with its block list unloaded, which only
    // setModified does, keeps the tree its header names.
    bool rebuilt = false;

    // The tree built over `blocks`, and the one it replaces.
    std::vector<uint64_t> nodes;
    std::vector<uint64_t> replaced;
  };

  // Everything one commit publishes and frees, taken before its first await. Changes made while it
  // writes belong to the next commit, so a checkpoint is the volume as it was at one instant.
  struct Transaction {
    std::vector<Publication> objects;

    // The length of the object table, in objects.
    uint64_t objectCount = 0;

    // Blocks freed by the changes this commit publishes. Blocks freed while it writes are in
    // pendingFree_ for the next commit, since this checkpoint may still name them.
    std::vector<uint64_t> freed;

    // Blocks this commit stops using itself: the trees it replaces, the old object table and the
    // old free map. Like `freed`, clear in the map it writes and reusable once it has finished.
    std::vector<uint64_t> stopped;

    // Changed objects no name reached when the commit started, published as cleared slots.
    struct Unnamed {
      Inode number = 0;
      uint64_t identity = 0;
    };
    std::vector<Unnamed> unnamed;

    // The free map object as written, installed once the checkpoint naming it is.
    desktopfs::ObjectHeader mapHeader;
    std::vector<desktopfs::Pointer> mapBlocks;
  };

  // commit() with committing_ already held.
  base::Async<bool> commitLocked(Reader &reader);

  // Writes a transaction's trees, free map, object table and checkpoint. On failure nothing it
  // wrote is referenced, and the caller returns the transaction's changes to the next commit.
  base::Async<bool> publish(Reader &reader, Transaction &transaction, desktopfs::Checkpoint &next);

  // Frees a block the commit in progress stopped using, as give() does for every other change.
  void stopUsing(Transaction &transaction, uint64_t block) const;

  // Frees a block once the commit replacing it has been written. With a snapshot held, only one
  // taken since the newest snapshot; the sweep frees the rest.
  void give(uint64_t block);

  // Whether a snapshot may reach a block, which give() must then leave to the sweep.
  bool mayBeKept(uint64_t block) const;

  // Allocates `count` blocks without writing them, for the two objects whose contents depend on the
  // allocation itself. See commit(). Takes nothing if it cannot take them all.
  bool reserve(uint64_t count, std::vector<uint64_t> &into);

  // Writes one block and returns a pointer to it.
  base::Async<bool> writeBlock(Reader &reader, uint64_t block, const uint8_t *bytes,
                               desktopfs::Pointer &into);

  // Builds the tree over an object's data blocks into node blocks reserved in advance (see
  // nodesFor), and returns the depth and root.
  base::Async<bool> buildTreeInto(Reader &reader, const std::vector<desktopfs::Pointer> &data,
                                  const std::vector<uint64_t> &nodes, uint32_t &levels,
                                  desktopfs::Pointer &root);

  // The number of node blocks and depth of a tree over that many data blocks.
  static uint64_t nodesFor(uint64_t blocks, uint32_t &levels);

  // Frees an object's old blocks and forgets them, the second half of every change: copy-on-write
  // frees what it replaced only once the replacement is written.
  void release(const std::vector<desktopfs::Pointer> &blocks);

  // Frees the block an unsettled replacement at `index` replaced, if there is one, for a change
  // that stops publishing it: the replacement is going, or the format wrote its successor itself.
  void settle(Object &object, uint64_t index);

  // The pointer to read an object's block at `index` from: the block, or, while it is unwritten,
  // the one it replaced. For a loaded object, and an index inside its block list.
  static const desktopfs::Pointer &contents(const Object &object, size_t index);

  // The object a change is to: the one its record names, or for an orphan the one its inode
  // names, which must still be an orphan. Null if there is none.
  base::Async<Object *> objectOf(Reader &reader, const Place &place, Inode &number);

  // Clears an object nothing names any longer and frees its blocks, its tree and its number, the
  // end of remove(), release() and of a create that failed. `nodes` is the tree collected when its
  // root was `collected`, which is collected again if a commit replaced it since.
  base::Async<bool> forgetObject(Reader &reader, Inode number, Object &object, uint64_t collected,
                                 std::vector<uint64_t> nodes);

  // Every block a walk of an object's tree touched, so a replaced tree can be freed along with its
  // data.
  base::Async<bool> collectNodes(Reader &reader, const desktopfs::ObjectHeader &header,
                                 std::vector<uint64_t> &into);

  // Every snapshot on the volume, from the table the checkpoint names.
  base::Async<bool> readSnapshots(Reader &reader, std::vector<desktopfs::Snapshot> &into);

  // Writes the snapshot table back, as taking or dropping a snapshot requires.
  base::Async<bool> writeSnapshots(Reader &reader, const std::vector<desktopfs::Snapshot> &from);

  // Reads every block in use and checks it against the seal.
  base::Async<bool> verifySeal(Reader &reader);

  // Marks every block reachable from a live root and updates the free map to match.
  //
  // This replaces incremental accounting once a snapshot exists for blocks allocated before it,
  // since one of those this transaction stopped using may belong to a snapshot and only a full walk
  // can tell. Reference counts are the alternative, and have been the hardest part of btrfs to get
  // right; this is O(volume size) and runs when a snapshot is dropped, or when the volume is full
  // while one is held.
  //
  // Only with committing_ held, and best straight after a commit: the roots are the committed ones,
  // so whatever this transaction allocated is kept only through taken_.
  base::Async<bool> sweep(Reader &reader);

  // A byte range of what an object's tree holds, which differs from a range of the file when the
  // file is compressed.
  base::Async<bool> readStream(Reader &reader, Inode number, Object &object, uint64_t at,
                               uint64_t length, uint8_t *into);

  // The table at the start of a compressed object, read once and kept.
  base::Async<bool> readChunks(Reader &reader, Inode number, Object &object);

  // Everything one root reaches: the object table, every object in it, and their trees.
  base::Async<bool> markFrom(Reader &reader, const desktopfs::ObjectHeader &table,
                             std::vector<uint8_t> &marks);

  // Reads the object table once and records every cleared slot, so numbers freed by earlier mounts
  // can be reused. Done up front rather than on demand, since the table is one run of blocks and
  // each slot is 64 bytes.
  base::Async<bool> readFreeObjects(Reader &reader);

  // An unused object number: the lowest freed one, or a new one past the end of the table.
  Inode takeObject();

  // Stores a newly created object at a number. A number freed earlier in this session still has its
  // cleared entry here, and objectAt returns the first entry for a number, so the entry is replaced
  // rather than added.
  void install(Inode number, std::unique_ptr<Object> made);

  // Frees an object number. It may be reused in the same transaction: the checkpoint being replaced
  // has its own copy of the table, and give() withholds the blocks it referenced until the commit
  // that stops that checkpoint being mounted.
  void giveObject(Inode number);

  // The directory entry for a name, in the form the library expects.
  base::Async<bool> describe(Reader &reader, Inode object, const std::string &name, Entry &into);

  // How many device blocks make one filesystem block, and where a filesystem block is.
  uint32_t perBlock_ = 0;
  uint64_t deviceBlock(uint64_t block) const { return block * perBlock_; }

  desktopfs::Superblock superblock_;
  desktopfs::Checkpoint checkpoint_;
  std::string label_;
  std::string identifier_;

  // Objects loaded so far. Headers are small and every extent() needs one, so rereading the table's
  // tree per page would dominate the read path; this is also where changes live until committed.
  //
  // Held by pointer so addresses are stable: callers hold one across a disk read, and a growing
  // vector would move it. FatFormat shares its chains rather than pointing into them for the same
  // reason.
  std::vector<std::pair<Inode, std::unique_ptr<Object>>> objects_;

  // The whole free-space map and the next allocation position. One bit per block: 2 KB for a 64
  // MB volume, so holding it costs less than reading a page of it.
  std::vector<uint8_t> freeMap_;
  uint64_t cursor_ = 0;

  // How many blocks the map has clear, so allocation can tell how close the volume is to full
  // without counting.
  uint64_t free_ = 0;

  // Blocks freed since the last discard pass, which it tells the device about; see discardFree().
  // untake() adds each block that becomes allocatable. `undiscardedAll_` stands for every free
  // block instead: at mount, since nothing records what earlier mounts discarded, after a sweep,
  // which frees what it finds without untake(), and when the list grows past its bound.
  bool discards_ = false;
  std::vector<uint64_t> undiscarded_;
  bool undiscardedAll_ = false;

  // Blocks a discard holds marked in the map, which no allocation may take until it finishes. An
  // allocation that finds the volume full waits for it in obtain(), so space() counts them as free.
  uint64_t discarding_ = 0;

  // What the device has been told since mount, in blocks, for space().
  uint64_t discarded_ = 0;

  // Held by every commit, and by snapshot operations, which commit and sweep. Made at probe, since
  // the executor comes with the reader.
  std::optional<base::AsyncMutex> committing_;

  // Held by create, remove, orphan and rename, each of which reads directory records and writes
  // them back changed, with awaits between. Two at once in one directory would each write back
  // what it read, and the first one's change would be lost: a created file's name, leaving its
  // object reachable from nothing, or a removal undone with the object already freed. Also by
  // release, which gives an object's number back as remove does. Made at probe, like committing_.
  // It is held across a commit an allocation makes, which never takes it.
  std::optional<base::AsyncMutex> naming_;

  // Every block take() returned since the last commit started, and those from the commit before.
  //
  // A sweep marks what committed roots reach, which is none of these until a commit includes them,
  // so it marks these as well. Two generations, since a block taken just before a commit started
  // may not be installed in its object until after that commit wrote the object's tree.
  std::vector<uint64_t> taken_;
  std::vector<uint64_t> takenBefore_;

  // Blocks this transaction stopped using, still marked in the map until the commit that stops the
  // previous checkpoint referencing them. One freed while a commit is writing waits for the commit
  // after it, since the checkpoint being written may still name it.
  std::vector<uint64_t> pendingFree_;

  // Whether there is anything to commit, and the next object number.
  //
  // The table is a dense array indexed by number and rewritten whole by every commit, so a number
  // never freed costs every later commit a slot. Removal frees the number as well as the blocks,
  // and commit trims any run of free numbers from the end.
  bool dirty_ = false;
  uint64_t nextObject_ = 0;

  // The last Object::identity handed out.
  uint64_t identities_ = 0;

  // Numbers below nextObject_ with cleared slots, largest first, so the back is the lowest and the
  // front is what a trim at commit can remove.
  std::vector<Inode> freeObjects_;

  // The number of snapshots on the volume. While any exist, a block this transaction stopped using
  // may belong to one, and only the sweep can tell, unless it is in takenSinceSnapshot_.
  size_t snapshots_ = 0;

  // One bit per block, set by take() and cleared when a snapshot is taken: blocks allocated since
  // the newest snapshot, or since mount, which no snapshot can reach, so give() frees them as it
  // would with none held. In memory only, so blocks taken before mount are kept until a sweep. The
  // same size as freeMap_.
  std::vector<uint8_t> takenSinceSnapshot_;

  // The last leaf walked to and its object. One entry, since sequential reading asks about one leaf
  // per megabyte and anything else walks the tree.
  Inode leafObject_ = desktopfs::kObjectNone;
  uint64_t leafFirst_ = 0;
  uint64_t leafCount_ = 0;
  std::vector<desktopfs::Pointer> leaf_;

  // Incremented by every commit, so a leafFor reading across a commit does not cache a leaf from
  // the replaced tree.
  uint64_t leafGeneration_ = 0;
};
} // namespace desktop::filesystem
