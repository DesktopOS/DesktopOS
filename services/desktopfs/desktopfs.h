/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <string_view>
#include <vector>

// The on-disk format only.
//
// Nothing here reads a disk, as in services/fatfs/fat.h: reading is asynchronous and the format is
// not, so the awaits live in one file and the byte layout in another.
//
// The structures are described in services/storage.md. tools/desktopfs.py implements the same
// layout in Python, and the two must agree byte for byte. The writer there computes every checksum
// and the reader here recomputes them, so a disagreement produces a volume that fails to mount
// rather than one that reads wrongly. EmptyVolume is the one volume written here whole, and
// tools/emptyvolume_test.py checks it against what the writer there makes.
namespace desktop::filesystem::desktopfs {

constexpr char kMagic[8] = {'D', 'T', 'O', 'P', 'F', 'S', '\0', '\0'};
constexpr uint32_t kVersion = 2;

// Equal to a page, since the cache is page-granular and a mismatched block size would make every
// fill straddle blocks.
constexpr uint32_t kBlockSize = 4096;

// A pointer is a block number, the hash of its contents and the generation it was born in, then
// eight bytes written as zero that keep the fanout a power of two. A node block holds exactly this
// many pointers with no header: a header would make the fanout 127, turning each tree-walk index
// step from a shift into a division.
constexpr uint32_t kPointerSize = 32;
constexpr uint32_t kFanout = kBlockSize / kPointerSize;
constexpr unsigned kFanoutShift = 7;
static_assert(kFanout == (1u << kFanoutShift));

constexpr uint64_t kSuperblockBlock = 0;
constexpr uint64_t kCheckpointFirst = 1;
constexpr uint32_t kCheckpointCount = 4;

// Object zero is never allocated: DirectoryEntry.inode must be nonzero, since zero inodes make
// programs such as zsh misidentify directories (zsh concluded it was in $HOME everywhere). Nor is
// object one, so the root has the number 2 that Unix gives a root directory.
constexpr uint64_t kObjectNone = 0;
constexpr uint64_t kObjectRoot = 2;

// The lowest number a file, directory or symlink may have.
constexpr uint64_t kFirstObject = 3;

constexpr uint16_t kTypeNone = 0;
constexpr uint16_t kTypeFile = 1;
constexpr uint16_t kTypeDirectory = 2;
constexpr uint16_t kTypeSymlink = 3;

// What an object written before modes were stored records instead of one: whether it may be run
// and whether it may be written. Neither is written any more; see ObjectHeader::mode.
constexpr uint16_t kFlagExecutable = 1 << 0;
constexpr uint16_t kFlagReadOnly = 1 << 1;

// Whether this object's bytes are stored compressed. Its tree then covers the compressed stream
// rather than the file, which is why the header carries both lengths.
constexpr uint16_t kFlagCompressed = 1 << 2;

// Whether the flags' top twelve bits hold the object's permission bits (07777), as st_mode has them
// below its type. See services/storage.md#metadata-and-images.
constexpr uint16_t kFlagMode = 1 << 3;
constexpr unsigned kModeShift = 4;
constexpr uint16_t kModeMask = 07777;

// The mode of an object written before modes were stored: the owner's alone, readable, writable
// and runnable, as everything was, and private, as nothing said otherwise. The legacy read-only
// flag, which no writer set, takes the write bit away.
constexpr uint16_t kLegacyMode = 0700;

// How much of a file one compressed chunk covers. Equal to a read buffer, so a chunk is one
// transfer and one decompression, and equal to what a page fault requests from the pager, so the
// cache's run and the format's run coincide.
constexpr uint64_t kChunkSize = 16 * kBlockSize;

constexpr size_t kObjectHeaderSize = 64;

// One snapshot: a kept root, its dead list and its name. Fixed width rather than packed like a
// directory record, since there are few and nothing gains from packing them.
constexpr size_t kSnapshotRecordSize = 512;
constexpr size_t kMaximumSnapshotName = 168;

// One dead list entry: a block and the generation it was born in.
constexpr size_t kFreedSize = 16;

constexpr size_t kDirectoryRecordSize = 16;
constexpr size_t kLabelSize = 64;
constexpr size_t kUuidSize = 16;
constexpr size_t kMaximumNameLength = 255;

// The maximum tree depth, which stops a corrupt header from sending a walk through arbitrary block
// contents. Five levels reach 128 TB.
constexpr uint32_t kMaximumLevels = 5;

// The size of the volume's cryptographic digest in bytes.
constexpr size_t kDigestSize = 32;

// SHA-256, for what xxHash64 cannot do.
//
// A pointer's checksum catches bad sectors and misdirected writes, but not deliberate tampering,
// since xxHash64 is not collision resistant. Sealing an install asks a different question (is this
// the volume that was built?), once, of a volume written once, so it can afford a much more
// expensive hash.
class Digest {
public:
  Digest();

