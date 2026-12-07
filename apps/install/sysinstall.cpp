/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   sysinstall
 *   Desktop System Utilities
 **********************************************************/
#include "../disks/partitions.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/power.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/system/system.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <curl/curl.h>
#include <desktop/boot_archive.h>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <openssl/evp.h>
#include <optional>
#include <string>
#include <string_view>
#include <sys/utsname.h>
#include <unistd.h>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <volume.capnp.h>
#include <volume.rpc.h>

// Copies a build onto a disk it can boot from: the system volume into a system slot, and the
// loader, kernel, boot archive and command line into \EFI\DesktopOS\ on the same disk's EFI system
// partition, or the one --esp names; see chooseEsp for a disk with several. The build is the
// running one, whose boot files a network boot's boot partition holds, or one fetched from the
// manifest --from names, which tools/publish.py serves; see kernel/boot.md#installing-to-a-disk.
//
// A system slot is a GPT partition named "Desktop System". With two, the slot written is the one
// the build kept to fall back to does not occupy, and the EFI system partition is changed last,
// once the file system has verified the written slot's seal, so a failed install leaves the
// installed build bootable. The new build counts its boots until --confirm says it reached the
// desktop, and the loader starts the kept one instead if it never does.
//
// --reboot restarts the machine through the Power service once an install has written everything
// and flushed the volumes; see services/power.md.
//
// The EFI system partition is read only to every program without vfs:boot, which this declares, so
// it is also how the command line beside the loader changes (--set-command-line), and where the
// source --update fetches from is kept: beside the build, in Source.txt, which nothing a person's
// programs can write. See services/files.md#boot-partitions.
namespace {

namespace fs = std::filesystem;

using desktop::partitions::borrow;
using desktop::partitions::Buffer;
using desktop::partitions::Disk;
using desktop::partitions::isFat;
using desktop::partitions::kEspType;
using desktop::partitions::lower;
using desktop::partitions::Mount;
using desktop::partitions::Partition;
using desktop::partitions::sameText;
using desktop::partitions::Services;
using desktop::partitions::sizeText;
using desktop::partitions::Survey;
using desktop::partitions::transfer;

constexpr const char *kProgram = "sysinstall";

constexpr const char *kSlotName = "Desktop System";
constexpr const char *kSealPath = "/Desktop/System/System.seal";

// Where the loader's files are, relative to an EFI system partition's root: the firmware's
// fallback path, which the build's own disks and a network boot's boot partition use, and the
// directory an install uses beside another system.
constexpr const char *kRemovableDirectory = "EFI/BOOT";
constexpr const char *kInstallDirectory = "EFI/DesktopOS";

// The files copied from the boot partition, and the role a manifest names each by. The command line
// is written, not copied, and so is the source a fetched build came from, which --update fetches
// from again.
constexpr const char *kBootFiles[] = {"BOOTX64.EFI", "Kernel", "Boot.img"};
constexpr const char *kBootRoles[] = {"loader", "kernel", "archive"};
constexpr size_t kArchive = 2;
constexpr const char *kCommandLineFile = "CommandLine.txt";
constexpr const char *kSourceFile = "Source.txt";

// The longest command line the loader passes on whole: it reads the file into 512 bytes, the last
// a NUL. See library/commandline.md#kernel-interface.
constexpr size_t kCommandLineLimit = 511;

// The boot counter an install leaves beside the build, which the loader lowers on every boot and
// --confirm removes once the desktop is up; and the directory beside it that keeps the build it
// replaced, which the loader starts instead when the count runs out. See
// kernel/boot.md#falling-back.
constexpr const char *kTriesFile = "Tries";
constexpr const char *kTries = "3\n";
constexpr const char *kPreviousSuffix = ".previous";

// A fetched build: the manifest at the source, and the role of the system volume's RAM disk file in
// it. tools/netboot.py writes the manifest; kernel/boot.md#installing-over-the-network describes
// it.
constexpr const char *kManifest = "Install.txt";
constexpr const char *kSystemRole = "system";

// The RAM disk file's trailer, as tools/mkramdisk.py writes it: this, then the image's full size.
constexpr char kRamDiskMagic[8] = {'D', 'T', 'O', 'P', 'R', 'A', 'M', 'D'};
constexpr size_t kRamDiskTrailer = 16;

// The superblock fields an install reads, at their offsets in block 0 of a desktopfs volume. See
// services/desktopfs/desktopfs.h and SUPERBLOCK in tools/desktopfs.py.
constexpr char kDesktopFsMagic[8] = {'D', 'T', 'O', 'P', 'F', 'S', '\0', '\0'};
constexpr size_t kSuperBlockSize = 12;
constexpr size_t kSuperBlockCount = 16;
constexpr size_t kSuperDigest = 144;
constexpr size_t kDigestSize = 32;

// How much of the system volume is moved at once. A multiple of every block size a disk reports.
constexpr size_t kChunk = 1024 * 1024;

// How long to wait for the VFS to mount the slot just written, once the claim on it is closed.
constexpr unsigned kMountAttempts = 300;
constexpr long kMountPause = 100 * 1000 * 1000;

struct Options {
  bool list = false;
  bool dryRun = false;
  bool removable = false;
  bool force = false;
  bool update = false;
  bool reinstall = false;
  bool reboot = false;
  bool confirm = false;
  std::string slot;
  std::string esp;
  std::string from;
  std::optional<std::string> commandLine;
  std::optional<std::string> setCommandLine;

  // The volume --set-user-volume marks, or --clear-user-volume unmarks, and which.
  std::optional<std::string> markVolume;
  bool marking = false;
};

// Everything an install decides before it writes anything, so --dry-run and --list can print it.
struct Plan : Survey {
  std::string runningSeal;

  // The seal and size of the system volume being installed: the running one's, or the fetched
  // one's.
  std::string seal;
  uint64_t systemBytes = 0;
  bool fetched = false;

  // The directory holding this build's boot files, such as /Volumes/BOOT/EFI/BOOT.
  std::string bootFiles;

  const Partition *slot = nullptr;
  const Partition *esp = nullptr;
  std::string installedSeal;

  // Whether the installed build is still counting its boots, and the seal of the previous build
  // kept beside it. A build still counting never reached the desktop, so an install replacing it
  // keeps the previous build instead of it.
  bool installedCounting = false;
  std::string previousSeal;

  // Whether the slot chosen holds the only copy of the installed build's system volume.
  bool lastCopy = false;
};

bool readWhole(const std::string &path, std::vector<uint8_t> &into) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return false;
  }
  into.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return !file.bad();
}

// A one-line file, such as CommandLine.txt, without the white space it ends with. False if it
// cannot be read.
bool readText(const std::string &path, std::string &into) {
  std::vector<uint8_t> contents;
  if (!readWhole(path, contents)) {
    return false;
  }
  into.assign(contents.begin(), contents.end());
  while (!into.empty() && isspace(static_cast<unsigned char>(into.back()))) {
    into.pop_back();
  }
  return true;
}

// The seal a boot archive names for its system volume, or empty if it is not one.
std::string archiveSeal(const std::vector<uint8_t> &contents) {
  desktop::BootArchive archive(contents.data(), contents.size());
  desktop::BootArchive::File seal;
  if (!archive || !archive.find(kSealPath, seal)) {
    return {};
  }

  std::string text(static_cast<const char *>(seal.data), seal.size);
  while (!text.empty() && isspace(static_cast<unsigned char>(text.back()))) {
    text.pop_back();
  }
  return lower(text);
}

std::string archiveSeal(const std::string &path) {
  std::vector<uint8_t> contents;
  return readWhole(path, contents) ? archiveSeal(contents) : std::string();
}

std::string hex(const uint8_t *bytes, size_t size) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string text;
  for (size_t index = 0; index < size; ++index) {
    text += kDigits[bytes[index] >> 4];
    text += kDigits[bytes[index] & 0xf];
  }
  return text;
}

