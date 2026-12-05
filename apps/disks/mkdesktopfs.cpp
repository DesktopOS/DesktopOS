/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   mkdesktopfs
 *   Desktop System Utilities
 **********************************************************/
#include "../../services/desktopfs/cipher.h"
#include "../../services/desktopfs/desktopfs.h"
#include "../../services/lock/slots.h"
#include "partitions.h"

#include <algorithm>
#include <base/async.h>
#include <base/executor.h>
#include <base/process.h>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <text/utf8.h>
#include <unistd.h>
#include <vector>

// Formats a partition as an empty desktopfs volume, as tools/mkdesktopfs.py does from another
// system: the layout is desktopfs::EmptyVolume's, which matches that tool's byte for byte. The
// partition is claimed from the partition layer while it is written, which withdraws whatever the
// VFS had mounted from it, and the VFS mounts the new volume once the claim is closed. See
// services/storage.md#formatting-a-partition.
//
// --encrypt encrypts it under a new key, which a password read from standard input and a recovery
// key it prints both unlock, and then unlocks it. See services/encryption-proposal.md.
namespace {

namespace desktopfs = desktop::filesystem::desktopfs;
namespace partitions = desktop::partitions;

using partitions::Partition;
using partitions::Services;

constexpr const char *kProgram = "mkdesktopfs";

// How much is written at once: a multiple of every block size a disk reports, and of the volume's.
constexpr size_t kChunk = 1024 * 1024;

// How much of the front of a partition is read to recognize what it holds: enough for every
// signature below, the furthest of which is Btrfs's, 64 bytes past 64 KiB.
constexpr size_t kFront = 72 * 1024;

// How long to wait for the VFS to mount the volume written, once the claim is closed.
constexpr unsigned kMountAttempts = 300;
constexpr long kMountPause = 100 * 1000 * 1000;

// GPT types of partitions that hold no file system of their own, or one another system boots from.
constexpr const char *kBiosBootType = "21686148-6449-6e6f-744e-656564454649";
constexpr const char *kMicrosoftReservedType = "e3c9e316-0b5c-4db8-817d-f92df00215ae";

// The MBR type of an EFI system partition.
constexpr uint8_t kEspMbrType = 0xef;

// What another system's volumes begin with, at their offsets from the start of the partition. A
// partition is refused without --force if it holds any of these, so formatting the wrong one, on
// a disk shared with another system, needs saying so. FAT is recognized separately, since its
// signature is in two parts.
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

struct Options {
  bool list = false;
  bool force = false;
  bool dryRun = false;
  bool encrypt = false;
  bool user = false;
  std::string label;
  std::string uuid;
  std::string partition;
};

bool matches(const std::vector<uint8_t> &front, size_t offset, std::string_view magic) {
  return (offset + magic.size() <= front.size()) &&
         !memcmp(front.data() + offset, magic.data(), magic.size());
}

// What the front of a partition says it holds, or empty if nothing this recognizes.
std::string recognize(const std::vector<uint8_t> &front) {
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

// Reads the front of a partition and says what it holds. Empty if it holds nothing recognized, or
// cannot be read, which the claim and the writes would then report.
desktop::base::Async<std::string> readFront(Services &services, const Partition &partition) {
  auto request = services.volumes().openRequest();
  request.setName(partition.name.c_str());
  auto opened = co_await request.send();
  if (!opened.ok() || !partition.blockSize) {
    co_return std::string();
  }

  partitions::Disk disk(services.executor(), opened.handles.volume.take(), partition.blockSize,
                        kProgram);
  auto size =
      std::min<uint64_t>(kFront, partition.bytes()) / partition.blockSize * partition.blockSize;
  std::string what;
  if (size) {
    auto buffer = co_await partitions::borrow(disk, kFront);
    if (buffer && co_await partitions::transfer(disk, false, 0, size, *buffer)) {
      what = recognize(std::vector<uint8_t>(buffer->bytes, buffer->bytes + size));
    }
  }
  disk.transport->stop();
  co_return what;
}

// What formatting the partition would destroy that is worth --force: a mounted volume, another
// system's file system, or a partition firmware or another system relies on.
std::vector<std::string> holdings(const partitions::Survey &survey, const Partition &partition,
                                  const std::string &front) {
  std::vector<std::string> held;
  if (partition.mount) {
    auto mounted = "holds a " + partition.mount->format + " volume \"" + partition.mount->label +
                   "\" at " + partition.mount->target;
    if (survey.user && (partition.mount == survey.user)) {
      mounted += ", which is /User";
    }
    held.push_back(mounted);
  } else if (!front.empty()) {
    held.push_back("holds " + front);
  }

  if ((partition.gpt && (partition.typeGuid == partitions::kEspType)) ||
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
    text += (index ? " and " : "") + parts[index];
  }
  return text;
}

int hexDigit(char character) {
  if ((character >= '0') && (character <= '9')) {
    return character - '0';
  }
  character = static_cast<char>(tolower(static_cast<unsigned char>(character)));
  return ((character >= 'a') && (character <= 'f')) ? character - 'a' + 10 : -1;
}

// A UUID in its canonical form, as a volume's identity shows it, with or without `desktopfs:`.
bool parseUuid(std::string_view text, uint8_t into[desktopfs::kUuidSize]) {
  if (text.starts_with("desktopfs:")) {
    text.remove_prefix(strlen("desktopfs:"));
  }
  if (text.size() != 36) {
    return false;
  }

  size_t at = 0;
  for (size_t index = 0; index < desktopfs::kUuidSize; ++index) {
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
    into[index] = static_cast<uint8_t>((high << 4) | low);
  }
  return true;
}

// A random UUID, version 4 in RFC 9562's terms, as tools/mkdesktopfs.py --uuid random makes.
bool randomUuid(uint8_t into[desktopfs::kUuidSize]) {
  if (getentropy(into, desktopfs::kUuidSize)) {
    return false;
  }
  into[6] = static_cast<uint8_t>((into[6] & 0x0f) | 0x40);
  into[8] = static_cast<uint8_t>((into[8] & 0x3f) | 0x80);
  return true;
}

std::string identity(const uint8_t uuid[desktopfs::kUuidSize]) {
  char text[64];
  snprintf(text, sizeof(text),
           "desktopfs:%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
           uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5], uuid[6], uuid[7], uuid[8], uuid[9],
           uuid[10], uuid[11], uuid[12], uuid[13], uuid[14], uuid[15]);
  return text;
}

desktop::base::Async<bool> listPartitions(Services &services, const partitions::Survey &survey) {
  // What an unmounted partition holds, which only reading it says.
  std::map<std::string, std::string> fronts;
  for (const auto &partition : survey.partitions) {
    if (!partition.mount) {
      fronts[partition.name] = co_await readFront(services, partition);
    }
  }

  partitions::printPartitions(survey, [&](const Partition &partition) {
    auto found = fronts.find(partition.name);
    return ((found != fronts.end()) && !found->second.empty()) ? " [" + found->second + "]"
                                                               : std::string();
  });
  co_return true;
}

desktop::base::Async<bool> flush(partitions::Disk &disk, const char *name) {
  auto flushed = co_await disk.block->flushRequest().send();
  if (!flushed.ok()) {
    fprintf(stderr, "%s: flushing %s failed (%ld).\n", kProgram, name,
            static_cast<long>(flushed.status()));
    co_return false;
  }
  co_return true;
}

// Writes the volume's blocks but its two superblocks, then the superblocks, each followed by a
// flush, so a superblock naming the new volume is on the device only once everything it describes
// is. Until then the superblocks are as they were, or discarded, and a mount accepts nothing, or,
// over a desktopfs volume of the same size, this empty one under that one's label and identity.
// Pointer checks refuse a checkpoint whose blocks were not all written.
desktop::base::Async<bool> writeVolume(partitions::Disk &disk, const desktopfs::EmptyVolume &volume,
                                       const char *name) {
  auto buffer = co_await partitions::borrow(disk, kChunk);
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
      if (!co_await partitions::transfer(disk, true, first * desktopfs::kBlockSize,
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
    if (!co_await partitions::transfer(disk, true, block * desktopfs::kBlockSize,
                                       desktopfs::kBlockSize, *buffer)) {
      co_return false;
    }
  }
  co_return co_await flush(disk, name);
}

desktop::base::Task run(desktop::base::Executor &executor, const Options &options, int &result) {
  result = 1;
  Services services(executor, kProgram);
  partitions::Survey survey;
  if (!co_await services.connect() || !co_await partitions::survey(services, survey)) {
    executor.stop();
    co_return;
  }

  if (options.list) {
    result = co_await listPartitions(services, survey) ? 0 : 1;
    executor.stop();
    co_return;
  }

  const auto *partition = partitions::find(survey, options.partition);
  if (!partition) {
    fprintf(stderr, "%s: no partition is %s; --list shows them.\n", kProgram,
            options.partition.c_str());
    executor.stop();
    co_return;
  }
  const auto &name = partition->name;

  if (survey.system && (name == survey.system->source)) {
    fprintf(stderr, "%s: %s is the running system volume.\n", kProgram, name.c_str());
    executor.stop();
    co_return;
  }

  // The volume's blocks are a whole number of the partition's, so a read never straddles one.
  if (!partition->blockSize || (desktopfs::kBlockSize % partition->blockSize)) {
    fprintf(stderr, "%s: %s has blocks of %u bytes, and desktopfs needs ones that divide %u.\n",
            kProgram, name.c_str(), partition->blockSize, desktopfs::kBlockSize);
    executor.stop();
    co_return;
  }

  uint8_t uuid[desktopfs::kUuidSize];
  if (options.uuid.empty() ? !randomUuid(uuid) : !parseUuid(options.uuid, uuid)) {
    fprintf(stderr, "%s: %s is not a UUID.\n", kProgram, options.uuid.c_str());
    executor.stop();
    co_return;
  }

  desktopfs::EmptyVolume volume;
  auto blocks = partition->bytes() / desktopfs::kBlockSize;
  uint16_t flags = options.user ? desktopfs::kVolumeUser : 0;
  if (!volume.layout(blocks, options.label, uuid, static_cast<uint64_t>(time(nullptr)), nullptr, {},
                     flags)) {
    fprintf(stderr, "%s: %s is %s, which is too small for a volume.\n", kProgram, name.c_str(),
            partitions::sizeText(partition->bytes()).c_str());
    executor.stop();
    co_return;
  }

  auto front = partition->mount ? std::string() : co_await readFront(services, *partition);
  auto held = holdings(survey, *partition, front);
  if (!held.empty() && !options.force) {
    fprintf(stderr, "%s: %s %s. --force formats it anyway.\n", kProgram, name.c_str(),
            joined(held).c_str());
    executor.stop();
    co_return;
  }

  printf("Formatting %s, %s on %s (%s)%s%s:\n", name.c_str(),
         partitions::sizeText(partition->bytes()).c_str(), partition->disk.c_str(),
         partitions::mediumName(partition->medium), partition->gpt ? ", GPT partition " : "",
         partition->gpt ? partition->uniqueGuid.c_str() : "");
  printf("  desktopfs, labeled \"%s\", identity %s%s%s\n", options.label.c_str(),
         identity(uuid).c_str(), options.encrypt ? ", encrypted" : "",
         options.user ? ", a user volume" : "");
  if (!held.empty()) {
    printf("  replacing what it holds: it %s\n", joined(held).c_str());
  }
  fflush(stdout);

  if (options.dryRun) {
    printf("Nothing was written (--dry-run).\n");
    result = 0;
    executor.stop();
    co_return;
  }

  // The volume's key, under a password and a recovery key, and the volume laid out again under it.
  desktopfs::Cipher cipher;
  desktop::lock::Secret volumeKey;
  std::string recovery;
  if (options.encrypt) {
    std::string password;
    std::string again;
    auto given = desktop::lock::readSecret("Password: ", password) && !password.empty();
    if (given && isatty(STDIN_FILENO) &&
        (!desktop::lock::readSecret("The same password again: ", again) || (again != password))) {
      fprintf(stderr, "%s: the two passwords differ; nothing was written.\n", kProgram);
      executor.stop();
      co_return;
    }
    if (!given) {
      fprintf(stderr,
              "%s: a volume is encrypted under a password, and none was given; nothing "
              "was written.\n",
              kProgram);
      executor.stop();
      co_return;
    }

    std::vector<uint8_t> keys;
    auto made =
        desktop::lock::makeKeyArea(password, {}, desktopfs::kFirstKey, keys, volumeKey, recovery) &&
        cipher.setKey(volumeKey.data()) &&
        volume.layout(blocks, options.label, uuid, static_cast<uint64_t>(time(nullptr)), &cipher,
                      keys, flags);
    std::fill(password.begin(), password.end(), '\0');
    std::fill(again.begin(), again.end(), '\0');
    if (!made) {
      fprintf(stderr, "%s: making the volume's keys failed; nothing was written.\n", kProgram);
      executor.stop();
      co_return;
    }
  }

  auto request = services.volumes().claimRequest();
  request.setName(name.c_str());
  auto claimed = co_await request.send();
  if (!claimed.ok()) {
    fprintf(stderr, "%s: claiming %s failed (%ld).\n", kProgram, name.c_str(),
            static_cast<long>(claimed.status()));
    executor.stop();
    co_return;
  }

  {
    partitions::Disk disk(executor, claimed.handles.volume.take(), partition->blockSize, kProgram);

    // Everything the partition held goes, which a device that discards is told, so an SSD does not
    // go on keeping it. One that cannot refuses, and the writes overwrite what the volume reads.
    if (co_await partitions::discard(disk, 0, partition->blockCount)) {
      printf("  discarded the partition.\n");
    }

    if (!co_await writeVolume(disk, volume, name.c_str())) {
      fprintf(stderr, "%s: %s was not formatted, and holds nothing a system can mount.\n", kProgram,
              name.c_str());
      executor.stop();
      co_return;
    }
    printf("  wrote %llu blocks.\n", static_cast<unsigned long long>(volume.blocksUsed()));
    fflush(stdout);

    // Closing the claim returns the partition, and the VFS mounts what was written.
    disk.transport->stop();
  }

  auto mount = co_await partitions::mountedAgain(services, *partition, kMountAttempts, kMountPause);
  if (!mount) {
    fprintf(stderr, "%s: %s was formatted, but the VFS did not mount it.\n", kProgram,
            name.c_str());
  } else if (mount->identifier != identity(uuid)) {
    fprintf(stderr, "%s: %s was formatted, but the VFS mounted it as %s, not %s.\n", kProgram,
            name.c_str(), mount->identifier.c_str(), identity(uuid).c_str());
  } else {
    result = 0;
    if (options.encrypt) {
      // Unlocked here, since this has the key; the volume is locked again whenever it is next
      // attached.
      auto unlock = services.vfs().unlockRequest();
      unlock.setTarget(mount->target.c_str());
      unlock.setGeneration(desktopfs::kFirstKey);
      unlock.setKey(capnp::Data::Reader(volumeKey.data(), volumeKey.size()));
      auto answer = co_await unlock.send();
      if (!answer.ok()) {
        fprintf(stderr, "%s: %s was formatted, but unlocking it failed (%ld).\n", kProgram,
                name.c_str(), static_cast<long>(answer.status()));
        result = 1;
      }
      printf("Its recovery key, which unlocks it if the password is lost, is\n  %s\n",
             recovery.c_str());
    }
    if (!result) {
      printf("Formatted, and mounted at %s.\n", mount->target.c_str());
    }
  }
  executor.stop();
}

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out,
          "usage: mkdesktopfs --list\n"
          "       mkdesktopfs [--label LABEL] [--uuid UUID] [--user] [--encrypt] [--force]\n"
          "                   [--dry-run] PARTITION\n"
          "Formats a partition as an empty desktopfs volume, which is then mounted under\n"
          "/Volumes. PARTITION is a name --list shows, such as volume/2, a GPT partition's\n"
          "unique GUID, or the mount point of the volume it holds.\n"
          "  --list         show every partition and what it holds, and write nothing\n"
          "  --label LABEL  the volume's label, which names its mount point: at most %zu\n"
          "                 bytes of UTF-8 (default: none, which is mounted as Untitled)\n"
          "  --uuid UUID    the volume's identity, which user= names (default: a new one)\n"
          "  --user         mark it as a user volume, which /User may link to without user=\n"
          "                 naming it\n"
          "  --encrypt      encrypt it under a password read from standard input, and print\n"
          "                 a recovery key that also unlocks it\n"
          "  --force        format a partition that holds a volume or another system's\n"
          "                 file system, or is an EFI system partition\n"
          "  --dry-run      say what would be formatted, and write nothing\n",
          desktopfs::kLabelSize);
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  Options options;
  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];
    if (argument == "--list") {
      options.list = true;
    } else if (argument == "--force") {
      options.force = true;
    } else if (argument == "--dry-run") {
      options.dryRun = true;
    } else if (argument == "--encrypt") {
      options.encrypt = true;
    } else if (argument == "--user") {
      options.user = true;
    } else if ((argument == "--label") && (index + 1 < argc)) {
      options.label = argv[++index];
    } else if ((argument == "--uuid") && (index + 1 < argc)) {
      options.uuid = argv[++index];
    } else if ((argument == "-h") || (argument == "--help")) {
      return usage(0);
    } else if (!argument.starts_with("-") && options.partition.empty()) {
      options.partition = argument;
    } else {
      fprintf(stderr, "%s: %s is not an option.\n", kProgram, argv[index]);
      return usage(1);
    }
  }

  if (options.list == !options.partition.empty()) {
    fprintf(stderr, "%s: name one partition to format, or --list them.\n", kProgram);
    return usage(1);
  }
  if ((options.label.size() > desktopfs::kLabelSize) || !desktop::text::valid(options.label)) {
    fprintf(stderr, "%s: a label is at most %zu bytes of UTF-8.\n", kProgram,
            desktopfs::kLabelSize);
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "%s: could not create an executor.\n", kProgram);
    return 1;
  }

  int result = 1;
  executor.spawn(run(executor, options, result));
  executor.run();
  return result;
}
