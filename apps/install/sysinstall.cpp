/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   sysinstall
 *   Desktop System Utilities
 **********************************************************/
#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/pageset.h>
#include <base/power.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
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
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <settings/registry.h>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <volume.capnp.h>
#include <volume.rpc.h>

// Copies a build onto a disk it can boot from: the system volume into a system slot, and the
// loader, kernel, boot archive and command line into \EFI\DesktopOS\ on the same disk's EFI system
// partition. The build is the running one, whose boot files a network boot's boot partition holds,
// or one fetched from the manifest --from names, which tools/publish.py serves; see
// kernel/boot.md#installing-to-a-disk.
//
// A system slot is a GPT partition named "Desktop System". With two, the slot written is the one
// the installed boot archive does not name, and the EFI system partition is changed last, once the
// file system has verified the written slot's seal, so a failed install leaves the installed build
// bootable.
//
// --reboot restarts the machine through the Power service once an install has written everything
// and flushed the volumes; see services/power.md.
namespace {

namespace fs = std::filesystem;

constexpr const char *kSlotName = "Desktop System";
constexpr const char *kEspType = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b";
constexpr const char *kSealPath = "/Desktop/System/System.seal";

// Where the loader's files are, relative to an EFI system partition's root: the firmware's
// fallback path, which the build's own disks and a network boot's boot partition use, and the
// directory an install uses beside another system.
constexpr const char *kRemovableDirectory = "EFI/BOOT";
constexpr const char *kInstallDirectory = "EFI/DesktopOS";

// The files copied from the boot partition, and the role a manifest names each by. The command line
// is written, not copied.
constexpr const char *kBootFiles[] = {"BOOTX64.EFI", "Kernel", "Boot.img"};
constexpr const char *kBootRoles[] = {"loader", "kernel", "archive"};
constexpr size_t kArchive = 2;
constexpr const char *kCommandLineFile = "CommandLine.txt";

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
constexpr size_t kSuperDigest = 120;
constexpr size_t kDigestSize = 32;

// Where an install remembers its source, for --update.
constexpr const char *kSettingsDomain = "system.install";
constexpr const char *kSourceKey = "source";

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
  std::string slot;
  std::string from;
  std::optional<std::string> commandLine;
};

struct Mount {
  std::string target;
  std::string source;
  std::string format;
  std::string label;
  std::string seal;
  bool readOnly = false;
};

struct Partition {
  std::string name;
  std::string disk;
  ::Medium medium = ::Medium::UNKNOWN;
  bool gpt = false;
  uint64_t firstBlock = 0;
  uint64_t blockCount = 0;
  uint32_t blockSize = 0;
  std::string typeGuid;
  std::string uniqueGuid;
  std::string label;
  const Mount *mount = nullptr;

  uint64_t bytes() const { return blockCount * blockSize; }
};

// Everything an install decides before it writes anything, so --dry-run and --list can print it.
struct Plan {
  std::vector<Mount> mounts;
  std::vector<Partition> partitions;

  std::string runningSeal;
  const Mount *system = nullptr;
  const Mount *user = nullptr;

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

  // Whether the slot chosen holds the only copy of the installed build's system volume.
  bool lastCopy = false;
};

std::string lower(std::string text) {
  for (auto &character : text) {
    character = static_cast<char>(tolower(static_cast<unsigned char>(character)));
  }
  return text;
}

bool sameText(std::string_view left, std::string_view right) {
  return lower(std::string(left)) == lower(std::string(right));
}

bool readWhole(const std::string &path, std::vector<uint8_t> &into) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return false;
  }
  into.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
  return !file.bad();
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

const char *mediumName(::Medium medium) {
  switch (medium) {
  case ::Medium::MEMORY:
    return "RAM disk";
  case ::Medium::VIRTIO:
    return "Virtual";
  case ::Medium::ATA:
    return "SATA";
  case ::Medium::USB:
    return "USB";
  case ::Medium::NVME:
    return "NVMe";
  default:
    return "-";
  }
}

