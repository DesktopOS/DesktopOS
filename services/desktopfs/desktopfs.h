/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "cipher.h"

#include <stddef.h>
#include <stdint.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The on-disk format only.
//
// Nothing here reads a disk, as in services/fatfs/fat.h: reading is asynchronous and the format is
// not, so the awaits live in one file and the byte layout in another.
//
// The structures are described in services/storage.md. tools/desktopfs.py implements the same
// layout in Python, and the two must agree byte for byte. The writer there computes every check
// and the reader here recomputes them, so a disagreement produces a volume that fails to mount
// rather than one that reads wrongly. EmptyVolume is the one volume written here whole, and
// tools/emptyvolume_test.py checks it against what the writer there makes.
namespace desktop::filesystem::desktopfs {

constexpr char kMagic[8] = {'D', 'T', 'O', 'P', 'F', 'S', '\0', '\0'};
constexpr uint32_t kVersion = 3;

// Equal to a page, since the cache is page-granular and a mismatched block size would make every
// fill straddle blocks.
constexpr uint32_t kBlockSize = 4096;

// A pointer is a block number and flags, a birth and a key generation, then a 128-bit check of the
// block. A node block holds exactly this many pointers with no header: a header would make the
// fanout 127, turning each tree-walk index step from a shift into a division.
constexpr uint32_t kPointerSize = 32;
constexpr uint32_t kFanout = kBlockSize / kPointerSize;
constexpr unsigned kFanoutShift = 7;
static_assert(kFanout == (1u << kFanoutShift));

// Block numbers and births are 48 bits, which leaves the top sixteen of each eight bytes for the
// pointer's flags and its key generation. 2^48 blocks of 4 KB is 1 EB.
constexpr uint64_t kPointerFieldMask = (uint64_t{1} << 48) - 1;

// The root area: the superblock, the checkpoint slots and the key area, which the volume holds
// twice, at its start and, reversed, at its end, so each copy's superblock is at one end of the
// volume. A bad sector in one copy leaves the other. See rootBlock().
constexpr uint64_t kSuperblockBlock = 0;
constexpr uint64_t kCheckpointFirst = 1;
constexpr uint32_t kCheckpointCount = 4;
constexpr uint64_t kKeyAreaFirst = kCheckpointFirst + kCheckpointCount;
constexpr uint32_t kKeyAreaBlocks = 4;
constexpr uint64_t kRootAreaBlocks = kKeyAreaFirst + kKeyAreaBlocks;

// The key generation a volume encrypted when it is made is under, and the first of one encrypted
// later; zero is the clear.
constexpr uint16_t kFirstKey = 1;

// Where block `at` of the root area is, in the copy at the volume's start or the one at its end.
inline uint64_t rootBlock(uint64_t blockCount, uint64_t at, bool end) {
  return end ? blockCount - 1 - at : at;
}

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

// Whether some chunk of this object is stored compressed, so its bytes are read a chunk at a time
// and decompressed, and it may not be written.
constexpr uint16_t kFlagCompressed = 1 << 0;

// The permission bits an object header records, as st_mode has them below its type.
constexpr uint16_t kModeMask = 07777;

// How much of a file one compressed chunk covers, aligned within the file. Equal to a read buffer,
// so a chunk is one transfer and one decompression, and equal to what a page fault requests from
// the pager, so the cache's run and the format's run coincide.
constexpr uint64_t kChunkBlocks = 16;
constexpr uint64_t kChunkSize = kChunkBlocks * kBlockSize;

// A pointer's flags. A mirrored block has a copy at its partner (partnerOf), which every read
// falls back to; see services/storage.md#mirrored-metadata.
constexpr uint16_t kPointerMirrored = 1 << 0;

// The first pointer of a compressed chunk records how the chunk is compressed and in how many
// blocks, which it and the pointers after it name; the rest of the chunk's pointers are holes. What
// is stored is the length of the LZ4 block, four bytes, then the block. See
// services/storage.md#compression-and-sealing.
constexpr unsigned kPointerAlgorithmShift = 1;
constexpr uint16_t kPointerAlgorithmMask = 0x3 << kPointerAlgorithmShift;
constexpr unsigned kPointerStoredShift = 3;
constexpr uint16_t kPointerStoredMask = 0xf << kPointerStoredShift;
constexpr uint16_t kAlgorithmLz4 = 1;

constexpr size_t kObjectHeaderSize = 128;

// Times are recorded in nanoseconds since the epoch.
constexpr uint64_t kNanoseconds = 1000000000;

// One snapshot: a kept root, its dead list, its name and its identity. Fixed width rather than
// packed like a directory record, since there are few and nothing gains from packing them.
constexpr size_t kSnapshotRecordSize = 1024;
constexpr size_t kMaximumSnapshotName = 255;

// Who took a snapshot.
constexpr uint16_t kSnapshotTaken = 1;
constexpr uint16_t kSnapshotAutomatic = 2;
constexpr uint16_t kSnapshotReceived = 3;

// One dead list or kept list entry: a block and the generation it was born in.
constexpr size_t kFreedSize = 16;

// One entry of the shared-block table: a run of blocks, and how many files beyond one name each.
constexpr size_t kSharedSize = 16;

constexpr size_t kDirectoryRecordSize = 16;
constexpr size_t kLabelSize = 64;
constexpr size_t kUuidSize = 16;
constexpr size_t kMaximumNameLength = 255;

// The maximum tree depth, which stops a corrupt header from sending a walk through arbitrary block
// contents. Five levels reach 128 TB.
constexpr uint32_t kMaximumLevels = 5;

// The size of the volume's cryptographic digest in bytes.
constexpr size_t kDigestSize = 32;

// How a volume checks its blocks: what the superblock records, and what every pointer's check is.
// XXH3-128 on a writable volume, and on a sealed one SHA-256, truncated to 128 bits, which makes
// its tree a hash tree ending in the seal.
constexpr uint16_t kChecksXxh3 = 1;
constexpr uint16_t kChecksSha256 = 2;

// The superblock's flags, which say what the volume is for. kVolumeUser marks a volume made to hold
// a person's files, which the namespace may choose as the user volume without being told its
// identity (services/storage.md#the-system-and-user-volumes). A volume with a flag this version
// does not know is refused, as one with an unknown feature is.
constexpr uint16_t kVolumeUser = 1 << 0;
constexpr uint16_t kKnownVolumeFlags = kVolumeUser;

// The features a volume may use, which the checkpoint records. A build mounts no volume that uses
// one it does not know, so a fallback to an older build refuses a volume rather than misreading it.
//
// kFeatureMirrored: blocks may have copies at their partners, which freeing a block frees too.
// kFeatureConverting: the volume is part way through being converted to another key generation,
// which the checkpoint's convert fields describe, so blocks are under two.
// kFeatureReverting: the next mount returns the live volume to the snapshot Checkpoint::revert
// names before serving anything, which a build that ignored it would serve unreverted.
// kFeatureNamesLogged: the intent log may hold records of names made, removed and renamed and of
// files exchanged (kLogMake and those after it), past which a build that replays only kLogData
// would stop, losing what fsync made durable. Every checkpoint a build that writes them commits
// has it.
// kFeatureShared: some blocks more than one file names, which the shared-block table counts, and a
// build that does not know would free one while another file still uses it.
// kFeatureReplica: the volume is a replica, made by receiving a stream sent from another volume
// (Checkpoint::replicaOf), whose contents only receiving changes, which a build that does not know
// would let anything write. See services/storage.md#sending-and-receiving.
constexpr uint64_t kFeatureMirrored = 1 << 0;
constexpr uint64_t kFeatureConverting = 1 << 1;
constexpr uint64_t kFeatureReverting = 1 << 2;
constexpr uint64_t kFeatureNamesLogged = 1 << 3;
constexpr uint64_t kFeatureShared = 1 << 4;
constexpr uint64_t kFeatureReplica = 1 << 5;
constexpr uint64_t kKnownFeatures = kFeatureMirrored | kFeatureConverting | kFeatureReverting |
                                    kFeatureNamesLogged | kFeatureShared | kFeatureReplica;

// Where a mirrored block's copy is: the block with the superblock's mirror distance, a power of
// two, flipped. Each of the two is the other's partner, and a run of blocks inside one aligned
// stretch of that length has its copies in a run too.
inline uint64_t partnerOf(uint64_t block, uint64_t distance) { return block ^ distance; }

// The mirror distance a writable volume of that many blocks is made with: 512 MB, or on one under
// 2 GB the largest power of two no more than a quarter of it. Zero, mirroring nothing, unless the
// blocks an empty volume uses past its root area, and their copies, all fit below the root area at
// its end: so not under 64 blocks, nor over 16 TB, whose free map alone is longer than 512 MB.
uint64_t mirrorDistance(uint64_t blockCount);

// SHA-256, for what XXH3 cannot do.
//
// A pointer's check catches bad sectors and misdirected writes, but not deliberate tampering, since
// XXH3 is not collision resistant. Sealing an install asks a different question (is this the
// volume that was built?), once, of a volume written once, so it can afford a much more expensive
// hash.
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

// A block's 128-bit check.
struct Check {
  uint64_t low = 0;
  uint64_t high = 0;

