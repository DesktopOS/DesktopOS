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
#include <base/timer.h>
#include <filesystem/mode.h>
#include <filesystem/name.h>
#include <optional>
#include <stdio.h>
#include <string.h>
#include <string_view>

namespace desktop::smbfs {
namespace {

// Handles kept open at once.
constexpr size_t kHandles = 32;

// How long a lost connection is tried again for, and how long after that requests fail at once
// before it is tried again. Requests wait through the tries, so the first bounds how long a server
// that has gone holds up whatever is reading, writing or shutting down.
constexpr auto kRelinkFor = std::chrono::seconds(20);
constexpr auto kRelinkAfter = std::chrono::seconds(10);

// What a removed file something still has is renamed to, in its directory, until release() deletes
// it: SMB keeps a name until its last handle closes. Listings hide such names.
constexpr std::string_view kRemovedPrefix = ".smbfs-removed-";

constexpr uint32_t kReading = smb::kReadData | smb::kReadAttributes | smb::kSynchronize;
constexpr uint32_t kWriting = kReading | smb::kWriteData | smb::kAppendData | smb::kWriteAttributes;
constexpr uint32_t kRemoving = smb::kDelete | smb::kReadAttributes | smb::kSynchronize;

// The most one WRITE carries, whatever the server allows.
constexpr uint32_t kWriteChunk = 1024 * 1024;

// SMB keeps no POSIX modes, only a read-only attribute, which a file system with one owner reads as
// FAT's are read: everything may be run, and a read-only file not written. See
// services/files.md#permissions.
uint16_t modeOf(bool directory, uint32_t attributes) {
  return (!directory && (attributes & smb::kAttributeReadOnly)) ? 0555 : 0755;
}

// What using a kept handle answers once the handle is no longer good, after which it is opened
// again.
bool stale(smb::Status status) {
  return (status == smb::kFileClosed) || (status == smb::kInvalidHandle) ||
         (status == smb::kDeletePending);
}

std::string joined(const std::string &directory, const std::string &name) {
  return directory.empty() ? name : directory + "/" + name;
}
} // namespace

ShareFormat::ShareFormat(base::Executor &executor, std::shared_ptr<smb::Tree> tree,
                         Reconnect reconnect, std::string label, std::string identifier)
    : executor_(executor), tree_(std::move(tree)), reconnect_(std::move(reconnect)),
      relinking_(executor), label_(std::move(label)), identifier_(std::move(identifier)),
      opening_(executor) {}

ShareFormat::~ShareFormat() = default;

bool ShareFormat::hidden(const std::string &name) { return name.starts_with(kRemovedPrefix); }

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
  filesystem::Entry root;
  root.inode = root_;
  root.kind = filesystem::Kind::kDirectory;
  root.mode = filesystem::kDirectoryMode;
  entries_[root_] = root;