  void add(const uint8_t *data, size_t length);
  void finish(uint8_t into[kDigestSize]);

private:
  void block(const uint8_t *at);

  uint32_t state_[8];
  uint64_t length_ = 0;
  uint8_t held_[64];
  size_t holding_ = 0;
};

// xxHash64 over a whole block.
//
// Chosen for speed and for being easy to match across two implementations, not for cryptographic
// strength: it detects bad sectors and misdirected writes, which is a pointer checksum's job.
// Sealing uses a different hash over different data.
uint64_t checksum(const uint8_t *data, size_t length);

// One pointer: the block, the hash of its contents, and its birth, the generation the next commit
// had when the block was taken. No checkpoint older than its birth can name it. Block zero is a
// hole.
//
// A snapshot is a checkpoint, so a block born after the newest snapshot is in none, and the volume
// can reuse it as soon as it stops using it; one born no later may be held by a snapshot, and goes
// on a dead list instead. See services/storage.md.
struct Pointer {
  uint64_t block = 0;
  uint64_t hash = 0;
  uint64_t birth = 0;
};

// A dead list entry: a block the volume stopped using while a snapshot may still hold it, and its
// birth, which says which snapshots those can be.
struct Freed {
  uint64_t block = 0;
  uint64_t birth = 0;
};

// One object table entry.
struct ObjectHeader {
  uint16_t type = kTypeNone;
  uint16_t flags = 0;
  uint32_t levels = 0;
  uint64_t size = 0;
  uint64_t modified = 0;
  uint64_t created = 0;
  Pointer root;

  // The number of bytes the tree holds, which differs from the file length when compressed. Zero
  // otherwise, where the two are equal.
  uint64_t stored = 0;

  bool compressed() const { return (flags & kFlagCompressed) != 0; }

  // The permission bits, recorded or, for an object written before they were, kLegacyMode.
  uint16_t mode() const {
    if (flags & kFlagMode) {
      return static_cast<uint16_t>((flags >> kModeShift) & kModeMask);
    }
    return (flags & kFlagReadOnly) ? (kLegacyMode & ~0200) : kLegacyMode;
  }

  // Records `mode`, replacing the legacy flags it supersedes.
  void setMode(uint16_t mode) {
    flags = static_cast<uint16_t>((flags & kFlagCompressed) | kFlagMode |
                                  ((mode & kModeMask) << kModeShift));
  }

  // The number of data blocks the object covers, which bounds every walk. The tree covers what is
  // stored, not the file length, and the two differ for compressed objects.
  uint64_t blocks() const {
    auto length = compressed() ? stored : size;
    return (length + kBlockSize - 1) / kBlockSize;
  }
};

// The contents of block 0, written once; everything that changes is in a checkpoint.
struct Superblock {
  // The format version the volume was written in, set whenever the magic matches, even when
  // readSuperblock then refuses it. Only kVersion is read: there is no compatibility with other
  // versions, and a volume written in one is reformatted rather than converted.
  uint32_t version = 0;
  uint64_t blockCount = 0;
  uint64_t checkpointFirst = 0;
  uint32_t checkpointCount = 0;
  std::string label;

  // The volume's UUID, in the order its canonical text names the bytes, and that text as the
  // volume's identity: `desktopfs:` and the UUID.
  uint8_t uuid[kUuidSize] = {};
  std::string identifier;

