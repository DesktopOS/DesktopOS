/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The host's folders shared with the guest
 *   Desktop VM Manager
 **********************************************************/
#pragma once
#include "virtio.h"
#include "watcher.h"
#include "window.h"
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace desktop::vms::worker::virtio {

inline constexpr uint32_t kFiles = 26;

// A folder of the host's that Linux sees at the same path, and whether Linux may change what is in
// it; or a single file, which Linux may then make where it is not there.
struct SharedFolder {
  std::string path;
  bool write = false;
  bool file = false;
};

class FileServer;

// The folders a person shared with Linux, as a virtio file system: Linux's FUSE client asks, and
// each request is answered from the host's file at the same path. Above the folders is a tree of
// directories, from the root through /User and /Volumes, holding only the names that lead to them.
// Requests are taken under the machine's lock and carried out outside it, on a thread of the
// device's own. With a `window`, Linux maps large files into it rather than reading copies. See
// services/vms.md#shared-folders.
class Files : public Device {
public:
  Files(Memory &memory, std::function<void()> raise, std::mutex &lock,
        std::vector<SharedFolder> folders, Window *window);
  ~Files() override;

  // Starts the thread.
  void start();

  // Shares `folders` in place of those shared before, from the next request on. What is no longer
  // shared goes missing to what Linux looks up next, while what it holds open stays open.
  void share(std::vector<SharedFolder> folders);

  // How to send the agent the changes on the host it is to make in Linux: `tell` sends a message,
  // and is called on the device's thread without the machine's lock.
  void tellWith(std::function<bool(const std::string &)> tell);

  // The agent's thread that makes them, by its ID in Linux, as Hello gives it, and that it made the
  // changes Changes `batch` sent. Called with the machine's lock held.
  void replayer(uint32_t thread);
  void replayed(uint32_t batch);

  // A saved guest keeps what Linux holds in the shared folders, whose files a resumed guest's
  // worker opens again by their paths (services/vms.md#saved-guests).
  bool save(Saved &saved) override;
  bool load(Loaded &loaded) override;
  bool settle(std::unique_lock<std::mutex> &held) override;

protected:
  void notified(unsigned queue) override;
  void reset() override;
  uint32_t configuration(uint64_t offset, unsigned size) override;
  bool sharedMemory(uint32_t id, uint64_t &address, uint64_t &length) const override;

private:
  void serve();

  std::mutex &lock_;
  Window *window_;
  std::unique_ptr<FileServer> server_;

  // Under lock_: whether the driver has made requests available since the thread last looked, and
  // how many times it has reset the device, which drops what was taken before and what Linux held.
  // Then what the watcher and the agent said since.
  std::condition_variable wake_;
  bool pending_ = false;
  uint64_t resets_ = 0;
  std::vector<DirectoryEvent> events_;
  std::optional<uint32_t> replayer_;
  std::vector<uint32_t> replayed_;

  // Under lock_: whether the thread waits for something to do, which it says on settled_.
  bool waiting_ = false;
  std::condition_variable settled_;
};
} // namespace desktop::vms::worker::virtio