std::string sha256(const std::vector<uint8_t> &contents) {
  uint8_t digest[EVP_MAX_MD_SIZE];
  unsigned size = 0;
  if (!EVP_Digest(contents.data(), contents.size(), digest, &size, EVP_sha256(), nullptr)) {
    return {};
  }
  return hex(digest, size);
}

template <typename Integer> Integer readLittle(const std::vector<uint8_t> &bytes, size_t at) {
  Integer value = 0;
  for (size_t index = 0; index < sizeof(Integer); ++index) {
    value |= static_cast<Integer>(bytes[at + index]) << (8 * index);
  }
  return value;
}

std::string shortSeal(const std::string &seal) { return seal.substr(0, 12); }

// The text of a GUID as a GPT entry stores it, as the partition layer writes one.
std::string guidText(const uint8_t *guid) {
  static constexpr unsigned kOrder[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string text;
  for (unsigned at = 0; at < 16; ++at) {
    if (at == 4 || at == 6 || at == 8 || at == 10) {
      text += '-';
    }
    text += kDigits[guid[kOrder[at]] >> 4];
    text += kDigits[guid[kOrder[at]] & 0xf];
  }
  return text;
}

// One file a manifest names.
struct Listed {
  uint64_t size = 0;
  std::string digest;
  std::string path;
};

// A build fetched from a source: what its manifest says, and what was fetched.
struct Fetched {
  std::string seal;
  // The release the build is, if its manifest says.
  std::string version;
  Listed boot[std::size(kBootFiles)];
  Listed system;

  std::vector<std::vector<uint8_t>> files{std::size(kBootFiles)};

  // The system volume's RAM disk file without its trailer, which is a disk image with its trailing
  // zeros removed, and where in that image the system volume is.
  std::vector<uint8_t> image;
  uint64_t volumeOffset = 0;
  uint64_t volumeBytes = 0;

  // What the image holds at a byte offset, the removed zeros included.
  uint8_t at(uint64_t offset) const { return offset < image.size() ? image[offset] : 0; }
};

bool isUrl(const std::string &source) { return source.find("://") != std::string::npos; }

// A file a manifest names, relative to the directory the manifest is in.
std::string locate(const std::string &source, const std::string &path) {
  return source + (source.ends_with("/") ? "" : "/") + path;
}

struct Progress {
  const char *name;
  unsigned reported = 0;
};

int reportProgress(void *context, curl_off_t total, curl_off_t now, curl_off_t, curl_off_t) {
  auto &progress = *static_cast<Progress *>(context);
  if (total > 0) {
    auto percent = static_cast<unsigned>(now * 100 / total);
    if (percent >= progress.reported + 10) {
      progress.reported = percent - percent % 10;
      printf("  %s: fetched %u%%\n", progress.name, progress.reported);
      fflush(stdout);
    }
  }
  return 0;
}

size_t collect(char *data, size_t size, size_t count, void *context) {
  auto &into = *static_cast<std::vector<uint8_t> *>(context);
  into.insert(into.end(), data, data + size * count);
  return size * count;
}

// Reads a whole file from a URL or a path. `expected`, when not zero, is the size the manifest
// gives, which only reserves room: what was fetched is checked against the manifest afterwards.
// Progress is reported for files large enough to take a while.
bool fetch(const std::string &location, uint64_t expected, std::vector<uint8_t> &into) {
  into.clear();
  if (!isUrl(location)) {
    if (!readWhole(location, into)) {
      fprintf(stderr, "sysinstall: reading %s failed: %s.\n", location.c_str(), strerror(errno));
      return false;
    }
    return true;
  }

  auto *curl = curl_easy_init();
  if (!curl) {
    fprintf(stderr, "sysinstall: could not start libcurl.\n");
    return false;
  }
  into.reserve(expected);

  auto leaf = location.substr(location.find_last_of('/') + 1);
  Progress progress{leaf.c_str()};
  char problem[CURL_ERROR_SIZE] = {};
  curl_easy_setopt(curl, CURLOPT_URL, location.c_str());
  curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, problem);
  curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
  // Gives up on a transfer that stalls, rather than on one that is merely long.
  curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
  curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, collect);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &into);
  if (expected >= kChunk * 4) {
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, reportProgress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &progress);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
  }

  auto result = curl_easy_perform(curl);
  curl_easy_cleanup(curl);
  if (result != CURLE_OK) {
    fprintf(stderr, "sysinstall: fetching %s failed: %s.\n", location.c_str(),
            problem[0] ? problem : curl_easy_strerror(result));
    return false;
  }
  return true;
}

// Reads the manifest at a source: the seal, the version if it names one, and every file by role.
bool readManifest(const std::string &source, Fetched &build) {
  std::vector<uint8_t> contents;
  auto location = locate(source, kManifest);
  if (!fetch(location, 0, contents)) {
    return false;
  }

  bool found[std::size(kBootFiles)] = {};
  bool foundSystem = false;
  std::string text(contents.begin(), contents.end());
  size_t at = 0;
  while (at < text.size()) {
    auto end = text.find('\n', at);
    if (end == std::string::npos) {
      end = text.size();
    }
    std::string line = text.substr(at, end - at);
    at = end + 1;

    char role[16];
    char digest[65];
    char path[256];
    unsigned long long size = 0;
    if (line.empty() || line.starts_with("#")) {
      continue;
    }
    if (sscanf(line.c_str(), "seal %64s", digest) == 1) {
      build.seal = lower(digest);
      continue;
    }
    // Any other line of two words says something about the build. One this build does not know is
    // a later build's to read, so a manifest can say more without an installed system refusing it.
    char key[16];
    char value[65];
    char more[2];
    if (sscanf(line.c_str(), "%15s %64s %1s", key, value, more) == 2) {
      if (!strcmp(key, "version")) {
        build.version = value;
      }
      continue;
    }

    // Paths are relative to the manifest, so a manifest cannot reach outside its source.
    if ((sscanf(line.c_str(), "%15s %llu %64s %255s", role, &size, digest, path) != 4) ||
        (path[0] == '/') || strstr(path, "..") || strstr(path, "://")) {
      fprintf(stderr, "sysinstall: %s has a line it does not understand: \"%s\"\n",
              location.c_str(), line.c_str());
      return false;
    }

    Listed listed{size, lower(digest), path};
    if (!strcmp(role, kSystemRole)) {
      build.system = listed;
      foundSystem = true;
    }
    for (size_t index = 0; index < std::size(kBootFiles); ++index) {
      if (!strcmp(role, kBootRoles[index])) {
        build.boot[index] = listed;
        found[index] = true;
      }
    }
  }

  auto complete = foundSystem && (build.seal.size() == kDigestSize * 2);
  for (auto has : found) {
    complete = complete && has;
  }
  if (!complete) {
    fprintf(stderr,
            "sysinstall: %s does not name a seal, a system volume and the three boot files.\n",
            location.c_str());
  }
  return complete;
}

// Fetches one file a manifest names, and checks it is what the manifest says.
bool fetchListed(const std::string &source, const Listed &listed, std::vector<uint8_t> &into) {
  auto location = locate(source, listed.path);
  if (!fetch(location, listed.size, into)) {
    return false;
  }
  if (into.size() != listed.size) {
    fprintf(
        stderr,
        "sysinstall: %s is %zu bytes, and the manifest says %llu. If the build changed while it "
        "was being fetched, try again.\n",
        location.c_str(), into.size(), static_cast<unsigned long long>(listed.size));
    return false;
  }
  if (sha256(into) != listed.digest) {
    fprintf(stderr,
            "sysinstall: %s is not the file the manifest names: its SHA-256 differs. If the build "
            "changed while it was being fetched, try again.\n",
            location.c_str());
    return false;
  }
  return true;
}

