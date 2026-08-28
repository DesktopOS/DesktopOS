/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   FAT32
 *   Desktop Core Program
 **********************************************************/
#include "fat.h"

#include <string.h>
#include <string_view>

namespace desktop::filesystem::fat {
namespace {

// The BIOS parameter block, by the offsets Microsoft's specification gives them.
constexpr size_t kBytesPerSector = 11;
constexpr size_t kSectorsPerCluster = 13;
constexpr size_t kReservedSectors = 14;
constexpr size_t kFatCount = 16;
constexpr size_t kRootEntryCount = 17;
constexpr size_t kTotalSectors16 = 19;
constexpr size_t kSectorsPerFat16 = 22;
constexpr size_t kTotalSectors32 = 32;
constexpr size_t kSectorsPerFat32 = 36;
constexpr size_t kRootClusterOffset = 44;
constexpr size_t kVolumeSerial = 67;
constexpr size_t kBootLabel = 71;
constexpr size_t kLabelSize = 11;
constexpr size_t kSignature = 510;

// What every formatter writes into the boot block's label field when it was given no label. It is a
// way of saying nothing, so it is read as nothing rather than as the name of the volume.
constexpr std::string_view kNoLabel = "NO NAME";

// A volume of fewer clusters than this is FAT16 wearing the same boot block, whatever else it says
// -- the cluster count is the definition. See the note on the size floor in tools/mkfatimage.py.
constexpr uint32_t kMinimumClusters = 65525;

// Within a directory record.
constexpr size_t kNameOffset = 0;
constexpr size_t kAttributesOffset = 11;
constexpr size_t kCaseOffset = 12;
constexpr size_t kClusterHighOffset = 20;
constexpr size_t kWriteTimeOffset = 22;
constexpr size_t kWriteDateOffset = 24;
constexpr size_t kClusterLowOffset = 26;
constexpr size_t kSizeOffset = 28;

constexpr uint8_t kAttributeReadOnly = 0x01;
constexpr uint8_t kAttributeHidden = 0x02;
constexpr uint8_t kAttributeSystem = 0x04;
constexpr uint8_t kAttributeVolumeLabel = 0x08;
constexpr uint8_t kAttributeDirectory = 0x10;
constexpr uint8_t kAttributeLongName =
    kAttributeReadOnly | kAttributeHidden | kAttributeSystem | kAttributeVolumeLabel;

// The two bits of the reserved byte that say the short name was stored upper case but meant lower.
constexpr uint8_t kLowerCaseBase = 0x08;
constexpr uint8_t kLowerCaseExtension = 0x10;

// The first byte of a record.
constexpr uint8_t kEndOfDirectory = 0x00;
constexpr uint8_t kDeleted = 0xe5;

// A deleted record's marker collides with a legal first character, so a name that begins with one
// is stored with this in its place.
constexpr uint8_t kEscapedFirstCharacter = 0x05;

// Within a long name record.
constexpr size_t kOrderOffset = 0;
constexpr size_t kChecksumOffset = 13;
constexpr uint8_t kLastLongRecord = 0x40;
constexpr uint8_t kOrderMask = 0x1f;

// The three runs of characters a long name record carries, and how many are in each.
constexpr struct {
  size_t offset;
  size_t count;
} kNameRuns[] = {{1, 5}, {14, 6}, {28, 2}};

constexpr unsigned kMaximumOrder = 20;

uint16_t read16(const uint8_t *from) { return static_cast<uint16_t>(from[0] | (from[1] << 8)); }

// A record's write time, as seconds since the epoch.
//
// The two words are the DOS encoding: the date is a year from 1980, a month and a day; the time is
// an hour, a minute, and a count of two-second units, which is where the format's two-second
// resolution comes from. A zero date is a record that carries no time at all, and stays zero rather
// than becoming 1980.
//
// The conversion is days-from-civil rather than a table: the calendar is shifted so that it starts
// in March, which puts the leap day at the end of the year and makes the month lengths a straight
// line. It is the standard algorithm and it is exact for every date the format can hold.
uint64_t decodeTimestamp(uint16_t time, uint16_t date) {
  if (!date) {
    return 0;
  }

  auto year = static_cast<int64_t>(1980 + ((date >> 9) & 0x7f));
  auto month = static_cast<int64_t>((date >> 5) & 0x0f);
  auto day = static_cast<int64_t>(date & 0x1f);

  // A record whose fields are outside the calendar is one nothing can date, rather than one to
  // extrapolate from.
  if ((month < 1) || (month > 12) || (day < 1) || (day > 31)) {
    return 0;
  }

  year -= (month <= 2) ? 1 : 0;
  auto era = ((year >= 0) ? year : year - 399) / 400;
  auto yearOfEra = year - era * 400;
  auto dayOfYear = (153 * (month + ((month > 2) ? -3 : 9)) + 2) / 5 + day - 1;
  auto dayOfEra = yearOfEra * 365 + yearOfEra / 4 - yearOfEra / 100 + dayOfYear;
  auto days = era * 146097 + dayOfEra - 719468;

  auto hours = static_cast<int64_t>((time >> 11) & 0x1f);
  auto minutes = static_cast<int64_t>((time >> 5) & 0x3f);
  auto seconds = static_cast<int64_t>((time & 0x1f) * 2);

  auto epoch = days * 86400 + hours * 3600 + minutes * 60 + seconds;
  return (epoch < 0) ? 0 : static_cast<uint64_t>(epoch);
}

uint32_t read32(const uint8_t *from) {
  return static_cast<uint32_t>(from[0]) | (static_cast<uint32_t>(from[1]) << 8) |
         (static_cast<uint32_t>(from[2]) << 16) | (static_cast<uint32_t>(from[3]) << 24);
}

// The checksum a long name record carries, computed from the short name it belongs to. Its only
// purpose is to say that the two go together, so a mismatch means the long records are somebody
// else's and the short name is the name.
uint8_t shortNameChecksum(const uint8_t *name) {
  uint8_t sum = 0;
  for (unsigned index = 0; index < 11; ++index) {
    sum = static_cast<uint8_t>(((sum & 1) ? 0x80 : 0) + (sum >> 1) + name[index]);
  }

  return sum;
}

void appendUtf8(std::string &into, uint32_t point) {
  if (point < 0x80) {
    into.push_back(static_cast<char>(point));
  } else if (point < 0x800) {
    into.push_back(static_cast<char>(0xc0 | (point >> 6)));
    into.push_back(static_cast<char>(0x80 | (point & 0x3f)));
  } else if (point < 0x10000) {
    into.push_back(static_cast<char>(0xe0 | (point >> 12)));
    into.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3f)));
    into.push_back(static_cast<char>(0x80 | (point & 0x3f)));
  } else {
    into.push_back(static_cast<char>(0xf0 | (point >> 18)));
    into.push_back(static_cast<char>(0x80 | ((point >> 12) & 0x3f)));
    into.push_back(static_cast<char>(0x80 | ((point >> 6) & 0x3f)));
    into.push_back(static_cast<char>(0x80 | (point & 0x3f)));
  }
}

