/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs as a file system format
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "cipher.h"
#include "desktopfs.h"
#include "pointers.h"

#include <algorithm>
#include <filesystem/format.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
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
// interleave with another at every co_await. State shared between calls (objects_, leaves_ and an
// Object's block list) is changed only after the last await of whatever computes it. Commits are
// the exception: one commit interleaved with another would publish a mix of both, so they hold
// committing_, as does writing a record to the intent log, which a commit replaces. Nothing else
// waits for a commit, so a commit takes what it publishes before its first await; see Transaction.
// Changes to directory records are serialized too; see naming_.
//
// Running out of space is not final while this transaction has freed blocks, since a commit makes
// them usable. So allocation commits and retries, and the blocks a commit needs are kept back from
// everything else; see obtain().
class DesktopFormat : public Format {
public:
  // A snapshot's format lets the live volume forget it once it goes, whether or not it was
  // detached.
  ~DesktopFormat() override { detached(); }

  const char *name() const override { return "desktopfs"; }

  base::Async<bool> probe(Reader &reader) override;
  const std::string &label() const override { return label_; }
  const std::string &identifier() const override { return identifier_; }
  Inode root() const override { return desktopfs::kObjectRoot; }
  uint16_t rootMode() const override { return rootMode_; }

  // A sealed volume's digest is checked here rather than at probe, and a writable one grows to fill
  // its partition. See Format::verify.
  base::Async<bool> verify(Reader &reader) override;
  std::string seal() const override;

  // A sealed volume, which nothing may write, a snapshot mounted as a volume, and a replica, which
  // only receive() writes. See Format::readOnly.
  bool readOnly() const override { return superblock_.sealed() || snapshotOf_ || replica_; }

  // A new random identity, in both copies of the superblock. See Format::renewIdentity.
  base::Async<bool> renewIdentity(Reader &reader) override;

  // kVolumeUser set or cleared, in both copies of the superblock. See Format::setUserVolume.
  base::Async<bool> setUserVolume(Reader &reader, bool userVolume) override;

  // In both copies of the superblock. See Format::setLabel.
  base::Async<SystemCallError> setLabel(Reader &reader, const std::string &label,
                                        uint64_t when) override;

  // A volume formatted as a user volume (kVolumeUser) that it would write.
  bool userVolume() const override {
    return (superblock_.flags & desktopfs::kVolumeUser) && !readOnly();
  }

  // An encrypted volume, whose newest checkpoint is under a key: everything but the superblock,
  // the key area and the checkpoints' clear part. See services/encryption-proposal.md.
  bool locked() const override { return locked_; }
  base::Async<bool> unlock(Reader &reader, uint16_t generation, const uint8_t *key,
                           size_t length) override;
  base::Async<bool> readKeyArea(Reader &reader, std::vector<uint8_t> &into) override;
  base::Async<bool> writeKeyArea(Reader &reader, const std::vector<uint8_t> &from) override;
  bool encrypts() const override { return key_ != 0; }
  base::Async<bool> sending(Reader &reader, Inode file, uint64_t block, uint8_t *bytes,
                            uint64_t length, uint16_t key) override;

  // Converting the volume to another key generation in place. See services/storage.md#converting
  // and convert.cpp.
  base::Async<bool> convert(Reader &reader, uint16_t generation, const uint8_t *key,
                            size_t length) override;
  base::Async<bool> convertPass(Reader &reader) override;
  bool encryption(Encryption &into) const override;

  base::Async<SystemCallError> list(Reader &reader, Inode directory,
                                    std::vector<Entry> &into) override;
  base::Async<Extent> extent(Reader &reader, Inode file, uint64_t offset) override;

  // A file's data goes to new blocks each time it is written back, which place() takes and
  // wrote() installs, so nothing a checkpoint or a reader may have is ever written over. See
  // services/storage.md#writing-a-file.
  bool places() const override { return true; }
  base::Async<Extent> place(Reader &reader, Inode file, uint64_t offset, uint64_t length) override;
  bool links() const override { return true; }

  // Blocks are a page, so allocate() backs whole pages.
  bool allocatesPages() const override { return desktopfs::kBlockSize == 4096; }
  base::Async<bool> readLink(Reader &reader, Inode link, std::string &into) override;
  base::Async<bool> fetch(Reader &reader, Inode file, uint64_t offset, uint64_t length,
                          uint8_t *into) override;

  // Each block a fill read, decrypted under the key its segment names and then checked against the
  // pointer naming it, so a damaged block fails the fill rather than reaching a program. A pointer
  // naming another block than the one read, as when the file changed while the read was under
  // way, says nothing of these bytes and is passed over.
  base::Async<bool> checkRead(Reader &reader, Inode file, uint64_t offset,
                              const std::vector<Reader::Segment> &segments,
                              uint8_t *bytes) override;
  // Nothing but this volume changes what a file holds, so a reader going through one in order is
  // always read ahead: in fewer, larger device reads, the next while it reads the last.
  uint64_t readAhead(Inode) const override { return 4 * 1024 * 1024; }

  base::Async<bool> allocate(Reader &reader, const Place &file, uint64_t offset, uint64_t length,
                             uint64_t modified, Entry &into) override;
  base::Async<SystemCallError> truncate(Reader &reader, const Place &file, uint64_t size,
                                        uint64_t modified, Entry &into) override;
  bool punches() const override { return !superblock_.sealed() && !snapshotOf_; }
  base::Async<bool> punch(Reader &reader, const Place &file, uint64_t offset, uint64_t length,
                          uint64_t modified, Entry &into) override;
  base::Async<SystemCallError> setModified(Reader &reader, const Place &target, uint64_t modified,
                                           Entry &into) override;
  base::Async<SystemCallError> setMode(Reader &reader, const Place &target, uint16_t mode,
                                       Entry &into) override;
  base::Async<SystemCallError> create(Reader &reader, Inode directory, const std::string &name,
                                      bool isDirectory, uint16_t mode, uint64_t modified,
                                      Entry &into) override;
  base::Async<SystemCallError> createLink(Reader &reader, Inode directory, const std::string &name,
                                          const std::string &target, uint64_t modified,
                                          Entry &into) override;
  base::Async<SystemCallError> remove(Reader &reader, Inode directory,
                                      const std::string &name) override;
  base::Async<SystemCallError> orphan(Reader &reader, Inode directory, const std::string &name,
                                      Inode &into) override;
  base::Async<bool> release(Reader &reader, Inode orphan) override;

  // Drafts and exchanges, which together save a file safely in place. See
  // services/files.md#safe-saves.
  bool exchanges() const override { return !superblock_.sealed() && !snapshotOf_; }
  bool clones() const override { return !superblock_.sealed() && !snapshotOf_; }
  base::Async<bool> clone(Reader &reader, const Place &from, const Place &into, uint64_t modified,
                          Entry &cloned) override;
  base::Async<bool> draft(Reader &reader, Inode near, uint16_t mode, uint64_t modified,
                          Entry &into) override;
  base::Async<bool> exchange(Reader &reader, const Place &one, const Place &other, Entry &oneInto,
                             Entry &otherInto) override;
  bool moves() const override { return true; }
  bool replaces() const override { return true; }
  bool entriesAsListed() const override { return true; }
  base::Async<SystemCallError> rename(Reader &reader, Inode directory, const std::string &name,
                                      Inode into, const std::string &to, bool replace,
                                      Entry &renamed, Inode &displaced) override;
  base::Async<bool> wrote(Reader &reader, Inode file, uint64_t offset, const uint8_t *bytes,
                          uint64_t length) override;
  std::optional<uint64_t> allocated(Inode file) const override {
    auto known = objects_.find(file);
    if ((known == objects_.end()) || (known->second->header.type == desktopfs::kTypeNone)) {
      return std::nullopt;
    }
    return occupiedOf(*known->second) * desktopfs::kBlockSize;
  }
  base::Async<bool> commit(Reader &reader) override;
  base::Async<bool> sync(Reader &reader, Inode file) override;
  base::Async<uint64_t> version(Reader &reader, Inode file) override;
  base::Async<bool> space(Reader &reader, Space &into) override;
  base::Async<bool> discardFree(Reader &reader) override;
  base::Async<bool> settleDiscards(Reader &reader) override;

  // See services/storage.md#snapshots and #reverting.
  base::Async<SystemCallError> snapshot(Reader &reader, const std::string &name,
                                        uint64_t when) override;
  base::Async<bool> listSnapshots(Reader &reader, std::vector<SnapshotInfo> &into) override;
  base::Async<SystemCallError> forgetSnapshot(Reader &reader, const std::string &name) override;
  base::Async<SystemCallError> revert(Reader &reader, const std::string &name) override;
  base::Async<SystemCallError> openSnapshot(Reader &reader, const std::string &name,
                                            std::unique_ptr<Format> &into) override;
  void detached() override;