// Finds the system volume in the fetched RAM disk file: a disk image whose first MBR partition is a
// desktopfs volume claiming the manifest's seal. The claim is checked here, and the file system
// verifies it against the volume's contents once the volume is written; see verifySlot.
bool readImage(Fetched &build) {
  auto &image = build.image;
  if ((image.size() < kRamDiskTrailer) ||
      memcmp(image.data() + image.size() - kRamDiskTrailer, kRamDiskMagic, sizeof(kRamDiskMagic))) {
    fprintf(stderr, "sysinstall: the system volume's file is not a RAM disk file.\n");
    return false;
  }
  auto imageBytes = readLittle<uint64_t>(image, image.size() - 8);
  image.resize(image.size() - kRamDiskTrailer);

  if ((image.size() < 512) || (image.size() > imageBytes) || (image[510] != 0x55) ||
      (image[511] != 0xaa) || !image[446 + 4]) {
    fprintf(stderr, "sysinstall: the system volume's image has no master boot record.\n");
    return false;
  }
  build.volumeOffset = uint64_t{readLittle<uint32_t>(image, 446 + 8)} * 512;
  auto partitionBytes = uint64_t{readLittle<uint32_t>(image, 446 + 12)} * 512;

  std::vector<uint8_t> superblock(kSuperDigest + kDigestSize);
  for (size_t index = 0; index < superblock.size(); ++index) {
    superblock[index] = build.at(build.volumeOffset + index);
  }
  auto blockSize = readLittle<uint32_t>(superblock, kSuperBlockSize);
  build.volumeBytes = readLittle<uint64_t>(superblock, kSuperBlockCount) * blockSize;
  if (memcmp(superblock.data(), kDesktopFsMagic, sizeof(kDesktopFsMagic)) || !blockSize ||
      (blockSize % 512) || (build.volumeOffset + partitionBytes > imageBytes) ||
      !build.volumeBytes || (build.volumeBytes > partitionBytes)) {
    fprintf(stderr, "sysinstall: the system volume's image does not hold a desktopfs volume.\n");
    return false;
  }

  auto claimed = hex(superblock.data() + kSuperDigest, kDigestSize);
  if (claimed != build.seal) {
    fprintf(stderr, "sysinstall: the system volume is sealed %s, and the manifest says %s.\n",
            claimed.c_str(), build.seal.c_str());
    return false;
  }
  return true;
}

// Fetches and checks everything an install writes.
bool fetchBuild(const std::string &source, Fetched &build) {
  for (size_t index = 0; index < std::size(kBootFiles); ++index) {
    if (!fetchListed(source, build.boot[index], build.files[index])) {
      return false;
    }
  }
  if (archiveSeal(build.files[kArchive]) != build.seal) {
    fprintf(stderr, "sysinstall: the boot archive does not name the manifest's seal.\n");
    return false;
  }
  return fetchListed(source, build.system, build.image) && readImage(build);
}

// What the machine has, and which of it is the running build.
desktop::base::Async<bool> survey(Services &services, Plan &plan) {
  if (!co_await desktop::partitions::survey(services, plan)) {
    co_return false;
  }
  if (!plan.system || plan.system->seal.empty()) {
    fprintf(stderr, "sysinstall: /Desktop is not a sealed system volume, so there is nothing to "
                    "install.\n");
    co_return false;
  }
  plan.runningSeal = plan.system->seal;
  plan.seal = plan.runningSeal;

  auto space = services.vfs().spaceRequest();
  space.setTarget("/Desktop");
  auto room = co_await space.send();
  if (!room.ok()) {
    fprintf(stderr, "sysinstall: sizing the system volume failed (%ld).\n",
            static_cast<long>(room.status()));
    co_return false;
  }
  plan.systemBytes = room.results().getTotalBlocks() * room.results().getBlockSize();

  // This build's boot files: a FAT volume whose boot archive names the running system volume.
  for (const auto &mount : plan.mounts) {
    if (!isFat(mount)) {
      continue;
    }
    auto directory = mount.target + "/" + kRemovableDirectory;
    if (archiveSeal(directory + "/Boot.img") == plan.runningSeal) {
      plan.bootFiles = directory;
      break;
    }
  }
  co_return true;
}

bool isSlot(const Partition &partition, const Options &options) {
  if (!options.slot.empty()) {
    return sameText(partition.uniqueGuid, options.slot);
  }
  return partition.gpt && (partition.label == kSlotName);
}

// The unique GUID of the partition the loader that started this boot came from, or empty if it did
// not come from one, as a network boot's does not. `into`, if given, receives what the loader said.
std::string loaderPartition(desktop::SystemBootSource *into = nullptr) {
  desktop::SystemBootSource source{};
  if ((desktop::base::systemBootSource(&source) != desktop::SystemCallError::kSuccess) ||
      std::all_of(std::begin(source.partition), std::end(source.partition),
                  [](uint8_t byte) { return byte == 0; })) {
    return {};
  }
  if (into) {
    *into = source;
  }
  return guidText(source.partition);
}

// Chooses the EFI system partition the boot files go into: the one --esp names, on any disk, since
// the boot archive finds its system volume by seal wherever it is; or else the one on `disk`, the
// slots'. Of several there, the one this boot's loader came from, or else the only one already
// holding an installed build, so an installed system updates without --esp; otherwise it asks for
// --esp.
bool chooseEsp(Plan &plan, const Options &options, const std::string &disk) {
  if (!options.esp.empty()) {
    plan.esp = desktop::partitions::find(plan, options.esp);
    if (!plan.esp) {
      fprintf(stderr, "sysinstall: no partition is named %s.\n", options.esp.c_str());
      return false;
    }
    if (!plan.esp->gpt || (plan.esp->typeGuid != kEspType)) {
      fprintf(stderr, "sysinstall: %s is not an EFI system partition.\n", options.esp.c_str());
      plan.esp = nullptr;
      return false;
    }
    return true;
  }

  std::vector<const Partition *> esps;
  for (const auto &partition : plan.partitions) {
    if ((partition.disk == disk) && partition.gpt && (partition.typeGuid == kEspType)) {
      esps.push_back(&partition);
    }
  }
  if (esps.empty()) {
    fprintf(stderr, "sysinstall: %s has no EFI system partition; name one with --esp.\n",
            disk.c_str());
    return false;
  }
  if (esps.size() == 1) {
    plan.esp = esps.front();
    return true;
  }

  auto loader = loaderPartition();
  std::vector<const Partition *> holding;
  for (const auto *esp : esps) {
    if (!loader.empty() && sameText(esp->uniqueGuid, loader)) {
      plan.esp = esp;
      return true;
    }
    std::error_code error;
    if (esp->mount &&
        fs::exists(esp->mount->target + "/" + kInstallDirectory + "/" + kBootFiles[kArchive],
                   error)) {
      holding.push_back(esp);
    }
  }
  if (holding.size() == 1) {
    plan.esp = holding.front();
    return true;
  }

  fprintf(stderr,
          "sysinstall: %s has %zu EFI system partitions, and %s; choose one with --esp, by its "
          "unique GUID or where it is mounted:\n",
          disk.c_str(), esps.size(),
          holding.empty() ? "none holds an installed build" : "more than one holds a build");
  for (const auto *esp : esps) {
    fprintf(stderr, "  %s  %s  %s\n", esp->uniqueGuid.c_str(), sizeText(esp->bytes()).c_str(),
            esp->mount ? esp->mount->target.c_str() : "not mounted");
  }
  return false;
}

