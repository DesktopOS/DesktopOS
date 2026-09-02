/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   FAT32
 *   Desktop Core Program
 **********************************************************/
#include "fat.h"

#include <ctype.h>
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

// The FSInfo block: where the boot block says it is, and the two signatures that say a block really
// is one. Both hints sit between them.
constexpr size_t kFsInfoSector = 48;
constexpr size_t kFsInfoLead = 0;
constexpr size_t kFsInfoStruct = 484;
constexpr size_t kFsInfoFreeCount = 488;
constexpr size_t kFsInfoNextFree = 492;
constexpr uint32_t kFsInfoLeadSignature = 0x41615252;
constexpr uint32_t kFsInfoStructSignature = 0x61417272;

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

uint16_t read16(const uint8_t *from) { return static_cast<uint16_t>(from[0] | (from[1] << 8)); }

void write16(uint8_t *into, uint16_t value) {
  into[0] = static_cast<uint8_t>(value);
  into[1] = static_cast<uint8_t>(value >> 8);
}

void write32(uint8_t *into, uint32_t value) {
  into[0] = static_cast<uint8_t>(value);
  into[1] = static_cast<uint8_t>(value >> 8);
  into[2] = static_cast<uint8_t>(value >> 16);
  into[3] = static_cast<uint8_t>(value >> 24);
}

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