  // Streams of snapshots, and replicas made by receiving them. See
  // services/storage.md#sending-and-receiving, send.cpp and receive.cpp.
  base::Async<SystemCallError> send(Reader &reader, const std::string &name,
                                    const std::string &from,
                                    std::unique_ptr<Sending> &into) override;
  base::Async<SystemCallError> receive(Reader &reader, Incoming &from,
                                       const std::function<void()> &starting,
                                       std::string &snapshot) override;
  bool replica(Replica &into) const override;

  // See services/storage.md#scrubbing and scrub.cpp, and #repairing and repair.cpp.
  base::Async<bool> scrub(Reader &reader, bool asked, bool writable, ScrubReport &into) override;
  base::Async<bool> repair(Reader &reader, bool holes, ScrubReport &into) override;

private:
  // The node pointers of a published tree, by level, kept in memory for whatever a commit rewrites:
  // an object being changed, the object table and the free map. A commit then rewrites only the
  // path to each block that changed, without reading the tree back, and a removal frees a tree
  // without walking it. See services/storage.md.
  struct Tree {
    // The data blocks the tree covers.
    uint64_t count = 0;

    // [0] points at the nodes just above the data, and the last level holds the root alone. Empty
    // for a tree of one data block or none, whose root is a data pointer.
    std::vector<desktopfs::Pointers> levels;
  };

  // A change to a tree, planned before a commit's first await and written during it: the nodes it
  // rewrites, each with what it will hold, and the nodes past a new end, which it drops.
  struct Edit {
    struct Node {
      // One for a node pointing at data blocks.
      uint32_t level = 0;
      uint64_t index = 0;
      std::vector<desktopfs::Pointer> slots;

      // The node it replaces, a hole if there was none.
      desktopfs::Pointer was;
    };

    uint64_t count = 0;
    uint32_t levels = 0;

    // In order of level and then index, so each node's rewritten children precede it.
    std::vector<Node> nodes;
    std::vector<desktopfs::Pointer> dropped;

    // Data pointers written during the commit, in order of index, which go into the nodes above
    // them in place of the ones planned. For the volume's own trees, whose data a commit writes.
    std::vector<std::pair<uint64_t, desktopfs::Pointer>> data;

    // Set by writeEdit: each node's new pointer, a hole for one left holding nothing, and the root.
    std::vector<desktopfs::Pointer> written;
    desktopfs::Pointer root;
  };

  // One of the volume's own trees, which the checkpoint names: the object table, the free map, the
  // snapshot table and the live volume's dead list. Everything but the contents of its data blocks,
  // so a commit can rewrite those that changed and the paths to them.
  struct Structure {
    desktopfs::ObjectHeader header;
    desktopfs::Pointers blocks;
    Tree tree;
  };

  // A directory's blocks as on the volume, with where each name's record is, so that a change to
  // its names reads nothing and writes only the blocks it touches. See setRecords().
  struct Listing {
    std::vector<std::vector<uint8_t>> blocks;

    // Where each block's records end, which is where one added to it goes.
    std::vector<size_t> ends;

    struct Slot {
      size_t block = 0;
      size_t offset = 0;
      size_t length = 0;
    };
    std::unordered_map<std::string, Slot> slots;

    // Each name's stored spelling by its folded one (folded()), since names are matched with case
    // folded and looking one up should not compare it with every other.
    std::unordered_map<std::string, std::string> spellings;

    // Bytes held by removed records, which a change leaves as holes until they are half the
    // directory, when it is packed afresh.
    size_t dead = 0;
  };

  // Object::trimmed of a file not shortened.
  static constexpr uint64_t kUntrimmed = UINT64_MAX;

  // One object: its header, and where its data blocks are.
  //
  // The block list is loaded only when the object is about to change, since readers use the leaf
  // cache below, and a file that is only read should not cost 40 bytes per block of memory. Holes
  // cost nothing; see services/storage.md#block-lists-in-memory.
  struct Object {
    // Its number, which is its key in objects_.
    Inode number = 0;
    desktopfs::ObjectHeader header;
    desktopfs::Pointers blocks;
    bool loaded = false;

    // A directory's records, once read; dropped by anything that replaces its blocks otherwise.
    std::unique_ptr<Listing> listing;

    // While loaded, the tree as last published. A commit in progress takes it (see Publication).
    Tree tree;

    // Indices whose pointer as the next commit publishes it may differ from the one in `tree`.
    std::unordered_set<uint64_t> changed;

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
    // slot with its blocks free, but for those a snapshot may hold. See services/storage.md.
    bool orphaned = false;

    // Whether its bytes changed since the commit that last took it, which stamps the generation of
    // the commit publishing them in its header's `contents`. See version().
    bool rewritten = false;

    // Whether it was given another file's tree since then (exchange()), which stamps its header's
    // `grafted` the same way.
    bool grafted = false;

    // Whether it was given blocks another file names since the commit that last took it (clone()),
    // which no record of the intent log can say: until a commit publishes it, a sync commits.
    bool cloned = false;

    // Tells this object from a later one given the same number, which a commit in progress must not
    // install its tree in. See install().
    uint64_t identity = 0;

    // How many times it has changed, which changed() counts, and that count when the intent log
    // last recorded it, or zero if it has not since the commit before. An object whose two are
    // equal is durable without a commit. See sync().
    uint64_t changes = 0;
    uint64_t logged = 0;

    // Whether the checkpoint in use holds it: read from the object table, or published since. The
    // intent log names an object by number, which only a checkpoint holding it can apply.
    bool checkpointed = false;

    // Data blocks place() took for writeback to write, by index, which wrote() puts in `blocks`
    // once they hold what the file does. Until then nothing names them, so a commit leaves them
    // clear in the map it writes.
    std::unordered_map<uint64_t, desktopfs::Pointer> placed;

    // Indices whose page allocate() set a block aside for, a count in reserved_, which place()
    // takes the block against, so a full volume refuses the write rather than its writeback.
    std::unordered_set<uint64_t> reserved;

    // How many indices of `changed` the commit publishing it took, which treeNeeds counts as still
    // changed until it finishes: if it fails, they are changed again.
    uint64_t lent = 0;

    // How many times an index was marked in `changed`, `placed` or `reserved` under another lowest
    // node than the index marked before it, since nothing was marked and nothing lent (marking()).
    // Every lowest node those indices are under was entered at least once, so this bounds how many
    // there are: a run of indices is one for each 128.
    uint64_t lowestNodes = 0;
    uint64_t lastLowest = UINT64_MAX;

    // While a commit that took its tree is under way, that tree (Publication::tree), from which
    // ensure() reads the runs of `blocks` not held.
    const Tree *lentTree = nullptr;

    // The shortest the file has been, in blocks, since the tree in hand was published, below which
    // a run of `blocks` not held is as that tree has it, and from which it is holes: kUntrimmed if
    // it has not been shortened. And the same for the tree a commit under way took, which applies
    // with this one until the commit finishes.
    uint64_t trimmed = kUntrimmed;
    uint64_t lentTrimmed = kUntrimmed;

    // Calls under way that use its block list after an await, such as place, wrote, truncate and
    // remove: none of its runs is let go of meanwhile (letGo()), and a conversion lets go of a
    // block list it loaded only while none is (unloadConverted()).
    uint32_t busy = 0;
  };

  // Counts a call as using an object's block list (Object::busy) for as long as it lives. By number
  // and identity, since the object may be replaced meanwhile.
  class Busy {
  public:
    Busy(DesktopFormat &format, const Object &object);
    ~Busy();
    Busy(const Busy &) = delete;
    Busy &operator=(const Busy &) = delete;

  private:
    DesktopFormat &format_;
    Inode number_;
    uint64_t identity_;
  };

  // What a probe reads once the newest checkpoint can be read, in the clear or decrypted: the
  // volume's own structures, its root and the intent log.
  base::Async<bool> openCheckpoint(Reader &reader);

  // Decrypts a block read from `block` under key generation `key`, in place; nothing for zero, a
  // block in the clear. False for a generation this volume was not given.
  bool decipher(uint16_t key, uint64_t block, uint8_t *bytes) const;

  // Encrypts a block going to `block` under key generation `key`, in place; nothing for zero. The
  // caller takes the generation, usually key_, once, and records that one in the pointer it makes,
  // since a conversion may start while the write awaits.
  void encipher(uint16_t key, uint64_t block, uint8_t *bytes) const;

