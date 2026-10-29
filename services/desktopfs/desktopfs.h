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

// The on-disk format only.
//
// Nothing here reads a disk, as in services/fatfs/fat.h: reading is asynchronous and the format is
// not, so the awaits live in one file and the byte layout in another.
//
// The structures are described in services/storage.md. tools/desktopfs.py implements the same
// layout in Python, and the two must agree byte for byte. The writer there computes every checksum
// and the reader here recomputes them, so a disagreement produces a volume that fails to mount
// rather than one that reads wrongly.
namespace desktop::filesystem::desktopfs {

constexpr char kMagic[8] = {'D', 'T', 'O', 'P', 'F', 'S', '\0', '\0'};
constexpr uint32_t kVersion = 1;

// Equal to a page, since the cache is page-granular and a mismatched block size would make every
// fill straddle blocks.
constexpr uint32_t kBlockSize = 4096;

// A pointer is a block number and the hash of its contents. A node block holds exactly this many
// pointers with no header: a header would make the fanout 255, turning each tree-walk index step
// from a shift into a division.
constexpr uint32_t kPointerSize = 16;
constexpr uint32_t kFanout = kBlockSize / kPointerSize;
constexpr unsigned kFanoutShift = 8;
static_assert(kFanout == (1u << kFanoutShift));

constexpr uint64_t kSuperblockBlock = 0;
constexpr uint64_t kCheckpointFirst = 1;
constexpr uint32_t kCheckpointCount = 4;

// Object zero is never allocated: DirectoryEntry.inode must be nonzero, since zero inodes make
// programs such as zsh misidentify directories (zsh concluded it was in $HOME everywhere).
constexpr uint64_t kObjectNone = 0;
constexpr uint64_t kObjectFreeMap = 1;
constexpr uint64_t kObjectRoot = 2;

// The lowest number a file, directory or symlink may have. The three below it describe the volume
// rather than live in it, so they are never allocated or freed.
constexpr uint64_t kFirstObject = 3;

constexpr uint16_t kTypeNone = 0;
constexpr uint16_t kTypeFile = 1;
constexpr uint16_t kTypeDirectory = 2;
constexpr uint16_t kTypeSymlink = 3;

constexpr uint16_t kFlagExecutable = 1 << 0;
constexpr uint16_t kFlagReadOnly = 1 << 1;

// Whether this object's bytes are stored compressed. Its tree then covers the compressed stream
// rather than the file, which is why the header carries both lengths.
constexpr uint16_t kFlagCompressed = 1 << 2;

// How much of a file one compressed chunk covers. Equal to a read buffer, so a chunk is one
// transfer and one decompression, and equal to what a page fault requests from the pager, so the
// cache's run and the format's run coincide.
constexpr uint64_t kChunkSize = 16 * kBlockSize;

constexpr size_t kObjectHeaderSize = 64;

// One snapshot: a kept root and its name. Fixed width rather than packed like a directory record,
// since there are few and an indexable table lets a sweep walk it without decoding.
constexpr size_t kSnapshotRecordSize = 256;
constexpr size_t kMaximumSnapshotName = 168;
constexpr size_t kDirectoryRecordSize = 16;
constexpr size_t kLabelSize = 64;
constexpr size_t kMaximumNameLength = 255;

// The maximum tree depth, which stops a corrupt header from sending a walk through arbitrary block
// contents. Four levels reach 16 TB.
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

// One pointer: the block, and the hash of its contents. Block zero is a hole.
struct Pointer {
  uint64_t block = 0;
  uint64_t hash = 0;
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

  bool executable() const { return (flags & kFlagExecutable) != 0; }
  bool readOnly() const { return (flags & kFlagReadOnly) != 0; }
  bool compressed() const { return (flags & kFlagCompressed) != 0; }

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
  std::string identifier;

  // The digest of the volume as built, or all zeros if unsealed.
  //
  // A sealed volume cannot be written, as a property of the format rather than a policy above it: a
  // digest of a volume that later changed would describe nothing.
  uint8_t digest[kDigestSize] = {};

  bool sealed() const;
};

// One checkpoint slot. The object table's own header is stored here rather than in the table, which
// is where the recursion stops.
struct Checkpoint {
  uint64_t generation = 0;
  uint64_t nextObject = 0;
  uint64_t blocksUsed = 0;
  uint64_t snapshotTable = 0;
  uint64_t time = 0;
  ObjectHeader table;
};

// One snapshot. A generation of zero is an unused slot.
struct Snapshot {
  uint64_t generation = 0;
  uint64_t time = 0;
  ObjectHeader table;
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
