/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Formatting a partition
 *   Desktop Setup Library
 **********************************************************/
#include "format.h"

#include "../../services/desktopfs/cipher.h"
#include "../../services/desktopfs/desktopfs.h"
#include "../../services/fatfs/fat.h"
#include "../../services/lock/slots.h"

#include <algorithm>
#include <base/username.h>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <text/utf8.h>
#include <unistd.h>

namespace desktop::setup {
namespace {

namespace desktopfs = filesystem::desktopfs;
namespace fat = filesystem::fat;

static_assert(kDesktopLabelSize == desktopfs::kLabelSize);
static_assert(kFatLabelSize == fat::kLabelSize);
static_assert(sizeof(Uuid::bytes) == desktopfs::kUuidSize);

// How much is written at once: a multiple of every block size a disk reports, and of the volume's.
constexpr size_t kChunk = 1024 * 1024;

// How much of the front of a partition is read to recognize what it holds: enough for every
// signature below, the furthest of which is Btrfs's, 64 bytes past 64 KB.
constexpr size_t kFront = 72 * 1024;

// GPT types of partitions that hold no file system of their own, or one another system boots from.
constexpr const char *kBiosBootType = "21686148-6449-6e6f-744e-656564454649";
constexpr const char *kMicrosoftReservedType = "e3c9e316-0b5c-4db8-817d-f92df00215ae";

// The MBR type of an EFI system partition.
constexpr uint8_t kEspMbrType = 0xef;

// What another system's volumes begin with, at their offsets from the start of the partition. FAT
// is recognized separately, since its signature is in two parts.
struct Signature {
  size_t offset;
  std::string_view magic;
  const char *what;
};

using namespace std::string_view_literals;
constexpr Signature kSignatures[] = {
    {0, "DTOPFS\0\0"sv, "a desktopfs volume"},
    {3, "EXFAT   "sv, "an exFAT volume"},
    {3, "NTFS    "sv, "an NTFS volume"},
    {1080, "\x53\xef"sv, "an ext2, ext3 or ext4 file system"},
    {0, "XFSB"sv, "an XFS file system"},
    {65600, "_BHRfS_M"sv, "a Btrfs file system"},
    {1024, "\x10\x20\xf5\xf2"sv, "an F2FS file system"},
    {4086, "SWAPSPACE2"sv, "Linux swap space"},
    {65526, "SWAPSPACE2"sv, "Linux swap space"},
    {0, "LUKS\xba\xbe"sv, "a LUKS encrypted volume"},
    {512, "LABELONE"sv, "an LVM physical volume"},
    {32, "NXSB"sv, "an APFS container"},
    {1024, "H+\0\x04"sv, "an HFS+ volume"},
    {1024, "HX\0\x05"sv, "an HFS+ volume"},
    {32769, "CD001"sv, "an ISO 9660 file system"},
};

bool matches(const std::vector<uint8_t> &front, size_t offset, std::string_view magic) {
  return (offset + magic.size() <= front.size()) &&
         !memcmp(front.data() + offset, magic.data(), magic.size());
}

// What the front of a partition says it holds, or empty if nothing this recognizes.
std::string recognizeFront(const std::vector<uint8_t> &front) {
  // A desktopfs volume this system does not mount is one of another version.
  if (matches(front, 0, kSignatures[0].magic)) {
    desktopfs::Superblock superblock;
    if (!desktopfs::readSuperblock(front.data(), superblock) && superblock.version &&
        (superblock.version != desktopfs::kVersion)) {
      return "a desktopfs volume of version " + std::to_string(superblock.version);
    }
    return kSignatures[0].what;
  }

  if (matches(front, 510, "\x55\xaa"sv) &&
      (matches(front, 54, "FAT"sv) || matches(front, 82, "FAT32"sv))) {
    return "a FAT volume";
  }

  for (const auto &signature : kSignatures) {
    if (matches(front, signature.offset, signature.magic)) {
      return signature.what;
    }
  }
  return {};
}

// The first kFront bytes of a partition or disk `bytes` long, or all of a shorter one. Empty if
// they cannot be read.
base::Async<std::vector<uint8_t>> readFront(Services &services, base::Channel channel,
                                            uint32_t blockSize, uint64_t bytes) {
  std::vector<uint8_t> front;
  Blocks disk(services, std::move(channel), blockSize);
  auto size = blockSize ? std::min<uint64_t>(kFront, bytes) / blockSize * blockSize : 0;
  if (size) {
    auto buffer = co_await borrow(disk, kFront);
    if (buffer && co_await transfer(disk, false, 0, size, *buffer)) {
      front.assign(buffer->bytes, buffer->bytes + size);
    }
  }
  disk.transport->stop();
  co_return front;
}

// Writes zeros over blocks [first, end), through a buffer of kChunk bytes.
base::Async<bool> clear(Blocks &disk, uint64_t first, uint64_t end, const Buffer &buffer) {
  memset(buffer.bytes, 0, kChunk);
  auto perChunk = kChunk / disk.blockSize;
  for (; first < end; first += std::min<uint64_t>(perChunk, end - first)) {
    auto count = std::min<uint64_t>(perChunk, end - first);
    if (!co_await transfer(disk, true, first * disk.blockSize, count * disk.blockSize, buffer)) {
      co_return false;
    }
  }
  co_return true;
}

int hexDigit(char character) {
  if ((character >= '0') && (character <= '9')) {
    return character - '0';
  }
  character = static_cast<char>(tolower(static_cast<unsigned char>(character)));
  return ((character >= 'a') && (character <= 'f')) ? character - 'a' + 10 : -1;
}

// A FAT volume's identity.
uint32_t serialOf(const Uuid &uuid) {
  return (uint32_t{uuid.bytes[0]} << 24) | (uint32_t{uuid.bytes[1]} << 16) |
         (uint32_t{uuid.bytes[2]} << 8) | uuid.bytes[3];
}

bool layOut(const Partition &partition, const NewVolume &volume, fat::EmptyVolume &into) {
  uint8_t label[fat::kLabelSize];
  return fat::encodeLabel(volume.label, label) &&
         into.layout(partition.blockSize, partition.blockCount, partition.firstBlock, label,
                     serialOf(volume.uuid), static_cast<uint64_t>(time(nullptr)));
}

// Lays `volume` out over the whole of `partition`, encrypted with `cipher` and `keys` if given.
bool layOut(const Partition &partition, const NewVolume &volume, desktopfs::EmptyVolume &into,
            const desktopfs::Cipher *cipher = nullptr, const std::vector<uint8_t> &keys = {}) {
  return into.layout(partition.bytes() / desktopfs::kBlockSize, volume.label, volume.uuid.bytes,
                     static_cast<uint64_t>(time(nullptr)), cipher, keys,
                     volume.user ? desktopfs::kVolumeUser : 0);
}

// Writes the volume's blocks but its two superblocks, then the superblocks, each followed by a
// flush, so a superblock naming the new volume is on the device only once everything it describes
// is. Until then the superblocks are as they were, or discarded, and a mount accepts nothing, or,
// over a desktopfs volume of the same size, this empty one under that one's label and identity.
// Pointer checks refuse a checkpoint whose blocks were not all written.
base::Async<bool> writeVolume(Blocks &disk, const desktopfs::EmptyVolume &volume,
                              const std::string &name) {
  auto buffer = co_await borrow(disk, kChunk);
  if (!buffer) {
    co_return false;
  }

  // Every block the volume uses but the superblock at its start and its copy in its last block.
  auto last = volume.tail() + desktopfs::kRootAreaBlocks - 1;
  constexpr uint64_t kPerChunk = kChunk / desktopfs::kBlockSize;
  for (auto [from, to] : volume.runs()) {
    from = std::max<uint64_t>(from, desktopfs::kSuperblockBlock + 1);
    to = std::min(to, last);
    for (auto first = from; first < to; first += kPerChunk) {
      auto count = std::min(kPerChunk, to - first);
      for (uint64_t block = 0; block < count; ++block) {
        volume.fill(first + block, buffer->bytes + block * desktopfs::kBlockSize);
      }
      if (!co_await transfer(disk, true, first * desktopfs::kBlockSize,
                             count * desktopfs::kBlockSize, *buffer)) {
        co_return false;
      }
    }
  }
  if (!co_await flush(disk, name)) {
    co_return false;
  }

  for (auto block : {desktopfs::kSuperblockBlock, last}) {
    volume.fill(block, buffer->bytes);
    if (!co_await transfer(disk, true, block * desktopfs::kBlockSize, desktopfs::kBlockSize,
                           *buffer)) {
      co_return false;
    }
  }
  co_return co_await flush(disk, name);
}

// Writes the volume's blocks, the first of them last: without it nothing is mounted, so it is
// cleared before the rest are written and is on the device only once they are. The end of the
// partition is cleared too, where a desktopfs volume this replaces keeps a superblock by which it
// would still be known.
base::Async<bool> writeVolume(Blocks &disk, const fat::EmptyVolume &volume,
                              const Partition &partition) {
  auto buffer = co_await borrow(disk, kChunk);
  if (!buffer) {
    co_return false;
  }
  auto perChunk = kChunk / disk.blockSize;
  auto tail = std::max(partition.blockCount - std::min<uint64_t>(perChunk, partition.blockCount),
                       volume.used());
  if (!co_await clear(disk, 0, 1, *buffer) ||
      !co_await clear(disk, tail, partition.blockCount, *buffer) ||
      !co_await flush(disk, partition.name)) {
    co_return false;
  }

  for (uint64_t first = 1; first < volume.used(); first += perChunk) {
    auto count = std::min<uint64_t>(perChunk, volume.used() - first);
    for (uint64_t block = 0; block < count; ++block) {
      volume.fill(first + block, buffer->bytes + block * disk.blockSize);
    }
    if (!co_await transfer(disk, true, first * disk.blockSize, count * disk.blockSize, *buffer)) {
      co_return false;
    }
  }
  if (!co_await flush(disk, partition.name)) {
    co_return false;
  }

  volume.fill(0, buffer->bytes);
  co_return co_await transfer(disk, true, 0, disk.blockSize, *buffer) &&
      co_await flush(disk, partition.name);
}
} // namespace

bool canLabel(Kind kind, const std::string &label, Report &report) {
  if (kind == Kind::kFat) {
    uint8_t encoded[fat::kLabelSize];
    return fat::encodeLabel(label, encoded) ||
           report.fail("a FAT volume's label is at most %zu characters: unaccented letters, "
                       "digits, spaces and the punctuation a short file name allows",
                       kFatLabelSize);
  }
  return ((label.size() <= kDesktopLabelSize) && text::valid(label)) ||
         report.fail("a label is at most %zu bytes of UTF-8", kDesktopLabelSize);
}

bool canName(const std::string &name, Report &report) {
  if (name.empty()) {
    return report.fail("a user volume needs a user name");
  }
  return base::isUserName(name) ||
         report.fail("\"%s\" is not a user name: at most %zu letters, digits, dots, hyphens and "
                     "underscores, not all digits and not starting with a hyphen",
                     name.c_str(), base::kUserNameSize);
}

std::string keptLabel(Kind kind, std::string label) {
  if (kind == Kind::kFat) {
    for (auto &character : label) {
      if ((character >= 'a') && (character <= 'z')) {
        character = static_cast<char>(character - ('a' - 'A'));
      }
    }
  }
  return label;
}

bool parseUuid(std::string_view text, Uuid &into) {
  if (text.starts_with("desktopfs:")) {
    text.remove_prefix(strlen("desktopfs:"));
  }
  if (text.size() != 36) {
    return false;
  }

  size_t at = 0;
  for (size_t index = 0; index < sizeof(into.bytes); ++index) {
    if ((index == 4) || (index == 6) || (index == 8) || (index == 10)) {
      if (text[at++] != '-') {
        return false;
      }
    }
    auto high = hexDigit(text[at++]);
    auto low = hexDigit(text[at++]);
    if ((high < 0) || (low < 0)) {
      return false;
    }
    into.bytes[index] = static_cast<uint8_t>((high << 4) | low);
  }
  return true;
}

bool randomUuid(Uuid &into) {
  if (getentropy(into.bytes, sizeof(into.bytes))) {
    return false;
  }
  into.bytes[6] = static_cast<uint8_t>((into.bytes[6] & 0x0f) | 0x40);
  into.bytes[8] = static_cast<uint8_t>((into.bytes[8] & 0x3f) | 0x80);
  return true;
}

std::string identity(const NewVolume &volume) {
  const auto *bytes = volume.uuid.bytes;
  char text[64];
  if (volume.kind == Kind::kFat) {
    snprintf(text, sizeof(text), "fat:%08x", serialOf(volume.uuid));
    return text;
  }
  snprintf(text, sizeof(text),
           "desktopfs:%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
           bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7], bytes[8],
           bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
  return text;
}

base::Async<std::string> recognize(Services &services, const Partition &partition) {
  auto request = services.volumes().openRequest();
  request.setName(partition.name.c_str());
  auto opened = co_await request.send();
  if (!opened.ok()) {
    co_return std::string();
  }
  co_return recognizeFront(co_await readFront(services, opened.handles.volume.take(),
                                              partition.blockSize, partition.bytes()));
}

base::Async<std::string> holding(Services &services, const Survey &survey, const Disk &disk) {
  if (disk.scheme == ::Scheme::GPT) {
    co_return std::string();
  }
  if (disk.scheme == ::Scheme::UNKNOWN) {
    co_return std::string("has an unsupported partition table");
  }

  // A FAT volume in the whole of a disk ends its first block as a master boot record does, and what
  // is then read as partitions is its boot code, which seldom describes any.
  if (!partitionsOf(survey, disk).empty()) {
    co_return std::string();
  }
  auto request = services.volumes().openDiskRequest();
  request.setDisk(disk.name.c_str());
  auto opened = co_await request.send();
  std::vector<uint8_t> front;
  if (opened.ok()) {
    front = co_await readFront(services, opened.handles.disk.take(), disk.blockSize, disk.bytes());
  }
  if (front.empty()) {
    co_return std::string("cannot be read");
  }
  if (auto what = recognizeFront(front); !what.empty()) {
    co_return "holds " + what;
  }
  auto blank = std::all_of(front.begin(), front.end(), [](uint8_t byte) { return byte == 0; });
  co_return ((disk.scheme == ::Scheme::NONE) && !blank)
      ? std::string("has no partition table, but is not blank")
      : std::string();
}

std::vector<std::string> holdings(const Survey &survey, const Partition &partition,
                                  const std::string &recognized) {
  std::vector<std::string> held;
  if (partition.mount) {
    auto mounted = "holds a " + partition.mount->format + " volume \"" + partition.mount->label +
                   "\"" + partition.mount->where();
    if (survey.user && (partition.mount == survey.user)) {
      mounted += ", the user volume";
    }
    held.push_back(mounted);
  } else if (!recognized.empty()) {
    held.push_back("holds " + recognized);
  }

  if ((partition.gpt && (partition.typeGuid == kEfiPartitionType)) ||
      (!partition.gpt && (partition.mbrType == kEspMbrType))) {
    held.push_back("is an EFI system partition");
  } else if (partition.gpt && (partition.typeGuid == kBiosBootType)) {
    held.push_back("is a BIOS boot partition");
  } else if (partition.gpt && (partition.typeGuid == kMicrosoftReservedType)) {
    held.push_back("is a Microsoft reserved partition");
  }
  return held;
}

std::string joined(const std::vector<std::string> &parts) {
  std::string text;
  for (size_t index = 0; index < parts.size(); ++index) {
    text += (!index ? "" : (index + 1 == parts.size()) ? " and " : ", ") + parts[index];
  }
  return text;
}

bool canFormat(const Survey &survey, const Partition &partition, const NewVolume &volume,
               Report &report) {
  if (!canLabel(volume.kind, volume.label, report)) {
    return false;
  }
  const auto *name = partition.name.c_str();
  if (survey.system && (partition.name == survey.system->source)) {
    return report.fail(Problem::kRunningSystem, "%s is the running system volume", name);
  }
  if (partition.readOnly) {
    return report.fail("%s cannot be written", name);
  }

  if (volume.kind == Kind::kFat) {
    if (volume.user || !volume.password.empty()) {
      return report.fail("a FAT volume cannot be encrypted or be a user volume");
    }
    fat::EmptyVolume layout;
    return layOut(partition, volume, layout) ||
           report.fail("%s is %s in blocks of %u bytes, too %s for a FAT32 volume", name,
                       sizeText(partition.bytes()).c_str(), partition.blockSize,
                       (partition.blockCount > UINT32_MAX) ? "large" : "small");
  }

  // The volume's blocks are a whole number of the partition's, so a read never straddles one.
  if (!partition.blockSize || (desktopfs::kBlockSize % partition.blockSize)) {
    return report.fail("%s has blocks of %u bytes, and desktopfs needs ones that divide %u", name,
                       partition.blockSize, desktopfs::kBlockSize);
  }

  desktopfs::EmptyVolume layout;
  if (!layOut(partition, volume, layout)) {
    return report.fail("%s is %s, too small for a volume", name,
                       sizeText(partition.bytes()).c_str());
  }
  return true;
}

base::Async<bool> format(Services &services, const Partition &partition, const NewVolume &volume,
                         Formatted &into) {
  auto &report = services.report();
  const auto *name = partition.name.c_str();

  // The volume's key, under the password and a recovery key.
  fat::EmptyVolume fatLayout;
  desktopfs::EmptyVolume layout;
  desktopfs::Cipher cipher;
  lock::Secret volumeKey;
  std::string recovery;
  auto encrypted = !volume.password.empty();
  if (volume.kind == Kind::kFat) {
    if (!layOut(partition, volume, fatLayout)) {
      co_return report.fail("%s cannot hold a FAT32 volume", name);
    }
  } else if (encrypted) {
    std::vector<uint8_t> keys;
    if (!lock::makeKeyArea(volume.password, {}, desktopfs::kFirstKey, keys, volumeKey, recovery) ||
        !cipher.setKey(volumeKey.data()) || !layOut(partition, volume, layout, &cipher, keys)) {
      co_return report.fail("making the volume's keys failed; nothing was written");
    }
  } else if (!layOut(partition, volume, layout)) {
    co_return report.fail("%s is too small for a volume", name);
  }

  auto request = services.volumes().claimRequest();
  request.setName(name);
  auto claimed = co_await request.send();
  if (!claimed.ok()) {
    co_return report.fail("claiming %s failed (%ld)", name, static_cast<long>(claimed.status()));
  }

  {
    Blocks disk(services, claimed.handles.volume.take(), partition.blockSize);

    // Everything the partition held goes, which a device that discards is told, so an SSD does not
    // go on keeping it. One that cannot refuses, and the writes overwrite what the volume reads.
    if (co_await discard(disk, 0, partition.blockCount)) {
      report.done("discarded the partition");
    }
    auto written = (volume.kind == Kind::kFat) ? co_await writeVolume(disk, fatLayout, partition)
                                               : co_await writeVolume(disk, layout, partition.name);
    if (!written) {
      co_return report.fail("%s was not formatted, and holds nothing a system can mount", name);
    }
    report.done("wrote %llu blocks",
                static_cast<unsigned long long>((volume.kind == Kind::kFat) ? fatLayout.used()
                                                                            : layout.blocksUsed()));

    // Closing the claim returns the partition, and the VFS mounts what was written.
    disk.transport->stop();
    into.recovery = recovery;
  }

  auto mount = co_await mountedAgain(services, partition);
  if (!mount) {
    co_return report.fail("%s was formatted, but the VFS did not mount it", name);
  }
  if (mount->identifier != identity(volume)) {
    co_return report.fail("%s was formatted, but the VFS mounted it as %s, not %s", name,
                          mount->identifier.c_str(), identity(volume).c_str());
  }
  into.target = mount->target;
  if (!encrypted) {
    co_return true;
  }

  // Unlocked here, since this has the key; the volume is locked again whenever it is next attached.
  auto unlock = services.vfs().unlockRequest();
  unlock.setTarget(mount->target.c_str());
  unlock.setGeneration(desktopfs::kFirstKey);
  unlock.setKey(capnp::Data::Reader(volumeKey.data(), volumeKey.size()));
  auto answer = co_await unlock.send();
  if (!answer.ok()) {
    co_return report.fail("%s was formatted, but unlocking it failed (%ld)", name,
                          static_cast<long>(answer.status()));
  }
  co_return true;
}

base::Async<bool> relabel(Services &services, const Partition &partition, const std::string &label,
                          std::string &into) {
  auto &report = services.report();
  const auto *name = partition.name.c_str();
  if (!partition.mount || partition.mount->target.empty()) {
    co_return report.fail(partition.mount ? "%s is a system volume; its label cannot be changed"
                                          : "%s holds no volume this system mounts",
                          name);
  }
  const auto &mount = *partition.mount;
  if (!canLabel(isFat(mount) ? Kind::kFat : Kind::kDesktop, label, report)) {
    co_return false;
  }

  auto request = services.vfs().setLabelRequest();
  request.setTarget(mount.target.c_str());
  request.setLabel(label.c_str());
  auto answer = co_await request.send();
  if (answer.ok()) {
    into = answer.results().getLabel().cStr();
    co_return true;
  }
  const auto *target = mount.target.c_str();
  switch (answer.status()) {
  case SystemCallError::kAccessDenied:
    co_return report.fail(Problem::kDenied,
                          "this program may not change the label of %s; a boot partition's needs "
                          "vfs:boot",
                          target);
  case SystemCallError::kNotFound:
    co_return report.fail("nothing is mounted at %s under /Volumes", target);
  case SystemCallError::kNoMemory:
    co_return report.fail("%s has no room for a label", target);
  case SystemCallError::kNoCall:
    co_return report.fail("the label of %s cannot be changed: it is locked, or cannot be written",
                          target);
  default:
    co_return report.fail("changing the label of %s failed (%ld)", target,
                          static_cast<long>(answer.status()));
  }
}
} // namespace desktop::setup