  // The key generation the next checkpoint, and the intent log that follows it, are under: key_,
  // or while converting to the clear, the generation converted from, so a volume any of which is
  // encrypted is locked when it is probed.
  uint16_t checkpointKey() const { return (converting_ && !key_) ? convertFrom_ : key_; }

  // The newest copy of the key area that checks, and its generation. False if neither does.
  base::Async<bool> readKeys(Reader &reader, uint64_t &generation, std::vector<uint8_t> &payload);

  // Reads one block, decrypts it under its pointer's key, and checks it against the hash the
  // pointer carried. A mirrored block that fails, or cannot be read, is read from its copy instead.
  //
  // Every read on this volume goes through here, which makes the tree a Merkle tree in practice: a
  // block that does not match its pointer is not returned, so a walk never descends into a bad
  // sector's contents.
  //
  // The pointer is a copy, since callers' pointers live in block lists that a change to the object
  // replaces while the read waits; the block read is checked against the pointer that named it.
  base::Async<bool> readBlock(Reader &reader, desktopfs::Pointer pointer, uint8_t *into);

  // Reads every node of a tree over `count` data blocks, and the data pointers below them, unless
  // it has more than `runs` nodes above them, when `data` holds no run (see load()).
  base::Async<bool> readTree(Reader &reader, const desktopfs::ObjectHeader &header, uint64_t count,
                             Tree &tree, desktopfs::Pointers &data, size_t runs = SIZE_MAX);

  // The contents of data blocks, in order, with holes read as zeroes.
  base::Async<bool> readData(Reader &reader, const desktopfs::Pointers &data,
                             std::vector<uint8_t> &into);

  // Plans the change that makes `tree` cover `count` data blocks with the blocks at `changed`
  // (in order) as `published` gives them. Rewrites the nodes above each one, the nodes a shorter
  // tree's new end falls in, and the nodes a deeper tree puts over its old root. Nothing awaits, so
  // a commit can plan before its first await.
  template <typename Published>
  static Edit plan(const Tree &tree, uint64_t count, const std::vector<uint64_t> &changed,
                   Published published);

  // Writes a planned edit's nodes into the places of `into`, in order, a block each, except those
  // left holding nothing, which become holes; `unused` gets the places it did not write. With
  // `lowest`, the nodes just above the data go into the first that many places and the rest into
  // the others, since a file's lowest nodes keep one copy and those above them two.
  base::Async<bool> writeEdit(Reader &reader, Edit &edit, const std::vector<uint64_t> &into,
                              std::vector<uint64_t> &unused, size_t lowest = SIZE_MAX);

  // Makes a tree in memory what a written edit made it on the volume.
  static void apply(Tree &tree, const Edit &edit);

  // Frees every node of a tree.
  void giveTree(const Tree &tree);

  // An object's block at `index`, a hole past its block list.
  static desktopfs::Pointer blockOf(const Object &object, uint64_t index) {
    return object.blocks[index];
  }

  // An object's header from the table on the volume.
  base::Async<bool> headerAt(Reader &reader, Inode number, desktopfs::ObjectHeader &into);

  // All of an object's bytes, loading its block list. Only for objects known to be small
  // (directories, symlink targets); file contents belong to the page cache.
  base::Async<bool> readBytes(Reader &reader, Object &object, std::vector<uint8_t> &into);

  // A leaf node's pointers, to the object's blocks [first, first + pointers.size()).
  struct Leaf {
    Inode object = desktopfs::kObjectNone;
    uint64_t first = 0;
    std::vector<desktopfs::Pointer> pointers;
  };

  // The leaf node covering `index`, or null if it could not be read. Cached because a run of a
  // file is served from one leaf, and the next request is usually for the next run of the same
  // file. The caller's reference stays valid whatever is cached meanwhile.
  base::Async<std::shared_ptr<const Leaf>>
  leafFor(Reader &reader, const desktopfs::ObjectHeader &header, Inode object, uint64_t index);

  // The object with a given number, loaded on first request. Null if the volume does not have it.
  base::Async<Object *> objectAt(Reader &reader, Inode number);

  // How many data blocks a tree covering `tree.count` holds, its holes not counted, from what
  // readTree read: the runs of `data`, or where it held none, each lowest node, read and not held.
  base::Async<bool> countBlocks(Reader &reader, const Tree &tree, const desktopfs::Pointers &data,
                                uint64_t &into);

  // How many data blocks an object holds: its block list's count once loaded, or what its header
  // recorded. A header that recorded none, of an object not loaded since, is taken to have a block
  // for each its length covers.
  static uint64_t occupiedOf(const Object &object) {
    return object.loaded           ? object.blocks.count()
           : object.header.counted ? object.header.occupied
                                   : object.header.blocks();
  }

  // Loads an object's block list, which changing it requires. A file whose tree has more than
  // kHeldRuns nodes above its data has its tree read and none of its runs, which ensure() reads as
  // they are needed. See services/storage.md#block-lists-in-memory.
  base::Async<bool> load(Reader &reader, Object &object);

  // How many runs of a file's block list a commit leaves held (letGo()), and the most load() reads.
  static constexpr size_t kHeldRuns = 16;

  // Whether a run of a loaded object's block list is not held but its tree has it, which ensure()
  // reads; `node` gets the node that holds it. The runs a file has not been shortened past since
  // its tree was published, and that are not holes there.
  static bool unheld(const Object &object, uint64_t run, desktopfs::Pointer *node = nullptr);

  // The tree a loaded object's runs not held are read from: the one a commit under way took, or its
  // own.
  static const Tree &treeOf(const Object &object) {
    return object.lentTree ? *object.lentTree : object.tree;
  }

  // Holds the runs of a loaded object's block list that cover the blocks [first, end), reading
  // those not held from its tree. They stay held across a later await while the object is Busy, or
  // once an index of each is changed. False if a read failed or the object went.
  base::Async<bool> ensure(Reader &reader, Object &object, uint64_t first, uint64_t end);
  base::Async<bool> ensureAll(Reader &reader, Object &object) {
    return ensure(reader, object, 0, std::max(object.blocks.size(), treeOf(object).count));
  }

  // The first block from `from` to `end` in a run not held (unheld()), or `end`.
  static uint64_t heldUntil(const Object &object, uint64_t from, uint64_t end);

  // Files that may hold more than kHeldRuns runs, by number, with their identity, which letGo()
  // goes over after each commit.
  std::map<Inode, uint64_t> crowded_;
  void crowd(const Object &object) {
    if (object.blocks.held() > kHeldRuns) {
      crowded_.insert_or_assign(object.number, object.identity);
    }
  }

  // Lets go of the runs of crowded_ files that what was just published holds as they are, those
  // with no index changed, placed or set aside, unless something uses the file (Busy) or a commit
  // never publishes it: an orphan, one not named yet, or one compressed. The file a conversion is
  // going over keeps its runs from where the conversion has reached.
  void letGo();

  // A directory's decoded records, from this session's copy, so an uncommitted change reads as it
  // will be committed.
  base::Async<bool> records(Reader &reader, Inode directory, std::vector<desktopfs::Record> &into);

  // Writes a directory's records back into its object; create, remove and rename all end here.
  // `freeing` is takeData's.
  base::Async<bool> setRecords(Reader &reader, Inode directory,
                               const std::vector<desktopfs::Record> &from, bool freeing = false);

  // A directory's listing, read once and then kept (records() reads it). Null if it is not a
  // directory or could not be read.
  base::Async<Listing *> listingOf(Reader &reader, Inode directory);

  // The record a name finds in a directory, matched as names are, without going through every
  // other. False if there is none.
  base::Async<bool> findRecord(Reader &reader, Inode directory, const std::string &name,
                               desktopfs::Record &into);

  // Removes the record of a stored spelling, adds one, or both, writing only the blocks they touch,
  // as setRecords does for a whole list. The caller holds naming_.
  base::Async<bool> changeRecords(Reader &reader, Inode directory, const std::string *removed,
                                  const desktopfs::Record *added, bool freeing);

  // The key names are matched by: each character as sameName() compares it.
  static std::string folded(std::string_view name);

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
  base::Async<SystemCallError> make(Reader &reader, Inode directory, const std::string &name,
                                    uint16_t type, uint16_t mode, const std::string &target,
                                    uint64_t modified, Entry &into);

  // Whether the in-memory map has a block in use, and changing it. mark and unmark record the map
  // block they changed for the next commit to rewrite.
  bool used(uint64_t block) const { return (freeMap_[block / 8] & (1u << (block % 8))) != 0; }
  void mark(uint64_t block);
  void unmark(uint64_t block);

