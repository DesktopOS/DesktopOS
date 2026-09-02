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

// How many long name records one name may be spread over. Thirteen characters apiece, so this is
// the 255 characters the format allows rounded up.
constexpr unsigned kMaximumOrder = 20;

// The free cluster of a chain's last entry, and what a directory record holds where a cluster
// number would be for a file of no length.
constexpr uint32_t kFreeCluster = 0;

// How many records a directory holds per cluster is arithmetic, but a name needs a run of them, and
// this is the longest run one name can want: nineteen long records and the short one they belong
// to.
constexpr unsigned kMaximumRecords = kMaximumOrder + 1;

// What the BIOS parameter block says, reduced to the questions that get asked of it.
struct Geometry {
  uint32_t bytesPerBlock = 0;
  uint32_t blocksPerCluster = 0;
  uint32_t rootCluster = 0;
  uint32_t clusterCount = 0;
  uint64_t firstFatBlock = 0;
  uint64_t firstDataBlock = 0;

  // How many copies of the table there are and how long each is. A volume carries more than one so
  // that a torn write can be recovered from, which only works if every write reaches all of them --
  // so a reader that never wrote could throw these away and a writer cannot.
  uint32_t fatCount = 0;
  uint32_t blocksPerFat = 0;

  // Where the free-cluster hints live, or zero for a volume that carries none. It is a cache and
  // not an authority: what is really free is what the table says, and this only says where to start
  // looking.
  uint64_t fsInfoBlock = 0;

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

  // The same block of the nth copy of the table, which is what mirroring a write means.
  uint64_t mirrorOf(uint64_t block, uint32_t copy) const {
    return block + uint64_t{copy} * blocksPerFat;
  }

  uint32_t recordsPerCluster() const { return bytesPerCluster() / kRecordSize; }
};

// The free-cluster hints, as the FSInfo block carries them.
//
// Both are advisory and either can be absent, which is what the sentinel means. A wrong count costs
// a wrong answer to "how much room is left"; a wrong hint costs a search that starts in the wrong
// place. Neither can lose a file, because the table is what actually says which clusters are taken.
constexpr uint32_t kUnknownHint = 0xffffffff;

struct FreeHints {
  uint32_t freeCount = kUnknownHint;
  uint32_t nextFree = kUnknownHint;
};

// Reads and writes them. False for a block that carries no FSInfo signatures, which is a volume
// whose hints are simply not there.
bool readFreeHints(const uint8_t *block, size_t size, FreeHints &hints);
bool writeFreeHints(uint8_t *block, size_t size, const FreeHints &hints);

// Reads the first block of a volume. False for anything that is not FAT32, with `error` set to why
// -- including a volume too small to be FAT32 at all, which is the failure a shrunken image gives.
bool readGeometry(const uint8_t *bootBlock, size_t size, Geometry &geometry, const char *&error);

// Which block of the first FAT holds a cluster's entry, and where in that block it is.
void fatEntry(const Geometry &geometry, uint32_t cluster, uint64_t &block, uint32_t &offset);

// The entry at `offset` in a FAT block that has been read.
uint32_t readEntry(const uint8_t *block, uint32_t offset);

// And writing one, which is not the reverse of reading it: the top four bits belong to whoever
// wrote them and are kept rather than replaced. `value` is the twenty-eight bit entry.
void writeEntry(uint8_t *block, uint32_t offset, uint32_t value);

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

  // Where this is written, counted in records from the start of the directory, and how many records
  // it occupies. A name needs a run of them and the short one comes last, so the record that says
  // how long the file is sits at `first + records - 1`.
  //
  // Which is what changing a file needs and reading one does not: a file's length lives in the
  // entry its parent holds, so setting it means finding that entry again -- and finding it by
  // walking the directory a second time would be finding it twice.
  uint32_t first = 0;
  uint32_t records = 1;
};

// What a name is stored as: the eleven-byte short name every record carries, and the long records
// that go in front of it when the short one is not the name.
//
// A name that is already eight-and-three needs no long records at all -- with the two case bits, a
// record can say "libbase.so" on its own -- so `records` is one for those and more for the rest.
// That is worth having beyond saving space: a volume written here is then one an ordinary DOS
// reader sees the same names on.
struct Name {
  uint8_t shortName[11] = {};
  unsigned records = 1;

  // The name in the encoding the long records carry, empty when there are none.
  std::u16string longName;

  // Which halves of the short name were meant lower case, for a name that needs no long records.
  uint8_t caseBits = 0;
};

// Works out how `name` will be stored, given a `tail` to put after a "~" when the short name has to
// be made up. False for a name this format cannot hold at all -- one that is empty, too long, or
// made only of characters a record may not carry.
//
// `tail` is tried by the caller until it finds one no existing record uses, which is the whole of
// how short name collisions are resolved. Zero means no tail, which is only ever accepted for a
// name that was already eight-and-three.
bool encodeName(std::string_view name, unsigned tail, Name &into);

// Whether a record's short name is this one, for the collision search above.
bool hasShortName(const uint8_t *record, const uint8_t *shortName);

// Writes the run of records one name occupies: `into.records` of them, the long ones first and the
// short one last. `size` is what the run has room for.
//
// `cluster` is where the file's data begins, or kFreeCluster for one with none; `modified` is
// seconds since the epoch and zero for a record that should carry no date.
bool writeRecords(uint8_t *into, size_t size, const Name &name, uint32_t cluster, uint64_t length,
                  bool directory, uint64_t modified);

// Changes what an existing record says about the file it names, leaving its name alone.
void updateRecord(uint8_t *record, uint32_t cluster, uint64_t length, uint64_t modified);

// Marks a run of records as no longer naming anything. The bytes stay where they are: a deleted
// record is one whose first byte says so, which is what leaves room for the next name to reuse.
void deleteRecords(uint8_t *records, size_t size, unsigned count);

// Whether a record is one nothing is using -- deleted, or past the end of the directory.
bool recordIsFree(const uint8_t *record);

// Whether a record is the end-of-directory marker, past which nothing has been written.
bool recordEndsDirectory(const uint8_t *record);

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

  // How many records have gone past, across every call. One of these reads a whole directory a
  // buffer at a time, so a running count is what an entry's position in that directory is.
  uint32_t position_ = 0;

  // Where the run being assembled began, which is the first long record of a name rather than the
  // short one that ends it.
  uint32_t start_ = 0;
};
} // namespace desktop::filesystem::fat