  // The digest of the volume as built, or all zeros if unsealed.
  //
  // A sealed volume cannot be written, as a property of the format rather than a policy above it: a
  // digest of a volume that later changed would describe nothing.
  uint8_t digest[kDigestSize] = {};

  bool sealed() const;
};

// One checkpoint slot. The headers of the volume's own structures are stored here rather than in
// the object table, which is where the recursion stops. A snapshot keeps an object table and what
// it reaches, so the free map, the snapshot table and the dead lists are in none.
struct Checkpoint {
  uint64_t generation = 0;
  uint64_t nextObject = 0;
  uint64_t blocksUsed = 0;
  uint64_t time = 0;
  ObjectHeader table;
  ObjectHeader map;
  ObjectHeader snapshots;

  // The live volume's dead list: blocks it stopped using since the newest snapshot that were born
  // no later than it, which that snapshot may hold.
  ObjectHeader dead;

  // The first block of this checkpoint's intent log, which the commit that wrote it took and marked
  // used, or zero for none: what fsync made durable since, which a mount replays. Zero in a volume
  // the host writer or EmptyVolume writes. See services/storage.md#the-intent-log.
  uint64_t log = 0;

  // kCheckpointDiscarded or not. Zero in a volume the host writer or EmptyVolume writes.
  uint64_t flags = 0;
};

// Every block free before the commit that wrote this checkpoint had been discarded, so a mount
// need not discard them all again; only the blocks that commit freed may not have been. See
// services/storage.md#discarding-free-blocks.
constexpr uint64_t kCheckpointDiscarded = 1;

// The intent log. Each block holds this header, then records, and is written whole, once, to the
// block the one before named as `next`, so a torn write fails its checksum and ends the log.
constexpr char kLogMagic[8] = {'D', 'T', 'O', 'P', 'L', 'O', 'G', '\0'};
constexpr size_t kLogHeaderSize = 48;

// A record: one file's length, time and flags, then each data pointer it changed since the
// checkpoint, by index. 32 bytes, then 40 per pointer.
constexpr size_t kLogRecordSize = 32;
constexpr size_t kLogEntrySize = 8 + kPointerSize;

struct LogEntry {
  uint64_t index = 0;
  Pointer pointer;
};

struct LogRecord {
  uint64_t object = 0;
  uint64_t size = 0;
  uint64_t modified = 0;
  uint16_t flags = 0;
  std::vector<LogEntry> entries;

  size_t bytes() const { return kLogRecordSize + (entries.size() * kLogEntrySize); }
};

struct LogBlock {
  // The generation of the checkpoint whose log this is, and this block's place in it, from zero.
  uint64_t generation = 0;
  uint64_t sequence = 0;

  // Where the next block of the log goes, taken before this one was written.
  uint64_t next = 0;
  std::vector<LogRecord> records;
};

// Fills a block with a log block and computes its checksum. False, writing nothing, if the records
// do not fit.
bool writeLogBlock(uint8_t *block, const LogBlock &from);

// Reads a log block. False for anything but the block `sequence` of the log of checkpoint
// `generation` whose checksum matches, which is where a log ends.
bool readLogBlock(const uint8_t *block, uint64_t generation, uint64_t sequence, LogBlock &into);

// One snapshot. A generation of zero is an unused slot.
struct Snapshot {
  uint64_t generation = 0;
  uint64_t time = 0;
  ObjectHeader table;