  bool operator==(const Check &) const = default;
};

// XXH3-128 of one block, with the default secret and no seed, as `xxh128sum` computes it.
//
// Chosen for speed and for being easy to match across two implementations, not for cryptographic
// strength: it detects bad sectors and misdirected writes, which is a pointer check's job. Sealing
// uses a different hash over different data.
Check check(const uint8_t block[kBlockSize]);

// A sealed volume's check of a block: SHA-256, its first sixteen bytes as the low and high halves.
Check sealCheck(const uint8_t block[kBlockSize]);

// One pointer: the block and the check of its contents, its birth, the generation the next commit
// had when the block was taken, and the key generation it is encrypted under, zero for the clear.
// No checkpoint older than its birth can name it. Block zero is a hole.
//
// A snapshot is a checkpoint, so a block born after the newest snapshot is in none, and the volume
// can reuse it as soon as it stops using it; one born no later may be held by a snapshot, and goes
// on a dead list instead. See services/storage.md.
struct Pointer {
  uint64_t block = 0;
  Check check;
  uint64_t birth = 0;
  uint16_t flags = 0;
  uint16_t key = 0;
};

// A dead list entry: a block the volume stopped using while a snapshot may still hold it, and its
// birth, which says which snapshots those can be.
struct Freed {
  uint64_t block = 0;
  uint64_t birth = 0;
};

// A shared-block table entry: `length` blocks from `block`, each of which `extra` files name
// besides one. A block in no run has one owner. See services/storage.md#clones.
struct Shared {
  uint64_t block = 0;
  uint32_t length = 0;
  uint32_t extra = 0;
};

// One object table entry.
struct ObjectHeader {
  uint16_t type = kTypeNone;
  uint16_t flags = 0;
  uint32_t levels = 0;
  uint16_t permissions = 0;
  uint64_t size = 0;