// Chooses the slot and the EFI system partition, or says why it cannot.
bool choose(Plan &plan, const Options &options) {
  std::vector<const Partition *> slots;
  for (const auto &partition : plan.partitions) {
    if (isSlot(partition, options)) {
      slots.push_back(&partition);
    }
  }

  if (slots.empty()) {
    if (options.slot.empty()) {
      fprintf(stderr,
              "sysinstall: no GPT partition is named \"%s\". Create one or two from "
              "Linux, larger than this build's %s to leave room for later ones, for example:\n"
              "  sudo sgdisk -n 0:0:+256M -c 0:\"%s\" /dev/nvme0n1\n"
              "or name a partition with --slot PARTUUID.\n",
              kSlotName, sizeText(plan.systemBytes).c_str(), kSlotName);
    } else {
      fprintf(stderr, "sysinstall: no partition has the unique GUID %s.\n", options.slot.c_str());
    }
    return false;
  }

  for (const auto *slot : slots) {
    if (slot->disk != slots.front()->disk) {
      fprintf(stderr, "sysinstall: slots are on more than one disk; choose one with --slot.\n");
      return false;
    }
  }

  if (!chooseEsp(plan, options, slots.front()->disk)) {
    return false;
  }
  if (!plan.esp->mount || !isFat(*plan.esp->mount) || plan.esp->mount->readOnly) {
    fprintf(stderr,
            "sysinstall: the EFI system partition %s is not mounted as a writable FAT "
            "volume.\n",
            plan.esp->name.c_str());
    return false;
  }

  auto installed = plan.esp->mount->target + "/" + kInstallDirectory;
  std::error_code error;
  plan.installedSeal = archiveSeal(installed + "/Boot.img");
  plan.installedCounting = fs::exists(installed + "/" + kTriesFile, error);
  plan.previousSeal = archiveSeal(installed + kPreviousSuffix + "/Boot.img");

  // Not the slot holding the build that will be kept to fall back to, so that build keeps booting
  // until the EFI system partition changes, and after: the installed one, unless it is still
  // counting its boots, when it is the previous one. Among the rest, an empty one first, and the
  // running one last, since refuse() turns it down.
  auto kept = plan.installedCounting ? plan.previousSeal : plan.installedSeal;
  auto running = [&](const Partition *slot) {
    return plan.system && (slot->name == plan.system->source);
  };
  auto rank = [&](const Partition *slot) { return running(slot) ? 2 : slot->mount ? 1 : 0; };
  std::vector<const Partition *> free;
  for (const auto *slot : slots) {
    auto holds = slot->mount ? slot->mount->seal : std::string();
    if (kept.empty() || (holds != kept)) {
      free.push_back(slot);
    }
  }
  std::stable_sort(free.begin(), free.end(), [&](const Partition *left, const Partition *right) {
    return rank(left) < rank(right);
  });

  // The running build is the installed one and still counting its boots, so the only slot not
  // holding the previous build is the one it runs from.
  if (!free.empty() && running(free.front()) && plan.installedCounting &&
      (plan.installedSeal == plan.runningSeal)) {
    fprintf(stderr,
            "sysinstall: the running build is the installed one, and its boots are still being "
            "counted, so the slot it runs from is the only one not holding the previous build. "
            "sysinstall --confirm ends the count, keeping the running build to fall back to.\n");
    return false;
  }

  // Every slot holds the kept build. With two copies, the one not running is written, and the
  // other still boots; with one, the disk boots nothing until the install finishes.
  if (free.empty()) {
    for (const auto *slot : slots) {
      if (!running(slot)) {
        free.push_back(slot);
      }
    }
    plan.lastCopy = slots.size() == 1;
  }
  plan.slot = free.empty() ? slots.front() : free.front();
  return true;
}

// Whether writing the chosen slot could destroy something that is not a system volume.
bool refuse(const Plan &plan, const Options &options) {
  const auto &slot = *plan.slot;
  if (slot.medium == ::Medium::MEMORY) {
    fprintf(stderr, "sysinstall: %s is a RAM disk, which does not survive a restart.\n",
            slot.name.c_str());
    return true;
  }
  if (plan.system && (slot.name == plan.system->source)) {
    fprintf(stderr, "sysinstall: %s is the running system volume.\n", slot.name.c_str());
    return true;
  }
  if (plan.user && (slot.name == plan.user->source)) {
    fprintf(stderr, "sysinstall: %s holds /User.\n", slot.name.c_str());
    return true;
  }
  if (slot.bytes() < plan.systemBytes) {
    fprintf(stderr, "sysinstall: %s is %s, and the system volume needs %s.\n", slot.name.c_str(),
            sizeText(slot.bytes()).c_str(), sizeText(plan.systemBytes).c_str());
    return true;
  }
  if (slot.mount && ((slot.mount->format != "desktopfs") || slot.mount->seal.empty()) &&
      !options.force) {
    fprintf(stderr,
            "sysinstall: %s holds a %s volume labeled \"%s\" that is not a system "
            "volume. --force overwrites it.\n",
            slot.name.c_str(), slot.mount->format.c_str(), slot.mount->label.c_str());
    return true;
  }
  return false;
}

// Whether the disk already boots the fetched build: the EFI system partition holds its three boot
// files, and a slot holds the system volume their archive names.
bool upToDate(const Plan &plan, const Fetched &build) {
  if (plan.installedSeal != build.seal) {
    return false;
  }
  for (size_t index = 0; index < std::size(kBootFiles); ++index) {
    std::vector<uint8_t> contents;
    auto path = plan.esp->mount->target + "/" + kInstallDirectory + "/" + kBootFiles[index];
    if (!readWhole(path, contents) || (sha256(contents) != build.boot[index].digest)) {
      return false;
    }
  }
  return std::any_of(plan.partitions.begin(), plan.partitions.end(), [&](const auto &partition) {
    return (partition.disk == plan.slot->disk) && partition.gpt && (partition.label == kSlotName) &&
           partition.mount && (partition.mount->seal == build.seal);
  });
}

void printList(const Plan &plan) {
  desktop::partitions::printPartitions(plan, [](const Partition &partition) {
    return (partition.gpt && (partition.label == kSlotName)) ? std::string(" [slot]")
                                                             : std::string();
  });
  struct utsname running = {};
  uname(&running);
  printf("\nRunning build: DesktopOS %s, sealed %s, a %s system volume.\n", running.release,
         shortSeal(plan.runningSeal).c_str(), sizeText(plan.systemBytes).c_str());
  printf("Boot files: %s\n",
         plan.bootFiles.empty() ? "not found on any FAT volume" : plan.bootFiles.c_str());
}

// Writes a file whole and flushes it to its volume.
bool writeFile(const std::string &path, const std::vector<uint8_t> &contents) {
  auto descriptor = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (descriptor < 0) {
    fprintf(stderr, "sysinstall: creating %s failed: %s.\n", path.c_str(), strerror(errno));
    return false;
  }

  size_t done = 0;
  while (done < contents.size()) {
    auto wrote = write(descriptor, contents.data() + done, contents.size() - done);
    if (wrote <= 0) {
      fprintf(stderr, "sysinstall: writing %s failed: %s.\n", path.c_str(), strerror(errno));
      close(descriptor);
      return false;
    }
    done += static_cast<size_t>(wrote);
  }

  auto synced = fsync(descriptor) == 0;
  auto closed = close(descriptor) == 0;
  if (!synced || !closed) {
    fprintf(stderr, "sysinstall: flushing %s failed: %s.\n", path.c_str(), strerror(errno));
    return false;
  }

  std::vector<uint8_t> check;
  if (!readWhole(path, check) || (check != contents)) {
    fprintf(stderr, "sysinstall: %s did not read back as written.\n", path.c_str());
    return false;
  }
  return true;
}

// Reads `size` bytes at `offset` of the system volume being installed into `into`: the running one
// through its partition and `lent`, a buffer it lent, or the fetched one from memory.
desktop::base::Async<bool> readSource(Disk *running, const Buffer *lent, const Fetched *build,
                                      uint64_t offset, uint64_t size, uint8_t *into) {
  if (!build) {
    if (!co_await transfer(*running, false, offset, size, *lent)) {
      co_return false;
    }
    memcpy(into, lent->bytes, size);
    co_return true;
  }
  // What the file holds, then the zeros it left out.
  auto from = build->volumeOffset + offset;
  auto held = from < build->image.size() ? std::min<uint64_t>(size, build->image.size() - from) : 0;
  if (held) {
    memcpy(into, build->image.data() + from, held);
  }
  memset(into + held, 0, size - held);
  co_return true;
}