// A long name is UTF-16 and a path here is bytes, so it is converted once the whole of it has
// arrived. A lone surrogate is a name no writer should have produced and is not worth a failure.
std::string toUtf8(const std::u16string &from) {
  std::string name;
  for (size_t index = 0; index < from.size(); ++index) {
    uint32_t unit = from[index];
    if ((unit >= 0xd800) && (unit < 0xdc00) && (index + 1 < from.size()) &&
        (from[index + 1] >= 0xdc00) && (from[index + 1] < 0xe000)) {
      appendUtf8(name, 0x10000 + ((unit - 0xd800) << 10) + (from[++index] - 0xdc00));
    } else if ((unit >= 0xd800) && (unit < 0xe000)) {
      name.push_back('?');
    } else {
      appendUtf8(name, unit);
    }
  }

  return name;
}

// The eight-and-three name, which is what a record carries when nothing wrote a long one. Stored
// upper case and space padded, with two bits elsewhere in the record saying which halves were meant
// to be lower -- so a file mtools wrote as "libbase.so" comes back as it was written.
std::string volumeLabel(const uint8_t *from) {
  size_t length = kLabelSize;
  while (length && (from[length - 1] == ' ')) {
    --length;
  }

  std::string text(reinterpret_cast<const char *>(from), length);
  return (text == kNoLabel) ? std::string() : text;
}