  // Where an allocation put a block: its number, with kPlaceMirrored set when it has a copy at its
  // partner. Taking, writing and untaking go by places, so a pair is never half freed.
  static constexpr uint64_t kPlaceMirrored = uint64_t{desktopfs::kPointerMirrored} << 48;
  static uint64_t blockAt(uint64_t place) { return place & desktopfs::kPointerFieldMask; }
  static uint64_t placeOf(const desktopfs::Pointer &pointer) {
    return pointer.block |
           ((pointer.flags & desktopfs::kPointerMirrored) ? kPlaceMirrored : uint64_t{0});
  }

  // A block's copy, on a volume that mirrors. See services/storage.md#mirrored-metadata.
  uint64_t partner(uint64_t block) const { return desktopfs::partnerOf(block, superblock_.mirror); }

  // Each block a place, or the block a pointer names, occupies: the block, and its partner if
  // mirrored. Lists of blocks to free hold the two apart.
  template <typename Each> void eachBlock(uint64_t place, Each each) const {
    each(blockAt(place));
    if (place & kPlaceMirrored) {
      each(partner(blockAt(place)));
    }
  }
  template <typename Each> void eachBlock(const desktopfs::Pointer &pointer, Each each) const {
    if (pointer.block) {
      eachBlock(placeOf(pointer), each);
    }
  }

  // How many copies of each block of metadata a commit writes, for what it keeps free: two on a
  // volume that mirrors, though one is written where no pair is free.
  uint64_t copies() const { return superblock_.mirror ? 2 : 1; }

  // Allocates and marks one unused block, the next after the last it took, and returns its place.
  // Zero when the volume is full. It passes over the run file data is growing into (dataWindow)
  // while anything else is free, so a commit's blocks do not land in the middle of a file being
  // written. A `mirrored` block is taken with its partner when a pair of free blocks is left, and
  // alone otherwise.
  //
  // Blocks this transaction freed are excluded: the previous checkpoint still references them, so
  // reusing one and then failing to commit would leave that checkpoint reading other data. They
  // become allocatable only after the commit completes.
  //
  // Only commit allocates with this directly. Everything else uses obtain(), which leaves what a
  // commit needs.
  uint64_t take(bool mirrored = false);

  // A free block whose partner is free too, both marked, searched for as take() searches; zero if
  // there is no such pair. noPairs_ remembers that there was none until a block is freed.
  uint64_t takePair();
  bool noPairs_ = false;

  // A block for file data, so a file lies in long runs and reads in few requests: `goal`, the block
  // after the one before it in the file, if that is free; otherwise, for a write that may start a
  // run (`wanted` blocks of it still to come), the start of a free run of kDataRun blocks or of
  // `wanted`, if longer, searched for from `goal` for a file going on and from past the data window
  // for a new one, never starting in the window; and failing both, take()'s. The
  // data window moves to what it takes, so commits keep out of the run ahead of a file being
  // written, and another file written at the same time starts its own run past it.
  uint64_t takeNear(uint64_t goal, uint64_t wanted);

  // The first block of a free run of at least `length` blocks, searching from `from` to the end
  // and then from the start, or zero if there is none.
  uint64_t findRun(uint64_t from, uint64_t length) const;

  // Returns a place take() handed out that nothing references yet, as when a write using it failed,
  // or a block one a commit has just stopped referring to. `committed` is for the second, which the
  // map the commit wrote already has clear, so the next commit need not rewrite that part of the
  // map. A mirrored place frees both its blocks.
  void untake(uint64_t place, bool committed = false);
  void untakeBlock(uint64_t block, bool committed);

  // A block for data or a directory, the change to `changing`, leaving enough free for the commit
  // that publishes it. Zero if that would not leave enough.
  //
  // `freeing` is for a change that frees space once committed (a removal), which may use a margin
  // kept for it: otherwise a full volume could not remove anything, since rewriting the directory
  // takes a block.
  //
  // With `goal` or `wanted`, a block of a file's data, placed by takeNear; without, take()'s, which
  // a `mirrored` one is, as a directory's or a link's is.
  uint64_t takeData(const Object *changing, bool freeing, uint64_t goal = 0, uint64_t wanted = 0,
                    bool mirrored = false);

  // takeData, committing first when nothing is left, since a commit is what makes the blocks this
  // transaction freed reusable. Zero if the volume is full even so.
  base::Async<uint64_t> obtain(Reader &reader, const Object *changing, bool freeing,
                               uint64_t goal = 0, uint64_t wanted = 0, bool mirrored = false);

  // Whether takeData would find a block for `changing`: the blocks free but those set aside
  // (reserved_) are more than a commit may need. And setting one aside, as allocate() does for a
  // page, committing first when there is none, as obtain() does.
  bool roomFor(const Object *changing, bool freeing) const;
  base::Async<bool> setAside(Reader &reader, const Object *changing);

  // Blocks allocate() set aside for pages no writeback has written yet, which nothing else may
  // take; see Object::reserved.
  uint64_t reserved_ = 0;
  uint64_t available() const { return (free_ > reserved_) ? free_ - reserved_ : 0; }

  // The blocks a commit could allocate if it ran now and `changing` had one more block: the nodes
  // above what changed in each changed object (treeNeeds), the whole object table and free map with
  // their trees, and with a snapshot held, the end of the dead list. Kept back by takeData.
  uint64_t commitNeeds(const Object *changing, bool freeing) const;

  // The nodes a commit may write for one object, `changing` if it is to have one more block: a
  // path for each lowest node an index changed, placed or set aside is under, and for its end
  // moving and its tree getting deeper, but no more than its whole tree. A sparse file costs what
  // changed in it rather than what its length would.
  static uint64_t treeNeeds(const Object &object, bool changing);

  // Counts the lowest node above `index` in the object's lowestNodes, as it is about to be marked
  // in `changed`, `placed` or `reserved`; with nothing marked or lent, the count starts again. One
  // marked already is counted already, so an index that moves from one of them to another is
  // marked in the next before it leaves the last.
  static void marking(Object &object, uint64_t index);

  // Changes to objects' block lists that treeNeeds counts, an index each: no fewer than what all of
  // them hold between them, and what an object a commit is publishing held as it started. Counted
  // as they are made (markChanged()), and afresh after each commit.
  uint64_t marks_ = 0;

  // Marks an index of an object's blocks changed, for the next commit to publish, which reads every
  // pointer of its run: that run must be held (ensure()).
  void markChanged(Object &object, uint64_t index);

  // The part of commitNeeds that does not depend on which objects changed.
  uint64_t commitBase(bool freeing) const;

  // What a commit that replaces up to `replaced` blocks of its own may add to the dead list, with a
  // snapshot held.
  uint64_t deadNeeds(uint64_t replaced) const;

  // The most that the dead lists can still grow by, or need while a snapshot is forgotten. With a
  // snapshot held, allocation for data leaves it free.
  uint64_t deadSpace() const;

  // One pass of discardFree(), or settleDiscards()'s when `now`, which sends whatever has been
  // freed at once, and nothing for a volume no pass has discarded whole since mount.
  base::Async<bool> discardPending(Reader &reader, bool now);

  // Discards the free blocks of `runs`, ascending [first, end) pairs, a request at a time: as many
  // free ranges as one takes, up to 64 MB in all, each request once the volume is quiet
  // (Reader::quiet) unless `now`. A pass over the `whole` volume gives up, leaving it all to the
  // next pass, when settleDiscards() is waiting. False if the device failed one.
  base::Async<bool> discardWithin(Reader &reader,
                                  const std::vector<std::pair<uint64_t, uint64_t>> &runs,
                                  bool whole, bool now);

  // One object as a commit publishes it: as it was when the commit started.
  struct Publication {
    Inode number = 0;
    uint64_t identity = 0;
    desktopfs::ObjectHeader header;

    // Whether its tree changes. An object changed with its block list unloaded, which only
    // setModified does, keeps the tree its header names.
    bool edited = false;

    // The tree it had, taken from the object for as long as the commit writes, and the change to
    // it. Whoever removes the object meanwhile leaves the tree to the commit, which frees the one
    // it published, or on failure the one it had.
    Tree tree;
    Edit edit;

    // The indices taken from Object::changed, which go back to it if the commit fails.
    std::vector<uint64_t> changed;

    // Whether its bytes changed, whether it was grafted and whether it was cloned, which go back to
    // the object if the commit fails.
    bool rewritten = false;
    bool grafted = false;
    bool cloned = false;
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

    // Blocks this commit stops using itself that no snapshot holds: the nodes and table blocks it
    // replaces that were born after the newest snapshot, and the blocks of the volume's own
    // structures it replaces. Like `freed`, clear in the map it writes and reusable once it has
    // finished.
    std::vector<uint64_t> stopped;