// Copies the system volume into the slot, then reads both back and compares them. The volume is the
// running one, or the fetched one when `build` is given.
desktop::base::Async<bool> writeSlot(desktop::base::Executor &executor, Services &services,
                                     const Plan &plan, const Fetched *build) {
  std::unique_ptr<Disk> running;
  if (!build) {
    const Partition *source = nullptr;
    for (const auto &partition : plan.partitions) {
      if (partition.name == plan.system->source) {
        source = &partition;
      }
    }
    if (!source) {
      fprintf(stderr, "sysinstall: the partition layer does not list %s.\n",
              plan.system->source.c_str());
      co_return false;
    }

    auto openRequest = services.volumes().openRequest();
    openRequest.setName(source->name.c_str());
    auto opened = co_await openRequest.send();
    if (!opened.ok()) {
      fprintf(stderr, "sysinstall: opening %s failed (%ld).\n", source->name.c_str(),
              static_cast<long>(opened.status()));
      co_return false;
    }
    running =
        std::make_unique<Disk>(executor, opened.handles.volume.take(), source->blockSize, kProgram);
  }

  auto claimRequest = services.volumes().claimRequest();
  claimRequest.setName(plan.slot->name.c_str());
  auto claimed = co_await claimRequest.send();
  if (!claimed.ok()) {
    fprintf(stderr, "sysinstall: claiming %s failed (%ld).\n", plan.slot->name.c_str(),
            static_cast<long>(claimed.status()));
    co_return false;
  }
  Disk to(executor, claimed.handles.volume.take(), plan.slot->blockSize, kProgram);

  // What is written is read into `writing`, through `source` when it comes from the running volume.
  // `checking` is what the slot reads back.
  auto writing = co_await borrow(to, kChunk);
  auto checking = co_await borrow(to, kChunk);
  std::unique_ptr<Buffer> source;
  if (running) {
    source = co_await borrow(*running, kChunk);
  }
  if (!writing || !checking || (running && !source)) {
    co_return false;
  }

  auto total = plan.systemBytes;
  unsigned reported = 0;
  for (uint64_t at = 0; at < total; at += kChunk) {
    auto size = std::min<uint64_t>(kChunk, total - at);
    if (!co_await readSource(running.get(), source.get(), build, at, size, writing->bytes) ||
        !co_await transfer(to, true, at, size, *writing)) {
      co_return false;
    }

    auto percent = static_cast<unsigned>((at + size) * 100 / total);
    if (percent >= reported + 10) {
      reported = percent - percent % 10;
      printf("  written %u%%\n", reported);
      fflush(stdout);
    }
  }

  auto flushed = co_await to.block->flushRequest().send();
  if (!flushed.ok()) {
    fprintf(stderr, "sysinstall: flushing %s failed (%ld).\n", plan.slot->name.c_str(),
            static_cast<long>(flushed.status()));
    co_return false;
  }

  for (uint64_t at = 0; at < total; at += kChunk) {
    auto size = std::min<uint64_t>(kChunk, total - at);
    if (!co_await readSource(running.get(), source.get(), build, at, size, writing->bytes) ||
        !co_await transfer(to, false, at, size, *checking)) {
      co_return false;
    }
    if (memcmp(writing->bytes, checking->bytes, size)) {
      fprintf(stderr, "sysinstall: %s reads back differently at byte %llu.\n",
              plan.slot->name.c_str(), static_cast<unsigned long long>(at));
      co_return false;
    }
  }
  printf("  read back and compared.\n");

  // The rest of the slot holds what an earlier install left, which nothing reads, since the volume
  // is fitted to its contents. A disk that discards is told so; one that cannot refuses, which is
  // no reason to fail, and neither is a discard that fails.
  auto end = plan.slot->blockCount;
  auto first = (total + plan.slot->blockSize - 1) / plan.slot->blockSize;
  if ((first < end) && co_await desktop::partitions::discard(to, first, end)) {
    printf("  discarded the rest of the slot.\n");
  }

  // Closing the claim returns the partition, and the VFS mounts what was written.
  to.transport->stop();
  if (running) {
    running->transport->stop();
  }
  co_return true;
}

// Waits for the VFS to mount the slot just written, which it does once the claim is closed, and
// opens it. Opening a sealed volume makes its file system verify the seal against the contents, as
// the next boot will, so a slot that would not boot is found before the EFI system partition names
// it.
desktop::base::Async<bool> verifySlot(Services &services, const Plan &plan) {
  auto mount =
      co_await desktop::partitions::mountedAgain(services, *plan.slot, kMountAttempts, kMountPause);
  if (!mount) {
    fprintf(stderr, "sysinstall: the slot written was not mounted, so its seal is unverified.\n");
    co_return false;
  }

  if (mount->seal != plan.seal) {
    fprintf(stderr, "sysinstall: %s is sealed %s after writing, not %s.\n", mount->source.c_str(),
            mount->seal.c_str(), plan.seal.c_str());
    co_return false;
  }
  auto *directory = opendir(mount->target.c_str());
  if (!directory) {
    fprintf(stderr, "sysinstall: %s, the slot written, does not match its seal: %s.\n",
            mount->target.c_str(), strerror(errno));
    co_return false;
  }
  closedir(directory);
  printf("  %s matches its seal.\n", mount->target.c_str());
  co_return true;
}

// Writes the boot files into a new directory, then swaps it in for the installed one.
// Reads the running build's boot files from the FAT volume survey found them on.
bool readBootFiles(const Plan &plan, std::vector<std::vector<uint8_t>> &contents) {
  contents.resize(std::size(kBootFiles));
  for (size_t index = 0; index < std::size(kBootFiles); ++index) {
    auto path = plan.bootFiles + "/" + kBootFiles[index];
    if (!readWhole(path, contents[index]) || contents[index].empty()) {
      fprintf(stderr, "sysinstall: reading %s failed.\n", path.c_str());
      return false;
    }
  }
  return true;
}

// The command line an install writes when --command-line gives none. A fetched build is an update,
// so it keeps the installed one; the running build carries the running one, so a network boot
// naming a persistent user volume installs a system using the same one.
std::string defaultCommandLine(const Plan &plan) {
  std::string line;
  auto path = plan.esp->mount->target + "/" + kInstallDirectory + "/" + kCommandLineFile;
  if (!plan.fetched || !readText(path, line)) {
    return desktop::base::commandLine();
  }
  return line;
}

// Where the installed build was fetched from, which --update fetches from again: Source.txt beside
// it, which only a program given vfs:boot writes, so no program a person runs can point the next
// update somewhere else. Empty if it was not fetched, or nothing is installed.
std::string installedSource(const Plan &plan) {
  std::string source;
  (void)readText(plan.esp->mount->target + "/" + kInstallDirectory + "/" + kSourceFile, source);
  return source;
}

// Records `source` beside the installed build, which the disk already boots, as an install from it
// would have. FAT cannot replace a file in one step, so the file is written in place; a stop part
// way leaves --update nothing to fetch from until the next --from.
bool recordSource(const Plan &plan, const std::string &source) {
  std::vector<uint8_t> contents(source.begin(), source.end());
  contents.push_back('\n');
  auto path = plan.esp->mount->target + "/" + kInstallDirectory + "/" + kSourceFile;
  if (!writeFile(path, contents)) {
    return false;
  }
  printf("  %s records it as where updates come from.\n", path.c_str());
  return true;
}

// Whether `line` is one the loader passes on whole, saying why not.
bool checkCommandLine(const std::string &line) {
  if (line.find_first_of("\r\n") != std::string::npos) {
    fprintf(stderr, "sysinstall: a command line is one line.\n");
    return false;
  }
  if (line.size() > kCommandLineLimit) {
    fprintf(stderr,
            "sysinstall: the command line is %zu bytes, and the loader passes on only %zu.\n",
            line.size(), kCommandLineLimit);
    return false;
  }
  return true;
}

