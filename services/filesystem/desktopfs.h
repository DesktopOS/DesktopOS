/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>

// The on-disk format, and nothing else.
//
// Not one function here reads a disk, for the reason services/filesystem/fat.h gives: the reading
// is asynchronous and the format is not, and keeping them apart is what lets the awaits live in one
// file and the byte layout in another.
//
// What the structures mean is in services/storage.md. tools/desktopfs.py is the same layout said in
// Python, and the two have to agree to the byte -- which they are made to do the only way that
// works: the writer there computes every checksum and the reader here recomputes them, so a
// disagreement is a volume that will not mount rather than one that reads wrongly.
namespace desktop::filesystem::desktopfs {

constexpr char kMagic[8] = {'D', 'T', 'O', 'P', 'F', 'S', '\0', '\0'};
constexpr uint32_t kVersion = 1;

// Equal to a page, because the cache is page-granular and a block that did not match would make
// every fill straddle.
constexpr uint32_t kBlockSize = 4096;

// A pointer is the block it names and the hash of what is there. A block of nothing but pointers
// holds exactly this many and carries no header: a header would make the fanout 255 and turn every
// index in a tree walk from a shift into a division.
constexpr uint32_t kPointerSize = 16;
constexpr uint32_t kFanout = kBlockSize / kPointerSize;
constexpr unsigned kFanoutShift = 8;
static_assert(kFanout == (1u << kFanoutShift));

constexpr uint64_t kSuperblockBlock = 0;
constexpr uint64_t kCheckpointFirst = 1;
constexpr uint32_t kCheckpointCount = 4;

// Object zero is never allocated: DirectoryEntry.inode has to be nonzero, and zero inodes are what
// made zsh believe it was in $HOME wherever it was.
constexpr uint64_t kObjectNone = 0;
constexpr uint64_t kObjectFreeMap = 1;
constexpr uint64_t kObjectRoot = 2;

constexpr uint16_t kTypeNone = 0;
constexpr uint16_t kTypeFile = 1;
constexpr uint16_t kTypeDirectory = 2;
constexpr uint16_t kTypeSymlink = 3;

constexpr uint16_t kFlagExecutable = 1 << 0;
constexpr uint16_t kFlagReadOnly = 1 << 1;

// Whether this object's bytes are stored compressed. Its tree then covers the compressed stream
// rather than the file, which is why the header carries both lengths.
constexpr uint16_t kFlagCompressed = 1 << 2;

// How much of a file one compressed chunk covers. Equal to a read buffer, so that a chunk is one
// transfer and one expansion, and equal to what a page fault asks the pager for -- so the run the
// cache wants and the run the format produces are the same run.
constexpr uint64_t kChunkSize = 16 * kBlockSize;

constexpr size_t kObjectHeaderSize = 64;

// One snapshot: a root that was kept, and a name for it. Fixed width rather than packed like a
// directory record, because there are few of them and a table that can be indexed is a table a
// sweep can walk without decoding.
constexpr size_t kSnapshotRecordSize = 256;
constexpr size_t kMaximumSnapshotName = 168;
constexpr size_t kDirectoryRecordSize = 16;
constexpr size_t kLabelSize = 64;
constexpr size_t kMaximumNameLength = 255;

// The deepest a tree may be, which is what stops a header claiming a depth that would have the walk
// following whatever a corrupt block holds. Four levels reach sixteen terabytes.
constexpr uint32_t kMaximumLevels = 5;

// How many bytes a cryptographic digest of this volume is.
constexpr size_t kDigestSize = 32;

// SHA-256, for the one thing xxHash64 cannot do.
//
// A pointer's checksum catches a bad sector and a misdirected write, which is what it is for. It
// does not survive somebody who is trying: xxHash64 is not collision resistant and was never meant
// to be. Sealing an install is a different question -- is this the volume that was built? -- and it
// is asked once, of a volume that is written once, which is why it can afford an answer this
// expensive.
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

// xxHash64, over a whole block.
//
// Chosen for being fast and for being something two implementations can be held to rather than for
// being cryptographic: it catches a bad sector and a misdirected write, which is what a pointer's
// checksum is for. Signing an install is a different hash over a different thing.
uint64_t checksum(const uint8_t *data, size_t length);

// One pointer: the block, and the hash of what is there. A block of zero is a hole.
struct Pointer {
  uint64_t block = 0;
  uint64_t hash = 0;
};

// What the object table holds one of per object.
struct ObjectHeader {
  uint16_t type = kTypeNone;
  uint16_t flags = 0;
  uint32_t levels = 0;
  uint64_t size = 0;
  uint64_t modified = 0;
  uint64_t created = 0;
  Pointer root;

  // How many bytes the tree actually holds, which is not the file's length when it is compressed.
  // Zero for everything else, where the two are the same thing.
  uint64_t stored = 0;