std::string sizeText(uint64_t bytes) {
  char text[32];
  if (bytes >= (uint64_t{1} << 30)) {
    snprintf(text, sizeof(text), "%.1f GB", static_cast<double>(bytes) / (1 << 30));
  } else {
    snprintf(text, sizeof(text), "%llu MB", static_cast<unsigned long long>(bytes >> 20));
  }
  return text;
}

std::string shortSeal(const std::string &seal) { return seal.substr(0, 12); }

// The FAT service names its format by width, as FAT32 is.
bool isFat(const Mount &mount) { return lower(mount.format).starts_with("fat"); }

// One file a manifest names.
struct Listed {
  uint64_t size = 0;
  std::string digest;
  std::string path;
};

// A build fetched from a source: what its manifest says, and what was fetched.
struct Fetched {
  std::string seal;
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

// Reads the manifest at a source: the seal, and every file by role.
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

// The source --update fetches from, which the last install from --from recorded.
std::string rememberedSource() {
  desktop::settings::Diagnostic error;
  auto store = desktop::settings::domain::open({}, kSettingsDomain, error);
  const auto *value = store ? store->get(kSourceKey) : nullptr;
  return (value && value->isString()) ? value->asString() : std::string();
}

void rememberSource(const std::string &source) {
  desktop::settings::Diagnostic error;
  auto store = desktop::settings::domain::open({}, kSettingsDomain, error);
  if (!store || !store->set(kSourceKey, desktop::settings::Value(source), error) ||
      !store->save(error)) {
    fprintf(stderr, "sysinstall: the install finished, but %s.%s could not be saved: %s\n",
            kSettingsDomain, kSourceKey, error.format().c_str());
  }
}

// A connection to the services an install needs, each on its own channel, all on one executor.
class Services {
public:
  explicit Services(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::Async<bool> connect() {
    auto registryChannel = desktop::base::connectRegistry();
    if (!registryChannel.valid()) {
      fprintf(stderr, "sysinstall: started without a channel to the services.\n");
      co_return false;
    }

    registryTransport_ = std::make_unique<desktop::base::rpc::Client>(
        executor_, std::move(registryChannel), desktop::rpc::ServiceRegistry::kInterfaceId);
    registry_ = std::make_unique<desktop::rpc::ServiceRegistry::Client>(*registryTransport_);
    registryTransport_->start();

    auto volumes = co_await open("volumes");
    auto vfs = co_await open("vfs");
    if (!volumes.valid() || !vfs.valid()) {
      co_return false;
    }

    volumesTransport_ = std::make_unique<desktop::base::rpc::Client>(
        executor_, std::move(volumes), desktop::rpc::VolumeRegistry::kInterfaceId);
    volumes_ = std::make_unique<desktop::rpc::VolumeRegistry::Client>(*volumesTransport_);
    volumesTransport_->start();

    vfsTransport_ = std::make_unique<desktop::base::rpc::Client>(executor_, std::move(vfs),
                                                                 desktop::rpc::Vfs::kInterfaceId);
    vfs_ = std::make_unique<desktop::rpc::Vfs::Client>(*vfsTransport_);
    vfsTransport_->start();
    co_return true;
  }

  desktop::rpc::VolumeRegistry::Client &volumes() { return *volumes_; }
  desktop::rpc::Vfs::Client &vfs() { return *vfs_; }

private:
  desktop::base::Async<desktop::base::Channel> open(const char *name) {
    auto request = registry_->openRequest();
    request.setName(name);
    auto opened = co_await request.send();
    if (!opened.ok()) {
      fprintf(stderr, "sysinstall: could not reach the %s service (%ld).\n", name,
              static_cast<long>(opened.status()));
      co_return desktop::base::Channel();
    }
    co_return opened.handles.service.take();
  }

  desktop::base::Executor &executor_;
  std::unique_ptr<desktop::base::rpc::Client> registryTransport_;
  std::unique_ptr<desktop::rpc::ServiceRegistry::Client> registry_;
  std::unique_ptr<desktop::base::rpc::Client> volumesTransport_;
  std::unique_ptr<desktop::rpc::VolumeRegistry::Client> volumes_;
  std::unique_ptr<desktop::base::rpc::Client> vfsTransport_;
  std::unique_ptr<desktop::rpc::Vfs::Client> vfs_;
};

// One partition's Block channel.
struct Disk {
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::Block::Client> block;
  uint32_t blockSize = 0;

