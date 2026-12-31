#pragma once
#include <base/rpc/client.h>
#include <cstdint>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::ui::files {

// The path of something named `name` in a folder.
std::string below(const std::string &folder, std::string_view name);

// Goes over a folder and everything below it, for a thread that may wait, as finding files and
// measuring folders do. Folders are read through their own channels rather than the C library,
// which gives no sizes or times with the names and walks each path from the root. Links are not
// followed.
class FolderWalk {
public:
  struct Visit {
    // Whether to go no further.
    std::function<bool()> over;
    // Something in a folder; answers whether to go into it, where it is a folder.
    std::function<bool(const std::string &folder, const ::DirectoryEntry::Reader &entry)> entry;
    // Every name in a folder has been given, and those in the folders among them come next.
    std::function<void()> read;
    // A folder could not be read, whole or at all.
    std::function<void()> unread;
  };

  explicit FolderWalk(Visit visit) : visit_(std::move(visit)) {}
  FolderWalk(const FolderWalk &) = delete;
  FolderWalk &operator=(const FolderWalk &) = delete;

  // Opens the namespace, which has to come first; false when it cannot be.
  bool open();
  rpc::Directory::Client &root() { return *root_; }
  uint64_t device() const { return device_; }

  // Goes over what is in `path`. It stays on the volume it began on, but from the namespace's own
  // top folder goes into the volumes mounted there.
  void over(const std::string &path);

private:
  // A folder on the way to the one being read: its channel, which the folders in it are opened
  // from, and those still to go into.
  struct Level {
    std::string path;
    uint64_t device = 0;
    std::unique_ptr<base::rpc::Client> transport; // null for the root
    std::unique_ptr<rpc::Directory::Client> opened;
    rpc::Directory::Client *directory = nullptr;
    std::vector<std::string> folders;
    size_t next = 0;
  };
  static Level level(std::string path, uint64_t device, base::Channel channel);
  void read(Level &level);

  Visit visit_;
  std::unique_ptr<base::rpc::Client> transport_;
  std::unique_ptr<rpc::Directory::Client> root_;
  uint64_t device_ = 0;
};
} // namespace desktop::ui::files
