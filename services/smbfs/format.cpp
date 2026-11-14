/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A share as a file system format
 *   Desktop SMB File System
 **********************************************************/
#include "format.h"

#include <algorithm>
#include <base/log.h>
#include <optional>
#include <string.h>

namespace desktop::smbfs {
namespace {

// Handles kept open for reading at once.
constexpr size_t kHandles = 32;

// SMB keeps no POSIX modes, only a read-only attribute, which a file system with one owner reads as
// FAT's are read: everything may be run, and a read-only file not written. See
// services/files.md#permissions.
uint16_t modeOf(const smb::Attributes &attributes) {
  return (!attributes.directory() && (attributes.attributes & smb::kAttributeReadOnly)) ? 0555
                                                                                        : 0755;
}

// What reading through a kept handle answers once the handle is no longer good, after which it is
// opened again.
bool stale(smb::Status status) {
  return (status == smb::kFileClosed) || (status == smb::kInvalidHandle) ||
         (status == smb::kDeletePending);
}
} // namespace

ShareFormat::ShareFormat(base::Executor &executor, std::shared_ptr<smb::Tree> tree,
                         std::string label, std::string identifier)
    : tree_(std::move(tree)), label_(std::move(label)), identifier_(std::move(identifier)),
      opening_(executor) {}

ShareFormat::~ShareFormat() = default;

base::Async<bool> ShareFormat::probe(filesystem::Reader &) {
  smb::Open open;
  open.access = smb::kReadAttributes | smb::kSynchronize;
  open.options = smb::kDirectoryFile;
  smb::Opened opened;
  if (auto status = co_await tree_->create(open, opened)) {
    base::logError("Opening the root of %s failed: 0x%08x.", identifier_.c_str(),
                   static_cast<unsigned>(status));
    co_return false;
  }
  uint64_t id = 0;
  (void)co_await tree_->identity(opened.id, id);
  (void)co_await tree_->close(opened.id);
  root_ = id ? id : nextMadeUp_++;
  nodes_[root_] = Node{0, std::string()};
  co_return true;
}

bool ShareFormat::pathOf(filesystem::Inode inode, std::string &into) const {
  into.clear();
  // Bounded, so a cycle a server's identifiers could make ends rather than loops.
  for (int depth = 0; depth < 4096; ++depth) {
    if (inode == root_) {
      return true;
    }
    auto found = nodes_.find(inode);
    if (found == nodes_.end()) {
      return false;
    }
    into = into.empty() ? found->second.name : found->second.name + "/" + into;
    inode = found->second.parent;
  }
  return false;
}

filesystem::Inode ShareFormat::inodeOf(uint64_t fileId, filesystem::Inode parent,
                                       const std::string &name) {
  filesystem::Inode inode = fileId;
  if (!inode || (inode == root_)) {
    auto key = std::to_string(parent) + "/" + name;
    auto known = madeUp_.find(key);
    inode = (known != madeUp_.end()) ? known->second : (madeUp_[key] = nextMadeUp_++);
  }
  nodes_[inode] = Node{parent, name};
  return inode;
}

base::Async<bool> ShareFormat::list(filesystem::Reader &, filesystem::Inode directory,
                                    std::vector<filesystem::Entry> &into) {
  std::string path;
  if (!pathOf(directory, path)) {
    co_return false;
  }
  smb::Open open;
  open.path = path;
  open.access = smb::kReadData | smb::kReadAttributes | smb::kSynchronize;
  open.options = smb::kDirectoryFile;
  smb::Opened opened;
  if (co_await tree_->create(open, opened)) {
    co_return false;
  }
  std::vector<smb::Entry> listed;
  auto status = co_await tree_->list(opened.id, listed);
  (void)co_await tree_->close(opened.id);
  if (status) {
    co_return false;
  }

  into.clear();
  into.reserve(listed.size());
  std::vector<filesystem::Inode> changed;
  for (const auto &found : listed) {
    filesystem::Entry entry;
    entry.name = found.name;
    entry.inode = inodeOf(found.fileId, directory, found.name);
    entry.kind =
        found.attributes.directory() ? filesystem::Kind::kDirectory : filesystem::Kind::kFile;
    entry.size = found.attributes.directory() ? 0 : found.attributes.size;
    entry.mode = modeOf(found.attributes);
    entry.modified = smb::unixSeconds(found.attributes.written);

    // A kept handle to a file the listing describes otherwise may read what is no longer there.
    for (const auto &[inode, handle] : handles_) {
      if ((inode == entry.inode) && ((handle.size != found.attributes.size) ||
                                     (handle.written != found.attributes.written))) {
        changed.push_back(inode);
      }
    }
    into.push_back(std::move(entry));
  }
  for (auto inode : changed) {
    (void)co_await drop(inode);
  }
  co_return true;
}

base::Async<filesystem::Extent> ShareFormat::extent(filesystem::Reader &, filesystem::Inode,
                                                    uint64_t, filesystem::ExtentUse) {
  // Never asked: a format that moves bytes itself is read through fetch().
  co_return filesystem::Extent{};
}

base::Async<std::optional<ShareFormat::Handle>> ShareFormat::handle(filesystem::Inode file) {
  auto held = co_await opening_.lock();
  for (auto at = handles_.begin(); at != handles_.end(); ++at) {
    if (at->first == file) {
      handles_.splice(handles_.begin(), handles_, at);
      co_return handles_.front().second;
    }
  }

  std::string path;
  if (!pathOf(file, path)) {
    co_return std::nullopt;
  }
  smb::Open open;
  open.path = path;
  open.access = smb::kReadData | smb::kReadAttributes | smb::kSynchronize;
  open.options = smb::kNonDirectoryFile;
  smb::Opened opened;
  if (auto status = co_await tree_->create(open, opened)) {
    base::logDebug("Opening %s on %s failed: 0x%08x.", path.c_str(), identifier_.c_str(),
                   static_cast<unsigned>(status));
    co_return std::nullopt;
  }
  handles_.emplace_front(file,
                         Handle{opened.id, opened.attributes.size, opened.attributes.written});
  while (handles_.size() > kHandles) {
    auto victim = handles_.back().second.id;
    handles_.pop_back();
    (void)co_await tree_->close(victim);
  }
  co_return handles_.front().second;
}

base::Async<bool> ShareFormat::drop(filesystem::Inode file) {
  for (auto at = handles_.begin(); at != handles_.end(); ++at) {
    if (at->first == file) {
      auto id = at->second.id;
      handles_.erase(at);
      (void)co_await tree_->close(id);
      co_return true;
    }
  }
  co_return false;
}

base::Async<bool> ShareFormat::fetch(filesystem::Reader &, filesystem::Inode file, uint64_t offset,
                                     uint64_t length, uint8_t *into) {
  auto most = tree_->session()->connection()->maxRead();
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto kept = co_await handle(file);
    if (!kept) {
      co_return false;
    }
    smb::Status status = smb::kSuccess;
    for (uint64_t done = 0; done < length;) {
      smb::Bytes data;
      auto want = static_cast<uint32_t>(std::min<uint64_t>(length - done, most));
      status = co_await tree_->read(kept->id, offset + done, want, data);
      if (status || data.empty()) {
        break;
      }
      auto taken = std::min<uint64_t>(data.size(), length - done);
      memcpy(into + done, data.data(), taken);
      done += taken;
    }
    // Reading past the end answers kEndOfFile, and the buffer is already zero there.
    if (!status || (status == smb::kEndOfFile)) {
      co_return true;
    }
    if (!stale(status)) {
      base::logWarning("Reading %llu bytes of a file on %s failed: 0x%08x.",
                       static_cast<unsigned long long>(length), identifier_.c_str(),
                       static_cast<unsigned>(status));
      co_return false;
    }
    (void)co_await drop(file);
  }
  co_return false;
}

base::Async<bool> ShareFormat::space(filesystem::Reader &, filesystem::Space &into) {
  smb::Open open;
  open.access = smb::kReadAttributes | smb::kSynchronize;
  open.options = smb::kDirectoryFile;
  smb::Opened opened;
  if (co_await tree_->create(open, opened)) {
    co_return false;
  }
  smb::Space space;
  auto status = co_await tree_->space(opened.id, space);
  (void)co_await tree_->close(opened.id);
  if (status) {
    co_return false;
  }
  into.blockSize = uint64_t{space.sectorsPerUnit} * space.bytesPerSector;
  into.totalBlocks = space.totalUnits;
  into.freeBlocks = space.availableUnits;
  co_return into.blockSize != 0;
}

base::Async<bool> ShareFormat::closeAll() {
  while (!handles_.empty()) {
    auto id = handles_.front().second.id;
    handles_.pop_front();
    (void)co_await tree_->close(id);
  }
  co_return true;
}
} // namespace desktop::smbfs
