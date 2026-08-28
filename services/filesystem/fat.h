/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   FAT32
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

// The on-disk format, and nothing else.
//
// Not one function here reads a disk. Everything takes bytes that have already arrived and says
// what they mean, because the reading is asynchronous and the format is not: keeping the two apart
// is what lets the awaits live in the service's handlers and the format live in one file that can
// be reasoned about without them.
namespace desktop::filesystem::fat {

// Cluster numbers zero and one are not clusters -- they are the two FAT entries that hold the media
// descriptor and the dirty flags -- so the first cluster of the data area is number two.
constexpr uint32_t kFirstCluster = 2;

// A FAT32 entry is 28 bits; the top four belong to whoever wrote it and must be preserved rather
// than read. Everything at or above kEndOfChain marks the last cluster of a chain.
constexpr uint32_t kEntryMask = 0x0fffffff;
constexpr uint32_t kBadCluster = 0x0ffffff7;
constexpr uint32_t kEndOfChain = 0x0ffffff8;

constexpr size_t kRecordSize = 32;

// What the BIOS parameter block says, reduced to the questions that get asked of it.
struct Geometry {
  uint32_t bytesPerBlock = 0;
  uint32_t blocksPerCluster = 0;
  uint32_t rootCluster = 0;
  uint32_t clusterCount = 0;
  uint64_t firstFatBlock = 0;
  uint64_t firstDataBlock = 0;

  // The formatter-assigned volume serial from the extended BIOS parameter block. Unlike the
  // label, this is an identity rather than a display name and does not change when the volume is
  // renamed.
  uint32_t volumeSerial = 0;

  // What the boot block calls the volume, trailing spaces trimmed. The weaker of the two places a
  // label is kept: the record in the root directory is what a rename updates and this is what was
  // written when the volume was made. Empty when the field holds the "NO NAME" every formatter
  // writes into it, which is a way of saying nothing rather than a label.
  std::string bootLabel;

  uint32_t bytesPerCluster() const { return bytesPerBlock * blocksPerCluster; }

  bool holds(uint32_t cluster) const {
    return (cluster >= kFirstCluster) && (cluster < kFirstCluster + clusterCount);
  }

  uint64_t blockOf(uint32_t cluster) const {
    return firstDataBlock + uint64_t{cluster - kFirstCluster} * blocksPerCluster;
  }

  // How many entries of the first FAT one block holds, which is what turns a cluster number into a
  // block to read.
  uint32_t entriesPerBlock() const { return bytesPerBlock / 4; }
};

// Reads the first block of a volume. False for anything that is not FAT32, with `error` set to why
// -- including a volume too small to be FAT32 at all, which is the failure a shrunken image gives.
bool readGeometry(const uint8_t *bootBlock, size_t size, Geometry &geometry, const char *&error);

// Which block of the first FAT holds a cluster's entry, and where in that block it is.
void fatEntry(const Geometry &geometry, uint32_t cluster, uint64_t &block, uint32_t &offset);

// The entry at `offset` in a FAT block that has been read.
uint32_t readEntry(const uint8_t *block, uint32_t offset);

// One directory entry, decoded: a long name if it had one, the short name if it did not.
struct Entry {
  std::string name;
  uint32_t cluster = 0;
  uint64_t size = 0;
  bool directory = false;

  // When the record says it was last written, in seconds since the epoch, and whether it says it
  // may not be. Zero is a record that carries no date, which is legal and which nothing should
  // read as 1970.
  //
  // FAT keeps local time with no zone anywhere on the volume, so there is nothing to convert from
  // and this is taken as UTC. A volume written in another zone reads that many hours out; the
  // alternative is inventing a zone, which would be wrong in a way that looks right.
  uint64_t modified = 0;
  bool readOnly = false;
};

// Decodes the 32-byte records of a directory, which arrive a cluster at a time.
//
// One of these per directory rather than per cluster, because a long name is spread over several
// records and a directory's records are spread over several clusters, so a name can straddle the
// boundary between two reads.
class Scanner {
public:
  // Appends what `records` holds to `into`, and returns false once the end-of-directory marker has
  // been reached -- at which point nothing further need be read.
  bool scan(const uint8_t *records, size_t size, std::vector<Entry> &into);

  // The volume label, if a record of the root directory carried one. It is a record rather than a
  // field because renaming a volume rewrites it, which is why this is the authoritative one -- and
  // why it is only ever found by scanning the root, since no other directory may hold one.
  //
  // Eleven raw bytes, space padded, and *not* an eight-and-three name: there is no extension and no
  // dot goes in, so the short name decoder must not be pointed at it.
  const std::string &label() const { return label_; }

private:
  void forget();

  // The name so far, in the encoding the records carry it in. Converted once, where the short entry
  // that ends the run arrives, so that a surrogate pair split across two records still decodes.
  std::u16string longName_;
  std::string label_;
  unsigned expected_ = 0;
  uint8_t checksum_ = 0;
};
} // namespace desktop::filesystem::fat
