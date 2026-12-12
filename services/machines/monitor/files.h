/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The host's folders shared with the guest
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include "virtio.h"
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace desktop::machines::monitor::virtio {

inline constexpr uint32_t kFiles = 26;

// A folder of the host's that Linux sees at the same path, and whether Linux may change what is in
// it.
struct SharedFolder {
  std::string path;
  bool write = false;
};

class FileServer;

// The folders a person shared with Linux, as a virtio file system: Linux's FUSE client asks, and
// each request is answered from the host's file at the same path. Above the folders is a tree of
// directories, from the root through /User and /Volumes, holding only the names that lead to them.
// Requests are taken under the machine's lock and carried out outside it, on a thread of the
// device's own. See services/machines.md#shared-folders.
class Files : public Device {
public:
  Files(Memory &memory, std::function<void()> raise, std::mutex &lock,
        std::vector<SharedFolder> folders);
  ~Files() override;

  // Starts the thread.
  void start();

  // Shares `folders` in place of those shared before, from the next request on. What is no longer
  // shared goes missing to what Linux looks up next, while what it holds open stays open.
  void share(std::vector<SharedFolder> folders);

protected:
  void notified(unsigned queue) override;
  void reset() override;
  uint32_t configuration(uint64_t offset, unsigned size) override;

private:
  void serve();

  std::mutex &lock_;
  std::unique_ptr<FileServer> server_;

  // Under lock_: whether the driver has made requests available since the thread last looked, and
  // how many times it has reset the device, which drops what was taken before and what Linux held.
  std::condition_variable wake_;
  bool pending_ = false;
  uint64_t resets_ = 0;
};
} // namespace desktop::machines::monitor::virtio
