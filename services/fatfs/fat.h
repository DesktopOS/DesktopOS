/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   FAT32
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <optional>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <string_view>
#include <vector>

// The on-disk format only.
//
// Nothing here reads a disk. Functions take bytes already read and interpret them: reading is
// asynchronous and the format is not, so the awaits live in the service's handlers and the format
// in one file that can be understood without them.
namespace desktop::filesystem::fat {

// Cluster numbers zero and one are not clusters (their FAT entries hold the media descriptor and
// dirty flags), so the first data cluster is number two.
constexpr uint32_t kFirstCluster = 2;

// A FAT32 entry is 28 bits; the top four belong to the writer and must be preserved, not
// interpreted. Any value at or above kEndOfChain marks the last cluster of a chain.
constexpr uint32_t kEntryMask = 0x0fffffff;
constexpr uint32_t kBadCluster = 0x0ffffff7;
constexpr uint32_t kEndOfChain = 0x0ffffff8;

constexpr size_t kRecordSize = 32;

// The maximum number of long-name records per name: 13 characters each, covering the format's 255
// characters.
constexpr unsigned kMaximumOrder = 20;

// The free-cluster value, used for the last entry of a chain and as the cluster number of an empty
// file's directory record.
constexpr uint32_t kFreeCluster = 0;

// The longest run of records one name needs: nineteen long-name records plus the short one.
constexpr unsigned kMaximumRecords = kMaximumOrder + 1;

// The BIOS parameter block, reduced to the values that are used.
struct Geometry {
  uint32_t bytesPerBlock = 0;
  uint32_t blocksPerCluster = 0;
  uint32_t rootCluster = 0;
  uint32_t clusterCount = 0;
  uint64_t firstFatBlock = 0;
  uint64_t firstDataBlock = 0;

  // The number and size of FAT copies. Volumes keep several so a torn write can be recovered, which
  // only works if every write reaches all of them, so a writer needs these even though a reader
  // does not.
  uint32_t fatCount = 0;
  uint32_t blocksPerFat = 0;

  // The location of the free-cluster hints, or zero if the volume has none. A cache, not an
  // authority: the FAT says what is free, and the hint only says where to start looking.
  uint64_t fsInfoBlock = 0;

  // The location of the boot block's backup, or zero if the volume has none.
  uint64_t backupBlock = 0;

  // The volume serial the formatter assigned, from the extended BIOS parameter block. Unlike the
  // label it is an identity, not a display name, and does not change when the volume is renamed.
  uint32_t volumeSerial = 0;

  // The boot block's volume label, with trailing spaces trimmed. The less authoritative of the two
  // labels: every system renames a volume in its root directory's record, and not every one here as
  // well. Empty when the field holds "NO NAME", which formatters write to mean no label.
  std::string bootLabel;

  uint32_t bytesPerCluster() const { return bytesPerBlock * blocksPerCluster; }

  bool holds(uint32_t cluster) const {
    return (cluster >= kFirstCluster) && (cluster < kFirstCluster + clusterCount);
  }

  uint64_t blockOf(uint32_t cluster) const {
    return firstDataBlock + uint64_t{cluster - kFirstCluster} * blocksPerCluster;
  }

  // FAT entries per block, used to map a cluster number to the block to read.
  uint32_t entriesPerBlock() const { return bytesPerBlock / 4; }

  // The same block in the nth FAT copy, for mirroring writes.
  uint64_t mirrorOf(uint64_t block, uint32_t copy) const {
    return block + uint64_t{copy} * blocksPerFat;
  }