  // In nanoseconds since the epoch.
  uint64_t modified = 0;
  uint64_t created = 0;

  // The generation of the commit that first published the object; with its number, its identity.
  uint64_t born = 0;

  // The directory that names it. The root names itself.
  uint64_t parent = 0;

  // The generations of the commits that last changed its bytes, last changed anything of it, and
  // last gave it another file's tree.
  uint64_t contents = 0;
  uint64_t changed = 0;
  uint64_t grafted = 0;

  Pointer root;

  // How many data blocks it holds, its holes not counted, if `counted`: a header written by the
  // host writer or a build that does not count them has none, and the count is taken when the
  // object's block list is next loaded. Kept on the volume as one more than the count, so the
  // zeroes such a build writes there read as no count. See services/storage.md#allocated-blocks.
  uint64_t occupied = 0;
  bool counted = false;

  bool compressed() const { return (flags & kFlagCompressed) != 0; }

  uint16_t mode() const { return permissions & kModeMask; }
  void setMode(uint16_t mode) { permissions = mode & kModeMask; }

  // The number of data blocks the object covers, which bounds every walk.
  uint64_t blocks() const { return (size + kBlockSize - 1) / kBlockSize; }
};

// The contents of the superblock, written once, at both ends of the volume; everything that
// changes is in a checkpoint.
struct Superblock {
  // The format version the volume was written in, set whenever the magic matches, even when
  // readSuperblock then refuses it. Only kVersion is read: there is no compatibility with other
  // versions, and a volume written in one is reformatted rather than converted.
  uint32_t version = 0;
  uint64_t blockCount = 0;
  std::string label;