// Puts the build written in `fresh` in place of the one in `installed`, keeping that one beside it
// as the previous build for the loader to fall back to. Unless it is still counting its boots: it
// has not reached the desktop, so the previous build it replaced is kept instead. FAT's rename does
// not replace, so the installed directory steps aside first; between the two renames there is
// none, and the firmware moves on to its next boot entry.
bool replaceBuild(const std::string &installed, const std::string &fresh) {
  std::error_code error;
  auto previous = installed + kPreviousSuffix;
  if (fs::exists(installed, error)) {
    if (fs::exists(installed + "/" + kTriesFile, error)) {
      printf("  %s has not reached the desktop, so it is dropped%s.\n", installed.c_str(),
             fs::exists(previous, error) ? (" and " + previous + " kept").c_str() : "");
      fs::remove_all(installed, error);
    } else {
      fs::remove_all(previous, error);
      if (!error) {
        fs::rename(installed, previous, error);
      }
    }
    if (error) {
      fprintf(stderr, "sysinstall: moving %s aside failed: %s.\n", installed.c_str(),
              error.message().c_str());
      return false;
    }
  }

  fs::rename(fresh, installed, error);
  if (error) {
    fprintf(stderr, "sysinstall: renaming %s failed: %s. The previous build is in %s.\n",
            fresh.c_str(), error.message().c_str(), previous.c_str());
    return false;
  }
  printf("  %s written, counting %c boots.\n", installed.c_str(), kTries[0]);
  return true;
}

// Writes the boot files, the command line, the source a fetched build came from, if any, and a boot
// counter into a new directory beside each directory the build is installed in, then puts it in
// place.
bool writeEsp(const Plan &plan, const Options &options,
              const std::vector<std::vector<uint8_t>> &contents, const std::string &commandLine,
              const std::string &source) {
  std::vector<uint8_t> line(commandLine.begin(), commandLine.end());
  line.push_back('\n');
  std::vector<uint8_t> tries(kTries, kTries + strlen(kTries));
  std::vector<uint8_t> from(source.begin(), source.end());
  from.push_back('\n');

  auto root = plan.esp->mount->target;
  auto install = [&](const std::string &installed) {
    auto fresh = installed + ".new";
    std::error_code error;
    fs::remove_all(fresh, error);
    if (!fs::create_directories(fresh, error) && error) {
      fprintf(stderr, "sysinstall: creating %s failed: %s.\n", fresh.c_str(),
              error.message().c_str());
      return false;
    }
    for (size_t index = 0; index < std::size(kBootFiles); ++index) {
      if (!writeFile(fresh + "/" + kBootFiles[index], contents[index])) {
        return false;
      }
    }
    return writeFile(fresh + "/" + kCommandLineFile, line) &&
           (source.empty() || writeFile(fresh + "/" + kSourceFile, from)) &&
           writeFile(fresh + "/" + kTriesFile, tries) && replaceBuild(installed, fresh);
  };

  if (!install(root + "/" + kInstallDirectory)) {
    return false;
  }

  if (options.removable) {
    auto removable = root + "/" + kRemovableDirectory;
    if (!plan.fetched && (removable == plan.bootFiles)) {
      printf("  %s already holds this build.\n", removable.c_str());
    } else if (!install(removable)) {
      return false;
    }
  }
  return true;
}

// The directory, under its partition's mount, of the loader `source` says started this boot, which
// holds its build's files. False, saying why, unless that partition is mounted as a FAT volume this
// program may write.
bool loaderDirectory(const Plan &plan, const desktop::SystemBootSource &source,
                     std::string &directory) {
  auto guid = guidText(source.partition);
  const Partition *esp = nullptr;
  for (const auto &partition : plan.partitions) {
    if (partition.gpt && sameText(partition.uniqueGuid, guid)) {
      esp = &partition;
    }
  }
  if (!esp || !esp->mount || !isFat(*esp->mount) || esp->mount->readOnly) {
    fprintf(stderr,
            "sysinstall: the partition this boot's loader came from, %s, is not mounted as a "
            "writable FAT volume.\n",
            guid.c_str());
    return false;
  }
  directory = esp->mount->target + source.directory;
  return true;
}

// For --list: the directory of the loader that started this boot, if it came from a partition, and
// the command line beside it, which that build's next boot reads.
void printLoader(const Plan &plan) {
  desktop::SystemBootSource source{};
  auto guid = loaderPartition(&source);
  if (guid.empty()) {
    return;
  }
  for (const auto &partition : plan.partitions) {
    if (partition.gpt && sameText(partition.uniqueGuid, guid) && partition.mount) {
      auto directory = partition.mount->target + source.directory;
      std::string line;
      if (readText(directory + "/" + kCommandLineFile, line)) {
        printf("Started from: %s, whose next boot's command line is \"%s\"\n", directory.c_str(),
               line.c_str());
      } else {
        printf("Started from: %s, which holds no command line\n", directory.c_str());
      }
      return;
    }
  }
}

// The running build reached the desktop, so its loader need not count its boots any more: removes
// the counter beside the loader that started this boot, which the loader says where to find. That
// is the build that ran, whatever the slots hold, even when only its kernel differs from the one
// before. See kernel/boot.md#falling-back.
bool confirmBoot(const Plan &plan) {
  desktop::SystemBootSource source{};
  auto error = desktop::base::systemBootSource(&source);
  if ((error == desktop::SystemCallError::kNotFound) ||
      ((error == desktop::SystemCallError::kSuccess) &&
       (source.triesLeft == desktop::kBootUncounted))) {
    printf("This boot was not counted, so there is nothing to confirm.\n");
    return true;
  }
  if (error != desktop::SystemCallError::kSuccess) {
    fprintf(stderr, "sysinstall: asking where this boot came from failed with %ld.\n",
            static_cast<long>(error));
    return false;
  }

  std::string directory;
  if (!loaderDirectory(plan, source, directory)) {
    return false;
  }

  // Gone already when an earlier --confirm in this boot removed it, but say so, since a path that
  // names the wrong file would otherwise look confirmed.
  auto path = directory + "/" + kTriesFile;
  if (unlink(path.c_str()) != 0) {
    if (errno == ENOENT) {
      printf("There is no boot counter at %s, so this boot was confirmed already.\n", path.c_str());
      return true;
    }
    fprintf(stderr, "sysinstall: removing %s failed: %s.\n", path.c_str(), strerror(errno));
    return false;
  }
  printf("Confirmed: the build in %s reached the desktop, so its boots are no longer counted.\n",
         directory.c_str());
  return true;
}

// Writes the command line beside the loader that started this boot, which it and every later boot
// of that build reads: a new file, flushed and read back, then put in the old one's place. FAT's
// rename does not replace, so the old one goes first; a stop between the two leaves no file, which
// the loader reads as an empty line, until the command line is set again. See
// library/commandline.md#on-an-installed-system.
bool setCommandLine(const Plan &plan, const std::string &line) {
  if (!checkCommandLine(line)) {
    return false;
  }
  desktop::SystemBootSource source{};
  auto error = desktop::base::systemBootSource(&source);
  if (error == desktop::SystemCallError::kNotFound) {
    fprintf(stderr, "sysinstall: this machine's loader does not say where it started from, so "
                    "there is no command line file to change.\n");
    return false;
  }
  if (error != desktop::SystemCallError::kSuccess) {
    fprintf(stderr, "sysinstall: asking where this boot came from failed with %ld.\n",
            static_cast<long>(error));
    return false;
  }
  if (std::all_of(std::begin(source.partition), std::end(source.partition),
                  [](uint8_t byte) { return byte == 0; })) {
    fprintf(stderr, "sysinstall: this boot came over the network, whose server gives the command "
                    "line: tools/netboot.py serve --command-line sets it.\n");
    return false;
  }

  std::string directory;
  if (!loaderDirectory(plan, source, directory)) {
    return false;
  }
  auto path = directory + "/" + kCommandLineFile;
  auto fresh = path + ".new";
  std::string before;
  auto had = readText(path, before);
  std::vector<uint8_t> contents(line.begin(), line.end());
  contents.push_back('\n');
  if (!writeFile(fresh, contents)) {
    (void)unlink(fresh.c_str());
    return false;
  }
  if (had && (unlink(path.c_str()) != 0) && (errno != ENOENT)) {
    fprintf(stderr, "sysinstall: removing %s failed: %s. The command line is unchanged.\n",
            path.c_str(), strerror(errno));
    (void)unlink(fresh.c_str());
    return false;
  }
  std::error_code renamed;
  fs::rename(fresh, path, renamed);
  if (renamed) {
    fprintf(stderr,
            "sysinstall: renaming %s to %s failed: %s. Until it is set again, the loader reads "
            "an empty command line.\n",
            fresh.c_str(), path.c_str(), renamed.message().c_str());
    return false;
  }
  if (had) {
    printf("The command line in %s was \"%s\".\n", path.c_str(), before.c_str());
  }
  printf("It is now \"%s\", from the next boot of the build in %s.\n", line.c_str(),
         directory.c_str());
  return true;
}