  uint32_t recordsPerCluster() const { return bytesPerCluster() / kRecordSize; }
};

// The free-cluster hints, as stored in the FSInfo block.
//
// Both are advisory and either may be absent (the sentinel). A wrong count gives a wrong free-space
// figure and a wrong hint starts a search in the wrong place; neither can lose data, since the FAT
// is authoritative.
constexpr uint32_t kUnknownHint = 0xffffffff;

struct FreeHints {
  uint32_t freeCount = kUnknownHint;
  uint32_t nextFree = kUnknownHint;
};

// Reads or writes the hints. False for a block without FSInfo signatures, meaning the volume has no
// hints.
bool readFreeHints(const uint8_t *block, size_t size, FreeHints &hints);
bool writeFreeHints(uint8_t *block, size_t size, const FreeHints &hints);

// Reads a volume's first block. False for anything that is not FAT32, with `error` set to the
// reason, including a volume too small for FAT32, which is what a shrunken image produces.
bool readGeometry(const uint8_t *bootBlock, size_t size, Geometry &geometry, const char *&error);

// The first FAT's block holding a cluster's entry, and the entry's offset in that block.
void fatEntry(const Geometry &geometry, uint32_t cluster, uint64_t &block, uint32_t &offset);

// Reads the entry at `offset` in a FAT block.
uint32_t readEntry(const uint8_t *block, uint32_t offset);

// Writes an entry, preserving the top four bits rather than overwriting them. `value` is the 28-bit
// entry.
void writeEntry(uint8_t *block, uint32_t offset, uint32_t value);

// One decoded directory entry: the long name if present, otherwise the short name.
struct Entry {
  std::string name;
  uint32_t cluster = 0;
  uint64_t size = 0;
  bool directory = false;

  // The record's last-write time in seconds since the epoch, and its read-only flag. Zero means the
  // record has no date, which is legal and must not be read as 1970.
  //
  // FAT stores local time with no zone, so it is taken as UTC. A volume written in another zone
  // reads off by that many hours; the alternative, guessing a zone, would be wrong in a less
  // obvious way.
  uint64_t modified = 0;
  bool readOnly = false;

  // The entry's position in records from the start of the directory, and how many records it
  // occupies. The short record comes last, so the record holding the file's length is at `first +
  // records - 1`.
  //
  // Changing a file needs this and reading does not: a file's length is stored in its parent's
  // entry, so setting it means finding that entry again without rewalking the directory.
  uint32_t first = 0;
  uint32_t records = 1;
};

// How a name is stored: the 11-byte short name every record has, plus the long-name records before
// it when the short name is not the name.
//
// A name that already fits 8.3 needs no long records (with the two case bits a record can hold
// "libbase.so" alone), so `records` is one for those. Besides saving space, this means DOS readers
// see the same names.
struct Name {
  uint8_t shortName[11] = {};
  unsigned records = 1;

  // The name in the long records' encoding, empty when there are none.
  std::u16string longName;