    // What this commit adds to the live volume's dead list: what was freed since the last commit
    // that a snapshot may hold, the first `captured`, and the nodes and table blocks it replaces
    // itself that a snapshot may hold.
    std::vector<desktopfs::Freed> dead;
    size_t captured = 0;

    // Of `dead`, how many the newest snapshot alone holds, which the checkpoint adds to held_.
    uint64_t held = 0;

    // The shared-block table as it was when it started, which it writes when it changed since the
    // checkpoint in use (`sharing`), and that table's header and change once written.
    bool sharing = false;
    std::vector<desktopfs::Shared> shared;
    desktopfs::ObjectHeader sharedHeader;
    Edit sharedEdit;

    // Changed objects no name reached when the commit started, published as cleared slots.
    struct Unnamed {
      Inode number = 0;
      uint64_t identity = 0;
    };
    std::vector<Unnamed> unnamed;

    // The object table, free map and dead list as written, installed once the checkpoint naming
    // them is: each one's header, and the change to its blocks and tree.
    desktopfs::ObjectHeader tableHeader;
    Edit tableEdit;
    desktopfs::ObjectHeader mapHeader;
    Edit mapEdit;
    desktopfs::ObjectHeader deadHeader;
    Edit deadEdit;

    // The object map as written: its bytes, which become objectBits_, its header and its edit.
    std::vector<uint8_t> objectBits;
    desktopfs::ObjectHeader objectsHeader;
    Edit objectsEdit;

    // The map blocks this commit rewrote, each with how many blocks it marks used, and those in
    // which the map it wrote has bits clear that stay set in memory; see mapCleared_.
    std::vector<std::pair<uint64_t, uint32_t>> mapUsed;
    std::vector<uint64_t> mapCleared;

    // How many blocks it wrote of trees, the table, the dead list and the map, for the log.
    uint64_t written = 0;

    // The first block of the intent log of the checkpoint it writes, taken for it before the map
    // is, or zero if none could be.
    uint64_t log = 0;

    // Whether every block free when it started had been discarded: kCheckpointDiscarded.
    bool discarded = false;

    // The blocks it took for what it writes, which go back if it fails before its checkpoint, and
    // whether it got as far as writing the checkpoint, after which a failure leaves the device
    // holding either checkpoint.
    std::vector<uint64_t> taken;
    bool checkpointing = false;

    // The kept list it writes: the blocks open orphans hold that a snapshot may hold too, as the
    // checkpoint leaves them marked used and reached by nothing. Taken with the rest, and written
    // whole, since it is short.
    std::vector<desktopfs::Freed> kept;
    desktopfs::ObjectHeader keptHeader;
    Edit keptEdit;
    bool keptWritten = false;

    // Whether it finishes a conversion: every object is under key_ already, so it rewrites the
    // blocks of the volume's own structures that are not, and its checkpoint records no
    // conversion. See convertFinishing_.
    bool finishing = false;
  };

  // commit() with committing_ already held.
  base::Async<bool> commitLocked(Reader &reader);

  // Grows the volume to fill its device, with committing_ held, when the device has room past it
  // for another root area: true, having changed nothing, when it has not. A new root area at the
  // device's end, a checkpoint there alone naming a map of the new size, then the superblocks
  // naming it, and a commit to both ends that frees the old one. See services/storage.md#growing.
  base::Async<bool> grow(Reader &reader);

  // Whether the superblock may be rewritten in place, as renewIdentity, setUserVolume and setLabel
  // do: not for a volume that is locked, sealed, a snapshot or a replica, halted, or on a device it
  // may not write.
  bool superblockWritable(const Reader &reader) const;

  // Writes the superblock as `edit` changes it over both copies and keeps it as superblock_: the
  // copy at the end, then block 0, which is what a probe reads, each behind a barrier, so a stop
  // between them leaves the volume as it was. Takes committing_, so no commit, grow or other edit
  // writes them meanwhile. False if either could not be written.
  base::Async<bool> editSuperblock(Reader &reader,
                                   const std::function<void(desktopfs::Superblock &)> &edit);

  // Makes an object durable by writing a record of it to the intent log, rather than committing,
  // with committing_ held. False, having written nothing the log reaches, for what a record cannot
  // say, or if the log or the block after it cannot be written; the caller then commits. See
  // services/storage.md#the-intent-log.
  base::Async<bool> logLocked(Reader &reader, Object &object);

  // Applies the records of the mounted checkpoint's intent log, as far as it is whole, and takes
  // the blocks it and they use. False only if the volume could not be read.
  base::Async<bool> replay(Reader &reader);
  base::Async<bool> replayLog(Reader &reader);
  base::Async<bool> applyRecord(Reader &reader, const desktopfs::LogRecord &record,
                                std::unordered_set<uint64_t> &named);

  // The intent log of the checkpoint in use: the block its next block goes to, or zero when it has
  // none; that block's place in it; and every block it has, which the commit that replaces the
  // checkpoint frees.
  uint64_t logNext_ = 0;
  uint64_t logSequence_ = 0;
  std::vector<uint64_t> logBlocks_;

  // Changes to names, and exchanges, since the checkpoint in use that no record of its log holds
  // yet, in the order they were made, as records: what any record written now goes after, so a
  // mount replaying the log has made them before it applies a file's data. A commit takes them,
  // since it publishes them. See services/storage.md#the-intent-log.
  std::vector<desktopfs::LogRecord> journal_;

  // A change to names no record says, such as a directory made or a time set on one, which from
  // then until the next commit makes a sync that would have to record journal_ commit instead.
  bool journalBroken_ = false;

  // Adds a record of a change to journal_, or for one no record can say, breaks it. A change replay
  // makes is in the log already: written there again, it would be one the next mount's replay finds
  // made, and stops at.
  void journal(desktopfs::LogRecord record) {
    if (!replaying_) {
      journal_.push_back(std::move(record));
    }
  }
  void breakJournal() { journalBroken_ = true; }

  // The objects no checkpoint holds as they are that a mount replaying its log meets anyway: those
  // made since it (kLogMake) and those made orphans since it (kLogRemove, or a kLogRename that
  // replaced them), by number and identity. A record may name these, and the objects the
  // checkpoint names, and nothing else. Reset by every commit, as journal_ is.
  std::set<std::pair<Inode, uint64_t>> recorded_;
  void remember(const Object &object) { recorded_.insert({object.number, object.identity}); }

  // Whether a replay of the log reaches an object: a named one the checkpoint holds, or one in
  // recorded_.
  bool replayable(const Object &object) const {
    return (object.named && !object.orphaned && object.checkpointed) ||
           recorded_.contains({object.number, object.identity});
  }

  // Set while a mount replays the intent log, which belongs to the checkpoint in use, so nothing
  // allocating meanwhile commits to make room.
  bool replaying_ = false;

  // Applies a record of a change to names or an exchange, as replay() does a file's data.
  base::Async<bool> applyNames(Reader &reader, const desktopfs::LogRecord &record);

  // Swaps what two loaded files hold, for exchange() and its replay: everything that is the
  // file's bytes, the tree and length and time, nothing that is the file. Nothing awaits, so a
  // commit takes both or neither.
  void swapContents(Object &one, Object &other);

  // Writes a transaction's trees, free map, object table and checkpoint. On failure nothing it
  // wrote is referenced, and the caller returns the transaction's changes to the next commit.
  base::Async<bool> publish(Reader &reader, Transaction &transaction, desktopfs::Checkpoint &next);

  // Writes the free map: the blocks of it that differ from the map the last commit wrote, the
  // blocks this one clears and the blocks it takes for itself, which it finds in one pass that
  // nothing interrupts. `held` are blocks the map clears that stay in use in memory.
  base::Async<bool> publishMap(Reader &reader, Transaction &transaction,
                               const std::vector<uint64_t> &held);

  // Adds a transaction's dead blocks to the end of the live volume's dead list.
  base::Async<bool> publishDead(Reader &reader, Transaction &transaction);

  // Writes the kept list whole, when it differs from the one the checkpoint in use names.
  base::Async<bool> publishKept(Reader &reader, Transaction &transaction);

  // Writes the shared-block table whole, when it changed since the checkpoint in use.
  base::Async<bool> publishShared(Reader &reader, Transaction &transaction);

  // Runs of blocks more than one file names, by first block: how many blocks long each is, and how
  // many files beyond one name each of its blocks. In memory whole, and changed as files are cloned
  // and as blocks they share are let go of; the commit after a change writes it whole
  // (`sharedChanged_`). Orphans' blocks count, which the kept list gives back after a stop. See
  // services/storage.md#clones.
  struct Run {
    uint64_t length = 0;
    uint32_t extra = 0;
  };
  std::map<uint64_t, Run> shared_;
  bool sharedChanged_ = false;