  // Blocks the volume stopped using between the snapshot before this one and this one that were
  // born no later than the one before, which it may hold. The volume's dead list as it was when
  // this snapshot was taken, and what forgetting the one before added to it.
  ObjectHeader dead;
  std::string name;
};

// One directory record.
struct Record {
  uint64_t object = 0;
  uint32_t length = 0;
  uint16_t type = kTypeNone;
  uint16_t flags = 0;
  std::string name;
};

// Reads block zero. False for anything that is not a volume of this format, which is a normal
// result used to match volumes to formats, not a failure.
bool readSuperblock(const uint8_t *block, Superblock &into);

// Reads one checkpoint slot. False for a slot never written or with a bad checksum; either way a
// mount cannot use it.
bool readCheckpoint(const uint8_t *block, Checkpoint &into);

// Reads an object header from an object table block. False for an implausible header: an unknown
// type, or a depth that cannot hold the claimed size.
bool readObjectHeader(const uint8_t *at, ObjectHeader &into);

// Reads the pointer at a slot of a node block.
Pointer readPointer(const uint8_t *block, uint32_t slot);

// Writes a pointer into a slot of a node block.
void writePointer(uint8_t *block, uint32_t slot, const Pointer &from);

// Reads and writes a dead list entry at a slot of one of the list's blocks.
Freed readFreed(const uint8_t *block, uint32_t slot);
void writeFreed(uint8_t *block, uint32_t slot, const Freed &from);

// Reads one snapshot record. False for an unused or implausible slot.
bool readSnapshot(const uint8_t *at, Snapshot &into);

void writeSnapshot(uint8_t *at, const Snapshot &from);

// Reads the record at `offset` in a directory block and advances `offset` past it. False at the end
// of the block: a zero-length record or no room for another header.
bool readRecord(const uint8_t *block, size_t &offset, Record &into);

// The writing half of the format.
//
// Writes are always whole blocks: a checkpoint is one, and object headers are written into a block
// about to be written. Nothing here reads a disk either.
void writeObjectHeader(uint8_t *at, const ObjectHeader &from);

// Fills a block with a checkpoint and computes its checksum. The caller chooses the slot from the
// generation.
void writeCheckpoint(uint8_t *block, const Checkpoint &from);

// Fills block 0 with a superblock of this version and computes its checksum. `from.identifier` is
// not read: the UUID is the identity.
void writeSuperblock(uint8_t *block, const Superblock &from);

// A volume holding nothing but an empty root directory, laid out as tools/mkdesktopfs.py lays out
// one made with no entries, byte for byte: the superblock, the checkpoint slots with generation 1
// in its slot, the root directory's one block, the free map, its tree, and the object table. Those
// are the volume's first used() blocks, and the map marks every block after them free, so they are
// all a writer writes: nothing reads a free block.
//
// The slots generation 1 does not use are blocks of zeros rather than blocks to skip, since a
// device can hold an earlier volume's checkpoints, and a mount would choose one with a higher
// generation.
class EmptyVolume {
public:
  // False if `blockCount` blocks cannot hold the volume with a block to spare, which is the
  // smallest volume the host writer makes. `time` is every timestamp, in seconds since the epoch.
  bool layout(uint64_t blockCount, std::string_view label, const uint8_t uuid[kUuidSize],
              uint64_t time);

  uint64_t used() const { return used_; }

  // The contents of a block below used().
  void fill(uint64_t block, uint8_t into[kBlockSize]) const;

private:
  // The map's blocks, each covering kBlockSize * 8 of the volume's, and the bits it sets.
  void fillMap(uint64_t index, uint8_t into[kBlockSize]) const;

  void fillTable(uint8_t into[kBlockSize]) const;

  Superblock superblock_;
  Checkpoint checkpoint_;
  ObjectHeader root_;
  uint64_t used_ = 0;
  uint64_t rootBlock_ = 0;
  uint64_t tableBlock_ = 0;

  // The free map's tree, from its data blocks up: the pointers at each level, and the block the
  // first of each level after the data is in. Those of a level are in consecutive blocks.
  std::vector<std::vector<Pointer>> levels_;
  std::vector<uint64_t> firstNode_;
};

// The offsets of the two fields excluded from a seal, which every seal computation must agree on.
constexpr size_t kSuperChecksumOffset = 112;
constexpr size_t kSuperDigestOffset = 120;

// Which slot of a level-`level` node covers data block `index` of an object. Level one is the node
// whose pointers name data blocks.
inline uint32_t slotFor(uint64_t index, uint32_t level) {
  return static_cast<uint32_t>((index >> (kFanoutShift * (level - 1))) & (kFanout - 1));
}

// Whether an object of that many blocks fits at that depth. A header claiming otherwise is refused
// rather than walked.
bool levelsHold(uint32_t levels, uint64_t blocks);
} // namespace desktop::filesystem::desktopfs