// The reverse, and the same calendar read the other way round. Zero seconds is a record that should
// carry no date, which is written as a zero date rather than as 1980.
//
// The two-second resolution is the format's: the seconds field counts pairs, so an odd second is
// rounded down. A date outside what the format can hold -- before 1980 or past 2107 -- is clamped
// to the end it ran off, because refusing to write a file because of its timestamp would be worse.
void encodeTimestamp(uint64_t epoch, uint16_t &time, uint16_t &date) {
  time = 0;
  date = 0;
  if (!epoch) {
    return;
  }

  auto days = static_cast<int64_t>(epoch / 86400);
  auto seconds = static_cast<int64_t>(epoch % 86400);

  // Days from civil, inverted: the calendar is shifted to start in March so that the leap day falls
  // at the end of the year, which is what makes the month lengths a straight line in both
  // directions.
  auto shifted = days + 719468;
  auto era = ((shifted >= 0) ? shifted : shifted - 146096) / 146097;
  auto dayOfEra = shifted - era * 146097;
  auto yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
  auto year = yearOfEra + era * 400;
  auto dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
  auto shiftedMonth = (5 * dayOfYear + 2) / 153;
  auto day = dayOfYear - (153 * shiftedMonth + 2) / 5 + 1;
  auto month = shiftedMonth + ((shiftedMonth < 10) ? 3 : -9);
  year += (month <= 2) ? 1 : 0;

  if (year < 1980) {
    year = 1980;
    month = 1;
    day = 1;
    seconds = 0;
  } else if (year > 2107) {
    year = 2107;
    month = 12;
    day = 31;
    seconds = 86399;
  }

  date = static_cast<uint16_t>(((year - 1980) << 9) | (month << 5) | day);
  time = static_cast<uint16_t>(((seconds / 3600) << 11) | (((seconds / 60) % 60) << 5) |
                               ((seconds % 60) / 2));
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

// Whether a byte may appear in a short name. The list is the format's, and what it excludes is the
// characters a DOS command line gave a meaning to plus the ones a record uses structurally.
bool shortNameCharacter(uint8_t character) {
  if ((character >= 'A') && (character <= 'Z')) {
    return true;
  }
  if ((character >= '0') && (character <= '9')) {
    return true;
  }
  if (character >= 0x80) {
    return true;
  }

  constexpr std::string_view kAllowed = "$%'-_@~`!(){}^#&";
  return kAllowed.find(static_cast<char>(character)) != std::string_view::npos;
}

// A name as UTF-16, which is what the long records carry. An ill-formed sequence is refused rather
// than repaired: this is a name somebody asked to create, so saying no is better than creating
// something with a different name than they asked for.
bool toUtf16(std::string_view from, std::u16string &into) {
  for (size_t index = 0; index < from.size();) {
    auto lead = static_cast<uint8_t>(from[index]);
    size_t following = 0;
    uint32_t point = 0;

    if (lead < 0x80) {
      point = lead;
    } else if ((lead & 0xe0) == 0xc0) {
      point = lead & 0x1fu;
      following = 1;
    } else if ((lead & 0xf0) == 0xe0) {
      point = lead & 0x0fu;
      following = 2;
    } else if ((lead & 0xf8) == 0xf0) {
      point = lead & 0x07u;
      following = 3;
    } else {
      return false;
    }

    if (index + following >= from.size() + (following ? 0 : 1)) {
      return false;
    }

    for (size_t step = 1; step <= following; ++step) {
      auto continuation = static_cast<uint8_t>(from[index + step]);
      if ((continuation & 0xc0) != 0x80) {
        return false;
      }

      point = (point << 6) | (continuation & 0x3fu);
    }

    index += following + 1;

    if ((point >= 0xd800) && (point < 0xe000)) {
      return false;
    }

    if (point < 0x10000) {
      into.push_back(static_cast<char16_t>(point));
    } else if (point < 0x110000) {
      point -= 0x10000;
      into.push_back(static_cast<char16_t>(0xd800 + (point >> 10)));
      into.push_back(static_cast<char16_t>(0xdc00 + (point & 0x3ff)));
    } else {
      return false;
    }
  }

  return true;
}

// Splits a name at its last dot, the way the format does: a leading dot is part of the name rather
// than the start of an extension, so ".profile" has no extension and is not eight-and-three.
void splitName(std::string_view name, std::string_view &base, std::string_view &extension) {
  auto dot = name.rfind('.');
  if ((dot == std::string_view::npos) || !dot) {
    base = name;
    extension = {};
    return;
  }

  base = name.substr(0, dot);
  extension = name.substr(dot + 1);
}

// Lays a base and an extension into the eleven space-padded bytes a record carries.
void placeShortName(std::string_view base, std::string_view extension, uint8_t *into) {
  memset(into, ' ', 11);
  for (size_t index = 0; (index < base.size()) && (index < 8); ++index) {
    into[index] = static_cast<uint8_t>(base[index]);
  }

  for (size_t index = 0; (index < extension.size()) && (index < 3); ++index) {
    into[8 + index] = static_cast<uint8_t>(extension[index]);
  }

  // A name that begins with the deleted marker is stored with the escape in its place, which is the
  // same substitution shortName() undoes on the way back.
  if (into[0] == kDeleted) {
    into[0] = kEscapedFirstCharacter;
  }
}

// Whether a name is one a short record can carry as it stands, and if so which halves were meant
// lower case. Anything else needs a made-up short name and the long records to say what it is.
bool asShortName(std::string_view name, uint8_t *into, uint8_t &reserved) {
  std::string_view base;
  std::string_view extension;
  splitName(name, base, extension);

  if (base.empty() || (base.size() > 8) || (extension.size() > 3)) {
    return false;
  }

  // A name with a second dot in it, or a trailing one, is not eight-and-three however short it is.
  if ((base.find('.') != std::string_view::npos) || name.empty() || (name.back() == '.')) {
    return false;
  }

  auto examine = [](std::string_view text, bool &lower, bool &upper) {
    for (auto character : text) {
      auto byte = static_cast<uint8_t>(character);
      if ((byte >= 'a') && (byte <= 'z')) {
        lower = true;
        byte = static_cast<uint8_t>(byte - 'a' + 'A');
      } else if ((byte >= 'A') && (byte <= 'Z')) {
        upper = true;
      }

      if (!shortNameCharacter(byte)) {
        return false;
      }
    }

    return true;
  };

  bool baseLower = false;
  bool baseUpper = false;
  bool extensionLower = false;
  bool extensionUpper = false;
  if (!examine(base, baseLower, baseUpper) || !examine(extension, extensionLower, extensionUpper)) {
    return false;
  }

  // Mixed case within one half is a name the two bits cannot describe, so it goes the long way.
  if ((baseLower && baseUpper) || (extensionLower && extensionUpper)) {
    return false;
  }

  std::string upperBase(base);
  std::string upperExtension(extension);
  for (auto &character : upperBase) {
    character = static_cast<char>(toupper(static_cast<unsigned char>(character)));
  }
  for (auto &character : upperExtension) {
    character = static_cast<char>(toupper(static_cast<unsigned char>(character)));
  }

  placeShortName(upperBase, upperExtension, into);
  reserved = static_cast<uint8_t>((baseLower ? kLowerCaseBase : 0) |
                                  (extensionLower ? kLowerCaseExtension : 0));
  return true;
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
  geometry.fatCount = fats;
  geometry.blocksPerFat = blocksPerFat;

  // Only if it is inside the reserved region, which is the only place it can be. A volume that
  // points somewhere else has no hints rather than hints somewhere surprising.
  auto fsInfo = read16(bootBlock + kFsInfoSector);
  geometry.fsInfoBlock = (fsInfo && (fsInfo < reserved)) ? fsInfo : 0;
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

void writeEntry(uint8_t *block, uint32_t offset, uint32_t value) {
  // The top four bits are reserved and belong to whoever wrote them, so this is a masked update
  // rather than a store. Reading them back is what readEntry deliberately does not do.
  auto kept = read32(block + offset) & ~kEntryMask;
  write32(block + offset, kept | (value & kEntryMask));
}

bool readFreeHints(const uint8_t *block, size_t size, FreeHints &hints) {
  if ((size < 512) || (read32(block + kFsInfoLead) != kFsInfoLeadSignature) ||
      (read32(block + kFsInfoStruct) != kFsInfoStructSignature)) {
    return false;
  }

  hints.freeCount = read32(block + kFsInfoFreeCount);
  hints.nextFree = read32(block + kFsInfoNextFree);
  return true;
}

bool writeFreeHints(uint8_t *block, size_t size, const FreeHints &hints) {
  if ((size < 512) || (read32(block + kFsInfoLead) != kFsInfoLeadSignature) ||
      (read32(block + kFsInfoStruct) != kFsInfoStructSignature)) {
    return false;
  }

  write32(block + kFsInfoFreeCount, hints.freeCount);
  write32(block + kFsInfoNextFree, hints.nextFree);
  return true;
}

bool encodeName(std::string_view name, unsigned tail, Name &into) {
  if (name.empty() || (name.size() > 255) || (name.find('/') != std::string_view::npos)) {
    return false;
  }

  // A name that is already eight-and-three is stored as itself, with the two case bits saying what
  // it looked like. No long records at all, so a volume written here reads the same on a system
  // that knows nothing about them.
  uint8_t reserved = 0;
  if (!tail && asShortName(name, into.shortName, reserved)) {
    into.records = 1;
    into.longName.clear();
    into.caseBits = reserved;
    return true;
  }

  if (!tail) {
    return false;
  }

  if (!toUtf16(name, into.longName) || into.longName.empty()) {
    return false;
  }

  // Made up from what the name has that a record may carry, with a "~n" on the end that the caller
  // varies until nothing else in the directory answers to it. Anything the format will not hold
  // becomes an underscore rather than being dropped, so that two different names do not collapse
  // into one before the tail has a chance to tell them apart.
  std::string_view base;
  std::string_view extension;
  splitName(name, base, extension);

  std::string stem;
  for (auto character : base) {
    auto byte = static_cast<uint8_t>(toupper(static_cast<unsigned char>(character)));
    if (byte == ' ') {
      continue;
    }

    stem.push_back(static_cast<char>(shortNameCharacter(byte) ? byte : '_'));
  }

  std::string suffix;
  for (auto character : extension) {
    auto byte = static_cast<uint8_t>(toupper(static_cast<unsigned char>(character)));
    if ((byte == ' ') || (suffix.size() == 3)) {
      continue;
    }

    suffix.push_back(static_cast<char>(shortNameCharacter(byte) ? byte : '_'));
  }

  char marker[8];
  auto used = snprintf(marker, sizeof(marker), "~%u", tail);
  if ((used <= 0) || (static_cast<size_t>(used) >= 8)) {
    return false;
  }

  auto room = 8 - static_cast<size_t>(used);
  if (stem.size() > room) {
    stem.resize(room);
  }
  if (stem.empty()) {
    stem = "_";
    if (stem.size() > room) {
      return false;
    }
  }

  stem += marker;
  placeShortName(stem, suffix, into.shortName);
  into.caseBits = 0;

  // Thirteen characters to a record, and the run has to hold a terminator as well when the name
  // does not fill the last one exactly.
  auto units = into.longName.size();
  auto records = (units + 13) / 13;
  if (!records || (records > kMaximumOrder)) {
    return false;
  }

  into.records = static_cast<unsigned>(records) + 1;
  return true;
}

bool hasShortName(const uint8_t *record, const uint8_t *shortName) {
  return !memcmp(record + kNameOffset, shortName, 11);
}

bool recordIsFree(const uint8_t *record) {
  return (record[0] == kDeleted) || (record[0] == kEndOfDirectory);
}

bool recordEndsDirectory(const uint8_t *record) { return record[0] == kEndOfDirectory; }

void updateRecord(uint8_t *record, uint32_t cluster, uint64_t length, uint64_t modified) {
  uint16_t time = 0;
  uint16_t date = 0;
  encodeTimestamp(modified, time, date);

  write16(record + kClusterHighOffset, static_cast<uint16_t>(cluster >> 16));
  write16(record + kClusterLowOffset, static_cast<uint16_t>(cluster));
  write32(record + kSizeOffset, static_cast<uint32_t>(length));
  write16(record + kWriteTimeOffset, time);
  write16(record + kWriteDateOffset, date);
}

bool writeRecords(uint8_t *into, size_t size, const Name &name, uint32_t cluster, uint64_t length,
                  bool directory, uint64_t modified) {
  if (!name.records || (size < name.records * kRecordSize)) {
    return false;
  }

  // A directory's length is not recorded. What it holds is its cluster chain, and a reader that
  // believed a length here would stop short of the records past it.
  if (directory) {
    length = 0;
  } else if (length > 0xffffffff) {
    return false;
  }

  memset(into, 0, name.records * kRecordSize);

  auto *record = into + (name.records - 1) * kRecordSize;
  memcpy(record + kNameOffset, name.shortName, 11);
  record[kAttributesOffset] = directory ? kAttributeDirectory : 0;
  record[kCaseOffset] = name.caseBits;
  updateRecord(record, cluster, length, modified);

  // The long records go in front of it in reverse: the last piece of the name is nearest the short
  // record and the first piece is furthest from it, which is the order a scanner reads them back
  // in.
  auto checksum = shortNameChecksum(name.shortName);
  for (unsigned index = 0; index + 1 < name.records; ++index) {
    auto *entry = into + index * kRecordSize;
    auto order = name.records - 1 - index;

    entry[kOrderOffset] = static_cast<uint8_t>(order | ((index == 0) ? kLastLongRecord : 0));
    entry[kAttributesOffset] = kAttributeLongName;
    entry[kChecksumOffset] = checksum;

    auto from = (order - 1) * 13;
    size_t taken = 0;
    for (const auto &run : kNameRuns) {
      for (size_t step = 0; step < run.count; ++step, ++taken) {
        auto at = from + taken;

        // Past the end of the name: one terminating zero and then every remaining slot filled with
        // the padding the format asks for, which is what stops a reader running on into the next
        // record.
        uint16_t unit = 0xffff;
        if (at < name.longName.size()) {
          unit = static_cast<uint16_t>(name.longName[at]);
        } else if (at == name.longName.size()) {
          unit = 0;
        }

        write16(entry + run.offset + step * 2, unit);
      }
    }
  }

  return true;
}

void deleteRecords(uint8_t *records, size_t size, unsigned count) {
  for (unsigned index = 0; (index < count) && ((index + 1) * kRecordSize <= size); ++index) {
    records[index * kRecordSize] = kDeleted;
  }
}

void Scanner::forget() {
  longName_.clear();
  expected_ = 0;
  checksum_ = 0;
}

bool Scanner::scan(const uint8_t *records, size_t size, std::vector<Entry> &into) {
  for (size_t at = 0; at + kRecordSize <= size; at += kRecordSize, ++position_) {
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

        // The run begins here, at the record that says how many there are rather than at the short
        // one that ends it.
        start_ = position_;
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
    //
    // A run this did not use is not part of what it names: the records are still there, but a
    // deletion that took them with it would be deleting records that belong to nothing this can
    // account for. So a short record whose long run did not check out is a run of one.
    std::string name;
    auto first = position_;
    if (!expected_ && !longName_.empty() &&
        (checksum_ == shortNameChecksum(record + kNameOffset))) {
      name = toUtf8(longName_);
      first = start_;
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
    entry.first = first;
    entry.records = position_ + 1 - first;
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