  // The table the checkpoint in use names.
  Structure sharedList_;

  // How many files beyond one name a block, and changing that by `delta`, splitting and joining
  // runs as needed.
  uint32_t extraOf(uint64_t block) const;
  void share(uint64_t block, int64_t delta);

  // Reads the shared-block table a checkpoint names into shared_.
  base::Async<bool> loadShared(Reader &reader, const desktopfs::ObjectHeader &header);

  // Makes shared_ again from what every file of an object table names, for a volume reverted to a
  // snapshot, whose table a clone since may have named blocks of, and one repaired.
  base::Async<bool> countShared(Reader &reader, const desktopfs::ObjectHeader &table);

  // reserve() for a commit, which records what it took, and untake() of one of those, which forgets
  // it, so a commit that fails gives back exactly what it still holds.
  bool reserveFor(Transaction &transaction, uint64_t count, std::vector<uint64_t> &into,
                  bool mirrored = true);
  void giveBack(Transaction &transaction, uint64_t place);

  // Adds the blocks a pointer names to a commit's `stopped`: what it stops using of the volume's
  // own structures, which no snapshot holds.
  void stop(Transaction &transaction, const desktopfs::Pointer &pointer) const;

  // Writes the object map's blocks holding a bit that the table this commit writes changes: set for
  // a number whose slot it fills, clear for one it clears, and nothing past the table's end; and
  // when the commit finishes a conversion, those under another key than key_.
  base::Async<bool>
  publishObjects(Reader &reader, Transaction &transaction,
                 const std::vector<std::pair<Inode, desktopfs::ObjectHeader>> &slots);

  // Frees a node or table block the commit in progress stopped using, as give() does for every
  // other change.
  void retire(Transaction &transaction, const desktopfs::Pointer &pointer) const;

  // Frees a block the checkpoint names once the commit replacing it has been written, or, if a
  // snapshot may hold it, adds it to the live volume's dead list with that commit.
  void give(const desktopfs::Pointer &pointer);

  // The birth of a block a commit writes for itself: the generation of the checkpoint it writes.
  // Every other block is born when the commit that first publishes it stamps it; until then its
  // birth is zero.
  uint64_t born() const { return checkpoint_.generation + 1; }

  // Allocates `count` places without writing them, so a commit can mark in the map it writes the
  // blocks it is about to write. Takes nothing if it cannot take them all.
  bool reserve(uint64_t count, std::vector<uint64_t> &into, bool mirrored);

  // Writes one block to a place, and to its partner too if mirrored, and returns a pointer to it,
  // born in `birth`: kBorn for born(), which is what the blocks a commit writes for itself have, or
  // zero for an object's data, which the commit that first publishes it stamps.
  static constexpr uint64_t kBorn = ~uint64_t{0};
  base::Async<bool> writeBlock(Reader &reader, uint64_t place, const uint8_t *bytes,
                               desktopfs::Pointer &into, uint64_t birth = kBorn);

  // The number of node blocks and depth of a tree over that many data blocks.
  static uint64_t nodesFor(uint64_t blocks, uint32_t &levels);

  // Frees an object's old blocks and forgets them, the second half of every change: copy-on-write
  // frees what it replaced only once the replacement is written.
  void release(const desktopfs::Pointers &blocks);

  // Lets go of what an object holds for its indices from `from` up to `to` that no block of it
  // names yet: the blocks placed for them, which nothing has written, and the blocks set aside for
  // them.
  void unplace(Object &object, uint64_t from, uint64_t to = UINT64_MAX);

  // The object a change is to: the one its record names, or for an orphan the one its inode
  // names, which must still be an orphan. Null if there is none.
  base::Async<Object *> objectOf(Reader &reader, const Place &place, Inode &number);

  // Clears an object nothing names any longer and frees its blocks, its tree and its number, the
  // end of remove(), release() and of a create that failed. For a loaded object, whose tree is in
  // memory, so nothing awaits between the caller's change to the records that named it and this.
  void forgetObject(Inode number, Object &object);

  // Every snapshot on the volume, from the snapshot table, oldest first.
  base::Async<bool> readSnapshots(Reader &reader, std::vector<desktopfs::Snapshot> &into);

  // Writes a structure afresh into new blocks, for the snapshot table and the dead lists, which
  // change only when a snapshot is taken or forgotten. Installs nothing: the caller does, with no
  // await, and frees what it replaces. Needs committing_, since it takes blocks with takeData;
  // `freeing` is takeData's.
  base::Async<bool> writeStructure(Reader &reader, const std::vector<uint8_t> &bytes, bool freeing,
                                   Structure &into);

  // The entries of a dead list, and the list itself, which forgetting a snapshot replaces.
  base::Async<bool> readDead(Reader &reader, const desktopfs::ObjectHeader &header, Structure &list,
                             std::vector<desktopfs::Freed> &into);

  // Frees a structure's blocks, none of which a snapshot holds.
  void giveStructure(const Structure &structure);

  // A block's check as this volume's pointers record it: see desktopfs::kChecksSha256.
  desktopfs::Check checkOf(const uint8_t *block) const {
    return (superblock_.checks == desktopfs::kChecksSha256) ? desktopfs::sealCheck(block)
                                                            : desktopfs::check(block);
  }

  // The blocks `pointers` name, in order, a block each into `into`, with holes read as zeros: each
  // run of consecutive blocks in one transfer, every block checked against its pointer.
  base::Async<bool> readPointers(Reader &reader, std::vector<desktopfs::Pointer> pointers,
                                 uint8_t *into);

  // Reads the object map and records every number it has clear, so numbers freed by earlier mounts
  // can be reused. A bit per number, so this reads one block for 32,768 objects rather than the
  // table's 256.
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

  // Where a scrub has got to, between its pieces: the root it is going over, by generation, a
  // snapshot's or kScrubLive for the live volume's, which comes after every snapshot's; what of it;
  // and the structure or object, and the first data block of its tree left. Every block born no
  // later than the snapshot before the root is in that snapshot, and was gone over with it.
  struct ScrubPlace {
    uint64_t root = 0;
    uint32_t stage = 0;
    uint64_t item = 0;
    uint64_t index = 0;
  };
  static constexpr uint64_t kScrubLive = ~uint64_t{0};

  // What a piece of a pass found it could not repair: what of a tree, for an object of the live
  // volume by its number and type, which a path is found for once the piece is done, and for
  // anything else, described already. `ranges` are the data blocks lost, and `metadata` says the
  // live volume lost one of its structures or its table, which a repair falls back to an older
  // checkpoint for; a directory is written again from what records it as parent instead.
  struct Loss {
    Inode object = 0;
    uint16_t type = desktopfs::kTypeNone;
    std::string text;
    std::vector<std::pair<uint64_t, uint64_t>> ranges;
    bool metadata = false;
  };

  // One piece of a pass, and then a description of each loss it found, in the report and the log.
  base::Async<bool> scrubOnce(Reader &reader, ScrubPlace &place, ScrubReport &into, bool &ok);
  base::Async<bool> reportLosses(Reader &reader, std::vector<Loss> &losses, ScrubReport &into);

  // One piece of a pass from `place`, under committing_, which no commit can then free a block of:
  // about kScrubPiece blocks read, or the last of a root. False once the pass has gone over every
  // root, or if the volume could not be read (`ok`).
  base::Async<bool> scrubPiece(Reader &reader, ScrubPlace &place, ScrubReport &into,
                               std::vector<Loss> &losses, bool &ok);

  // Goes over a tree from data block `from`: the nodes down to the one above it, checking each
  // `from` is the first of, and then that node's data blocks from `from` on, all but those born no
  // later than `bound`. `lowest` says the data and the nodes just above it are metadata, as a
  // directory's are and a file's are not. A range that could not be read is added to `lost`, in
  // data blocks. Answers the first data block left: the tree's count once it is done.
  base::Async<uint64_t> scrubTree(Reader &reader, const desktopfs::ObjectHeader &header,
                                  uint64_t bound, bool lowest, uint64_t from, ScrubReport &into,
                                  std::vector<std::pair<uint64_t, uint64_t>> &lost);

  // Reads blocks, both copies of a mirrored one, from the device rather than the reader's cache,
  // checks each, and writes a copy that does not match again from one that does. `good` says
  // whether some copy of each matched, and `contents`, if given, gets a block each of what they
  // hold. False if no buffer could be had.
  base::Async<bool> scrubBlocks(Reader &reader, const std::vector<desktopfs::Pointer> &pointers,
                                bool metadata, std::vector<bool> &good, uint8_t *contents,
                                ScrubReport &into);

