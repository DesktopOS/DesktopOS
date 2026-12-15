/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The guest's disk
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "virtio.h"
#include <base/channel.h>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>

namespace desktop::base::rpc {
class Client;
}

namespace desktop::vms::worker::virtio {

inline constexpr uint32_t kBlock = 2;

// Linux's disk, a file of the host's: a virtio block device of 4 KB blocks. Requests are taken
// under the machine's lock and carried out outside it, on a thread of the device's own, so a
// processor never waits on the host's files: a read or write at the same offset in the file, a
// flush as fsync, and a discard or a range to zero as a hole punched in the file. See
// services/vms.md#the-disk.
class Disk : public Device {
public:
  // `file` is open to read and write, and is the disk's from here on. `holes` is a File channel on
  // it, invalid where no holes are punched: discards are then not offered, and zeroes are written.
  Disk(Memory &memory, std::function<void()> raise, std::mutex &lock, int file, uint64_t size,
       base::Channel holes);
  ~Disk() override;

  // Starts the thread.
  void start();

  // The disk's file.
  int file() const { return file_; }

  bool save(Saved &saved) override;
  bool load(Loaded &loaded) override;
  bool settle(std::unique_lock<std::mutex> &held) override;

protected:
  void notified(unsigned queue) override;
  void reset() override;
  uint32_t configuration(uint64_t offset, unsigned size) override;

private:
  void serve();

  // Carries out a request outside the machine's lock, and says how many bytes it wrote into the
  // chain, its status last.
  uint32_t carry(Chain &chain);
  uint8_t fetch(Chain &chain, uint64_t offset, size_t length);
  uint8_t store(const Chain &chain, uint64_t offset, size_t length);
  uint8_t clear(const Chain &chain, bool zero);
  // Makes [offset, offset + length) read as zeroes, punching a hole where it can, or with `zero`
  // writing zeroes where it cannot. False if a write failed.
  bool punch(uint64_t offset, uint64_t length, bool zero);
  // Has the host write out what Linux has written, and waits for it, where the file has a channel.
  void writeOut();

  std::mutex &lock_;
  int file_;
  uint64_t size_;
  std::unique_ptr<base::rpc::Client> holes_;

  // Under lock_: whether the driver has made requests available since the thread last looked, and
  // how many times it has reset the device, which drops what was taken before.
  std::condition_variable wake_;
  bool pending_ = false;
  uint64_t resets_ = 0;

  // Under lock_: whether the thread waits for requests, which it says on settled_.
  bool waiting_ = false;
  std::condition_variable settled_;

  // The thread's buffer, through which every byte passes between the chain and the file.
  std::vector<uint8_t> buffer_;

  // The thread's count of bytes written since the host was last asked to write them out. Linux
  // writes as fast as the host's memory takes them, and a page not yet written out cannot be
  // reclaimed.
  uint64_t unwritten_ = 0;
};
} // namespace desktop::vms::worker::virtio
