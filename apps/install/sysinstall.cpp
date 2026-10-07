/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <desktop/boot_archive.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <volume.capnp.h>
#include <volume.rpc.h>

// Copies the running build onto a disk it can boot from: the system volume into a system slot, and
// the loader, kernel, boot archive and command line into \EFI\DesktopOS\ on the same disk's EFI
// system partition. Meant to be run from a network boot, whose boot partition is a RAM disk, so the
// files the machine booted from can be copied; see kernel/disk-boot-proposal.md.
//
// A system slot is a GPT partition named "Desktop System". With two, the slot written is the one
// the installed boot archive does not name, and the EFI system partition is changed last, so a
// failed install leaves the installed build bootable.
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

// The files copied from the boot partition. The command line is written, not copied.
constexpr const char *kBootFiles[] = {"BOOTX64.EFI", "Kernel", "Boot.img"};
constexpr const char *kCommandLineFile = "CommandLine.txt";

// How much of the system volume is moved at once. A multiple of every block size a disk reports.
constexpr size_t kChunk = 1024 * 1024;

struct Options {
  bool list = false;
  bool dryRun = false;
  bool removable = false;
  bool force = false;
  std::string slot;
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
  uint64_t systemBytes = 0;

  // The directory holding this build's boot files, such as /Volumes/BOOT/EFI/BOOT.
  std::string bootFiles;