std::string shortName(const uint8_t *record) {
  auto part = [record](size_t start, size_t count, bool lower) {
    std::string text;
    for (size_t index = 0; index < count; ++index) {
      auto character = record[kNameOffset + start + index];
      if (character == ' ') {
        break;
      }

      if (!index && !start && (character == kEscapedFirstCharacter)) {
        character = kDeleted;
      }

      if (lower && (character >= 'A') && (character <= 'Z')) {
        character = static_cast<uint8_t>(character - 'A' + 'a');
      }

      text.push_back(static_cast<char>(character));
    }

    return text;
  };

  auto reserved = record[kCaseOffset];
  auto name = part(0, 8, reserved & kLowerCaseBase);
  auto extension = part(8, 3, reserved & kLowerCaseExtension);

  return extension.empty() ? name : name + "." + extension;
}
} // namespace

bool readGeometry(const uint8_t *bootBlock, size_t size, Geometry &geometry, const char *&error) {
  if (size < 512) {
    error = "the first block of a volume is at least 512 bytes";
    return false;
  }

  if ((bootBlock[kSignature] != 0x55) || (bootBlock[kSignature + 1] != 0xaa)) {
    error = "no boot block signature";
    return false;
  }

  uint32_t bytesPerBlock = read16(bootBlock + kBytesPerSector);
  uint32_t blocksPerCluster = bootBlock[kSectorsPerCluster];
  uint32_t reserved = read16(bootBlock + kReservedSectors);
  uint32_t fats = bootBlock[kFatCount];

  // Two powers of two and two counts, all of which a corrupt block can make nonsense of. They are
  // checked here rather than where they are used, because everything below divides by them.
  if (!bytesPerBlock || (bytesPerBlock & (bytesPerBlock - 1)) || (bytesPerBlock < 512)) {
    error = "the block size is not a power of two of at least 512";
    return false;
  }

  if (!blocksPerCluster || (blocksPerCluster & (blocksPerCluster - 1))) {
    error = "the cluster size is not a power of two of blocks";
    return false;
  }

  if (!reserved || !fats) {
    error = "a volume has a reserved region and at least one file allocation table";
    return false;
  }

  // What makes this FAT32 rather than a smaller width: the two sixteen-bit fields are zero and the
  // thirty-two-bit ones beside them carry the figures instead, and there is no fixed root
  // directory because the root is a cluster chain like any other.
  if (read16(bootBlock + kRootEntryCount) || read16(bootBlock + kSectorsPerFat16)) {
    error = "this is a FAT12 or FAT16 volume";
    return false;
  }

  uint32_t blocksPerFat = read32(bootBlock + kSectorsPerFat32);
  uint32_t totalBlocks = read32(bootBlock + kTotalSectors32);
  if (!totalBlocks) {
    totalBlocks = read16(bootBlock + kTotalSectors16);
  }

  if (!blocksPerFat) {
    error = "the file allocation table has no size";
    return false;
  }

  uint64_t firstDataBlock = uint64_t{reserved} + uint64_t{fats} * blocksPerFat;
  if (totalBlocks <= firstDataBlock) {
    error = "the volume ends before its data does";
    return false;
  }

  geometry.bytesPerBlock = bytesPerBlock;
  geometry.blocksPerCluster = blocksPerCluster;
  geometry.rootCluster = read32(bootBlock + kRootClusterOffset);
  geometry.clusterCount = static_cast<uint32_t>((totalBlocks - firstDataBlock) / blocksPerCluster);
  geometry.firstFatBlock = reserved;
  geometry.firstDataBlock = firstDataBlock;
  geometry.volumeSerial = read32(bootBlock + kVolumeSerial);
  geometry.bootLabel = volumeLabel(bootBlock + kBootLabel);

  if (geometry.clusterCount < kMinimumClusters) {
    error = "too few clusters to be FAT32, whatever the boot block says";
    return false;
  }

  if (!geometry.holds(geometry.rootCluster)) {
    error = "the root directory is not in the data area";
    return false;
  }

  return true;
}