  // Writable as far as the server lets this session write the share.
  readOnly_ = !(tree_->maximalAccess() & (smb::kWriteData | smb::kAppendData));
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
    if ((found == nodes_.end()) || found->second.name.empty()) {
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

std::optional<filesystem::Inode> ShareFormat::named(filesystem::Inode directory,
                                                    const std::string &name) const {
  for (const auto &[inode, node] : nodes_) {
    if ((node.parent == directory) && filesystem::sameName(node.name, name)) {
      return inode;
    }
  }
  return std::nullopt;
}

filesystem::Entry ShareFormat::known(filesystem::Inode inode) const {
  filesystem::Entry entry;
  if (auto found = entries_.find(inode); found != entries_.end()) {
    entry = found->second;
  }
  if (auto node = nodes_.find(inode); node != nodes_.end()) {
    entry.name = node->second.name;
  }
  entry.inode = inode;
  if (auto owing = owed_.find(inode); owing != owed_.end()) {
    entry.size = owing->second.length.value_or(entry.size);
    entry.modified = owing->second.modified.value_or(entry.modified);
  }
  return entry;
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
  std::vector<smb::Entry> listed;
  for (int attempt = 0;; ++attempt) {
    auto seen = generation_;
    auto tree = tree_;
    smb::Opened opened;
    auto status = co_await tree->create(open, opened);
    if (!status) {
      status = co_await tree->list(opened.id, listed);
      (void)co_await tree->close(opened.id);
    }
    if (!status) {
      break;
    }
    if (attempt || !lost(status) || !co_await relink(seen)) {
      co_return false;
    }
  }

  into.clear();
  into.reserve(listed.size());
  std::vector<filesystem::Inode> changed;
  for (const auto &found : listed) {
    if (hidden(found.name)) {
      continue;
    }
    filesystem::Entry entry;
    entry.name = found.name;
    entry.inode = inodeOf(found.fileId, directory, found.name);
    auto isDirectory = found.attributes.directory();
    entry.kind = isDirectory ? filesystem::Kind::kDirectory : filesystem::Kind::kFile;
    entry.size = isDirectory ? 0 : found.attributes.size;
    entry.mode = modeOf(isDirectory, found.attributes.attributes);
    entry.modified = smb::unixSeconds(found.attributes.written);
    entries_[entry.inode] = entry;

    // A kept handle to a file the listing describes otherwise may read what is no longer there.
    // One owing the server a length or time is this machine's own change, which the listing has
    // not caught up with.
    if (!owed_.count(entry.inode)) {
      for (const auto &[inode, handle] : handles_) {
        if ((inode == entry.inode) && handle.flushed &&
            ((handle.size != found.attributes.size) ||
             (handle.written != found.attributes.written))) {
          changed.push_back(inode);
        }
      }
    }
    into.push_back(known(entry.inode));
  }
  for (auto inode : changed) {
    (void)co_await drop(inode);
  }
  co_return true;
}

base::Async<filesystem::Extent> ShareFormat::extent(filesystem::Reader &, filesystem::Inode,
                                                    uint64_t, filesystem::ExtentUse) {
  // Never asked: a format that moves bytes itself is read through fetch() and written through
  // store().
  co_return filesystem::Extent{};
}

base::Async<std::optional<ShareFormat::Handle>> ShareFormat::handle(filesystem::Inode file,
                                                                    bool writing, bool retried) {
  std::optional<base::AsyncMutex::Guard> held;
  held.emplace(co_await opening_.lock());
  for (auto at = handles_.begin(); at != handles_.end(); ++at) {
    if (at->first != file) {
      continue;
    }
    if (!writing || at->second.writable) {
      handles_.splice(handles_.begin(), handles_, at);
      co_return handles_.front().second;
    }
    // Kept for reading only: opened again for writing.
    auto id = at->second.id;
    handles_.erase(at);
    (void)co_await tree_->close(id);
    break;
  }

  std::string path;
  if (!pathOf(file, path)) {
    co_return std::nullopt;
  }
  smb::Open open;
  open.path = path;
  open.access = writing ? kWriting : kReading;
  open.options = smb::kNonDirectoryFile;
  smb::Opened opened;
  auto seen = generation_;
  if (auto status = co_await tree_->create(open, opened)) {
    base::logDebug("Opening %s on %s failed: 0x%08x.", path.c_str(), identifier_.c_str(),
                   static_cast<unsigned>(status));
    // Relinked without the lock every other open waits for, and opened once more afresh.
    if (retried || !lost(status)) {
      co_return std::nullopt;
    }
    held.reset();
    if (!co_await relink(seen)) {
      co_return std::nullopt;
    }
    co_return co_await handle(file, writing, true);
  }
  handles_.emplace_front(
      file, Handle{opened.id, opened.attributes.size, opened.attributes.written, writing, true});
  while (handles_.size() > kHandles) {
    auto victim = handles_.back().second;
    handles_.pop_back();
    if (!victim.flushed) {
      (void)co_await tree_->flush(victim.id);
    }
    (void)co_await tree_->close(victim.id);
  }
  co_return handles_.front().second;
}

base::Async<bool> ShareFormat::drop(filesystem::Inode file) {
  for (auto at = handles_.begin(); at != handles_.end(); ++at) {
    if (at->first == file) {
      auto handle = at->second;
      handles_.erase(at);
      if (!handle.flushed) {
        (void)co_await tree_->flush(handle.id);
      }
      (void)co_await tree_->close(handle.id);
      co_return true;
    }
  }
  co_return false;
}

base::Async<bool> ShareFormat::fetch(filesystem::Reader &, filesystem::Inode file, uint64_t offset,
                                     uint64_t length, uint8_t *into) {
  auto most = tree_->session()->connection()->maxRead();
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto seen = generation_;
    auto kept = co_await handle(file, false);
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
    if (lost(status)) {
      if (!co_await relink(seen)) {
        co_return false;
      }
      continue;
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

base::Async<bool> ShareFormat::store(filesystem::Reader &, filesystem::Inode file, uint64_t offset,
                                     const uint8_t *bytes, uint64_t length) {
  auto most = std::min(tree_->session()->connection()->maxWrite(), kWriteChunk);
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto seen = generation_;
    auto kept = co_await handle(file, true);
    if (!kept) {
      co_return false;
    }
    smb::Status status = smb::kSuccess;
    for (uint64_t done = 0; done < length;) {
      uint32_t written = 0;
      auto want = std::min<uint64_t>(length - done, most);
      status = co_await tree_->write(kept->id, offset + done, {bytes + done, want}, written);
      if (!status && !written) {
        status = smb::kInvalidNetworkResponse;
      }
      if (status) {
        break;
      }
      done += written;
    }
    if (!status) {
      for (auto &[inode, handle] : handles_) {
        if (inode == file) {
          handle.flushed = false;
        }
      }
      co_return true;
    }
    if (lost(status)) {
      if (!co_await relink(seen)) {
        co_return false;
      }
      continue;
    }
    if (!stale(status)) {
      base::logWarning("Writing %llu bytes of a file on %s failed: 0x%08x.",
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
  smb::Space space;
  for (int attempt = 0;; ++attempt) {
    auto seen = generation_;
    auto tree = tree_;
    smb::Opened opened;
    auto status = co_await tree->create(open, opened);
    if (!status) {
      status = co_await tree->space(opened.id, space);
      (void)co_await tree->close(opened.id);
    }
    if (!status) {
      break;
    }
    if (attempt || !lost(status) || !co_await relink(seen)) {
      co_return false;
    }
  }
  into.blockSize = uint64_t{space.sectorsPerUnit} * space.bytesPerSector;
  into.totalBlocks = space.totalUnits;
  into.freeBlocks = space.availableUnits;
  co_return into.blockSize != 0;
}

base::Async<bool> ShareFormat::allocate(filesystem::Reader &, const filesystem::Place &file,
                                        uint64_t, uint64_t, uint64_t modified,
                                        filesystem::Entry &into) {
  // Nothing is reserved on the server: a full share is reported when the bytes are written back.
  owed_[file.inode].modified = modified;
  into = known(file.inode);
  co_return true;
}

base::Async<bool> ShareFormat::truncate(filesystem::Reader &, const filesystem::Place &file,
                                        uint64_t size, uint64_t modified, filesystem::Entry &into) {
  auto serverSize = entries_[file.inode].size;
  owed_[file.inode].modified = modified;

  // A file growing is owed to the server until the next commit or sync, by which time what was
  // written into it has been, so a file written a few bytes at a time costs no round trip a write.
  // One shrinking past what the server holds is shortened now, before anything is written past
  // its new end.
  if (size >= serverSize) {
    owed_[file.inode].length = size;
  } else {
    auto seen = generation_;
    auto kept = co_await handle(file.inode, true);
    auto status = kept ? co_await tree_->setLength(kept->id, size) : smb::kNotFound;
    if (lost(status) && co_await relink(seen) && (kept = co_await handle(file.inode, true))) {
      status = co_await tree_->setLength(kept->id, size);
    }
    if (status) {
      co_return false;
    }
    entries_[file.inode].size = size;
    owed_[file.inode].length.reset();
  }
  into = known(file.inode);
  co_return true;
}

base::Async<bool> ShareFormat::setModified(filesystem::Reader &, const filesystem::Place &target,
                                           uint64_t modified, filesystem::Entry &into) {
  owed_[target.inode].modified = modified;
  into = known(target.inode);
  co_return true;
}

template <typename Change>
base::Async<smb::Status> ShareFormat::changing(const std::string &path, uint32_t access,
                                               uint32_t options, Change change) {
  smb::Open open;
  open.path = path;
  open.access = access;
  open.options = options;
  smb::Opened opened;
  auto seen = generation_;
  auto status = co_await tree_->create(open, opened);
  // Opened afresh once a lost connection is mended. The change itself is not made again, since the
  // server may have made it before the connection went.
  if (lost(status) && co_await relink(seen)) {
    status = co_await tree_->create(open, opened);
  }
  if (status) {
    co_return status;
  }
  auto tree = tree_;
  status = co_await change(opened);
  auto closed = co_await tree->close(opened.id);
  co_return status ? status : closed;
}

base::Async<bool> ShareFormat::setMode(filesystem::Reader &, const filesystem::Place &target,
                                       uint16_t mode, filesystem::Entry &into) {
  std::string path;
  if (!pathOf(target.inode, path)) {
    co_return false;
  }
  auto isDirectory = known(target.inode).directory();
  uint32_t kept = 0;
  auto status = co_await changing(
      path, smb::kReadAttributes | smb::kWriteAttributes | smb::kSynchronize,
      isDirectory ? smb::kDirectoryFile : smb::kNonDirectoryFile,
      [&](const smb::Opened &opened) -> base::Async<smb::Status> {
        kept = opened.attributes.attributes;
        // A directory's read-only attribute means something else to Windows, so only a file's
        // follows the owner's write bit.
        if (isDirectory) {
          co_return smb::kSuccess;
        }
        auto attributes = (mode & filesystem::kOwnerWrite) ? (kept & ~smb::kAttributeReadOnly)
                                                           : (kept | smb::kAttributeReadOnly);
        attributes &= ~smb::kAttributeNormal;
        kept = attributes;
        co_return co_await tree_->setBasic(opened.id, 0,
                                           attributes ? attributes : smb::kAttributeNormal);
      });
  if (status) {
    co_return false;
  }
  entries_[target.inode].mode = modeOf(isDirectory, kept);
  into = known(target.inode);
  co_return true;
}

base::Async<bool> ShareFormat::create(filesystem::Reader &, filesystem::Inode directory,
                                      const std::string &name, bool isDirectory, uint16_t mode,
                                      uint64_t, filesystem::Entry &into) {
  std::string parent;
  if (hidden(name) || !pathOf(directory, parent)) {
    co_return false;
  }
  smb::Open open;
  open.path = joined(parent, name);
  open.disposition = smb::kCreateNew;
  open.options = isDirectory ? smb::kDirectoryFile : smb::kNonDirectoryFile;
  open.access = isDirectory ? (smb::kReadAttributes | smb::kSynchronize) : kWriting;
  // A directory says it is one: Samba makes a directory's Unix mode from the attributes asked for,
  // and without this leaves it no execute bits, so that nobody can open it.
  open.attributes = isDirectory                         ? smb::kAttributeDirectory
                    : !(mode & filesystem::kOwnerWrite) ? smb::kAttributeReadOnly
                                                        : 0;
  smb::Opened opened;
  auto seen = generation_;
  auto status = co_await tree_->create(open, opened);
  if (lost(status) && co_await relink(seen)) {
    status = co_await tree_->create(open, opened);
  }
  if (status) {
    base::logDebug("Creating %s on %s failed: 0x%08x.", open.path.c_str(), identifier_.c_str(),
                   static_cast<unsigned>(status));
    co_return false;
  }
  uint64_t id = 0;
  (void)co_await tree_->identity(opened.id, id);
  auto inode = inodeOf(id, directory, name);

  filesystem::Entry entry;
  entry.name = name;
  entry.inode = inode;
  entry.kind = isDirectory ? filesystem::Kind::kDirectory : filesystem::Kind::kFile;
  entry.mode = modeOf(isDirectory, opened.attributes.attributes);
  entry.modified = smb::unixSeconds(opened.attributes.written);
  entries_[inode] = entry;
  owed_.erase(inode);

  // A new file is written next, so its handle is kept for that.
  if (isDirectory) {
    (void)co_await tree_->close(opened.id);
  } else {
    auto held = co_await opening_.lock();
    handles_.emplace_front(inode, Handle{opened.id, 0, opened.attributes.written, true, true});
  }
  into = entry;
  co_return true;
}

base::Async<bool> ShareFormat::remove(filesystem::Reader &, filesystem::Inode directory,
                                      const std::string &name) {
  auto inode = named(directory, name);
  std::string parent;
  if (!inode || !pathOf(directory, parent)) {
    co_return false;
  }
  (void)co_await drop(*inode);
  auto isDirectory = known(*inode).directory();
  auto status = co_await changing(joined(parent, name), kRemoving,
                                  isDirectory ? smb::kDirectoryFile : smb::kNonDirectoryFile,
                                  [&](const smb::Opened &opened) -> base::Async<smb::Status> {
                                    co_return co_await tree_->setDeleting(opened.id);
                                  });
  if (status) {
    co_return false;
  }
  nodes_.erase(*inode);
  entries_.erase(*inode);
  owed_.erase(*inode);
  co_return true;
}

base::Async<bool> ShareFormat::orphan(filesystem::Reader &, filesystem::Inode directory,
                                      const std::string &name, filesystem::Inode &into) {
  auto inode = named(directory, name);
  std::string parent;
  if (!inode || !pathOf(directory, parent)) {
    co_return false;
  }
  char suffix[48];
  snprintf(suffix, sizeof(suffix), "%llx-%llu", static_cast<unsigned long long>(*inode),
           static_cast<unsigned long long>(++removals_));
  auto hiddenName = std::string(kRemovedPrefix) + suffix;
  auto target = joined(parent, hiddenName);
  auto status = co_await changing(joined(parent, name), kRemoving, smb::kNonDirectoryFile,
                                  [&](const smb::Opened &opened) -> base::Async<smb::Status> {
                                    co_return co_await tree_->rename(opened.id, target, false);
                                  });
  if (status) {
    co_return false;
  }
  nodes_[*inode] = Node{directory, hiddenName};
  removed_[*inode] = target;
  into = *inode;
  co_return true;
}

base::Async<bool> ShareFormat::release(filesystem::Reader &, filesystem::Inode orphan) {
  (void)co_await drop(orphan);
  auto path = removed_[orphan];
  removed_.erase(orphan);
  nodes_.erase(orphan);
  entries_.erase(orphan);
  owed_.erase(orphan);
  if (path.empty()) {
    co_return true;
  }
  auto status = co_await changing(path, kRemoving, smb::kNonDirectoryFile,
                                  [&](const smb::Opened &opened) -> base::Async<smb::Status> {
                                    co_return co_await tree_->setDeleting(opened.id);
                                  });
  if (status) {
    base::logWarning("Deleting %s on %s failed: 0x%08x.", path.c_str(), identifier_.c_str(),
                     static_cast<unsigned>(status));
  }
  co_return !status;
}

base::Async<bool> ShareFormat::rename(filesystem::Reader &, filesystem::Inode directory,
                                      const std::string &name, filesystem::Inode into,
                                      const std::string &to, bool replace,
                                      filesystem::Entry &renamed, filesystem::Inode &displaced) {
  auto inode = named(directory, name);
  std::string from;
  std::string destination;
  if (!inode || !pathOf(*inode, from) || !pathOf(into, destination) || hidden(to)) {
    co_return false;
  }
  destination = joined(destination, to);
  auto replaced = replace ? named(into, to) : std::nullopt;

  // A server refuses to replace a file open through another handle, this format's own included.
  if (replaced && (*replaced != *inode)) {
    (void)co_await drop(*replaced);
  }
  auto status = co_await changing(
      from, kRemoving, 0, [&](const smb::Opened &opened) -> base::Async<smb::Status> {
        co_return co_await tree_->rename(opened.id, destination, replace);
      });
  if (status) {
    co_return false;
  }

  // What the rename replaced: a file goes on for whoever has it, as an orphan the server has
  // already deleted; anything else is gone.
  displaced = 0;
  if (replaced && (*replaced != *inode)) {
    if (!known(*replaced).directory()) {
      displaced = *replaced;
      removed_[*replaced] = std::string();
      nodes_[*replaced] = Node{into, std::string()};
    } else {
      nodes_.erase(*replaced);
      entries_.erase(*replaced);
      owed_.erase(*replaced);
    }
  }
  nodes_[*inode] = Node{into, to};
  renamed = known(*inode);
  co_return true;
}

base::Async<bool> ShareFormat::settle(filesystem::Inode file) {
  auto ok = true;
  auto owing = owed_.find(file);
  if ((owing != owed_.end()) && !removed_.count(file)) {
    auto owe = owing->second;
    if (known(file).directory()) {
      std::string path;
      ok = pathOf(file, path);
      if (ok && owe.modified) {
        ok = !co_await changing(
            path, smb::kWriteAttributes | smb::kSynchronize, smb::kDirectoryFile,
            [&](const smb::Opened &opened) -> base::Async<smb::Status> {
              co_return co_await tree_->setBasic(opened.id, smb::ntlm::fileTime(*owe.modified), 0);
            });
      }
    } else {
      // Telling the server a length or a time again does no harm, so both are told again after a
      // lost connection is mended.
      for (int attempt = 0; attempt < 2; ++attempt) {
        auto seen = generation_;
        auto kept = co_await handle(file, true);
        auto status = kept ? smb::kSuccess : smb::kNotFound;
        if (kept && owe.length) {
          status = co_await tree_->setLength(kept->id, *owe.length);
        }
        if (kept && !status && owe.modified) {
          status = co_await tree_->setBasic(kept->id, smb::ntlm::fileTime(*owe.modified), 0);
        }
        ok = !status;
        if (ok || !lost(status) || !co_await relink(seen)) {
          break;
        }
      }
    }
    if (ok) {
      auto &entry = entries_[file];
      entry.size = owe.length.value_or(entry.size);
      entry.modified = owe.modified.value_or(entry.modified);
      owed_.erase(file);
    }
  }
  // Marked before the request, which other requests may run beside, changing the list; a write
  // meanwhile marks it again.
  std::optional<smb::FileId> unflushed;
  for (auto &[inode, handle] : handles_) {
    if ((inode == file) && !handle.flushed) {
      unflushed = handle.id;
      handle.flushed = true;
    }
  }
  if (unflushed) {
    ok = !co_await tree_->flush(*unflushed) && ok;
  }
  co_return ok;
}

bool ShareFormat::lost(smb::Status status) {
  switch (status) {
  case smb::kConnectionDisconnected:
  case smb::kConnectionReset:
  case smb::kIoTimeout:
  case smb::kUserSessionDeleted:
  case smb::kNetworkSessionExpired:
  case smb::kNetworkNameDeleted:
    return true;
  default:
    return false;
  }
}

base::Async<bool> ShareFormat::relink(uint64_t seen) {
  auto held = co_await relinking_.lock();
  if (generation_ != seen) {
    co_return true;
  }
  auto started = base::MonotonicClock::now();
  if (unreachableUntil_ && (started < *unreachableUntil_)) {
    co_return false;
  }

  // What was kept open went with the connection, so there is nothing to close.
  handles_.clear();
  tree_->session()->connection()->close();

  auto timer = base::Timer::create();
  auto wait = std::chrono::milliseconds(500);
  smb::Status status = smb::kSuccess;
  for (;;) {
    std::shared_ptr<smb::Tree> fresh;
    status = co_await reconnect_(fresh);
    if (!status) {
      tree_ = std::move(fresh);
      ++generation_;
      unreachableUntil_.reset();
      base::logInfo("%s was connected again.", identifier_.c_str());
      co_return true;
    }
    // A server that answers and refuses is not asked again and again.
    auto refused = (status == smb::kLogonFailure) || (status == smb::kAccessDenied) ||
                   (status == smb::kNoPassword) || (status == smb::kBadNetworkName) ||
                   (status == smb::kDialectRefused);
    if (refused || (base::MonotonicClock::now() + wait - started > kRelinkFor)) {
      break;
    }
    timer.setAfter(wait, wait / 4);
    co_await base::Awaitable(executor_, timer.handle());
    wait = std::min<std::chrono::milliseconds>(wait * 2, std::chrono::seconds(4));
  }
  unreachableUntil_ = base::MonotonicClock::now() + kRelinkAfter;
  base::logWarning("%s could not be connected again: 0x%08x.", identifier_.c_str(),
                   static_cast<unsigned>(status));
  co_return false;
}

base::Async<bool> ShareFormat::awaitChange(filesystem::Reader &, filesystem::Inode directory) {
  auto seen = generation_;
  auto tree = tree_;
  auto watching = watched_.find(directory);
  if ((watching == watched_.end()) || (watching->second.generation != seen)) {
    std::string path;
    if (!pathOf(directory, path)) {
      co_return false;
    }
    smb::Open open;
    open.path = path;
    open.access = smb::kReadData | smb::kReadAttributes | smb::kSynchronize;
    open.options = smb::kDirectoryFile;
    smb::Opened opened;
    auto status = co_await tree->create(open, opened);
    if (status) {
      // Mended, the caller lists the directory again, which catches up with what changed while
      // the connection was gone, and asks again.
      co_return lost(status) && co_await relink(seen);
    }
    watching = watched_.insert_or_assign(directory, Watched{opened.id, seen}).first;
  }
  auto status = co_await tree->notify(watching->second.id);
  if ((status == smb::kSuccess) || (status == smb::kNotifyEnumDirectory)) {
    co_return true;
  }
  // Closed, as at disconnecting, or no longer good: listening ends, and a later watch starts it
  // again.
  watched_.erase(directory);
  co_return lost(status) && co_await relink(seen);
}

base::Async<bool> ShareFormat::commit(filesystem::Reader &) {
  std::vector<filesystem::Inode> files;
  for (const auto &[inode, owe] : owed_) {
    files.push_back(inode);
  }
  for (const auto &[inode, handle] : handles_) {
    if (!handle.flushed) {
      files.push_back(inode);
    }
  }
  std::sort(files.begin(), files.end());
  files.erase(std::unique(files.begin(), files.end()), files.end());
  auto ok = true;
  for (auto file : files) {
    ok = co_await settle(file) && ok;
  }
  co_return ok;
}

base::Async<bool> ShareFormat::sync(filesystem::Reader &, filesystem::Inode file) {
  co_return co_await settle(file);
}

base::Async<bool> ShareFormat::closeAll() {
  // Each answers the notification waiting on it with STATUS_NOTIFY_CLEANUP, which ends listening.
  auto watched = std::move(watched_);
  watched_.clear();
  for (const auto &[directory, watching] : watched) {
    (void)co_await tree_->close(watching.id);
  }
  while (!handles_.empty()) {
    auto handle = handles_.front().second;
    handles_.pop_front();
    if (!handle.flushed) {
      (void)co_await tree_->flush(handle.id);
    }
    (void)co_await tree_->close(handle.id);
  }
  co_return true;
}
} // namespace desktop::smbfs