  // The data pointer at `index` of a tree, walked to from its root.
  base::Async<bool> dataPointer(Reader &reader, const desktopfs::ObjectHeader &header,
                                uint64_t index, desktopfs::Pointer &into);

  // Whether a background pass is due: more than kScrubEvery since the last whole pass, or since the
  // volume was made, at least kScrubSettle after the mount, on a volume that can be written. And
  // whether the machine is on mains power, as a background pass also waits for.
  bool scrubDue() const;
  base::Async<bool> onMains(Reader &reader);

  // Records a whole pass in the next checkpoint, on a volume it may write: when it ended, and
  // whether it found damage it could not repair (kCheckpointDamaged), which a pass finding none
  // clears.
  void scrubbed(const ScrubReport &report);

  // Whether the pass under way may write: repair copies and record itself. Set by scrub().
  bool scrubWrites_ = false;

  // Every checkpoint whose check matched at probe, one for each generation, newest first, as stored
  // and where, which a repair falls back through when one's structures do not read whole.
  struct Candidate {
    desktopfs::Checkpoint checkpoint;
    std::vector<uint8_t> stored;
    uint64_t at = 0;
  };
  std::vector<Candidate> candidates_;

  // While a repair goes over the volume, a bit for each block it reaches, which scrubBlocks() sets.
  std::vector<uint8_t> *reached_ = nullptr;

  // Puts back every object of the live volume no directory names: in its recorded parent, rebuilt
  // from them if its own records could not be read, which `rebuilt` gets, or in "Lost files" at the
  // root, each named by its number.
  base::Async<bool> reattach(Reader &reader, ScrubReport &into, std::unordered_set<Inode> &rebuilt);

  // Makes the free map and the object map agree with what the volume reaches, a bit for each block
  // in `reached`, and what its table holds.
  base::Async<bool> rebuildMaps(Reader &reader, std::vector<uint8_t> &reached, ScrubReport &into);

  // Held by each pass, so an asked one and the background one take turns; the background one
  // stops between pieces while scrubAsked_ says one waits. Made at probe.
  std::optional<base::AsyncMutex> scrubTurn_;
  size_t scrubAsked_ = 0;

  // The background pass, which goes on where it stopped when next asked, within one mount.
  ScrubPlace background_;
  ScrubReport backgroundReport_;
  bool backgroundRunning_ = false;

  // When the volume was mounted, on the monotonic clock, in nanoseconds.
  uint64_t mountedAt_ = 0;

  // The checkpoint flag and scrub time the next commit writes. See scrubbed().
  bool damaged_ = false;
  uint64_t scrubbedAt_ = 0;

  // How many device blocks make one filesystem block, and where a filesystem block is.
  uint32_t perBlock_ = 0;
  uint64_t deviceBlock(uint64_t block) const { return block * perBlock_; }

  desktopfs::Superblock superblock_;
  desktopfs::Checkpoint checkpoint_;
  std::string label_;

  // The root's mode, read while probing, since no directory names the root.
  uint16_t rootMode_ = 0;
  std::string identifier_;

  // Objects loaded so far, by number. Headers are small and every extent() needs one, so rereading
  // the table's tree per page would dominate the read path; this is also where changes live until
  // committed. Every lookup comes here, and a volume a browser's cache has used holds tens of
  // thousands, so it is a map rather than a list to search.
  //
  // Held by pointer so addresses are stable: callers hold one across a disk read. FatFormat shares
  // its chains rather than pointing into them for the same reason.
  std::map<Inode, std::unique_ptr<Object>> objects_;

  // The objects a commit has to look at, by number: those changed, being published, holding
  // blocks placed or set aside for writeback, or not yet named. A superset, pruned by commits, so
  // that what a commit costs follows what changed rather than everything loaded. Added to with
  // every such change (see activate()), and kept pointing at what objects_ holds: install()
  // replaces an entry with the object it installs, and trimming the table drops both.
  std::map<Inode, Object *> active_;

  void activate(Object &object) { active_.insert_or_assign(object.number, &object); }

  // Marks an object changed for the next commit.
  void changed(Object &object) {
    object.dirty = true;
    ++object.changes;
    dirty_ = true;
    activate(object);
  }

  // The volume's own structures as the newest checkpoint has them, apart from an installed snapshot
  // table or dead list the next commit will publish. The table's header is checkpoint_.table.
  Structure table_;
  Structure objectMap_;
  Structure map_;
  Structure snapshots_;
  Structure dead_;

  // The kept list the checkpoint in use names, and its entries.
  Structure kept_;
  std::vector<desktopfs::Freed> keptEntries_;

  // Set when a commit fails writing its checkpoint or the barrier after it. The device then holds
  // either that checkpoint or the one before, and only a mount can tell which, so nothing is
  // written to the volume again until it is mounted again: every change fails.
  bool halted_ = false;

  // The block count the volume had while grow() commits the enlarged volume's first checkpoint,
  // which goes to the new root area at the end alone, since block 0 names the old size until that
  // checkpoint is on the device; 0 otherwise.
  uint64_t growingFrom_ = 0;

  // The object map's bytes as the newest checkpoint has them.
  std::vector<uint8_t> objectBits_;

  // A sealed volume's superblock as read, which its seal covers.
  std::vector<uint8_t> sealedSuperblock_;

  // The newest checkpoint as read, and the block it was read from: what a sealed volume's seal
  // covers, and what unlock() decrypts.
  std::vector<uint8_t> storedCheckpoint_;
  uint64_t storedCheckpointAt_ = 0;

  // The ciphers of the key generations unlock() and convert() were given, and the generation
  // everything written now is under: the newest checkpoint's, or while converting, the one
  // converted to. Zero and none for a volume in the clear. locked_ while an encrypted volume has
  // not been given the key of its checkpoint's generation. The cipher of a generation a conversion
  // finished leaving stays until the volume is mounted again, for reads already under way. Shared
  // with the formats of its snapshots that are mounted.
  std::map<uint16_t, std::shared_ptr<desktopfs::Cipher>> ciphers_;
  uint16_t key_ = 0;
  bool locked_ = false;

  // A conversion under way: whether there is one, the generation it converts from, and how far it
  // has got, as the checkpoint records them (Checkpoint::convertFrom and the rest). See
  // services/storage.md#converting.
  bool converting_ = false;
  uint16_t convertFrom_ = 0;
  uint64_t convertObject_ = 0;
  uint64_t convertIndex_ = 0;

  // Set by the pass for the commit that finishes a conversion, once every object is done and the
  // structures no commit rewrites have been written afresh (refreshStructures()).
  bool convertFinishing_ = false;

  // Blocks written under the new key since the volume was mounted, and why the pass stopped, empty
  // while it goes on or may.
  uint64_t convertRewritten_ = 0;
  std::string convertStopped_;

  // Objects the pass loaded to convert, by number and identity, which it lets go of once a commit
  // has published them and nothing uses them, so a conversion does not leave every file's block
  // list in memory.
  std::vector<std::pair<Inode, uint64_t>> convertLoaded_;

  // Held by each pass, so one goes on at a time. Made at probe.
  std::optional<base::AsyncMutex> convertTurn_;

  // One piece of a pass, with naming_ and committing_ held: about kConvertPiece blocks rewritten or
  // objects gone over, from where the last stopped. False once every object is done, or if the
  // pass cannot go on (`ok`, with convertStopped_ saying why).
  base::Async<bool> convertPiece(Reader &reader, bool &ok);

  // Rewrites an object's data blocks at `indices` under key_, into new blocks, and puts each in
  // place of the one it had if that is still there. A block that does not match its pointer is
  // rewritten as it reads, so it stays damaged rather than holding the conversion up. False, with
  // convertStopped_ set, if no blocks could be had or the device failed.
  base::Async<bool> convertBlocks(Reader &reader, Object &object,
                                  const std::vector<uint64_t> &indices);

  // Lets go of the block lists of objects in convertLoaded_ that are now as a commit published them
  // and that nothing uses.
  void unloadConverted();

  // Adds to an object's changed indices the first data block under each of its nodes that is under
  // another key than key_, so the next commit rewrites the node. False if a run of those blocks
  // could not be read back.
  base::Async<bool> markStaleNodes(Reader &reader, Object &object);

  // A structure's data blocks under another key than key_, by index, and the first under each node
  // that is: what the commit finishing a conversion rewrites.
  std::vector<uint64_t> stale(const Structure &structure) const;