void fatEntry(const Geometry &geometry, uint32_t cluster, uint64_t &block, uint32_t &offset) {
  auto perBlock = geometry.entriesPerBlock();
  block = geometry.firstFatBlock + cluster / perBlock;
  offset = (cluster % perBlock) * 4;
}

uint32_t readEntry(const uint8_t *block, uint32_t offset) {
  return read32(block + offset) & kEntryMask;
}

void Scanner::forget() {
  longName_.clear();
  expected_ = 0;
  checksum_ = 0;
}

bool Scanner::scan(const uint8_t *records, size_t size, std::vector<Entry> &into) {
  for (size_t at = 0; at + kRecordSize <= size; at += kRecordSize) {
    const auto *record = records + at;

    if (record[0] == kEndOfDirectory) {
      return false;
    }

    if (record[0] == kDeleted) {
      forget();
      continue;
    }

    auto attributes = record[kAttributesOffset];
    if ((attributes & 0x3f) == kAttributeLongName) {
      auto order = record[kOrderOffset];
      auto sequence = static_cast<unsigned>(order & kOrderMask);

      // Long records come last part first, so the run opens with the one that says so and each
      // record after it must be the next sequence down. Anything else is a directory somebody
      // wrote badly, and the short name at the end of the run is still usable.
      if (order & kLastLongRecord) {
        forget();
        if (!sequence || (sequence > kMaximumOrder)) {
          continue;
        }

        expected_ = sequence;
        checksum_ = record[kChecksumOffset];
      } else if (!expected_ || (sequence != expected_) || (record[kChecksumOffset] != checksum_)) {
        forget();
        continue;
      }

      std::u16string part;
      for (const auto &run : kNameRuns) {
        for (size_t index = 0; index < run.count; ++index) {
          auto unit = read16(record + run.offset + index * 2);
          if (!unit || (unit == 0xffff)) {
            break;
          }

          part.push_back(static_cast<char16_t>(unit));
        }
      }

      // Prepended rather than appended: the record just read holds the characters that come before
      // everything gathered so far.
      longName_.insert(0, part);
      --expected_;
      continue;
    }

    // A short record ends whatever run of long ones preceded it, whether or not it used them.
    std::string name;
    if (!expected_ && !longName_.empty() &&
        (checksum_ == shortNameChecksum(record + kNameOffset))) {
      name = toUtf8(longName_);
    }

    forget();

    // The volume's own name, which is a record of the root directory rather than a file in it. Only
    // the root may hold one, so a scanner pointed anywhere else simply never sees it.
    if (attributes & kAttributeVolumeLabel) {
      label_ = volumeLabel(record + kNameOffset);
      continue;
    }

    if (name.empty()) {
      name = shortName(record);
    }

    // The two records every subdirectory begins with. They name the directory itself and its
    // parent, which is navigation this system does not have: a directory handle is the capability,
    // so there is nothing for a walk upwards to mean.
    if ((name == ".") || (name == "..")) {
      continue;
    }

    Entry entry;
    entry.name = std::move(name);
    entry.cluster = (static_cast<uint32_t>(read16(record + kClusterHighOffset)) << 16) |
                    read16(record + kClusterLowOffset);
    entry.size = read32(record + kSizeOffset);
    entry.directory = (attributes & kAttributeDirectory) != 0;
    entry.modified =
        decodeTimestamp(read16(record + kWriteTimeOffset), read16(record + kWriteDateOffset));
    entry.readOnly = (attributes & kAttributeReadOnly) != 0;

    // A directory's length is not recorded and its records say instead where it ends, so the size
    // field of one is zero and means nothing.
    if (entry.directory) {
      entry.size = 0;
    }

    into.push_back(std::move(entry));
  }

  return true;
}
} // namespace desktop::filesystem::fat