// Marks the volume `named` names, by mount point, partition or unique GUID, as a user volume, which
// the next boot may link /User to without user=, or takes the mark away: Vfs.setUserVolume, which
// only a program given vfs:boot may ask. See services/storage.md#marking-a-user-volume.
desktop::base::Async<bool> markUserVolume(Services &services, const Plan &plan,
                                          const std::string &named, bool marking) {
  const auto *partition = desktop::partitions::find(plan, named);
  const auto *mount = partition ? partition->mount : nullptr;
  if (!mount || !mount->target.starts_with("/Volumes/")) {
    fprintf(stderr, "sysinstall: %s is %s.\n", named.c_str(),
            mount ? "the running system volume" : "no partition holding a mounted volume");
    co_return false;
  }

  auto request = services.vfs().setUserVolumeRequest();
  request.setTarget(mount->target.c_str());
  request.setUserVolume(marking);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    auto status = answer.status();
    fprintf(stderr, "sysinstall: %s could not be %s: %s.\n", mount->target.c_str(),
            marking ? "marked" : "unmarked",
            (status == desktop::SystemCallError::kAccessDenied)
                ? "this program was not given vfs:boot; run it from the launcher's Run row"
            : (status == desktop::SystemCallError::kNoCall)
                ? "only a desktopfs volume the system writes can be marked, not a sealed one, a "
                  "snapshot, a replica or a locked one"
                : "it failed; the log says why");
    co_return false;
  }

  printf("%s is %s a user volume, from the next boot.\n", mount->target.c_str(),
         marking ? "now" : "no longer");
  for (const auto &other : plan.mounts) {
    if (marking && other.userVolume && (&other != mount)) {
      printf("%s is marked too.\n", other.target.c_str());
    }
  }
  if (auto user = desktop::base::commandLineOption("user")) {
    printf("This boot's command line names user=%s; while a boot's does, it reads no mark.\n",
           user->c_str());
  }
  co_return true;
}