  bool executable() const { return (flags & kFlagExecutable) != 0; }
  bool readOnly() const { return (flags & kFlagReadOnly) != 0; }
  bool compressed() const { return (flags & kFlagCompressed) != 0; }

  // How many data blocks the object covers, which is what bounds every walk of it. The tree covers
  // what is stored and not what the file says it is, and for a compressed object those differ.
  uint64_t blocks() const {
    auto length = compressed() ? stored : size;
    return (length + kBlockSize - 1) / kBlockSize;
  }
};

// What block 0 says, and it is written once: everything that changes is in a checkpoint.
struct Superblock {
  uint64_t blockCount = 0;
  uint64_t checkpointFirst = 0;
  uint32_t checkpointCount = 0;
  std::string label;
  std::string identifier;

  // The digest of the volume as it was built, or all zeroes for one that was not sealed.
  //
  // A sealed volume may not be written to, and that is not a policy above the format but a
  // property of it: a digest of a volume that then changed would be a digest of nothing, so the
  // only way for the answer to stay true is for there to be no second answer.
  uint8_t digest[kDigestSize] = {};

  bool sealed() const;
};

// One checkpoint slot. The object table's own header is here rather than in the table, which is the
// one place the recursion has to stop.
struct Checkpoint {
  uint64_t generation = 0;
  uint64_t nextObject = 0;
  uint64_t blocksUsed = 0;
  uint64_t snapshotTable = 0;
  uint64_t time = 0;
  ObjectHeader table;
};

// One snapshot of a volume. A generation of zero is a slot nothing is using.
struct Snapshot {
  uint64_t generation = 0;
  uint64_t time = 0;
  ObjectHeader table;
  std::string name;
};

// One record of a directory.
struct Record {
  uint64_t object = 0;
  uint32_t length = 0;
  uint16_t type = kTypeNone;
  uint16_t flags = 0;
  std::string name;
};

// Expands one LZ4 block into `length` bytes, which is what a compressed chunk holds.
//
// The format is LZ4's block format and nothing around it -- no frame, no magic, no checksum -- for
// the reason tools/lz4.py gives: the volume already says how long a chunk is and already has a
// checksum of the blocks it sits in.
//
// False for anything that does not expand to exactly `length` bytes, which covers a truncated
// chunk, one that reaches back past its own start, and one that would run past the buffer. Every
// byte of this comes off a disk, so none of it is trusted.
bool expand(const uint8_t *from, size_t fromLength, uint8_t *into, size_t length);

// Reads block zero. False for anything that is not a volume of this format, which is the ordinary
// answer rather than a failure -- it is how a volume is matched to a format.
bool readSuperblock(const uint8_t *block, Superblock &into);

// Reads one checkpoint slot. False for a slot that was never written or whose checksum does not
// match, which are the same thing to a mount: not a checkpoint it may use.
bool readCheckpoint(const uint8_t *block, Checkpoint &into);

// Reads an object header out of a block of the object table. False for one this cannot believe --
// an unknown type, or a depth that could not hold what the size claims.
bool readObjectHeader(const uint8_t *at, ObjectHeader &into);

// Reads the pointer at a slot of a node block.
Pointer readPointer(const uint8_t *block, uint32_t slot);

// Reads one snapshot record. False for a slot nothing is using, and for one this cannot believe.
bool readSnapshot(const uint8_t *at, Snapshot &into);

void writeSnapshot(uint8_t *at, const Snapshot &from);

// Reads the record at `offset` of a directory block, and moves `offset` past it. False at the end
// of the block, which is a record of no length or no room for another header.
bool readRecord(const uint8_t *block, size_t &offset, Record &into);

// And the other direction, for the half of the format that changes a volume.
//
// Writing is only ever of a whole block: a checkpoint is one, and an object header is written into
// one that is about to be. Nothing here reads a disk either.
void writeObjectHeader(uint8_t *at, const ObjectHeader &from);

// Fills a whole block with a checkpoint, computing the checksum over what it wrote. The generation
// decides which slot it belongs in, which is the caller's arithmetic and not this one's.
void writeCheckpoint(uint8_t *block, const Checkpoint &from);

// Where the two fields a seal is taken without are, which whoever computes one has to agree on.
constexpr size_t kSuperChecksumOffset = 112;
constexpr size_t kSuperDigestOffset = 120;

// Which slot of a node at `level` the block at `index` of an object lies under. Level one is the
// node whose pointers name data blocks.
inline uint32_t slotFor(uint64_t index, uint32_t level) {
  return static_cast<uint32_t>((index >> (kFanoutShift * (level - 1))) & (kFanout - 1));
}

// Whether an object of that many blocks can be reached at that depth. A header claiming otherwise
// is one this refuses rather than walks.
bool levelsHold(uint32_t levels, uint64_t blocks);
} // namespace desktop::filesystem::desktopfs
