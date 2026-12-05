/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Partitions
 *   Desktop System Utilities
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/rpc/client.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string>
#include <string_view>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <volume.capnp.h>
#include <volume.rpc.h>

// What the programs that write partitions whole share: a connection to the partition layer and the
// VFS, a survey of every partition and what is mounted from it, and transfers through a partition's
// Block channel. sysinstall and mkdesktopfs compile it. Each names itself, as `program`, at the
// start of what it reports here.
namespace desktop::partitions {

// One mount, as the VFS lists it.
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
};

// One partition, as the partition layer describes it, and what is mounted from it.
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
  const Mount *mount = nullptr;

  uint64_t bytes() const { return blockCount * blockSize; }
};

// What the machine has. The pointers are into `mounts`, which is not changed once surveyed.
struct Survey {
  std::vector<Mount> mounts;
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

// The FAT service names its format by width, as FAT32 is.
bool isFat(const Mount &mount);

// A connection to the partition layer and the VFS, each on its own channel, on one executor.
class Services {
public:
  Services(base::Executor &executor, const char *program)
      : executor_(executor), program_(program) {}

  base::Async<bool> connect();

  rpc::VolumeRegistry::Client &volumes() { return *volumes_; }
  rpc::Vfs::Client &vfs() { return *vfs_; }
  base::Executor &executor() { return executor_; }
  const char *program() const { return program_; }

private:
  base::Async<base::Channel> open(const char *name);

  base::Executor &executor_;
  const char *program_;
  std::unique_ptr<base::rpc::Client> registryTransport_;
  std::unique_ptr<rpc::ServiceRegistry::Client> registry_;
  std::unique_ptr<base::rpc::Client> volumesTransport_;
  std::unique_ptr<rpc::VolumeRegistry::Client> volumes_;
  std::unique_ptr<base::rpc::Client> vfsTransport_;
  std::unique_ptr<rpc::Vfs::Client> vfs_;
};

// Every mount and every partition, which partition each mount is of, and which are /Desktop and
// /User.
base::Async<bool> survey(Services &services, Survey &into);

// Prints a table of the partitions and what they hold. `roles` adds a program's own notes to a
// partition's line, each written as " [note]".
void printPartitions(const Survey &survey,
                     const std::function<std::string(const Partition &)> &roles = {});

// The partition that a partition layer name such as `volume/2`, the unique GUID of a GPT
// partition, or the path of a mount point names. Null if none is.
const Partition *find(const Survey &survey, std::string_view named);

// The mount the VFS makes of `was` once a claim on it is closed. The partition comes back under a
// new name, so it is found by where it is on its disk. Null if nothing is mounted from it after
// `attempts` tries `pause` nanoseconds apart.
base::Async<std::unique_ptr<Mount>> mountedAgain(Services &services, const Partition &was,
                                                 unsigned attempts, long pause);

// One partition's Block channel.
struct Disk {
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Block::Client> block;
  uint32_t blockSize = 0;
  const char *program = nullptr;

  Disk(base::Executor &executor, base::Channel channel, uint32_t size, const char *program);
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

// Borrows a buffer of `size` bytes from `disk`. Null, said why, if it would not lend one.
base::Async<std::unique_ptr<Buffer>> borrow(Disk &disk, size_t size);

// Reads or writes `size` bytes at byte `offset` of a partition, retrying a short transfer for the
// remainder as the Block class allows. `buffer` is one `disk` lent, and both are multiples of its
// block size.
base::Async<bool> transfer(Disk &disk, bool writing, uint64_t offset, uint64_t size,
                           const Buffer &buffer);

// Tells the device the blocks from `first` to `end` hold nothing worth keeping. True if all of
// them were discarded. A device that cannot discard refuses, which is no failure and is not
// reported; any other refusal is.
base::Async<bool> discard(Disk &disk, uint64_t first, uint64_t end);
} // namespace desktop::partitions
