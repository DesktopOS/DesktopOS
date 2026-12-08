/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   FAT32
 *   Desktop Core Program
 **********************************************************/
#include "fat.h"

#include <algorithm>
#include <ctype.h>
#include <string.h>
#include <string_view>
#include <text/utf8.h>

namespace desktop::filesystem::fat {
namespace {

// The BIOS parameter block, at the offsets in Microsoft's specification.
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
constexpr size_t kSignature = 510;

// And those only a formatter writes.
constexpr size_t kOemName = 3;
constexpr size_t kMedia = 21;
constexpr size_t kSectorsPerTrack = 24;
constexpr size_t kHeads = 26;
constexpr size_t kHiddenSectors = 28;
constexpr size_t kBackupBootSector = 50;
constexpr size_t kDriveNumber = 64;
constexpr size_t kExtendedSignature = 66;
constexpr size_t kFormatName = 82;
constexpr size_t kBootCode = 90;

// The extended signature of a boot block whose serial, label and format name are there.
constexpr uint8_t kHasLabel = 0x29;

// The FSInfo block: its location from the boot block, and the two signatures that identify it. Both
// hints sit between them.
constexpr size_t kFsInfoSector = 48;
constexpr size_t kFsInfoLead = 0;
constexpr size_t kFsInfoStruct = 484;
constexpr size_t kFsInfoFreeCount = 488;
constexpr size_t kFsInfoNextFree = 492;
constexpr uint32_t kFsInfoLeadSignature = 0x41615252;
constexpr uint32_t kFsInfoStructSignature = 0x61417272;
constexpr size_t kFsInfoTrail = 508;
constexpr uint32_t kFsInfoTrailSignature = 0xaa550000;

// Where a formatter puts the hints, and the boot block's backup, which the hints' follows; and the
// fewest blocks it keeps before the first FAT.
constexpr uint64_t kFsInfoBlock = 1;
constexpr uint64_t kBackupBlock = 6;
constexpr uint64_t kReservedBlocks = 32;
constexpr uint32_t kFatCopies = 2;
constexpr uint8_t kMediaFixed = 0xf8;

// What formatters write into the boot block's label field when given no label. It means no label,
// so it is read as empty.
constexpr std::string_view kNoLabel = "NO NAME";

// A volume with fewer clusters than this is FAT16 in a FAT32-style boot block, whatever else it
// says: the cluster count defines the type. See the note on the size floor in tools/mkfatimage.py.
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

// The reserved-byte bits marking a short name's halves as lowercase despite being stored uppercase.
constexpr uint8_t kLowerCaseBase = 0x08;
constexpr uint8_t kLowerCaseExtension = 0x10;

// The first byte of a record.
constexpr uint8_t kEndOfDirectory = 0x00;
constexpr uint8_t kDeleted = 0xe5;

// The deleted-record marker is also a legal first character, so a name starting with it is stored
// with this value instead.
constexpr uint8_t kEscapedFirstCharacter = 0x05;

// Within a long name record.
constexpr size_t kOrderOffset = 0;
constexpr size_t kChecksumOffset = 13;
constexpr uint8_t kLastLongRecord = 0x40;
constexpr uint8_t kOrderMask = 0x1f;

// The three character runs a long-name record holds, and their lengths.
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
// The two words use the DOS encoding: the date is a year from 1980, a month and a day; the time is
// an hour, a minute and a count of two-second units, hence the format's two-second resolution. A
// zero date means no time and stays zero rather than becoming 1980.
//
// The conversion uses the standard days-from-civil algorithm rather than a table: shifting the
// calendar to start in March puts the leap day at the end of the year and makes month lengths
// linear. It is exact for every date the format can hold.
uint64_t decodeTimestamp(uint16_t time, uint16_t date) {
  if (!date) {
    return 0;
  }

  auto year = static_cast<int64_t>(1980 + ((date >> 9) & 0x7f));
  auto month = static_cast<int64_t>((date >> 5) & 0x0f);
  auto day = static_cast<int64_t>(date & 0x1f);

  // A record with fields outside the calendar cannot be dated, so it is not extrapolated.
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

// The reverse conversion. Zero seconds means no date, written as a zero date rather than 1980.
//
// The seconds field counts pairs, so odd seconds round down. Dates outside the format's range
// (before 1980 or after 2107) are clamped, since refusing to write a file because of its timestamp
// would be worse.
void encodeTimestamp(uint64_t epoch, uint16_t &time, uint16_t &date) {
  time = 0;
  date = 0;
  if (!epoch) {
    return;
  }

  auto days = static_cast<int64_t>(epoch / 86400);
  auto seconds = static_cast<int64_t>(epoch % 86400);

  // Days-from-civil inverted, with the same March-based calendar.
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

// The checksum a long-name record carries, computed from its short name. It only ties the two
// together, so a mismatch means the long records belong elsewhere and the short name is the name.
uint8_t shortNameChecksum(const uint8_t *name) {
  uint8_t sum = 0;
  for (unsigned index = 0; index < 11; ++index) {
    sum = static_cast<uint8_t>(((sum & 1) ? 0x80 : 0) + (sum >> 1) + name[index]);
  }

  return sum;
}

// The upper half of code page 437, the OEM code page short names are written in: what Python's
// cp437 codec decodes each byte from 0x80 to 0xff to. Short names are the one legacy encoding on
// the volume; this turns them into UTF-8 like every other name. See library/text.md.
constexpr char16_t kCodePage437[128] = {
    0x00c7, 0x00fc, 0x00e9, 0x00e2, 0x00e4, 0x00e0, 0x00e5, 0x00e7, 0x00ea, 0x00eb, 0x00e8, 0x00ef,
    0x00ee, 0x00ec, 0x00c4, 0x00c5, 0x00c9, 0x00e6, 0x00c6, 0x00f4, 0x00f6, 0x00f2, 0x00fb, 0x00f9,
    0x00ff, 0x00d6, 0x00dc, 0x00a2, 0x00a3, 0x00a5, 0x20a7, 0x0192, 0x00e1, 0x00ed, 0x00f3, 0x00fa,
    0x00f1, 0x00d1, 0x00aa, 0x00ba, 0x00bf, 0x2310, 0x00ac, 0x00bd, 0x00bc, 0x00a1, 0x00ab, 0x00bb,
    0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557,
    0x255d, 0x255c, 0x255b, 0x2510, 0x2514, 0x2534, 0x252c, 0x251c, 0x2500, 0x253c, 0x255e, 0x255f,
    0x255a, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256c, 0x2567, 0x2568, 0x2564, 0x2565, 0x2559,
    0x2558, 0x2552, 0x2553, 0x256b, 0x256a, 0x2518, 0x250c, 0x2588, 0x2584, 0x258c, 0x2590, 0x2580,
    0x03b1, 0x00df, 0x0393, 0x03c0, 0x03a3, 0x03c3, 0x00b5, 0x03c4, 0x03a6, 0x0398, 0x03a9, 0x03b4,
    0x221e, 0x03c6, 0x03b5, 0x2229, 0x2261, 0x00b1, 0x2265, 0x2264, 0x2320, 0x2321, 0x00f7, 0x2248,
    0x00b0, 0x2219, 0x00b7, 0x221a, 0x207f, 0x00b2, 0x25a0, 0x00a0,
};

// Appends one byte of a short name or label, decoded from code page 437.
void appendOem(std::string &into, uint8_t byte) {
  if (byte < 0x80) {
    into.push_back(static_cast<char>(byte));
  } else {
    text::append(into, kCodePage437[byte - 0x80]);
  }
}

// Long names are UTF-16 and paths here are bytes, so the name is converted once complete. A lone
// surrogate is malformed but not worth failing on.
std::string toUtf8(const std::u16string &from) {
  std::string name;
  for (size_t index = 0; index < from.size(); ++index) {
    uint32_t unit = from[index];
    if ((unit >= 0xd800) && (unit < 0xdc00) && (index + 1 < from.size()) &&
        (from[index + 1] >= 0xdc00) && (from[index + 1] < 0xe000)) {
      text::append(name, 0x10000 + ((unit - 0xd800) << 10) + (from[++index] - 0xdc00));
    } else if ((unit >= 0xd800) && (unit < 0xe000)) {
      name.push_back('?');
    } else {
      text::append(name, unit);
    }
  }

  return name;
}

// The 8.3 name a record carries when no long name was written. Stored uppercase and space-padded,
// with two bits elsewhere in the record marking which halves were lowercase, so a file mtools wrote
// as "libbase.so" reads back unchanged.
std::string volumeLabel(const uint8_t *from) {
  size_t length = kLabelSize;
  while (length && (from[length - 1] == ' ')) {
    --length;
  }

  std::string label;
  for (size_t index = 0; index < length; ++index) {
    appendOem(label, from[index]);
  }
  return (label == kNoLabel) ? std::string() : label;
}

// Whether a byte may appear in a short name this writes. The format excludes characters DOS command
// lines treat specially and those records use structurally. It allows bytes above 0x7f, which are
// characters of the volume's OEM code page; nothing here writes them, so a name with any character
// beyond ASCII goes in long records with an ASCII short name beside it.
bool shortNameCharacter(uint8_t character) {
  if ((character >= 'A') && (character <= 'Z')) {
    return true;
  }
  if ((character >= '0') && (character <= '9')) {
    return true;
  }
  constexpr std::string_view kAllowed = "$%'-_@~`!(){}^#&";
  return kAllowed.find(static_cast<char>(character)) != std::string_view::npos;
}

// A name as UTF-16, as long records store it. Ill-formed input is rejected rather than repaired:
// this is a name being created, and creating a different name than requested would be worse than
// refusing.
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

// Splits a name at its last dot, as the format does. A leading dot is part of the name, so
// ".profile" has no extension and is not 8.3.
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

// Places a base and extension into a record's 11 space-padded bytes.
void placeShortName(std::string_view base, std::string_view extension, uint8_t *into) {
  memset(into, ' ', 11);
  for (size_t index = 0; (index < base.size()) && (index < 8); ++index) {
    into[index] = static_cast<uint8_t>(base[index]);
  }

  for (size_t index = 0; (index < extension.size()) && (index < 3); ++index) {
    into[8 + index] = static_cast<uint8_t>(extension[index]);
  }

  // A name starting with the deleted marker is stored with the escape value, which shortName()
  // reverses.
  if (into[0] == kDeleted) {
    into[0] = kEscapedFirstCharacter;
  }
}

// Whether a short record can hold a name as is, and if so which halves are lowercase. Otherwise the
// name needs a generated short name plus long records.
bool asShortName(std::string_view name, uint8_t *into, uint8_t &reserved) {
  std::string_view base;
  std::string_view extension;
  splitName(name, base, extension);

  if (base.empty() || (base.size() > 8) || (extension.size() > 3)) {
    return false;
  }

  // A name with a second dot or a trailing dot is not 8.3 regardless of length.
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

  // Mixed case within one half cannot be expressed by the two bits, so the name needs long records.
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

      appendOem(text, character);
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

  // Two powers of two and two counts that a corrupt block could make nonsensical. Checked here
  // rather than at use, since everything below divides by them.
  if (!bytesPerBlock || (bytesPerBlock & (bytesPerBlock - 1)) || (bytesPerBlock < 512)) {
    error = "the block size is not a power of two of at least 512";
    return false;
  }

  if (!blocksPerCluster || (blocksPerCluster & (blocksPerCluster - 1))) {
    error = "the cluster size is not a power of two of blocks";
    return false;
  }

  if (!reserved || !fats) {
    error = "no reserved region or no file allocation table";
    return false;
  }

  // What makes this FAT32: the two 16-bit fields are zero and the 32-bit fields beside them hold
  // the values, and there is no fixed root directory, since the root is an ordinary cluster chain.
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

  // Only if it is inside the reserved region, the only valid location. A volume pointing elsewhere
  // is treated as having no hints.
  auto fsInfo = read16(bootBlock + kFsInfoSector);
  geometry.fsInfoBlock = (fsInfo && (fsInfo < reserved)) ? fsInfo : 0;
  auto backup = read16(bootBlock + kBackupBootSector);
  geometry.backupBlock = (backup < reserved) ? backup : 0;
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
  // The top four bits are reserved for the writer, so this is a masked update rather than a store;
  // readEntry deliberately ignores them.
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

  // A name that fits 8.3 is stored as is, with the case bits recording its appearance. No long
  // records, so the volume reads the same on systems without long-name support.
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

  // Generated from the name's allowed characters, with a "~n" suffix the caller varies until no
  // other entry matches. Disallowed characters become underscores rather than being dropped, so two
  // different names do not collapse to one before the suffix distinguishes them.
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

  // Thirteen characters per record, plus a terminator when the name does not fill the last record
  // exactly.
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

void setRecordCluster(uint8_t *record, uint32_t cluster) {
  write16(record + kClusterHighOffset, static_cast<uint16_t>(cluster >> 16));
  write16(record + kClusterLowOffset, static_cast<uint16_t>(cluster));
}

void setRecordReadOnly(uint8_t *record, bool readOnly) {
  record[kAttributesOffset] =
      static_cast<uint8_t>(readOnly ? (record[kAttributesOffset] | kAttributeReadOnly)
                                    : (record[kAttributesOffset] & ~kAttributeReadOnly));
}

bool writeRecords(uint8_t *into, size_t size, const Name &name, uint32_t cluster, uint64_t length,
                  bool directory, bool readOnly, uint64_t modified) {
  if (!name.records || (size < name.records * kRecordSize)) {
    return false;
  }

  // A directory's length is not recorded; its extent is its cluster chain, and a reader trusting a
  // length here would stop before later records.
  if (directory) {
    length = 0;
  } else if (length > 0xffffffff) {
    return false;
  }

  memset(into, 0, name.records * kRecordSize);

  auto *record = into + (name.records - 1) * kRecordSize;
  memcpy(record + kNameOffset, name.shortName, 11);
  record[kAttributesOffset] = static_cast<uint8_t>((directory ? kAttributeDirectory : 0) |
                                                   (readOnly ? kAttributeReadOnly : 0));
  record[kCaseOffset] = name.caseBits;
  updateRecord(record, cluster, length, modified);

  // The long records precede the short one in reverse order: the last piece of the name is nearest
  // the short record, the order a scanner reads them back.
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

        // Past the end of the name: one terminating zero, then padding in every remaining slot as
        // the format requires, so a reader does not run into the next record.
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

      // Long records appear last part first, so a run starts with the record carrying that flag and
      // each subsequent record must have the next lower sequence number. Anything else is a
      // malformed directory, and the short name ending the run is still usable.
      if (order & kLastLongRecord) {
        forget();
        if (!sequence || (sequence > kMaximumOrder)) {
          continue;
        }

        // The run starts here, at the record giving the count, not at the short one that ends it.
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

      // Prepended, since the record just read holds characters that precede everything gathered so
      // far.
      longName_.insert(0, part);
      --expected_;
      continue;
    }

    // A short record ends the preceding run of long ones, whether or not it used them.
    //
    // An unused run is not part of this entry: the records remain, but deleting them with it would
    // delete records this cannot account for. So a short record whose long run failed validation is
    // a run of one.
    std::string name;
    auto first = position_;
    if (!expected_ && !longName_.empty() &&
        (checksum_ == shortNameChecksum(record + kNameOffset))) {
      name = toUtf8(longName_);
      first = start_;
    }

    forget();

    // The volume label: a root directory record, not a file. Only the root may hold one, so
    // scanners of other directories never see it.
    if (attributes & kAttributeVolumeLabel) {
      label_ = volumeLabel(record + kNameOffset);
      labelRecord_ = position_;
      continue;
    }

    if (name.empty()) {
      name = shortName(record);
    }

    // The two records every subdirectory starts with, naming itself and its parent. This system has
    // no upward navigation, since a directory handle is the capability, so they are skipped.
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

    // A directory's length is not recorded, and its records mark where it ends, so its size field
    // is zero and meaningless.
    if (entry.directory) {
      entry.size = 0;
    }

    into.push_back(std::move(entry));
  }

  return true;
}

bool encodeLabel(std::string_view label, uint8_t into[kLabelSize]) {
  memset(into, ' ', kLabelSize);
  if ((label.size() > kLabelSize) || label.starts_with(' ') || label.ends_with(' ')) {
    return false;
  }
  for (size_t index = 0; index < label.size(); ++index) {
    auto character = static_cast<uint8_t>(label[index]);
    if ((character >= 'a') && (character <= 'z')) {
      character = static_cast<uint8_t>(character - 'a' + 'A');
    }
    if ((character != ' ') && !shortNameCharacter(character)) {
      return false;
    }
    into[index] = character;
  }
  return volumeLabel(into).empty() == label.empty();
}

void writeLabelRecord(uint8_t *record, const uint8_t label[kLabelSize], uint64_t modified) {
  memset(record, 0, kRecordSize);
  memcpy(record + kNameOffset, label, kLabelSize);
  record[kAttributesOffset] = kAttributeVolumeLabel;
  uint16_t time = 0;
  uint16_t date = 0;
  encodeTimestamp(modified, time, date);
  write16(record + kWriteTimeOffset, time);
  write16(record + kWriteDateOffset, date);
}

void writeBootLabel(uint8_t *bootBlock, const uint8_t label[kLabelSize]) {
  if (bootBlock[kExtendedSignature] != kHasLabel) {
    return;
  }
  auto empty = label[0] == ' ';
  memset(bootBlock + kBootLabel, ' ', kLabelSize);
  memcpy(bootBlock + kBootLabel, empty ? reinterpret_cast<const uint8_t *>(kNoLabel.data()) : label,
         empty ? kNoLabel.size() : kLabelSize);
}

bool EmptyVolume::layout(uint32_t blockSize, uint64_t blockCount, uint64_t first,
                         const uint8_t label[kLabelSize], uint32_t serial, uint64_t time) {
  if ((blockSize < 512) || (blockSize > 4096) || (blockSize & (blockSize - 1)) ||
      (blockCount > 0xffffffff)) {
    return false;
  }

  // The cluster sizes Microsoft's specification gives by the volume's size, or the next smaller
  // that makes enough clusters for FAT32.
  auto bytes = blockCount * blockSize;
  uint32_t cluster = (bytes <= (uint64_t{260} << 20))  ? 512
                     : (bytes <= (uint64_t{8} << 30))  ? 4096
                     : (bytes <= (uint64_t{16} << 30)) ? 8192
                     : (bytes <= (uint64_t{32} << 30)) ? 16384
                                                       : 32768;
  for (cluster = std::max(cluster, blockSize); cluster >= blockSize; cluster /= 2) {
    auto perCluster = cluster / blockSize;

    // The FAT has an entry for each cluster and for the two numbers before the first, and what it
    // takes is not there for clusters, so its size is found by taking it from what is left until
    // that stops changing it. The clusters start on a multiple of their size, so that one is never
    // in two of the blocks a flash device writes; `first` is the partition's, on a megabyte.
    uint64_t perFat = 1;
    uint64_t data = 0;
    uint64_t clusters = 0;
    for (;;) {
      data = kReservedBlocks + kFatCopies * perFat;
      data = (data + perCluster - 1) / perCluster * perCluster;
      clusters = (blockCount > data) ? (blockCount - data) / perCluster : 0;
      auto needed = ((clusters + kFirstCluster) * 4 + blockSize - 1) / blockSize;
      if (needed <= perFat) {
        break;
      }
      perFat = needed;
    }
    if (clusters < kMinimumClusters) {
      continue;
    }
    if (clusters > kEntryMask - 15) {
      return false;
    }

    geometry_ = {};
    geometry_.bytesPerBlock = blockSize;
    geometry_.blocksPerCluster = perCluster;
    geometry_.rootCluster = kFirstCluster;
    geometry_.clusterCount = static_cast<uint32_t>(clusters);
    geometry_.firstFatBlock = data - kFatCopies * perFat;
    geometry_.firstDataBlock = data;
    geometry_.fatCount = kFatCopies;
    geometry_.blocksPerFat = static_cast<uint32_t>(perFat);
    geometry_.fsInfoBlock = kFsInfoBlock;
    geometry_.backupBlock = kBackupBlock;
    geometry_.volumeSerial = serial;
    memcpy(label_, label, kLabelSize);
    blockCount_ = blockCount;
    first_ = first;
    time_ = time;
    return true;
  }
  return false;
}

void EmptyVolume::fillBoot(uint8_t *into) const {
  // A jump past the parameters to code that halts, since nothing here boots through it; firmware
  // reads the volume itself.
  static constexpr uint8_t kJump[] = {0xeb, kBootCode - 2, 0x90};
  static constexpr uint8_t kHalt[] = {0xfa, 0xf4, 0xeb, 0xfd};
  memcpy(into, kJump, sizeof(kJump));
  memcpy(into + kBootCode, kHalt, sizeof(kHalt));

  // The name Microsoft's specification recommends, since some readers refuse others.
  memcpy(into + kOemName, "MSWIN4.1", 8);
  write16(into + kBytesPerSector, static_cast<uint16_t>(geometry_.bytesPerBlock));
  into[kSectorsPerCluster] = static_cast<uint8_t>(geometry_.blocksPerCluster);
  write16(into + kReservedSectors, static_cast<uint16_t>(geometry_.firstFatBlock));
  into[kFatCount] = static_cast<uint8_t>(geometry_.fatCount);
  into[kMedia] = kMediaFixed;
  write16(into + kSectorsPerTrack, 63);
  write16(into + kHeads, 255);
  write32(into + kHiddenSectors, (first_ > 0xffffffff) ? 0 : static_cast<uint32_t>(first_));
  write32(into + kTotalSectors32, static_cast<uint32_t>(blockCount_));
  write32(into + kSectorsPerFat32, geometry_.blocksPerFat);
  write32(into + kRootClusterOffset, geometry_.rootCluster);
  write16(into + kFsInfoSector, static_cast<uint16_t>(geometry_.fsInfoBlock));
  write16(into + kBackupBootSector, static_cast<uint16_t>(kBackupBlock));
  into[kDriveNumber] = 0x80;
  into[kExtendedSignature] = kHasLabel;
  write32(into + kVolumeSerial, geometry_.volumeSerial);
  writeBootLabel(into, label_);
  memcpy(into + kFormatName, "FAT32   ", 8);
  into[kSignature] = 0x55;
  into[kSignature + 1] = 0xaa;
}

void EmptyVolume::fill(uint64_t block, uint8_t *into) const {
  memset(into, 0, geometry_.bytesPerBlock);
  if ((block == 0) || (block == kBackupBlock)) {
    fillBoot(into);
  } else if ((block == kFsInfoBlock) || (block == kBackupBlock + kFsInfoBlock)) {
    write32(into + kFsInfoLead, kFsInfoLeadSignature);
    write32(into + kFsInfoStruct, kFsInfoStructSignature);
    write32(into + kFsInfoFreeCount, geometry_.clusterCount - 1);
    write32(into + kFsInfoNextFree, kFirstCluster + 1);
    write32(into + kFsInfoTrail, kFsInfoTrailSignature);
  } else if ((block == geometry_.firstFatBlock) ||
             (block == geometry_.firstFatBlock + geometry_.blocksPerFat)) {
    // The media byte, a volume that was shut down and has no known errors, and the root directory.
    write32(into, 0x0fffff00 | kMediaFixed);
    write32(into + 4, kEntryMask);
    write32(into + 4 * kFirstCluster, kEntryMask);
  } else if ((block == geometry_.firstDataBlock) && (label_[0] != ' ')) {
    writeLabelRecord(into, label_, time_);
  }
}
} // namespace desktop::filesystem::fat