  // The volume's UUID, in the order its canonical text names the bytes, and that text as the
  // volume's identity: `desktopfs:` and the UUID.
  uint8_t uuid[kUuidSize] = {};
  std::string identifier;

  // How every pointer checks its block.
  uint16_t checks = kChecksXxh3;

  // kVolumeUser, or nothing.
  uint16_t flags = 0;

  // The distance between a mirrored block and its copy, a power of two, or zero on a volume that
  // mirrors nothing, as a sealed one does not. See partnerOf().
  uint64_t mirror = 0;

  // The digest of the volume as built, or all zeros if unsealed.
  //
  // A sealed volume cannot be written, as a property of the format rather than a policy above it: a
  // digest of a volume that later changed would describe nothing.
  uint8_t digest[kDigestSize] = {};

  bool sealed() const;
};

// One checkpoint slot. The headers of the volume's own structures are stored here rather than in
// the object table, which is where the recursion stops. A snapshot keeps an object table and what
// it reaches, so the object map, the free map, the snapshot table and the lists are in none.
struct Checkpoint {
  uint64_t generation = 0;

  // The key generation the rest of the checkpoint is encrypted under, zero for the clear. While the
  // volume converts, the one converted to, or when that is the clear, the one converted from, so a
  // volume any of which is encrypted is locked until it is given that key.
  uint16_t key = 0;

  // When the volume was made, in nanoseconds since the epoch, which every commit carries forward.
  uint64_t time = 0;

  // Which kKnownFeatures the volume uses.
  uint64_t features = 0;

  uint64_t nextObject = 0;
  uint64_t blocksUsed = 0;

  // The first block of this checkpoint's intent log, which the commit that wrote it took and marked
  // used, or zero for none: what fsync made durable since, which a mount replays. Zero in a volume
  // the host writer or EmptyVolume writes. See services/storage.md#the-intent-log.
  uint64_t log = 0;

  // kCheckpointDiscarded, kCheckpointDamaged and kCheckpointCounted. Zero in a volume the host
  // writer or EmptyVolume writes.
  uint64_t flags = 0;

  // When a scrub last went over the whole volume, in nanoseconds since the epoch, or zero for one
  // never scrubbed, which is due as if scrubbed when it was made. See
  // services/storage.md#scrubbing.
  uint64_t scrubbed = 0;

  // With kFeatureConverting, the conversion under way: the key generation it converts from, the one
  // everything is written under now, zero for the clear, and how far it has got. Every object
  // numbered below `convertObject`, and that object's data blocks below `convertIndex`, are under
  // `convertTo`. Zero without the feature. See services/storage.md#converting.
  uint16_t convertFrom = 0;
  uint16_t convertTo = 0;
  uint64_t convertObject = 0;
  uint64_t convertIndex = 0;

  // How many blocks the newest snapshot alone holds, which forgetting it would free: the entries of
  // the live volume's dead list born after the snapshot before it. Every other snapshot's count is
  // in its record (Snapshot::held). Zero with no snapshot. See services/storage.md#snapshots.
  uint64_t held = 0;

  // With kFeatureReverting, the generation of the snapshot the next mount returns the live volume
  // to; zero without it. See services/storage.md#reverting.
  uint64_t revert = 0;

  ObjectHeader table;

  // A bit for each object number, set when the number is in use or is never allocated (0 and 1), so
  // a mount finds the free numbers without reading the table.
  ObjectHeader objects;

  ObjectHeader map;
  ObjectHeader snapshots;

  // The live volume's dead list: blocks it stopped using since the newest snapshot that were born
  // no later than it, which that snapshot may hold.
  ObjectHeader dead;

  // Runs of blocks more than one file names (Shared), with kFeatureShared. See
  // services/storage.md#clones.
  ObjectHeader shared;

  // Blocks open orphans hold that a snapshot or another file may hold too, entries as the dead
  // list's, which a mount gives back as a removal would. See
  // services/storage.md#removed-open-files.
  ObjectHeader kept;

  // With kFeatureReplica, the UUID of the volume whose stream it last received; zeros without it.
  uint8_t replicaOf[kUuidSize] = {};