  const Partition *slot = nullptr;
  const Partition *esp = nullptr;
  std::string installedSeal;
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

// The seal a boot archive file names for its system volume, or empty if it is not one.
std::string archiveSeal(const std::string &path) {
  std::vector<uint8_t> contents;
  if (!readWhole(path, contents)) {
    return {};
  }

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

// A connection to the services an install needs, each on its own channel, all on one executor.
class Services {
public:
  explicit Services(desktop::base::Executor &executor) : executor_(executor) {}

  desktop::base::Async<bool> connect() {
    registryChannel_ = desktop::base::connectRegistry();
    if (!registryChannel_.valid()) {
      fprintf(stderr, "sysinstall: started without a channel to the services.\n");
      co_return false;
    }

    registryTransport_ = std::make_unique<desktop::base::rpc::Client>(
        executor_, registryChannel_.handle(), desktop::rpc::ServiceRegistry::kInterfaceId);
    registry_ = std::make_unique<desktop::rpc::ServiceRegistry::Client>(*registryTransport_);
    registryTransport_->start();

    auto volumes = co_await open("volumes");
    auto vfs = co_await open("vfs");
    if (!volumes.valid() || !vfs.valid()) {
      co_return false;
    }

    volumesChannel_ = std::move(volumes);
    volumesTransport_ = std::make_unique<desktop::base::rpc::Client>(
        executor_, volumesChannel_.handle(), desktop::rpc::VolumeRegistry::kInterfaceId);
    volumes_ = std::make_unique<desktop::rpc::VolumeRegistry::Client>(*volumesTransport_);
    volumesTransport_->start();

    vfsChannel_ = std::move(vfs);
    vfsTransport_ = std::make_unique<desktop::base::rpc::Client>(executor_, vfsChannel_.handle(),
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
    co_return desktop::base::Channel(desktop::base::ChannelRef(opened.handles.service));
  }

  desktop::base::Executor &executor_;
  desktop::base::Channel registryChannel_;
  std::unique_ptr<desktop::base::rpc::Client> registryTransport_;
  std::unique_ptr<desktop::rpc::ServiceRegistry::Client> registry_;
  desktop::base::Channel volumesChannel_;
  std::unique_ptr<desktop::base::rpc::Client> volumesTransport_;
  std::unique_ptr<desktop::rpc::VolumeRegistry::Client> volumes_;
  desktop::base::Channel vfsChannel_;
  std::unique_ptr<desktop::base::rpc::Client> vfsTransport_;
  std::unique_ptr<desktop::rpc::Vfs::Client> vfs_;
};

// One partition's Block channel.
struct Disk {
  desktop::base::Channel channel;
  std::unique_ptr<desktop::base::rpc::Client> transport;
  std::unique_ptr<desktop::rpc::Block::Client> block;
  uint32_t blockSize = 0;

  Disk(desktop::base::Executor &executor, desktop::ChannelHandle handle, uint32_t size)
      : channel(desktop::base::ChannelRef(handle)), blockSize(size) {
    transport = std::make_unique<desktop::base::rpc::Client>(executor, channel.handle(),
                                                             desktop::rpc::Block::kInterfaceId);
    block = std::make_unique<desktop::rpc::Block::Client>(*transport);
    transport->start();
  }
};

// A buffer the size of one chunk, shared with the drivers by pageset and read here by mapping.
struct Buffer {
  desktop::base::Pageset pages;
  desktop::base::Vmar vmar;
  uint8_t *bytes = nullptr;

  Buffer()
      : pages(desktop::base::PagesetRef::create(kChunk)),
        vmar(desktop::base::Vmar::reserve(desktop::kCurrentAddressSpace, kChunk)) {
    pages.alloc(0, kChunk);
    bytes =
        reinterpret_cast<uint8_t *>(vmar.map(pages, kChunk, desktop::MemoryPermissions::kReadWrite,
                                             desktop::MemoryCache::kWriteBack, 0, vmar.start()));
  }
};

// Reads or writes `size` bytes at byte `offset` of a partition, retrying a short transfer for the
// remainder as the Block class allows.
desktop::base::Async<bool> transfer(Disk &disk, bool writing, uint64_t offset, uint64_t size,
                                    Buffer &buffer) {
  uint64_t done = 0;
  while (done < size) {
    auto first = (offset + done) / disk.blockSize;
    auto count = static_cast<uint32_t>((size - done) / disk.blockSize);
    auto share = buffer.pages.duplicate(desktop::PagesetRights::kAll);

    uint32_t transferred = 0;
    if (writing) {
      auto request = disk.block->writeRequest();
      request.setBlock(first);
      request.setCount(count);
      request.setOffset(done);
      request.handles.buffer = share.handle();
      auto sending = request.send();
      if (sending.sent()) {
        share.release();
      }
      auto answer = co_await sending;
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
      request.setOffset(done);
      request.handles.buffer = share.handle();
      auto sending = request.send();
      if (sending.sent()) {
        share.release();
      }
      auto answer = co_await sending;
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
              "sysinstall: no GPT partition is named \"%s\". Create one or two of at "
              "least %s from Linux, for example:\n"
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

  if (!free.empty()) {
    plan.slot = free.front();
  } else {
    plan.slot = slots.front();
    printf("Only one slot, which holds the installed build: the disk cannot boot until this "
           "install finishes.\n");
  }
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

// Copies the running system volume into the slot, then reads both back and compares them.
desktop::base::Async<bool> writeSlot(desktop::base::Executor &executor, Services &services,
                                     const Plan &plan) {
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
  Disk from(executor, opened.handles.volume, source->blockSize);

  auto claimRequest = services.volumes().claimRequest();
  claimRequest.setName(plan.slot->name.c_str());
  auto claimed = co_await claimRequest.send();
  if (!claimed.ok()) {
    fprintf(stderr, "sysinstall: claiming %s failed (%ld).\n", plan.slot->name.c_str(),
            static_cast<long>(claimed.status()));
    co_return false;
  }
  Disk to(executor, claimed.handles.volume, plan.slot->blockSize);

  Buffer reading;
  Buffer checking;
  auto total = plan.systemBytes;
  unsigned reported = 0;
  for (uint64_t at = 0; at < total; at += kChunk) {
    auto size = std::min<uint64_t>(kChunk, total - at);
    if (!co_await transfer(from, false, at, size, reading) ||
        !co_await transfer(to, true, at, size, reading)) {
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
    if (!co_await transfer(from, false, at, size, reading) ||
        !co_await transfer(to, false, at, size, checking)) {
      co_return false;
    }
    if (memcmp(reading.bytes, checking.bytes, size)) {
      fprintf(stderr, "sysinstall: %s reads back differently at byte %llu.\n",
              plan.slot->name.c_str(), static_cast<unsigned long long>(at));
      co_return false;
    }
  }
  printf("  read back and compared.\n");

  // Closing the claim returns the partition, and the VFS mounts what was written.
  to.transport->stop();
  from.transport->stop();
  co_return true;
}

// Writes the boot files into a new directory, then swaps it in for the installed one.
bool writeEsp(const Plan &plan, const Options &options, const std::string &commandLine) {
  std::vector<std::vector<uint8_t>> contents(std::size(kBootFiles));
  for (size_t index = 0; index < std::size(kBootFiles); ++index) {
    auto path = plan.bootFiles + "/" + kBootFiles[index];
    if (!readWhole(path, contents[index]) || contents[index].empty()) {
      fprintf(stderr, "sysinstall: reading %s failed.\n", path.c_str());
      return false;
    }
  }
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
    if (removable == plan.bootFiles) {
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

desktop::base::Task run(desktop::base::Executor &executor, const Options &options, int &result) {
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

  if (plan.bootFiles.empty()) {
    fprintf(stderr,
            "sysinstall: no FAT volume holds %s/Boot.img naming the running system "
            "volume, so there are no boot files to install. A network boot of this build "
            "provides them at /Volumes/BOOT.\n",
            kRemovableDirectory);
    executor.stop();
    co_return;
  }

  if (!choose(plan, options) || refuse(plan, options)) {
    executor.stop();
    co_return;
  }

  auto commandLine = options.commandLine ? *options.commandLine : desktop::base::commandLine();

  printf("Installing the build sealed %s from %s:\n", shortSeal(plan.runningSeal).c_str(),
         plan.bootFiles.c_str());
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
  fflush(stdout);

  if (options.dryRun) {
    printf("Nothing was written (--dry-run).\n");
    result = 0;
    executor.stop();
    co_return;
  }

  if (!co_await writeSlot(executor, services, plan) || !writeEsp(plan, options, commandLine)) {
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
  result = 0;
  executor.stop();
}

int usage(int status) {
  auto *out = status ? stderr : stdout;
  fprintf(out,
          "usage: sysinstall --list\n"
          "       sysinstall [--slot PARTUUID] [--command-line TEXT] [--removable] [--force]\n"
          "                  [--dry-run]\n"
          "Copies the running build onto a disk it can boot from: the system volume into a GPT\n"
          "partition named \"%s\", and the boot files into \\EFI\\DesktopOS\\ on that disk's\n"
          "EFI system partition.\n"
          "  --list          show every partition and what it holds, and write nothing\n"
          "  --slot GUID     write this partition, by its unique GUID, instead of a named slot\n"
          "  --command-line  the installed kernel command line; the running one by default\n"
          "  --removable     also write \\EFI\\BOOT\\, for a disk nothing else boots from\n"
          "  --force         overwrite a slot holding a volume that is not a system volume\n"
          "  --dry-run       say what would be written, and write nothing\n",
          kSlotName);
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

  desktop::base::Executor executor;
  if (!executor.valid()) {
    fprintf(stderr, "sysinstall: could not create an executor.\n");
    return 1;
  }

  int result = 1;
  executor.spawn(run(executor, options, result));
  executor.run();
  return result;
}
