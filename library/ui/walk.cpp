#include "walk.h"
#include <base/vfs.h>
#include <utility>

// Reading folders below one. See library/ui/files.md#searching.
namespace desktop::ui::files {

std::string below(const std::string &folder, std::string_view name) {
  auto path = folder == "/" ? std::string() : folder;
  return path.append("/").append(name);
}

bool FolderWalk::open() {
  base::Channel channel;
  if (vfs::openRoot(channel, device_) != SystemCallError::kSuccess) {
    return false;
  }
  transport_ =
      std::make_unique<base::rpc::Client>(std::move(channel), rpc::Directory::kInterfaceId);
  root_ = std::make_unique<rpc::Directory::Client>(*transport_);
  return true;
}

// Each folder's own entries come before what is in the folders among them.
void FolderWalk::over(const std::string &path) {
  std::vector<Level> levels;
  if (path == "/") {
    levels.push_back({.path = path, .device = device_, .directory = root_.get()});
  } else {
    auto opened = vfs::openPath(*root_, path, device_);
    if (!opened.directory.valid()) {
      visit_.unread();
      return;
    }
    levels.push_back(level(path, opened.device, std::move(opened.directory)));
  }
  read(levels.back());
  while (!levels.empty() && !visit_.over()) {
    auto &at = levels.back();
    if (at.next == at.folders.size()) {
      levels.pop_back();
      continue;
    }
    const auto &name = at.folders[at.next++];
    auto request = at.directory->openDirectoryRequest();
    request.setName(name.c_str());
    auto answer = request.send().wait();
    if (!answer.ok()) {
      // One that has gone since it was listed holds nothing.
      if (answer.status() != SystemCallError::kNotFound) {
        visit_.unread();
      }
      continue;
    }
    auto device = answer.results().getDevice() ? answer.results().getDevice() : at.device;
    if (device != at.device && at.path != "/") {
      continue;
    }
    auto within = level(below(at.path, name), device, answer.handles.directory.take());
    read(within);
    levels.push_back(std::move(within));
  }
}

FolderWalk::Level FolderWalk::level(std::string path, uint64_t device, base::Channel channel) {
  Level level{.path = std::move(path), .device = device};
  level.transport =
      std::make_unique<base::rpc::Client>(std::move(channel), rpc::Directory::kInterfaceId);
  level.opened = std::make_unique<rpc::Directory::Client>(*level.transport);
  level.directory = level.opened.get();
  return level;
}

void FolderWalk::read(Level &level) {
  for (uint32_t cursor = 0; !visit_.over();) {
    auto request = level.directory->listRequest();
    request.setCursor(cursor);
    auto answer = request.send().wait();
    if (!answer.ok()) {
      visit_.unread();
      break;
    }
    for (auto entry : answer.results().getEntries()) {
      if (visit_.entry(level.path, entry) && entry.getKind() == ::Kind::DIRECTORY) {
        level.folders.push_back(entry.getName().cStr());
      }
    }
    cursor = answer.results().getNext();
    if (!answer.results().getMore()) {
      break;
    }
  }
  if (visit_.read) {
    visit_.read();
  }
}
} // namespace desktop::ui::files