// Sets result to the exit status, and installed once a build has been written and flushed.
desktop::base::Task run(desktop::base::Executor &executor, const Options &options, int &result,
                        bool &installed) {
  result = 1;
  Services services(executor, kProgram);
  Plan plan;
  if (!co_await services.connect() || !co_await survey(services, plan)) {
    executor.stop();
    co_return;
  }

  if (options.list) {
    printList(plan);
    printLoader(plan);
    result = 0;
    executor.stop();
    co_return;
  }

  if (options.confirm) {
    result = confirmBoot(plan) ? 0 : 1;
    executor.stop();
    co_return;
  }

  if (options.setCommandLine) {
    result = setCommandLine(plan, *options.setCommandLine) ? 0 : 1;
    executor.stop();
    co_return;
  }

  if (options.markVolume) {
    result = co_await markUserVolume(services, plan, *options.markVolume, options.marking) ? 0 : 1;
    executor.stop();
    co_return;
  }

  auto fetching = !options.from.empty() || options.update;
  if (!fetching && plan.bootFiles.empty()) {
    fprintf(stderr,
            "sysinstall: no FAT volume holds %s/Boot.img naming the running system "
            "volume, so there are no boot files to install. A network boot of this build "
            "provides them at /Volumes/BOOT, and --from installs a build from elsewhere.\n",
            kRemovableDirectory);
    executor.stop();
    co_return;
  }

  if (!choose(plan, options)) {
    executor.stop();
    co_return;
  }

  // Where the installed build came from, which --update fetches from again and an install of the
  // running build keeps.
  auto installedFrom = installedSource(plan);
  auto source = options.from;
  if (options.update) {
    source = installedFrom;
    if (source.empty()) {
      fprintf(stderr,
              "sysinstall: %s/%s/%s does not say where the installed build was fetched from, so "
              "there is nothing to update from. Install once with --from SOURCE, which records "
              "it there.\n",
              plan.esp->mount->target.c_str(), kInstallDirectory, kSourceFile);
      executor.stop();
      co_return;
    }
  }

  // A fetched build is named by its manifest first; the rest is fetched once an install is needed.
  std::unique_ptr<Fetched> build;
  if (!source.empty()) {
    build = std::make_unique<Fetched>();
    if (!readManifest(source, *build)) {
      executor.stop();
      co_return;
    }
    plan.seal = build->seal;
    plan.fetched = true;
  }

  std::vector<std::vector<uint8_t>> bootFiles;
  if (build) {
    if (!options.reinstall && upToDate(plan, *build)) {
      printf("The build at %s, sealed %s, is already installed; --reinstall installs it again.\n",
             source.c_str(), shortSeal(build->seal).c_str());
      result = (options.dryRun || (source == installedFrom) || recordSource(plan, source)) ? 0 : 1;
      executor.stop();
      co_return;
    }

    printf("Fetching the build sealed %s%s from %s:\n", shortSeal(build->seal).c_str(),
           build->version.empty() ? "" : (", DesktopOS " + build->version).c_str(), source.c_str());
    fflush(stdout);
    if (!fetchBuild(source, *build)) {
      fprintf(stderr, "sysinstall: nothing was written.\n");
      executor.stop();
      co_return;
    }
    printf("  fetched, and every file matches the manifest.\n");
    plan.systemBytes = build->volumeBytes;
    bootFiles = build->files;
  } else if (!readBootFiles(plan, bootFiles)) {
    executor.stop();
    co_return;
  }

  if (refuse(plan, options)) {
    executor.stop();
    co_return;
  }

  auto commandLine = options.commandLine ? *options.commandLine : defaultCommandLine(plan);
  if (!checkCommandLine(commandLine)) {
    executor.stop();
    co_return;
  }
  // A fetched build records where it came from; the running one keeps the installed build's.
  auto recorded = build ? source : installedFrom;

  printf("Installing the build sealed %s from %s:\n", shortSeal(plan.seal).c_str(),
         build ? source.c_str() : plan.bootFiles.c_str());
  printf("  system volume (%s) into %s, %s on %s, GUID %s%s\n", sizeText(plan.systemBytes).c_str(),
         plan.slot->name.c_str(), sizeText(plan.slot->bytes()).c_str(), plan.slot->disk.c_str(),
         plan.slot->uniqueGuid.c_str(),
         plan.slot->mount ? (", replacing \"" + plan.slot->mount->label + "\"").c_str() : "");
  printf("  boot files into %s/%s%s\n", plan.esp->mount->target.c_str(), kInstallDirectory,
         options.removable ? (" and " + plan.esp->mount->target + "/" + kRemovableDirectory).c_str()
                           : "");
  printf("  command line: \"%s\"\n", commandLine.c_str());
  if (!recorded.empty()) {
    printf("  updates from: %s\n", recorded.c_str());
  }
  if (!plan.installedSeal.empty() && plan.installedCounting) {
    printf("  replacing the installed build sealed %s, which has not reached the desktop%s\n",
           shortSeal(plan.installedSeal).c_str(),
           plan.previousSeal.empty()
               ? ""
               : (", and keeping the previous one sealed " + shortSeal(plan.previousSeal)).c_str());
  } else if (!plan.installedSeal.empty()) {
    printf("  replacing the installed build sealed %s, and keeping it as the previous one\n",
           shortSeal(plan.installedSeal).c_str());
  }
  if (plan.lastCopy) {
    printf("  only one slot, which holds the installed build: the disk cannot boot until this "
           "install finishes\n");
  }
  fflush(stdout);

  if (options.dryRun) {
    printf("Nothing was written (--dry-run).\n");
    result = 0;
    executor.stop();
    co_return;
  }

  if (!co_await writeSlot(executor, services, plan, build.get()) ||
      !co_await verifySlot(services, plan) ||
      !writeEsp(plan, options, bootFiles, commandLine, recorded)) {
    fprintf(stderr, "sysinstall: the install did not finish.\n");
    executor.stop();
    co_return;
  }

  auto flushed = co_await services.vfs().flushRequest().send();
  if (!flushed.ok() || flushed.results().getFailed()) {
    fprintf(stderr, "sysinstall: flushing the volumes afterwards failed.\n");
    executor.stop();
    co_return;
  }

  printf("Installed. If the firmware has no boot entry for \\EFI\\DesktopOS\\BOOTX64.EFI yet, "
         "make one from Linux:\n"
         "  sudo efibootmgr --create --disk /dev/<disk> --part <EFI partition number> "
         "--label DesktopOS --loader '\\EFI\\DesktopOS\\BOOTX64.EFI'\n");
  installed = true;
  result = 0;
  executor.stop();
}

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(
      out,
      "usage: sysinstall --list\n"
      "       sysinstall --confirm\n"
      "       sysinstall --set-command-line TEXT\n"
      "       sysinstall --set-user-volume VOLUME | --clear-user-volume VOLUME\n"
      "       sysinstall [--from SOURCE | --update] [--slot PARTUUID] [--esp PARTITION]\n"
      "                  [--command-line TEXT] [--removable] [--force] [--reinstall] [--reboot]\n"
      "                  [--dry-run]\n"
      "Copies a build onto a disk it can boot from: the system volume into a GPT partition\n"
      "named \"%s\", and the boot files into \\EFI\\DesktopOS\\ on that disk's EFI\n"
      "system partition, or the one --esp names. The build is the running one unless --from\n"
      "or --update names another.\n"
      "  --list          show every partition and what it holds, and write nothing\n"
      "  --confirm       say the running build reached the desktop, so the loader stops\n"
      "                  counting its boots and will not fall back to the previous build\n"
      "  --set-command-line TEXT\n"
      "                  change the command line beside the loader that started this boot,\n"
      "                  which its next boot reads, and install nothing\n"
      "  --set-user-volume VOLUME\n"
      "                  mark the volume, by its mount point, partition or unique GUID, as a\n"
      "                  user volume, which /User may link to from the next boot when the\n"
      "                  command line has no user=, and install nothing\n"
      "  --clear-user-volume VOLUME\n"
      "                  take that mark away\n"
      "  --from SOURCE   fetch the build from an http or https URL, or a directory, holding\n"
      "                  %s, as tools/publish.py serves it, and record SOURCE beside it\n"
      "  --update        fetch the build from the source recorded beside the installed one\n"
      "  --slot GUID     write this partition, by its unique GUID, instead of a named slot\n"
      "  --esp PARTITION write the boot files to this EFI system partition, on any disk, by\n"
      "                  its unique GUID or mount point; needed when the slots' disk has\n"
      "                  several and neither this boot's loader nor an installed build is\n"
      "                  on one of them\n"
      "  --command-line  the installed kernel command line; by default the running one, or\n"
      "                  with --from or --update the installed one\n"
      "  --removable     also write \\EFI\\BOOT\\, for a disk nothing else boots from\n"
      "  --force         overwrite a slot holding a volume that is not a system volume\n"
      "  --reinstall     install a fetched build even if the disk already boots it\n"
      "  --reboot        restart the machine once the install has finished; not when it\n"
      "                  fails or finds the build already installed\n"
      "  --dry-run       say what would be written, and write nothing; a fetched build is\n"
      "                  still fetched and checked\n",
      kSlotName, kManifest);
  return status;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  Options options;
  for (int index = 1; index < argc; ++index) {
    std::string_view argument = argv[index];
    if (argument == "--list") {
      options.list = true;
    } else if (argument == "--confirm") {
      options.confirm = true;
    } else if (argument == "--dry-run") {
      options.dryRun = true;
    } else if (argument == "--removable") {
      options.removable = true;
    } else if (argument == "--force") {
      options.force = true;
    } else if (argument == "--update") {
      options.update = true;
    } else if (argument == "--reinstall") {
      options.reinstall = true;
    } else if (argument == "--reboot") {
      options.reboot = true;
    } else if ((argument == "--from") && (index + 1 < argc)) {
      options.from = argv[++index];
    } else if ((argument == "--slot") && (index + 1 < argc)) {
      options.slot = argv[++index];
    } else if ((argument == "--esp") && (index + 1 < argc)) {
      options.esp = argv[++index];
    } else if ((argument == "--command-line") && (index + 1 < argc)) {
      options.commandLine = argv[++index];
    } else if ((argument == "--set-command-line") && (index + 1 < argc)) {
      options.setCommandLine = argv[++index];
    } else if (((argument == "--set-user-volume") || (argument == "--clear-user-volume")) &&
               (index + 1 < argc)) {
      options.marking = argument == "--set-user-volume";
      options.markVolume = argv[++index];
    } else if ((argument == "-h") || (argument == "--help")) {
      return usage(0);
    } else {
      fprintf(stderr, "sysinstall: %s is not an option.\n", argv[index]);
      return usage(1);
    }
  }

  // What --set-command-line, --set-user-volume and --clear-user-volume do alone.
  auto anythingElse = options.list || options.confirm || options.update || !options.from.empty() ||
                      options.commandLine || options.reboot || options.dryRun ||
                      options.removable || !options.slot.empty() || !options.esp.empty();
  if (options.setCommandLine && (anythingElse || options.markVolume)) {
    fprintf(stderr, "sysinstall: --set-command-line changes the command line alone; to install "
                    "with one, --command-line gives it.\n");
    return usage(1);
  }
  if (options.markVolume && anythingElse) {
    fprintf(stderr, "sysinstall: --set-user-volume and --clear-user-volume change a volume's mark "
                    "alone.\n");
    return usage(1);
  }
  if (options.update && !options.from.empty()) {
    fprintf(stderr, "sysinstall: --update fetches from the remembered source; --from names one.\n");
    return usage(1);
  }
  if (options.reboot && (options.list || options.dryRun)) {
    fprintf(stderr, "sysinstall: --reboot restarts after an install; %s writes nothing.\n",
            options.list ? "--list" : "--dry-run");
    return usage(1);
  }
  if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
    fprintf(stderr, "sysinstall: could not start libcurl.\n");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "sysinstall: could not create an executor.\n");
    return 1;
  }

  int result = 1;
  bool installed = false;
  executor.spawn(run(executor, options, result, installed));
  executor.run();
  if (!options.reboot || !installed) {
    return result;
  }

  printf("Restarting...\n");
  fflush(stdout);

  // Everything is written and flushed, so Power can end this program without waiting for it. A
  // restart returns only on failure, which leaves the install in place for a restart by hand.
  long error = 0;
  desktop::power::restart("sysinstall --reboot", error, true);
  fprintf(stderr, "sysinstall: the install finished, but restarting failed (%ld).\n", error);
  return 1;
}