  // Which halves of the short name are lowercase, for a name needing no long records.
  uint8_t caseBits = 0;
};

// Computes how `name` will be stored, using `tail` after a "~" when a short name must be generated.
// False for a name the format cannot hold: empty, too long, or made only of disallowed characters.
//
// The caller tries tails until one is unused, which is how short-name collisions are resolved. Zero
// means no tail, which is accepted only for a name that already fits 8.3.
bool encodeName(std::string_view name, unsigned tail, Name &into);

// Whether a record's short name matches, for the collision search above.
bool hasShortName(const uint8_t *record, const uint8_t *shortName);

// Writes the run of records for one name: `into.records` records, long ones first and the short one
// last. `size` is the space available.
//
// `cluster` is the file's first data cluster, or kFreeCluster if it has none; `modified` is seconds
// since the epoch, or zero for no date; `readOnly` sets the read-only attribute.
bool writeRecords(uint8_t *into, size_t size, const Name &name, uint32_t cluster, uint64_t length,
                  bool directory, bool readOnly, uint64_t modified);

// Updates an existing record's file information, leaving the name unchanged.
void updateRecord(uint8_t *record, uint32_t cluster, uint64_t length, uint64_t modified);

// Sets or clears a record's read-only attribute, changing nothing else.
void setRecordReadOnly(uint8_t *record, bool readOnly);

// Points a record at another first cluster, changing nothing else, as moving a directory does to
// its
// ".." record.
void setRecordCluster(uint8_t *record, uint32_t cluster);

// Marks a run of records as deleted. The bytes stay; a deleted record is marked by its first byte,
// which leaves the slots for reuse.
void deleteRecords(uint8_t *records, size_t size, unsigned count);

// Whether a record is unused: deleted, or past the end of the directory.
bool recordIsFree(const uint8_t *record);

// Whether a record is the end-of-directory marker, after which nothing has been written.
bool recordEndsDirectory(const uint8_t *record);

// A label as the boot block and the root directory's label record hold one: eleven characters,
// padded with spaces, with ASCII letters in upper case, as other systems write them. Zero or more
// of letters, digits, spaces between them and the punctuation a short name may have; false for
// anything else. No characters is no label.
constexpr size_t kLabelSize = 11;
bool encodeLabel(std::string_view label, uint8_t into[kLabelSize]);

// Writes the root directory's label record, and the boot block's copy of the label, for which no
// label is "NO NAME" rather than no record. A boot block without a label's field is left as it is.
void writeLabelRecord(uint8_t *record, const uint8_t label[kLabelSize], uint64_t modified);
void writeBootLabel(uint8_t *bootBlock, const uint8_t label[kLabelSize]);

// An empty FAT32 volume, as tools/mkfatimage.py has mformat make one from another system: the boot
// block and its backup, the free-cluster hints and theirs, two copies of the FAT, and the root
// directory's one cluster, holding the label. Those are the blocks below used(), and all a writer
// writes: the FAT marks every cluster but the root directory's free, and nothing reads a free one.
class EmptyVolume {
public:
  // For a partition of `blockCount` blocks of `blockSize` bytes that starts at block `first` of its
  // disk, which the boot block records. False if it cannot hold FAT32, which takes at least 65525
  // clusters of a block or more and has no more than 2^32 - 1 blocks: 33 MB to 2 TB with blocks of
  // 512 bytes, and 257 MB to 16 TB with blocks of 4096. `label` is encodeLabel()'s, `serial` the
  // volume's identity and `time` the label's, in seconds since the epoch.
  bool layout(uint32_t blockSize, uint64_t blockCount, uint64_t first,
              const uint8_t label[kLabelSize], uint32_t serial, uint64_t time);

  uint64_t used() const { return geometry_.firstDataBlock + geometry_.blocksPerCluster; }
  const Geometry &geometry() const { return geometry_; }

  // The contents of a block below used().
  void fill(uint64_t block, uint8_t *into) const;

private:
  void fillBoot(uint8_t *into) const;

  Geometry geometry_;
  uint64_t blockCount_ = 0;
  uint64_t first_ = 0;
  uint8_t label_[kLabelSize] = {};
  uint64_t time_ = 0;
};

// Decodes a directory's 32-byte records, delivered a cluster at a time.
//
// One per directory rather than per cluster, since a long name spans several records and a
// directory spans several clusters, so a name can straddle two reads.
class Scanner {
public:
  // Appends the entries in `records` to `into`, returning false once the end-of-directory marker is
  // reached, after which nothing more needs reading.
  bool scan(const uint8_t *records, size_t size, std::vector<Entry> &into);

  // The volume label, if a root directory record holds one. Renaming a volume rewrites this record,
  // so it is authoritative, and it appears only in the root directory.
  //
  // Eleven space-padded raw bytes, not an 8.3 name: there is no extension or dot, so the short-name
  // decoder must not be used on it.
  const std::string &label() const { return label_; }

  // Where that record is, counted in records from the directory's start.
  std::optional<uint32_t> labelRecord() const { return labelRecord_; }

private:
  void forget();

  // The name so far, in the records' encoding. Converted once, when the short entry ending the run
  // arrives, so a surrogate pair split across records still decodes.
  std::u16string longName_;
  std::string label_;
  std::optional<uint32_t> labelRecord_;
  unsigned expected_ = 0;
  uint8_t checksum_ = 0;

  // Records consumed across all calls. A whole directory is read a buffer at a time, so this
  // running count gives an entry's position in the directory.
  uint32_t position_ = 0;

  // Where the current run began: the first long record, not the short one that ends it.
  uint32_t start_ = 0;
};
} // namespace desktop::filesystem::fat