  // Writes the snapshot table, the dead list and the kept list afresh, under key_, when any of
  // their blocks is under another, before the commit finishing a conversion. With committing_
  // held.
  base::Async<bool> refreshStructures(Reader &reader);

  // The whole free-space map and the next allocation position. One bit per block: 2 KB for a 64
  // MB volume, so holding it costs less than reading a page of it.
  std::vector<uint8_t> freeMap_;
  uint64_t cursor_ = 0;

  // The block file data last took, and the run ahead of it, [dataWindow_, dataWindow_ + kDataRun),
  // which take() passes over while it can and the next search for a run starts after.
  uint64_t dataWindow_ = 0;

  // Per block of the map: whether mark() or unmark() changed it since the last commit wrote it,
  // and how many blocks the version on the volume marks used, which the checkpoint totals.
  std::vector<bool> mapDirty_;
  std::vector<uint32_t> mapUsed_;

  // Map blocks in which the last commit's map has bits clear that are set here: blocks placed for
  // writeback and the blocks of objects it published as cleared slots. The next commit rewrites
  // them, since what kept those bits clear may have ended.
  std::vector<uint64_t> mapCleared_;

  // How many blocks the map has clear, so allocation can tell how close the volume is to full
  // without counting.
  uint64_t free_ = 0;

  // Blocks freed since the last discard pass, which it tells the device about; see discardFree().
  // untake() adds each block that becomes allocatable. `undiscardedAll_` stands for every free
  // block instead: at mount, unless the checkpoint says every block free before it was discarded
  // (kCheckpointDiscarded), and when the list grows past its bound.
  bool discards_ = false;
  std::vector<uint64_t> undiscarded_;
  bool undiscardedAll_ = false;

  // Held by each discard pass, so the timer's and settleDiscards()'s take turns. Made at probe.
  std::optional<base::AsyncMutex> discardTurn_;

  // Whether a pass has taken blocks from undiscarded_, or the whole volume, and not yet discarded
  // them all, and how many settleDiscards() wait for it, which then stops waiting for quiet.
  bool passHolding_ = false;
  size_t hurry_ = 0;

  // Blocks a discard holds marked in the map, which no allocation may take until it finishes. An
  // allocation that finds the volume full waits for it in obtain(), so space() counts them as free.
  uint64_t discarding_ = 0;

  // What the device has been told since mount, in blocks, for space().
  uint64_t discarded_ = 0;

  // Held by every commit, and by snapshot operations, which commit and rewrite the snapshot table
  // and dead lists. Made at probe, since the executor comes with the reader.
  std::optional<base::AsyncMutex> committing_;

  // Held by create, remove, orphan and rename, each of which reads directory records and writes
  // them back changed, with awaits between. Two at once in one directory would each write back
  // what it read, and the first one's change would be lost: a created file's name, leaving its
  // object reachable from nothing, or a removal undone with the object already freed. Also by
  // release, which gives an object's number back as remove does, and by list and objectOf while
  // they read records, so a reader never sees a directory part way through a change, nor reads
  // the blocks a change gave up. Made at probe, like committing_. It is held across a commit an
  // allocation makes, which never takes it.
  std::optional<base::AsyncMutex> naming_;

  // Blocks this transaction stopped using that no snapshot holds, still marked in the map until the
  // commit that stops the previous checkpoint referencing them. One freed while a commit is writing
  // waits for the commit after it, since the checkpoint being written may still name it. Their
  // births are kept, since a snapshot taken straight after that commit may hold them after all.
  std::vector<desktopfs::Freed> pendingFree_;

  // Blocks this transaction stopped using that a snapshot may hold, which the next commit adds to
  // the live volume's dead list. Like pendingFree_, one freed while a commit writes waits for the
  // commit after it.
  std::vector<desktopfs::Freed> deadPending_;

  // Whether there is anything to commit, and the next object number.
  //
  // The table is a dense array indexed by number, so a number never freed costs the table a slot
  // for good, and the table is read whole at mount. Removal frees the number as well as the blocks,
  // and commit trims any run of free numbers from the end.
  bool dirty_ = false;
  uint64_t nextObject_ = 0;

  // The last Object::identity handed out.
  uint64_t identities_ = 0;

  // Numbers below nextObject_ with cleared slots, largest first, so the back is the lowest and the
  // front is what a trim at commit can remove.
  std::vector<Inode> freeObjects_;

  // The newest snapshot's generation, zero with none. A block born after it is in no snapshot. And
  // the generation of the one before it, zero with fewer than two, which says which blocks on the
  // live dead list the newest alone holds.
  uint64_t newest_ = 0;
  uint64_t previous_ = 0;

  // How many blocks the newest snapshot alone holds, as the next checkpoint records it
  // (Checkpoint::held): what of the live dead list was born after previous_.
  uint64_t held_ = 0;

  // The generation of the snapshot the next mount reverts to, which every checkpoint carries until
  // one is mounted, or zero. See services/storage.md#reverting.
  uint64_t revert_ = 0;

  // The snapshot table as the next commit writes it, when it differs from the one snapshots_ holds:
  // the counts a mount found missing and counted again (recount()).
  std::optional<std::vector<desktopfs::Snapshot>> restated_;

  // Counts again what each snapshot alone holds, from the dead lists, for a checkpoint a build that
  // keeps no counts wrote, and has the next commit write them.
  base::Async<bool> recount(Reader &reader, std::vector<desktopfs::Snapshot> &kept);

  // Returns the live volume to the snapshot revert_ names, at mount, before anything is read from
  // it: frees every block born after the snapshot that the live volume uses, found by a walk that
  // skips every node born no later than it, and drops the dead and kept lists, whose blocks the
  // snapshot holds. The table becomes the snapshot's, and the object map is made from it with the
  // next commit (reverted_). False if the volume could not be read.
  base::Async<bool> revertLive(Reader &reader, const desktopfs::Snapshot &to);

  // Frees, as revertLive does, every block of a tree of `levels` levels above its data that was
  // born after `after`.
  base::Async<bool> dropAfter(Reader &reader, const desktopfs::Pointer &root, uint32_t levels,
                              uint64_t after);

  // The object map revertLive made from the snapshot's table, which the next commit writes in place
  // of the one the checkpoint names.
  std::optional<std::vector<uint8_t>> reverted_;

  // Which snapshots are mounted, by generation, each with how many formats read it: none can be
  // forgotten until they let go. Shared with those formats, which may outlive this one.
  std::shared_ptr<std::map<uint64_t, uint32_t>> mountedSnapshots_ =
      std::make_shared<std::map<uint64_t, uint32_t>>();

  // For a format reading a snapshot as a volume of its own (openSnapshot): the generation it reads,
  // and the live volume's count of mounted snapshots, which detached() takes it out of. Zero and
  // null for any other.
  uint64_t snapshotOf_ = 0;
  std::shared_ptr<std::map<uint64_t, uint32_t>> mountedIn_;

  // What probe() reads of a snapshot: its table and root, with everything else the live volume's.
  base::Async<bool> probeSnapshot(Reader &reader);

  // Keeps the volume as its last commit left it, under `kept`'s name, time, kind and identity,
  // with committing_ held: writes the snapshot table and commits it. snapshot() and receive() end
  // here.
  base::Async<SystemCallError> keep(Reader &reader, desktopfs::Snapshot kept);

  // A stream being sent (send()), which reads this volume. See send.cpp.
  class Sender;

  // The snapshots streams are being sent from or since, by generation, each with how many streams:
  // none can be forgotten until they end.
  std::map<uint64_t, uint32_t> sending_;

  // A replica's: the volume whose stream it last received, and whether it is part way through
  // receiving one, and which, as the checkpoint records them (Checkpoint::replicaOf and the rest).
  // Every commit writes them. See services/storage.md#sending-and-receiving.
  bool replica_ = false;
  uint8_t replicaOf_[desktopfs::kUuidSize] = {};
  bool receiving_ = false;
  uint8_t receivingFrom_[desktopfs::kUuidSize] = {};
  uint8_t receivingTo_[desktopfs::kUuidSize] = {};

  // A stream being received (receive()). See receive.cpp.
  class Receiver;

  // The leaves last walked to, least recently used first, at most kCachedLeaves. Several, since
  // fills and a prefetch of one file take turns with each other and with other files' fills, and
  // finding a leaf again walks down to it, reading and checking every node on the way.
  std::vector<std::shared_ptr<const Leaf>> leaves_;

  // Incremented by every commit, so a leafFor reading across a commit does not cache a leaf from
  // the replaced tree.
  uint64_t leafGeneration_ = 0;
};
} // namespace desktop::filesystem