  // With kCheckpointReceiving, the stream a replica is part way through receiving: the UUIDs of the
  // snapshot it starts from, zeros for a full stream, and of the one it ends in. Only that stream
  // is received until it is whole. Zeros without the flag. See
  // services/storage.md#sending-and-receiving.
  uint8_t receivingFrom[kUuidSize] = {};
  uint8_t receivingTo[kUuidSize] = {};
};

// Every block free before the commit that wrote this checkpoint had been discarded, so a mount
// need not discard them all again; only the blocks that commit freed may not have been. See
// services/storage.md#discarding-free-blocks.
constexpr uint64_t kCheckpointDiscarded = 1;

// A scrub found damage it could not repair: a block no copy of which matched its pointer. Every
// mount logs it, until a scrub over the whole volume finds none. See services/storage.md#scrubbing.
constexpr uint64_t kCheckpointDamaged = 2;

// The snapshots' counts of what each alone holds (Snapshot::held and Checkpoint::held) are current.
// A build that does not keep them writes checkpoints without this, and a mount of one that holds
// snapshots counts them again from the dead lists.
constexpr uint64_t kCheckpointCounted = 4;

// A replica is part way through receiving the stream Checkpoint::receivingFrom and receivingTo
// name, so it differs from its newest snapshot.
constexpr uint64_t kCheckpointReceiving = 8;

// The intent log. Each block holds this header, then records, and is written whole, once, to the
// block the one before named as `next`, so a torn write fails its check and ends the log.
constexpr char kLogMagic[8] = {'D', 'T', 'O', 'P', 'L', 'O', 'G', '\0'};
constexpr size_t kLogHeaderSize = 56;

// A record: 40 bytes saying what it records and of which object, then what its kind adds: for
// kLogData, 40 bytes for each data pointer, and for one naming names, the names. See LogRecord.
constexpr size_t kLogRecordSize = 40;
constexpr size_t kLogEntrySize = 8 + kPointerSize;

// What a record says. kLogData: a file's data and length, and its time and mode. The rest change
// names, each as the call that made it did, so a mount replaying them in order ends with the
// volume as it was when the last was written (services/storage.md#the-intent-log); a volume whose
// checkpoints say kFeatureNamesLogged may hold them.
//
// - kLogMake: a file made in `directory`, named `name`, with `flags` its type, `mode`, and
//   `modified` its time; with no name, a draft, which nothing names (File.draft).
// - kLogRemove: `name` taken out of `directory`, which named `object`, a file.
// - kLogRename: `name` in `directory`, which named `object`, given the name `to` in `into`,
//   replacing a file named so there when `flags` has kLogReplace.
// - kLogExchange: what `object` and `other` hold swapped (File.exchange).
constexpr uint16_t kLogData = 1;
constexpr uint16_t kLogMake = 2;
constexpr uint16_t kLogRemove = 3;
constexpr uint16_t kLogRename = 4;
constexpr uint16_t kLogExchange = 5;

constexpr uint16_t kLogReplace = 1;

struct LogEntry {
  uint64_t index = 0;
  Pointer pointer;
};

struct LogRecord {
  uint16_t kind = kLogData;
  uint64_t object = 0;

  // kLogData's: the file's length, time, flags and mode, and the pointers it changed.
  uint64_t size = 0;
  uint64_t modified = 0;
  uint16_t flags = 0;
  uint16_t mode = 0;
  std::vector<LogEntry> entries;

  // The others': the directories and names a name is changed in, and the file an exchange swaps
  // with. Stored in the fields kLogData has for its length and time, and the names after them.
  uint64_t directory = 0;
  uint64_t into = 0;
  uint64_t other = 0;
  std::string name;
  std::string to;

  // What the names take after the 40 bytes: their two lengths, then each, rounded up to 8 bytes.
  size_t named() const { return (4 + name.size() + to.size() + 7) & ~size_t{7}; }

  size_t bytes() const {
    switch (kind) {
    case kLogData:
      return kLogRecordSize + (entries.size() * kLogEntrySize);
    case kLogExchange:
      return kLogRecordSize;
    default:
      return kLogRecordSize + named();
    }
  }
};

struct LogBlock {
  // The generation of the checkpoint whose log this is, and this block's place in it, from zero.
  uint64_t generation = 0;
  uint64_t sequence = 0;

