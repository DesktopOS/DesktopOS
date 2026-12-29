/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Disks, partitions and what they hold
 *   Desktop Setup Library
 **********************************************************/
#pragma once
#include "report.h"

#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <volume.capnp.h>
#include <volume.rpc.h>

// A connection to the partition layer and the VFS, a survey of every partition and what is mounted
// from it, and transfers through a partition's Block channel, which the rest of the library is
// built on. See library/setup/README.md.
namespace desktop::setup {

// One volume the VFS knows: a mount, or a system volume that is not the running one, which has no
// path and so an empty target (Vfs.spareSystems).
struct Mount {
  std::string target;
  std::string source;
  std::string format;
  std::string label;
  std::string identifier;
  std::string seal;
  bool readOnly = false;

  // Marked as a user volume, which the next boot may link /User to without user=; see
  // services/storage.md#marking-a-user-volume.
  bool userVolume = false;

  // The bytes a FAT one in an EFI system partition has free, unless they could not be read.
  std::optional<uint64_t> free;

  // Where it is, as a line about a partition ends: " at /Volumes/Backup", or nothing without a
  // path.
  std::string where() const { return target.empty() ? std::string() : " at " + target; }
};

// One disk, as the partition layer describes it.
struct Disk {
  std::string name;
  ::Medium medium = ::Medium::UNKNOWN;
  std::string model;
  uint32_t blockSize = 0;
  uint64_t blockCount = 0;
  bool readOnly = false;
  ::Scheme scheme = ::Scheme::UNKNOWN;

  // The blocks partitions can take, [firstUsable, endUsable), and which table this was read from,
  // for changing it (partition.h).
  uint64_t firstUsable = 0;
  uint64_t endUsable = 0;
  uint64_t table = 0;

  // It has one of Apple's partitions, so only macOS may change its table
  // (services/storage.md#a-macs-disk).
  bool apple = false;

  uint64_t bytes() const { return blockCount * blockSize; }
};

// One partition, as the partition layer describes it, and the volume the VFS found on it.
struct Partition {
  std::string name;
  std::string disk;
  ::Medium medium = ::Medium::UNKNOWN;
  bool gpt = false;
  uint64_t firstBlock = 0;
  uint64_t blockCount = 0;
  uint32_t blockSize = 0;
  uint8_t mbrType = 0;
  std::string typeGuid;
  std::string uniqueGuid;
  std::string label;
  bool readOnly = false;
  const Mount *mount = nullptr;

  uint64_t bytes() const { return blockCount * blockSize; }
};

// What the machine has. The pointers, and those of its partitions, are into `mounts`, which is not
// changed once surveyed, so a survey can be moved but not copied.
struct Survey {
  Survey() = default;
  Survey(Survey &&) = default;
  Survey &operator=(Survey &&) = default;
  Survey(const Survey &) = delete;
  Survey &operator=(const Survey &) = delete;

  std::vector<Mount> mounts;
  std::vector<Disk> disks;
  std::vector<Partition> partitions;

  // What /Desktop and /User are mounted from, if anything.
  const Mount *system = nullptr;
  const Mount *user = nullptr;
};

// The EFI system partition's GPT type.
inline constexpr const char *kEspType = "c12a7328-f81f-11d2-ba4b-00a0c93ec93b";

std::string lower(std::string text);
bool sameText(std::string_view left, std::string_view right);
const char *mediumName(::Medium medium);
std::string sizeText(uint64_t bytes);

// Reads a size a person typed, such as 512M, 512 MB or 100 GB, in the powers of 1024 sizeText()
// shows. False for anything else, and for zero.
bool parseSize(std::string_view text, uint64_t &into);

// The FAT service names its format by width, as FAT32 is.
bool isFat(const Mount &mount);

// A connection to the partition layer and the VFS, each on its own channel, on one executor, and
// where what is done through it is reported.
class Services {
public:
  Services(base::Executor &executor, Report &report) : executor_(executor), report_(report) {}

  base::Async<bool> connect();

  rpc::VolumeRegistry::Client &volumes() { return *volumes_; }
  rpc::Vfs::Client &vfs() { return *vfs_; }
  base::Executor &executor() { return executor_; }
  Report &report() { return report_; }

private:
  base::Async<base::Channel> open(const char *name);

  base::Executor &executor_;
  Report &report_;
  std::unique_ptr<base::rpc::Client> registryTransport_;
  std::unique_ptr<rpc::ServiceRegistry::Client> registry_;
  std::unique_ptr<base::rpc::Client> volumesTransport_;
  std::unique_ptr<rpc::VolumeRegistry::Client> volumes_;
  std::unique_ptr<base::rpc::Client> vfsTransport_;
  std::unique_ptr<rpc::Vfs::Client> vfs_;
};

// Every volume, disk and partition, which partition each volume is on, and which are /Desktop and
// /User.
base::Async<bool> survey(Services &services, Survey &into);

// The partition that a partition layer name such as `volume/2`, the unique GUID of a GPT
// partition, or the path of a mount point names. Null if none is.
const Partition *find(const Survey &survey, std::string_view named);

// The disk with a name such as `block/0`. Null if none has it.
const Disk *findDisk(const Survey &survey, std::string_view named);

// The partitions on a disk, in the order of their blocks.
std::vector<const Partition *> partitionsOf(const Survey &survey, const Disk &disk);

// The volume the VFS finds on `was` once a claim on it is closed. The partition comes back under a
// new name, so it is found by where it is on its disk. Null if the VFS finds none within thirty
// seconds.
base::Async<std::unique_ptr<Mount>> mountedAgain(Services &services, const Partition &was);

// One partition's Block channel.
struct Blocks {
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Block::Client> block;
  uint32_t blockSize = 0;
  Report &report;

  Blocks(Services &services, base::Channel channel, uint32_t size);
};

// A buffer lent by a partition's block driver and mapped here. A transfer names a buffer its own
// connection was lent, so copying from one partition to another goes through this process. See
// drivers/block.capnp.
struct Buffer {
  uint32_t id = 0;
  size_t size = 0;
  base::Pageset pages;
  base::Vmar vmar;
  uint8_t *bytes = nullptr;
};

// Borrows a buffer of `size` bytes from `disk`. Null, reported, if it would not lend one.
base::Async<std::unique_ptr<Buffer>> borrow(Blocks &disk, size_t size);

// Reads or writes `size` bytes at byte `offset` of a partition, retrying a short transfer for the
// remainder as the Block class allows. `buffer` is one `disk` lent, and both are multiples of its
// block size.
base::Async<bool> transfer(Blocks &disk, bool writing, uint64_t offset, uint64_t size,
                           const Buffer &buffer);

// Makes what was written to a partition last.
base::Async<bool> flush(Blocks &disk, const std::string &name);

// Tells the device the blocks from `first` to `end` hold nothing worth keeping. True if all of
// them were discarded. A device that cannot discard refuses, which is no failure and is not
// reported; any other refusal is.
base::Async<bool> discard(Blocks &disk, uint64_t first, uint64_t end);
} // namespace desktop::setup