  Disk(desktop::base::Executor &executor, desktop::base::Channel channel, uint32_t size)
      : blockSize(size) {
    transport = std::make_unique<desktop::base::rpc::Client>(executor, std::move(channel),
                                                             desktop::rpc::Block::kInterfaceId);
    block = std::make_unique<desktop::rpc::Block::Client>(*transport);
    transport->start();
  }
};

// A buffer the size of one chunk, lent by a partition's block driver and mapped here. A transfer
// names a buffer its own connection was lent, so copying from one partition to another goes through
// this process. See drivers/block.capnp.
struct Buffer {
  uint32_t id = 0;
  desktop::base::Pageset pages;
  desktop::base::Vmar vmar;
  uint8_t *bytes = nullptr;
};

// Borrows a buffer from `disk`. Null, said why, if it would not lend one.
desktop::base::Async<std::unique_ptr<Buffer>> borrow(Disk &disk) {
  auto request = disk.block->allocateRequest();
  request.setSize(kChunk);
  auto lent = co_await request.send();
  desktop::base::Pageset pages = lent.ok() ? lent.handles.pages.take() : desktop::base::Pageset{};
  if (!lent.ok() || (pages.size() < kChunk)) {
    fprintf(stderr, "sysinstall: a partition would not lend a buffer (%ld).\n",
            static_cast<long>(lent.status()));
    co_return nullptr;
  }

  auto buffer = std::make_unique<Buffer>();
  buffer->id = lent.results().getBuffer();
  buffer->pages = std::move(pages);
  buffer->vmar = desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kChunk);
  buffer->bytes = reinterpret_cast<uint8_t *>(
      buffer->vmar.map(buffer->pages, kChunk, desktop::MemoryPermissions::kReadWrite,
                       desktop::MemoryCache::kWriteBack, 0, buffer->vmar.start()));
  co_return buffer;
}

// Reads or writes `size` bytes at byte `offset` of a partition, retrying a short transfer for the
// remainder as the Block class allows. `buffer` is one `disk` lent.
desktop::base::Async<bool> transfer(Disk &disk, bool writing, uint64_t offset, uint64_t size,
                                    const Buffer &buffer) {
  uint64_t done = 0;
  while (done < size) {
    auto first = (offset + done) / disk.blockSize;
    auto count = static_cast<uint32_t>((size - done) / disk.blockSize);

    uint32_t transferred = 0;
    if (writing) {
      auto request = disk.block->writeRequest();
      request.setBlock(first);
      request.setCount(count);
      request.setBuffer(buffer.id);
      request.setOffset(done);
      auto answer = co_await request.send();
      if (!answer.ok()) {
        fprintf(stderr, "sysinstall: writing at byte %llu failed (%ld).\n",
                static_cast<unsigned long long>(offset + done), static_cast<long>(answer.status()));
        co_return false;
      }
      transferred = answer.results().getTransferred();
    } else {
      auto request = disk.block->readRequest();
      request.setBlock(first);
      request.setCount(count);
      request.setBuffer(buffer.id);
      request.setOffset(done);
      auto answer = co_await request.send();
      if (!answer.ok()) {
        fprintf(stderr, "sysinstall: reading at byte %llu failed (%ld).\n",
                static_cast<unsigned long long>(offset + done), static_cast<long>(answer.status()));
        co_return false;
      }
      transferred = answer.results().getTransferred();
    }

    if (!transferred) {
      fprintf(stderr, "sysinstall: a transfer at byte %llu moved nothing.\n",
              static_cast<unsigned long long>(offset + done));
      co_return false;
    }
    done += uint64_t{transferred} * disk.blockSize;
  }
  co_return true;
}

// What the machine has: every mount, every partition, and which is which.
desktop::base::Async<bool> survey(Services &services, Plan &plan) {
  auto mounted = co_await services.vfs().mountsRequest().send();
  if (!mounted.ok()) {
    fprintf(stderr, "sysinstall: reading the mount table failed (%ld).\n",
            static_cast<long>(mounted.status()));
    co_return false;
  }
  for (auto mount : mounted.results().getMounts()) {
    plan.mounts.push_back({mount.getTarget().cStr(), mount.getSource().cStr(),
                           mount.getFormat().cStr(), mount.getLabel().cStr(),
                           lower(mount.getSeal().cStr()), mount.getReadOnly()});
  }

  for (const auto &mount : plan.mounts) {
    if (mount.target == "/Desktop") {
      plan.system = &mount;
    }
  }
  if (!plan.system || plan.system->seal.empty()) {
    fprintf(stderr, "sysinstall: /Desktop is not a sealed system volume, so there is nothing to "
                    "install.\n");
    co_return false;
  }
  plan.runningSeal = plan.system->seal;
  plan.seal = plan.runningSeal;

  // /User is a link to the user volume's mount point.
  char link[512];
  auto length = readlink("/User", link, sizeof(link) - 1);
  if (length > 0) {
    std::string target(link, static_cast<size_t>(length));
    for (const auto &mount : plan.mounts) {
      if (target == mount.target) {
        plan.user = &mount;
      }
    }
  }

  auto space = services.vfs().spaceRequest();
  space.setTarget("/Desktop");
  auto room = co_await space.send();
  if (!room.ok()) {
    fprintf(stderr, "sysinstall: sizing the system volume failed (%ld).\n",
            static_cast<long>(room.status()));
    co_return false;
  }
  plan.systemBytes = room.results().getTotalBlocks() * room.results().getBlockSize();

  auto listed = co_await services.volumes().listRequest().send();
  if (!listed.ok()) {
    fprintf(stderr, "sysinstall: listing partitions failed (%ld).\n",
            static_cast<long>(listed.status()));
    co_return false;
  }
  for (auto name : listed.results().getVolumes()) {
    auto request = services.volumes().describeRequest();
    request.setName(name);
    auto described = co_await request.send();
    if (!described.ok()) {
      continue;
    }

    auto place = described.results().getDescription();
    Partition partition;
    partition.name = name.cStr();
    partition.disk = place.getDisk().cStr();
    partition.medium = place.getMedium();
    partition.gpt = place.getScheme() == ::Scheme::GPT;
    partition.firstBlock = place.getFirstBlock();
    partition.blockCount = place.getBlockCount();
    partition.blockSize = place.getBlockSize();
    partition.typeGuid = place.getTypeGuid().cStr();
    partition.uniqueGuid = place.getUniqueGuid().cStr();
    partition.label = place.getName().cStr();
    for (const auto &mount : plan.mounts) {
      if (mount.source == partition.name) {
        partition.mount = &mount;
      }
    }
    plan.partitions.push_back(std::move(partition));
  }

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

  // The EFI system partition beside the slots.
  for (const auto &partition : plan.partitions) {
    if ((partition.disk == slots.front()->disk) && partition.gpt &&
        (partition.typeGuid == kEspType)) {
      if (plan.esp) {
        fprintf(stderr, "sysinstall: %s has more than one EFI system partition.\n",
                partition.disk.c_str());
        return false;
      }
      plan.esp = &partition;
    }
  }
  if (!plan.esp) {
    fprintf(stderr, "sysinstall: %s has no EFI system partition.\n", slots.front()->disk.c_str());
    return false;
  }
  if (!plan.esp->mount || !isFat(*plan.esp->mount) || plan.esp->mount->readOnly) {
    fprintf(stderr,
            "sysinstall: the EFI system partition %s is not mounted as a writable FAT "
            "volume.\n",
            plan.esp->name.c_str());
    return false;
  }

  plan.installedSeal = archiveSeal(plan.esp->mount->target + "/" + kInstallDirectory + "/Boot.img");

  // Not the slot the installed boot archive names, so that build keeps booting until the EFI
  // system partition changes. Among the rest, an empty one first.
  std::vector<const Partition *> free;
  for (const auto *slot : slots) {
    auto holds = slot->mount ? slot->mount->seal : std::string();
    if (plan.installedSeal.empty() || (holds != plan.installedSeal)) {
      free.push_back(slot);
    }
  }
  std::stable_sort(free.begin(), free.end(), [](const Partition *left, const Partition *right) {
    return !left->mount && right->mount;
  });

  // Every slot holds the installed build. With two copies, the one not running is written, and the
  // other still boots; with one, the disk boots nothing until the install finishes.
  if (free.empty()) {
    for (const auto *slot : slots) {
      if (!plan.system || (slot->name != plan.system->source)) {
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
  printf("%-10s %-8s %-9s %9s  %-18s %-36s  %s\n", "PARTITION", "DISK", "MEDIUM", "SIZE",
         "GPT NAME", "UNIQUE GUID", "CONTENTS");
  for (const auto &partition : plan.partitions) {
    std::string contents = "-";
    if (partition.mount) {
      contents = partition.mount->format + " \"" + partition.mount->label + "\" at " +
                 partition.mount->target;
      if (!partition.mount->seal.empty()) {
        contents += ", sealed " + shortSeal(partition.mount->seal);
      }
    }
    std::string roles;
    if (plan.system && (partition.name == plan.system->source)) {
      roles += " [running system]";
    }
    if (plan.user && (partition.name == plan.user->source)) {
      roles += " [user]";
    }
    if (partition.gpt && (partition.typeGuid == kEspType)) {
      roles += " [EFI system]";
    }
    if (partition.gpt && (partition.label == kSlotName)) {
      roles += " [slot]";
    }
    printf("%-10s %-8s %-9s %9s  %-18s %-36s  %s%s\n", partition.name.c_str(),
           partition.disk.c_str(), mediumName(partition.medium),
           sizeText(partition.bytes()).c_str(),
           partition.label.empty() ? "-" : partition.label.c_str(),
           partition.uniqueGuid.empty() ? "-" : partition.uniqueGuid.c_str(), contents.c_str(),
           roles.c_str());
  }
  printf("\nRunning build: sealed %s, a %s system volume.\n", shortSeal(plan.runningSeal).c_str(),
         sizeText(plan.systemBytes).c_str());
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
    running = std::make_unique<Disk>(executor, opened.handles.volume.take(), source->blockSize);
  }

  auto claimRequest = services.volumes().claimRequest();
  claimRequest.setName(plan.slot->name.c_str());
  auto claimed = co_await claimRequest.send();
  if (!claimed.ok()) {
    fprintf(stderr, "sysinstall: claiming %s failed (%ld).\n", plan.slot->name.c_str(),
            static_cast<long>(claimed.status()));
    co_return false;
  }
  Disk to(executor, claimed.handles.volume.take(), plan.slot->blockSize);

  // What is written is read into `writing`, through `source` when it comes from the running volume.
  // `checking` is what the slot reads back.
  auto writing = co_await borrow(to);
  auto checking = co_await borrow(to);
  std::unique_ptr<Buffer> source;
  if (running) {
    source = co_await borrow(*running);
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
  auto at = first;
  while (at < end) {
    auto request = to.block->discardRequest();
    request.setBlock(at);
    request.setCount(end - at);
    auto answer = co_await request.send();
    if (!answer.ok() || !answer.results().getDiscarded()) {
      if (answer.status() != desktop::SystemCallError::kNoCall) {
        fprintf(stderr, "sysinstall: discarding the rest of %s failed (%ld).\n",
                plan.slot->name.c_str(), static_cast<long>(answer.status()));
      }
      break;
    }
    at += answer.results().getDiscarded();
  }
  if ((first < end) && (at >= end)) {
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
  timespec pause{0, kMountPause};
  for (unsigned attempt = 0; attempt < kMountAttempts; ++attempt, nanosleep(&pause, nullptr)) {
    // The partition returns under a new name, so it is found by its unique GUID.
    auto listed = co_await services.volumes().listRequest().send();
    if (!listed.ok()) {
      continue;
    }
    std::string name;
    for (auto volume : listed.results().getVolumes()) {
      auto request = services.volumes().describeRequest();
      request.setName(volume);
      auto described = co_await request.send();
      if (described.ok() && sameText(described.results().getDescription().getUniqueGuid().cStr(),
                                     plan.slot->uniqueGuid)) {
        name = volume.cStr();
      }
    }
    if (name.empty()) {
      continue;
    }

    auto mounted = co_await services.vfs().mountsRequest().send();
    if (!mounted.ok()) {
      continue;
    }
    for (auto mount : mounted.results().getMounts()) {
      if (mount.getSource() != name.c_str()) {
        continue;
      }
      std::string target = mount.getTarget().cStr();
      if (lower(mount.getSeal().cStr()) != plan.seal) {
        fprintf(stderr, "sysinstall: %s is sealed %s after writing, not %s.\n", name.c_str(),
                mount.getSeal().cStr(), plan.seal.c_str());
        co_return false;
      }
      auto *directory = opendir(target.c_str());
      if (!directory) {
        fprintf(stderr, "sysinstall: %s, the slot written, does not match its seal: %s.\n",
                target.c_str(), strerror(errno));
        co_return false;
      }
      closedir(directory);
      printf("  %s matches its seal.\n", target.c_str());
      co_return true;
    }
  }

  fprintf(stderr, "sysinstall: the slot written was not mounted, so its seal is unverified.\n");
  co_return false;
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
  std::vector<uint8_t> installed;
  auto path = plan.esp->mount->target + "/" + kInstallDirectory + "/" + kCommandLineFile;
  if (!plan.fetched || !readWhole(path, installed)) {
    return desktop::base::commandLine();
  }
  std::string line(installed.begin(), installed.end());
  while (!line.empty() && isspace(static_cast<unsigned char>(line.back()))) {
    line.pop_back();
  }
  return line;
}

bool writeEsp(const Plan &plan, const Options &options,
              const std::vector<std::vector<uint8_t>> &contents, const std::string &commandLine) {
  std::vector<uint8_t> line(commandLine.begin(), commandLine.end());
  line.push_back('\n');

  auto root = plan.esp->mount->target;
  auto writeAll = [&](const std::string &directory) {
    for (size_t index = 0; index < std::size(kBootFiles); ++index) {
      if (!writeFile(directory + "/" + kBootFiles[index], contents[index])) {
        return false;
      }
    }
    return writeFile(directory + "/" + kCommandLineFile, line);
  };

  std::error_code error;
  auto installed = root + "/" + kInstallDirectory;
  auto fresh = installed + ".new";
  auto previous = installed + ".old";

  fs::remove_all(fresh, error);
  if (!fs::create_directories(fresh, error) && error) {
    fprintf(stderr, "sysinstall: creating %s failed: %s.\n", fresh.c_str(),
            error.message().c_str());
    return false;
  }
  if (!writeAll(fresh)) {
    return false;
  }

  // FAT's rename does not replace, so the installed directory steps aside first. Between the two
  // renames there is no \EFI\DesktopOS\, and the firmware moves on to its next boot entry.
  fs::remove_all(previous, error);
  if (fs::exists(installed)) {
    fs::rename(installed, previous, error);
    if (error) {
      fprintf(stderr, "sysinstall: moving %s aside failed: %s.\n", installed.c_str(),
              error.message().c_str());
      return false;
    }
  }
  fs::rename(fresh, installed, error);
  if (error) {
    fprintf(stderr, "sysinstall: renaming %s failed: %s. The previous files are in %s.\n",
            fresh.c_str(), error.message().c_str(), previous.c_str());
    return false;
  }
  fs::remove_all(previous, error);
  printf("  %s written.\n", installed.c_str());

  if (options.removable) {
    auto removable = root + "/" + kRemovableDirectory;
    if (!plan.fetched && (removable == plan.bootFiles)) {
      printf("  %s already holds this build.\n", removable.c_str());
    } else {
      fs::create_directories(removable, error);
      for (const auto *name : kBootFiles) {
        fs::remove(removable + "/" + name, error);
      }
      fs::remove(removable + "/" + kCommandLineFile, error);
      if (!writeAll(removable)) {
        return false;
      }
      printf("  %s written.\n", removable.c_str());
    }
  }
  return true;
}

// Sets result to the exit status, and installed once a build has been written and flushed.
desktop::base::Task run(desktop::base::Executor &executor, const Options &options, int &result,
                        bool &installed) {
  result = 1;
  Services services(executor);
  Plan plan;
  if (!co_await services.connect() || !co_await survey(services, plan)) {
    executor.stop();
    co_return;
  }

  if (options.list) {
    printList(plan);
    result = 0;
    executor.stop();
    co_return;
  }

  auto source = options.from;
  if (options.update) {
    source = rememberedSource();
    if (source.empty()) {
      fprintf(stderr,
              "sysinstall: %s.%s is not set, so there is nothing to update from. Install once "
              "with --from SOURCE, which sets it.\n",
              kSettingsDomain, kSourceKey);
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
  } else if (plan.bootFiles.empty()) {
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

  std::vector<std::vector<uint8_t>> bootFiles;
  if (build) {
    if (!options.reinstall && upToDate(plan, *build)) {
      printf("The build at %s, sealed %s, is already installed; --reinstall installs it again.\n",
             source.c_str(), shortSeal(build->seal).c_str());
      if (!options.dryRun && !options.update) {
        rememberSource(source);
      }
      result = 0;
      executor.stop();
      co_return;
    }

    printf("Fetching the build sealed %s from %s:\n", shortSeal(build->seal).c_str(),
           source.c_str());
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
  if (!plan.installedSeal.empty()) {
    printf("  replacing the installed build sealed %s\n", shortSeal(plan.installedSeal).c_str());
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
      !co_await verifySlot(services, plan) || !writeEsp(plan, options, bootFiles, commandLine)) {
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

  if (build && !options.update) {
    rememberSource(source);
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
      "       sysinstall [--from SOURCE | --update] [--slot PARTUUID] [--command-line TEXT]\n"
      "                  [--removable] [--force] [--reinstall] [--reboot] [--dry-run]\n"
      "Copies a build onto a disk it can boot from: the system volume into a GPT partition\n"
      "named \"%s\", and the boot files into \\EFI\\DesktopOS\\ on that disk's EFI\n"
      "system partition. The build is the running one unless --from or --update names another.\n"
      "  --list          show every partition and what it holds, and write nothing\n"
      "  --from SOURCE   fetch the build from an http or https URL, or a directory, holding\n"
      "                  %s, as tools/publish.py serves it, and remember SOURCE for --update\n"
      "  --update        fetch the build from the source the last --from install remembered\n"
      "  --slot GUID     write this partition, by its unique GUID, instead of a named slot\n"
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
    } else if ((argument == "--command-line") && (index + 1 < argc)) {
      options.commandLine = argv[++index];
    } else if ((argument == "-h") || (argument == "--help")) {
      return usage(0);
    } else {
      fprintf(stderr, "sysinstall: %s is not an option.\n", argv[index]);
      return usage(1);
    }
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