  // Where the next block of the log goes, taken before this one was written.
  uint64_t next = 0;
  std::vector<LogRecord> records;
};

// Fills a block with a log block and computes its check. False, writing nothing, if the records do
// not fit.
bool writeLogBlock(uint8_t *block, const LogBlock &from);

// Reads a log block. False for anything but the block `sequence` of the log of checkpoint
// `generation` whose check matches, which is where a log ends.
bool readLogBlock(const uint8_t *block, uint64_t generation, uint64_t sequence, LogBlock &into);

// One snapshot. A generation of zero is an unused slot.
struct Snapshot {
  uint64_t generation = 0;

  // In nanoseconds since the epoch.
  uint64_t time = 0;

  // How many blocks only this snapshot holds, which forgetting it would free: the entries of the
  // dead list of what follows it, the next snapshot, born after the one before it. The newest
  // snapshot's is the checkpoint's (Checkpoint::held), since the live volume's dead list grows with
  // every commit; its record keeps zero.
  uint64_t held = 0;

  uint16_t kind = kSnapshotTaken;

  // Names the snapshot across volumes, and for a received one, the snapshot it was received from.
  uint8_t uuid[kUuidSize] = {};
  uint8_t source[kUuidSize] = {};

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

// Reads a superblock. False for anything that is not a volume of this format, which is a normal
// result used to match volumes to formats, not a failure.
bool readSuperblock(const uint8_t *block, Superblock &into);

// A UUID as its canonical text names it, as a volume's identifier has it after `desktopfs:`.
std::string formatUuid(const uint8_t *at);

// How many bytes a checkpoint keeps in the clear: its generation, the key generation of the rest,
// and its check, which covers the block as stored, so a mount can choose the newest before
// decrypting.
constexpr size_t kCheckpointClear = 32;

// Reads one checkpoint slot as stored. False for a slot never written or with a bad check; either
// way a mount cannot use it. Of a checkpoint under a key, only the generation and the key are read:
// readCheckpointBody reads the rest once it is decrypted.
bool readCheckpoint(const uint8_t *block, Checkpoint &into);

// Reads what follows a checkpoint's clear part, from a block holding it in the clear. False for
// implausible structures, which is also what a wrong key gives.
bool readCheckpointBody(const uint8_t *block, Checkpoint &into);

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

// The same for the shared-block table.
Shared readShared(const uint8_t *block, uint32_t slot);
void writeShared(uint8_t *block, uint32_t slot, const Shared &from);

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

// Fills a block with a checkpoint and computes its check. The caller chooses the slot from the
// generation. A checkpoint under a key is then encrypted with encryptCheckpoint.
void writeCheckpoint(uint8_t *block, const Checkpoint &from);

// Encrypts all but the clear part of a checkpoint going to block `number`, and checks it again,
// since the check covers it as stored. decryptCheckpoint undoes the first, so readCheckpointBody
// can read it.
void encryptCheckpoint(uint8_t *block, uint64_t number, const Cipher &cipher);
void decryptCheckpoint(uint8_t *block, uint64_t number, const Cipher &cipher);

// The key area: each copy begins with this, a generation, the length of what it holds and that
// payload's SHA-256, and a mount takes the newest copy whose digest matches. What the payload says
// is the Lock service's; see services/encryption-proposal.md#the-key-area.
constexpr char kKeyAreaMagic[8] = {'D', 'T', 'O', 'P', 'K', 'E', 'Y', 'S'};
constexpr size_t kKeyAreaHeader = 64;
constexpr size_t kKeyAreaPayload = kKeyAreaBlocks * kBlockSize - kKeyAreaHeader;

// Reads one copy of the key area, kKeyAreaBlocks blocks. False for one never written or damaged.
bool readKeyArea(const uint8_t *area, uint64_t &generation, std::vector<uint8_t> &payload);

// Fills kKeyAreaBlocks blocks with a copy of the key area. False if the payload does not fit.
bool writeKeyArea(uint8_t *area, uint64_t generation, const std::vector<uint8_t> &payload);

// Fills a block with a superblock of this version and computes its check. `from.identifier` is not
// read: the UUID is the identity.
void writeSuperblock(uint8_t *block, const Superblock &from);

// A volume holding nothing but an empty root directory, laid out as tools/mkdesktopfs.py lays out
// one made with no entries, byte for byte: the root area, the root directory's one block, the free
// map, its tree, the object map and the object table, then the root area's copy at the end of the
// volume. Every block past the root area below used() is mirrored, its copy mirror() blocks on
// (mirrorDistance()), unless the volume mirrors nothing. Those are the blocks of runs(), and the
// map marks every other block free, so they are all a writer writes: nothing reads a free block.
//
// The slots generation 1 does not use are blocks of zeros rather than blocks to skip, since a
// device can hold an earlier volume's checkpoints, and a mount would choose one with a higher
// generation. So is the key area, but for an encrypted volume's, which holds what unlocks it.
//
// An encrypted volume is under key generation kFirstKey: every block but the superblock, the key
// area and the checkpoint's clear part.
class EmptyVolume {
public:
  // False if `blockCount` blocks cannot hold the volume with a block to spare, which is the
  // smallest volume the host writer makes. `time` is every timestamp, in seconds since the epoch.
  //
  // With a cipher, which must outlive this, the volume is encrypted, and `keys` is what its key
  // area holds; false if that does not fit.
  //
  // `volumeFlags` are the superblock's, such as kVolumeUser.
  bool layout(uint64_t blockCount, std::string_view label, const uint8_t uuid[kUuidSize],
              uint64_t time, const Cipher *cipher = nullptr, const std::vector<uint8_t> &keys = {},
              uint16_t volumeFlags = 0);

  uint64_t used() const { return used_; }

  // The first block of the root area's copy at the end, which runs to the volume's end.
  uint64_t tail() const { return superblock_.blockCount - kRootAreaBlocks; }

  // The mirror distance, and so where the copies of the blocks from the root area to used() are;
  // zero for a volume that mirrors nothing.
  uint64_t mirror() const { return superblock_.mirror; }

  // Every block the volume uses, as [first, end) runs in ascending order: from block 0 to used(),
  // their copies, and from tail() to the end.
  std::vector<std::pair<uint64_t, uint64_t>> runs() const;

  // How many blocks it uses, which is what its map marks.
  uint64_t blocksUsed() const;

  // The contents of a block of runs(), as the device holds them.
  void fill(uint64_t block, uint8_t into[kBlockSize]) const;

private:
  // A block's contents before encryption.
  void fillClear(uint64_t block, uint8_t into[kBlockSize]) const;

  // The map's blocks, each covering kBlockSize * 8 of the volume's, and the bits it sets.
  void fillMap(uint64_t index, uint8_t into[kBlockSize]) const;

  void fillTable(uint8_t into[kBlockSize]) const;

  Superblock superblock_;
  Checkpoint checkpoint_;
  ObjectHeader root_;
  uint64_t used_ = 0;
  uint64_t rootBlock_ = 0;
  uint64_t tableBlock_ = 0;
  uint64_t objectsBlock_ = 0;

  // The free map's tree, from its data blocks up: the pointers at each level, and the block the
  // first of each level after the data is in. Those of a level are in consecutive blocks.
  std::vector<std::vector<Pointer>> levels_;
  std::vector<uint64_t> firstNode_;

  // An encrypted volume's cipher and key generation, and its key area, kKeyAreaBlocks blocks.
  const Cipher *cipher_ = nullptr;
  uint16_t key_ = 0;
  std::vector<uint8_t> keyArea_;
};

// The offsets of the two fields excluded from a seal, which every seal computation must agree on.
constexpr size_t kSuperCheckOffset = 128;
constexpr size_t kSuperDigestOffset = 144;

// Which slot of a level-`level` node covers data block `index` of an object. Level one is the node
// whose pointers name data blocks.
inline uint32_t slotFor(uint64_t index, uint32_t level) {
  return static_cast<uint32_t>((index >> (kFanoutShift * (level - 1))) & (kFanout - 1));
}

// Whether an object of that many blocks fits at that depth. A header claiming otherwise is refused
// rather than walked.
bool levelsHold(uint32_t levels, uint64_t blocks);
} // namespace desktop::filesystem::desktopfs
