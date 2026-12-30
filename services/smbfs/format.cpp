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
#include <unistd.h>
#include <unordered_set>

namespace desktop::smbfs {
namespace {

// Handles kept open at once: files', and directories' for the leases on their listings.
constexpr size_t kHandles = 32;
constexpr size_t kListings = 16;

// How many files a commit settles with the server at once, each some requests that wait for it.
constexpr size_t kSettledAtOnce = 8;

// How far the volume reads a file ahead of a reader going through it in order, while a lease lets
// this machine cache the file's reads (Format::readAhead): at a film's few megabits a second, many
// seconds of a network that stalls, and as much as Linux's SMB client reads ahead at most.
constexpr uint64_t kReadAhead = 8 * 1024 * 1024;

// What leases are asked for: a file's reads, writes and handles, and a directory's listing and
// handles, since nothing is written to a directory itself.
constexpr uint32_t kFileLease = smb::kLeaseRead | smb::kLeaseWrite | smb::kLeaseHandle;
constexpr uint32_t kDirectoryLease = smb::kLeaseRead | smb::kLeaseHandle;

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

// Why the server refused a change, as the volume library says it (filesystem/format.h).
SystemCallError reasonOf(smb::Status status) {
  switch (status) {
  case smb::kSuccess:
    return SystemCallError::kSuccess;
  case smb::kNoSuchFile:
  case smb::kObjectNameNotFound:
  case smb::kObjectPathNotFound:
  case smb::kNotFound:
  case smb::kNotADirectory:
    return SystemCallError::kNotFound;
  case smb::kAccessDenied:
  case smb::kCannotDelete:
  case smb::kMediaWriteProtected:
    return SystemCallError::kAccessDenied;
  case smb::kObjectNameCollision:
    return SystemCallError::kExists;
  case smb::kDirectoryNotEmpty:
    return SystemCallError::kNotReady;
  case smb::kObjectNameInvalid:
  case smb::kNameTooLong:
    return SystemCallError::kBadFormat;
  case smb::kDiskFull:
  case smb::kQuotaExceeded:
    return SystemCallError::kNoMemory;
  case smb::kSharingViolation:
  case smb::kDeletePending:
  case smb::kFileLockConflict:
    return SystemCallError::kBusy;
  default:
    return SystemCallError::kUnexpected;
  }
}
} // namespace

ShareFormat::ShareFormat(base::Executor &executor, std::shared_ptr<smb::Tree> tree,
                         Reconnect reconnect, std::string label, std::string identifier)
    : executor_(executor), tree_(std::move(tree)), reconnect_(std::move(reconnect)),
      relinking_(executor), label_(std::move(label)), identifier_(std::move(identifier)),
      opening_(executor), breaking_(executor) {}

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

filesystem::Inode ShareFormat::identify(uint64_t fileId, filesystem::Inode parent,
                                        const std::string &name) {
  filesystem::Inode inode = fileId;
  if (!inode || (inode == root_)) {
    auto key = std::to_string(parent) + "/" + name;
    auto known = madeUp_.find(key);
    inode = (known != madeUp_.end()) ? known->second : (madeUp_[key] = nextMadeUp_++);
  }
  return inode;
}

void ShareFormat::nameIs(filesystem::Inode inode, filesystem::Inode parent,
                         const std::string &name) {
  Node node{parent, name};
  auto &named = names_[node];
  if (named.inode && (named.inode != inode)) {
    auto had = nodes_.find(named.inode);
    if ((had != nodes_.end()) && (had->second.parent == parent) &&
        filesystem::sameName(had->second.name, name)) {
      retired_.insert(named.inode);
    }
  }
  named.inode = inode;
  nodes_[inode] = std::move(node);
  retired_.erase(inode);
}

void ShareFormat::unname(filesystem::Inode parent, const std::string &name) {
  names_.erase(Node{parent, name});
}

void ShareFormat::forgetRetired() {
  auto needed = [&](filesystem::Inode inode) {
    auto kept = [inode](const auto &each) { return each.first == inode; };
    return removed_.count(inode) || watched_.count(inode) ||
           std::any_of(handles_.begin(), handles_.end(), kept) ||
           std::any_of(listings_.begin(), listings_.end(), kept);
  };
  std::vector<filesystem::Inode> gone(retired_.begin(), retired_.end());
  while (!gone.empty()) {
    auto inode = gone.back();
    gone.pop_back();
    if (needed(inode)) {
      continue;
    }
    for (auto at = names_.lower_bound(Node{inode, std::string()});
         (at != names_.end()) && (at->first.parent == inode);) {
      auto below = at->second.inode;
      at = names_.erase(at);
      if (auto node = nodes_.find(below);
          (node != nodes_.end()) && (node->second.parent == inode)) {
        retired_.insert(below);
        gone.push_back(below);
      }
    }
    retired_.erase(inode);
    forget(inode);
  }
}

void ShareFormat::recordChange(filesystem::Inode inode) {
  ++changes_;
  if (listingsUnderway_) {
    changedAt_[inode] = changes_;
  }
}

std::optional<filesystem::Inode> ShareFormat::named(filesystem::Inode directory,
                                                    const std::string &name) const {
  auto found = names_.find(Node{directory, name});
  return (found != names_.end()) ? std::optional(found->second.inode) : std::nullopt;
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

base::Async<SystemCallError> ShareFormat::list(filesystem::Reader &, filesystem::Inode directory,
                                               std::vector<filesystem::Entry> &into) {
  std::string path;
  if (!pathOf(directory, path)) {
    co_return SystemCallError::kNotFound;
  }
  // What the format changes while the server lists is newer than the listing may be.
  struct Underway {
    ShareFormat &format;
    explicit Underway(ShareFormat &listing) : format(listing) { ++format.listingsUnderway_; }
    ~Underway() {
      if (!--format.listingsUnderway_) {
        format.changedAt_.clear();
      }
    }
  } underway(*this);
  auto began = changes_;
  auto changedSince = [&](filesystem::Inode inode) {
    auto at = changedAt_.find(inode);
    return (at != changedAt_.end()) && (at->second > began);
  };

  smb::Open open;
  open.path = path;
  open.access = smb::kReadData | smb::kReadAttributes | smb::kSynchronize;
  open.options = smb::kDirectoryFile;
  std::vector<smb::Entry> listed;
  for (int attempt = 0;; ++attempt) {
    auto seen = generation_;
    auto tree = tree_;
    smb::Opened opened;
    auto status = co_await opening(tree, open, directory, true, opened);
    if (!status) {
      status = co_await tree->list(opened.id, listed);
      // Kept open while the server leases the listing, which stays current until it says otherwise
      // (listingHeld). A lease it has begun to take back since the open is not kept.
      auto lease = leases_.find(directory);
      if (!status && (lease != leases_.end()) && (lease->second.state & smb::kLeaseRead) &&
          (generation_ == seen) && !closed_) {
        (void)co_await keepListing(directory, opened.id);
      } else {
        (void)co_await tree->close(opened.id);
      }
    }
    if (!status) {
      break;
    }
    if (attempt || !lost(status) || !co_await relink(seen, "listing", status)) {
      base::logDebug("Listing %s on %s failed: 0x%08x.", path.c_str(), identifier_.c_str(),
                     static_cast<unsigned>(status));
      co_return reasonOf(status);
    }
  }

  into.clear();
  into.reserve(listed.size());
  std::unordered_set<filesystem::Inode> included;
  auto listing = ++listed_;
  // A name the format made, renamed, removed or changed the length, time or mode of while the
  // server listed is as the format left it, since the listing may show the server from before:
  // under its name now, if it is still here.
  auto keep = [&](filesystem::Inode inode) {
    auto node = nodes_.find(inode);
    if ((node != nodes_.end()) && (node->second.parent == directory) &&
        !node->second.name.empty() && !hidden(node->second.name)) {
      if (auto name = names_.find(node->second); name != names_.end()) {
        name->second.listing = listing;
      }
      if (included.insert(inode).second) {
        into.push_back(known(inode));
      }
    }
  };
  std::vector<filesystem::Inode> changed;
  for (const auto &found : listed) {
    if (hidden(found.name)) {
      continue;
    }
    if (auto inode = identify(found.fileId, directory, found.name); changedSince(inode)) {
      keep(inode);
      continue;
    }
    filesystem::Entry entry;
    entry.name = found.name;
    entry.inode = identify(found.fileId, directory, found.name);
    nameIs(entry.inode, directory, found.name);
    names_[Node{directory, found.name}].listing = listing;
    included.insert(entry.inode);
    auto isDirectory = found.attributes.directory();
    entry.kind = isDirectory ? filesystem::Kind::kDirectory : filesystem::Kind::kFile;
    entry.size = isDirectory ? 0 : found.attributes.size;
    entry.allocated = isDirectory ? 0 : found.attributes.allocation;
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
  for (const auto &[inode, at] : changedAt_) {
    if (at > began) {
      keep(inode);
    }
  }

  // A name the server no longer has here is forgotten, with what it was unless another name has
  // that now.
  for (auto at = names_.lower_bound(Node{directory, std::string()});
       (at != names_.end()) && (at->first.parent == directory);) {
    if (at->second.listing == listing) {
      ++at;
      continue;
    }
    auto node = nodes_.find(at->second.inode);
    if ((node != nodes_.end()) && (node->second.parent == directory) &&
        filesystem::sameName(node->second.name, at->first.name)) {
      retired_.insert(at->second.inode);
    }
    at = names_.erase(at);
  }
  forgetRetired();
  for (auto inode : changed) {
    (void)co_await drop(inode);
  }
  co_return SystemCallError::kSuccess;
}

base::Async<filesystem::Extent> ShareFormat::extent(filesystem::Reader &, filesystem::Inode,
                                                    uint64_t) {
  // Never asked: a format that moves bytes itself is read through fetch() and written through
  // store().
  co_return filesystem::Extent{};
}

base::Async<std::optional<ShareFormat::Handle>>
ShareFormat::handle(filesystem::Inode file, bool writing, smb::Status &status, bool retried) {
  status = smb::kSuccess;
  std::optional<base::AsyncMutex::Guard> held;
  held.emplace(co_await opening_.lock());
  std::optional<smb::FileId> reading;
  for (auto at = handles_.begin(); at != handles_.end(); ++at) {
    if (at->first != file) {
      continue;
    }
    if (!writing || at->second.writable) {
      handles_.splice(handles_.begin(), handles_, at);
      co_return handles_.front().second;
    }
    // Kept for reading only: opened again for writing, and closed once that is open, so that the
    // lease both share lasts.
    reading = at->second.id;
    handles_.erase(at);
    break;
  }

  std::string path;
  auto known = pathOf(file, path);
  smb::Open open;
  open.path = path;
  open.access = writing ? kWriting : kReading;
  open.options = smb::kNonDirectoryFile;
  smb::Opened opened;
  auto seen = generation_;
  auto tree = tree_;
  status = known ? co_await opening(tree, open, file, false, opened) : smb::kNotFound;
  if (reading && (generation_ == seen)) {
    (void)co_await tree->close(*reading);
  }
  if (!known) {
    co_return std::nullopt;
  }
  if (status) {
    base::logDebug("Opening %s on %s failed: 0x%08x.", path.c_str(), identifier_.c_str(),
                   static_cast<unsigned>(status));
    // Relinked without the lock every other open waits for, and opened once more afresh.
    if (retried || !lost(status)) {
      co_return std::nullopt;
    }
    held.reset();
    if (!co_await relink(seen, "opening a file", status)) {
      co_return std::nullopt;
    }
    co_return co_await handle(file, writing, status, true);
  }

  // A file opened afresh may have changed since the volume last read it, with no lease to say so,
  // as when the handle that held one was closed or the connection lost: the volume reads it
  // afresh. Not one owing the server a length or time, which the server has yet to hear of.
  auto entry = entries_.find(file);
  if (!reading && (entry != entries_.end()) && !owed_.count(file) &&
      ((entry->second.size != opened.attributes.size) ||
       (entry->second.modified != smb::unixSeconds(opened.attributes.written)))) {
    Break changed;
    changed.inode = file;
    changed.stale = true;
    untaken_.push_back(changed);
    breaking_.notify();
  }

  handles_.emplace_front(
      file, Handle{opened.id, opened.attributes.size, opened.attributes.written, writing, true});
  while (handles_.size() > kHandles) {
    auto [inode, victim] = handles_.back();
    handles_.pop_back();
    if (auto lease = leases_.find(inode); lease != leases_.end()) {
      lease->second.state = 0;
    }
    if (!victim.flushed) {
      (void)co_await tree->flush(victim.id);
    }
    (void)co_await tree->close(victim.id);
  }
  co_return handles_.front().second;
}

base::Async<bool> ShareFormat::drop(filesystem::Inode file) {
  for (auto at = handles_.begin(); at != handles_.end(); ++at) {
    if (at->first == file) {
      auto handle = at->second;
      handles_.erase(at);
      if (auto lease = leases_.find(file); lease != leases_.end()) {
        lease->second.state = 0;
      }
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
    smb::Status status = smb::kSuccess;
    auto kept = co_await handle(file, false, status);
    if (!kept) {
      co_return false;
    }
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
      if (!co_await relink(seen, "reading", status)) {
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
    smb::Status status = smb::kSuccess;
    auto kept = co_await handle(file, true, status);
    if (!kept) {
      co_return false;
    }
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
      auto &size = entries_[file].size;
      size = std::max(size, offset + length);
      co_return true;
    }
    if (lost(status)) {
      if (!co_await relink(seen, "writing", status)) {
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

base::Async<SystemCallError>
ShareFormat::copyRange(filesystem::Reader &, filesystem::Format &source,
                       const filesystem::Place &from, uint64_t fromOffset,
                       const filesystem::Place &into, uint64_t offset, uint64_t length,
                       uint64_t modified, uint64_t &copied, filesystem::Entry &updated) {
  copied = 0;
  auto &other = static_cast<ShareFormat &>(source);

  // The server must know how long both are: to copy what a file grew by, and so that a length owed
  // for this one does not shorten it afterward.
  auto owesLength = [](const ShareFormat &format, filesystem::Inode inode) {
    auto owed = format.owed_.find(inode);
    return (owed != format.owed_.end()) && owed->second.length;
  };
  if ((owesLength(other, from.inode) && !co_await other.settle(from.inode)) ||
      (owesLength(*this, into.inode) && !co_await settle(into.inode))) {
    co_return SystemCallError::kUnexpected;
  }

  for (int attempt = 0; attempt < 2; ++attempt) {
    auto seen = generation_;
    auto seenThere = other.generation_;
    smb::Status status = smb::kSuccess;
    // Opened for writing first, since that closes a handle the same file had for reading alone.
    auto writing = co_await handle(into.inode, true, status);
    if (!writing) {
      co_return reasonOf(status);
    }
    auto reading = co_await other.handle(from.inode, false, status);
    if (!reading) {
      co_return reasonOf(status);
    }

    smb::CopySource named{};
    status = co_await other.tree_->copySource(reading->id, named);
    if (!status) {
      status = co_await tree_->copy(named, fromOffset, writing->id, offset, length, copied);
    }
    if (!status) {
      for (auto &[inode, handle] : handles_) {
        if (inode == into.inode) {
          handle.flushed = false;
        }
      }
      auto &entry = entries_[into.inode];
      entry.size = std::max(entry.size, offset + copied);
      owed_[into.inode].modified = modified;
      recordChange(into.inode);
      updated = known(into.inode);
      co_return SystemCallError::kSuccess;
    }
    if (lost(status)) {
      if (!co_await other.relink(seenThere, "copying", status) ||
          !co_await relink(seen, "copying", status)) {
        co_return SystemCallError::kUnexpected;
      }
      continue;
    }
    if ((status == smb::kNotSupported) || (status == smb::kInvalidDeviceRequest)) {
      co_return SystemCallError::kNoCall;
    }
    if (!stale(status)) {
      base::logWarning("Copying %llu bytes on %s failed: 0x%08x.",
                       static_cast<unsigned long long>(length), identifier_.c_str(),
                       static_cast<unsigned>(status));
      co_return reasonOf(status);
    }
    (void)co_await other.drop(from.inode);
    (void)co_await drop(into.inode);
  }
  co_return SystemCallError::kUnexpected;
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
    if (attempt || !lost(status) || !co_await relink(seen, "asking for free space", status)) {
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

base::Async<SystemCallError> ShareFormat::truncate(filesystem::Reader &,
                                                   const filesystem::Place &file, uint64_t size,
                                                   uint64_t modified, filesystem::Entry &into) {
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
    smb::Status status = smb::kSuccess;
    auto kept = co_await handle(file.inode, true, status);
    if (kept) {
      status = co_await tree_->setLength(kept->id, size);
    }
    if (kept && lost(status) && co_await relink(seen, "shortening a file", status) &&
        (kept = co_await handle(file.inode, true, status))) {
      status = co_await tree_->setLength(kept->id, size);
    }
    if (status) {
      co_return reasonOf(status);
    }
    entries_[file.inode].size = size;
    owed_[file.inode].length.reset();
    recordChange(file.inode);
  }
  into = known(file.inode);
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> ShareFormat::setModified(filesystem::Reader &,
                                                      const filesystem::Place &target,
                                                      uint64_t modified, filesystem::Entry &into) {
  owed_[target.inode].modified = modified;
  into = known(target.inode);
  co_return SystemCallError::kSuccess;
}

template <typename Change>
base::Async<smb::Status>
ShareFormat::changing(const std::string &path, uint32_t access, uint32_t options,
                      std::optional<smb::LeaseRequest> lease, Change change) {
  smb::Open open;
  open.path = path;
  open.access = access;
  open.options = options;
  open.lease = lease;
  smb::Opened opened;
  auto seen = generation_;
  auto status = co_await tree_->create(open, opened);
  // Opened afresh once a lost connection is mended. The change itself is not made again, since the
  // server may have made it before the connection went.
  if (lost(status) && co_await relink(seen, "opening to change", status)) {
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

base::Async<SystemCallError> ShareFormat::setMode(filesystem::Reader &,
                                                  const filesystem::Place &target, uint16_t mode,
                                                  filesystem::Entry &into) {
  std::string path;
  if (!pathOf(target.inode, path)) {
    co_return SystemCallError::kNotFound;
  }
  auto isDirectory = known(target.inode).directory();
  uint32_t kept = 0;
  auto status = co_await changing(
      path, smb::kReadAttributes | smb::kWriteAttributes | smb::kSynchronize,
      isDirectory ? smb::kDirectoryFile : smb::kNonDirectoryFile,
      leaseFor(target.inode, isDirectory),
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
    co_return reasonOf(status);
  }
  entries_[target.inode].mode = modeOf(isDirectory, kept);
  recordChange(target.inode);
  into = known(target.inode);
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> ShareFormat::create(filesystem::Reader &, filesystem::Inode directory,
                                                 const std::string &name, bool isDirectory,
                                                 uint16_t mode, uint64_t, filesystem::Entry &into) {
  std::string parent;
  if (hidden(name)) {
    co_return SystemCallError::kBadFormat;
  }
  if (!pathOf(directory, parent)) {
    co_return SystemCallError::kNotFound;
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
  open.identify = true;
  // Asked for with a key of its own, which becomes the new name's once its inode is known; and with
  // the directory's, whose lease making the name then does not break.
  auto connection = tree_->session()->connection();
  smb::LeaseKey key{};
  if ((isDirectory ? connection->directoryLeasing() : connection->leasing()) && freshKey(key)) {
    smb::LeaseRequest lease{key, isDirectory ? kDirectoryLease : kFileLease, std::nullopt};
    if (auto parent = leases_.find(directory);
        (parent != leases_.end()) && (parent->second.key != smb::LeaseKey{})) {
      lease.parent = parent->second.key;
    }
    open.lease = lease;
  }
  smb::Opened opened;
  auto seen = generation_;
  auto status = co_await tree_->create(open, opened);
  if (lost(status) && co_await relink(seen, "creating", status)) {
    status = co_await tree_->create(open, opened);
  }
  if (status) {
    base::logDebug("Creating %s on %s failed: 0x%08x.", open.path.c_str(), identifier_.c_str(),
                   static_cast<unsigned>(status));
    co_return reasonOf(status);
  }
  auto id = opened.identity;
  if (!id) {
    (void)co_await tree_->identity(opened.id, id);
  }
  auto inode = identify(id, directory, name);
  nameIs(inode, directory, name);
  recordChange(inode);
  if (open.lease) {
    auto &lease = leases_[inode];
    if (lease.key != smb::LeaseKey{}) {
      leased_.erase(lease.key);
    }
    lease.key = key;
    leased_[key] = inode;
    granted(inode, opened);
  }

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
    leases_[inode].state = 0;
  } else {
    auto held = co_await opening_.lock();
    handles_.emplace_front(inode, Handle{opened.id, 0, opened.attributes.written, true, true});
  }
  into = entry;
  co_return SystemCallError::kSuccess;
}

base::Async<smb::Status> ShareFormat::deleting(const std::string &path, bool directory,
                                               std::optional<smb::LeaseRequest> lease) {
  auto options = directory ? smb::kDirectoryFile : smb::kNonDirectoryFile;
  auto status = co_await changing(path, kRemoving, options, lease,
                                  [&](const smb::Opened &opened) -> base::Async<smb::Status> {
                                    co_return co_await tree_->setDeleting(opened.id);
                                  });
  if (status != smb::kCannotDelete) {
    co_return status;
  }
  co_return co_await changing(
      path, kRemoving | smb::kWriteAttributes, options, lease,
      [&](const smb::Opened &opened) -> base::Async<smb::Status> {
        if (auto refused = co_await tree_->setBasic(opened.id, 0, smb::kAttributeNormal)) {
          co_return refused;
        }
        co_return co_await tree_->setDeleting(opened.id);
      });
}

base::Async<bool> ShareFormat::clearRemoved(filesystem::Inode directory, const std::string &path) {
  smb::Open open;
  open.path = path;
  open.access = smb::kReadData | smb::kReadAttributes | smb::kSynchronize;
  open.options = smb::kDirectoryFile;
  open.lease = leaseFor(directory, true);
  smb::Opened opened;
  std::vector<smb::Entry> inside;
  auto tree = tree_;
  if (co_await tree->create(open, opened)) {
    co_return false;
  }
  auto status = co_await tree->list(opened.id, inside);
  (void)co_await tree->close(opened.id);
  if (status || inside.empty() ||
      !std::all_of(inside.begin(), inside.end(),
                   [](const smb::Entry &entry) { return hidden(entry.name); })) {
    co_return false;
  }

  auto above = nodes_[directory].parent;
  std::string aside;
  auto reachable = pathOf(above, aside);
  for (const auto &entry : inside) {
    auto from = joined(path, entry.name);
    auto kept = std::find_if(removed_.begin(), removed_.end(),
                             [&](const auto &removed) { return removed.second == from; });
    if (kept == removed_.end()) {
      if (co_await deleting(from, false, std::nullopt)) {
        co_return false;
      }
      continue;
    }
    auto inode = kept->first;
    auto to = joined(aside, entry.name);
    if (!reachable ||
        co_await changing(from, kRemoving, smb::kNonDirectoryFile, leaseFor(inode, false),
                          [&](const smb::Opened &each) -> base::Async<smb::Status> {
                            co_return co_await tree_->rename(each.id, to, false);
                          })) {
      co_return false;
    }
    // Released meanwhile, by its old name, which this gave another.
    if (auto still = removed_.find(inode); still != removed_.end()) {
      still->second = to;
      nodes_[inode] = Node{above, entry.name};
    } else {
      undeleted_.push_back(to);
    }
  }
  co_return true;
}

base::Async<SystemCallError> ShareFormat::remove(filesystem::Reader &, filesystem::Inode directory,
                                                 const std::string &name) {
  auto inode = named(directory, name);
  std::string parent;
  if (!inode || !pathOf(directory, parent)) {
    base::logDebug("Removing %s on %s failed: where it is is not known.", name.c_str(),
                   identifier_.c_str());
    co_return SystemCallError::kNotFound;
  }
  (void)co_await drop(*inode);
  auto isDirectory = known(*inode).directory();
  // A directory the server is told to delete goes once its last handle closes, so the format's
  // own are closed first.
  if (isDirectory) {
    (void)co_await closeListing(*inode);
    (void)co_await closeWatched(*inode);
  }
  auto path = joined(parent, name);
  auto status = co_await deleting(path, isDirectory, leaseFor(*inode, isDirectory));
  if (isDirectory && (status == smb::kDirectoryNotEmpty) && co_await clearRemoved(*inode, path)) {
    status = co_await deleting(path, isDirectory, leaseFor(*inode, isDirectory));
  }
  if (status) {
    base::logDebug("Removing %s on %s failed: 0x%08x.", joined(parent, name).c_str(),
                   identifier_.c_str(), static_cast<unsigned>(status));
    co_return reasonOf(status);
  }
  forget(*inode);
  recordChange(*inode);
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> ShareFormat::orphan(filesystem::Reader &, filesystem::Inode directory,
                                                 const std::string &name, filesystem::Inode &into) {
  auto inode = named(directory, name);
  std::string parent;
  if (!inode || !pathOf(directory, parent)) {
    co_return SystemCallError::kNotFound;
  }
  char suffix[48];
  snprintf(suffix, sizeof(suffix), "%llx-%llu", static_cast<unsigned long long>(*inode),
           static_cast<unsigned long long>(++removals_));
  auto hiddenName = std::string(kRemovedPrefix) + suffix;
  auto target = joined(parent, hiddenName);
  auto status = co_await changing(joined(parent, name), kRemoving, smb::kNonDirectoryFile,
                                  leaseFor(*inode, false),
                                  [&](const smb::Opened &opened) -> base::Async<smb::Status> {
                                    co_return co_await tree_->rename(opened.id, target, false);
                                  });
  if (status) {
    co_return reasonOf(status);
  }
  unname(directory, name);
  nodes_[*inode] = Node{directory, hiddenName};
  recordChange(*inode);
  removed_[*inode] = target;
  into = *inode;
  co_return SystemCallError::kSuccess;
}

base::Async<bool> ShareFormat::release(filesystem::Reader &, filesystem::Inode orphan) {
  (void)co_await drop(orphan);
  auto path = removed_[orphan];
  auto lease = leaseFor(orphan, false);
  removed_.erase(orphan);
  forget(orphan);
  recordChange(orphan);
  if (path.empty()) {
    co_return true;
  }
  auto status = co_await deleting(path, false, lease);
  if (lost(status)) {
    undeleted_.push_back(path);
  }
  if (status) {
    base::logWarning("Deleting %s on %s failed: 0x%08x.", path.c_str(), identifier_.c_str(),
                     static_cast<unsigned>(status));
  }
  co_return !status;
}

base::Async<SystemCallError> ShareFormat::rename(filesystem::Reader &, filesystem::Inode directory,
                                                 const std::string &name, filesystem::Inode into,
                                                 const std::string &to, bool replace,
                                                 filesystem::Entry &renamed,
                                                 filesystem::Inode &displaced) {
  auto inode = named(directory, name);
  std::string from;
  std::string destination;
  if (hidden(to)) {
    co_return SystemCallError::kBadFormat;
  }
  if (!inode || !pathOf(directory, from) || !pathOf(into, destination)) {
    base::logDebug("Renaming %s on %s failed: where it is is not known.", name.c_str(),
                   identifier_.c_str());
    co_return SystemCallError::kNotFound;
  }
  from = joined(from, name);
  destination = joined(destination, to);
  auto replaced = replace ? named(into, to) : std::nullopt;

  // A server refuses to replace a file open through another handle, this format's own included.
  if (replaced && (*replaced != *inode)) {
    (void)co_await drop(*replaced);
    (void)co_await closeListing(*replaced);
  }
  auto isDirectory = known(*inode).directory();
  if (isDirectory) {
    (void)co_await closeBelow(*inode);
  }
  auto status =
      co_await changing(from, kRemoving, 0, leaseFor(*inode, isDirectory),
                        [&](const smb::Opened &opened) -> base::Async<smb::Status> {
                          co_return co_await tree_->rename(opened.id, destination, replace);
                        });
  if (status) {
    base::logDebug("Renaming %s to %s on %s failed: 0x%08x.", from.c_str(), destination.c_str(),
                   identifier_.c_str(), static_cast<unsigned>(status));
    co_return reasonOf(status);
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
      forget(*replaced);
    }
    recordChange(*replaced);
  }
  unname(directory, name);
  nameIs(*inode, into, to);
  recordChange(*inode);
  renamed = known(*inode);
  co_return SystemCallError::kSuccess;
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
            leaseFor(file, true), [&](const smb::Opened &opened) -> base::Async<smb::Status> {
              co_return co_await tree_->setBasic(opened.id, smb::ntlm::fileTime(*owe.modified), 0);
            });
      }
    } else {
      // Telling the server a length or a time again does no harm, so both are told again after a
      // lost connection is mended.
      for (int attempt = 0; attempt < 2; ++attempt) {
        auto seen = generation_;
        smb::Status status = smb::kSuccess;
        auto kept = co_await handle(file, true, status);
        // Writing the file's last bytes gave it its length already.
        if (kept && owe.length && (*owe.length != entries_[file].size)) {
          status = co_await tree_->setLength(kept->id, *owe.length);
        }
        if (kept && !status && owe.modified) {
          status = co_await tree_->setBasic(kept->id, smb::ntlm::fileTime(*owe.modified), 0);
        }
        ok = !status;
        if (ok || !lost(status) || !co_await relink(seen, "writing back", status)) {
          break;
        }
      }
    }
    if (ok) {
      auto &entry = entries_[file];
      entry.size = owe.length.value_or(entry.size);
      entry.modified = owe.modified.value_or(entry.modified);
      // What was set since is still owed.
      if (auto now = owed_.find(file); (now != owed_.end()) && (now->second == owe)) {
        owed_.erase(now);
      }
      recordChange(file);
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

base::Async<bool> ShareFormat::relink(uint64_t seen, const char *doing, smb::Status lostWith) {
  auto held = co_await relinking_.lock();
  // A share being disconnected is not connected again.
  if (closed_) {
    co_return false;
  }
  if (generation_ != seen) {
    co_return true;
  }
  auto now = base::MonotonicClock::now();
  if (unreachableUntil_ && (now < *unreachableUntil_)) {
    co_return false;
  }

  // What was kept open went with the tree, so there is nothing to close, and so did the leases.
  handles_.clear();
  listings_.clear();
  for (auto &[inode, lease] : leases_) {
    lease.state = 0;
    lease.breaking.reset();
  }

  auto timer = base::Timer::create();
  auto started = base::MonotonicClock::now();
  auto wait = std::chrono::milliseconds(500);
  smb::Status status = smb::kSuccess;
  Lost lost{tree_->session(), doing, lostWith};
  for (;;) {
    std::shared_ptr<smb::Tree> fresh;
    status = co_await reconnect_(lost, fresh);
    if (!status) {
      tree_ = std::move(fresh);
      ++generation_;
      unreachableUntil_.reset();
      base::logInfo("%s was connected again, as %s answered 0x%08x.", identifier_.c_str(), doing,
                    static_cast<unsigned>(lostWith));
      co_return true;
    }
    // A server that answers and refuses is not asked again and again.
    auto refused = (status == smb::kLogonFailure) || (status == smb::kAccessDenied) ||
                   (status == smb::kNoPassword) || (status == smb::kBadNetworkName) ||
                   (status == smb::kDialectRefused);
    if (refused || closed_ || (base::MonotonicClock::now() + wait - started > kRelinkFor)) {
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
      co_return lost(status) && co_await relink(seen, "opening to watch", status);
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
  co_return lost(status) && co_await relink(seen, "watching", status);
}

// Closing the handle answers the notification waiting on it with STATUS_NOTIFY_CLEANUP.
base::Async<bool> ShareFormat::stopAwaiting(filesystem::Reader &, filesystem::Inode directory) {
  co_return co_await closeWatched(directory);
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
  for (size_t first = 0; first < files.size(); first += kSettledAtOnce) {
    std::vector<std::unique_ptr<base::Async<bool>>> settling;
    for (auto at = first; at < std::min(files.size(), first + kSettledAtOnce); ++at) {
      settling.emplace_back(new base::Async<bool>(settle(files[at])));
    }
    for (auto &each : settling) {
      ok = co_await *each && ok;
    }
  }
  for (const auto &path : std::exchange(undeleted_, {})) {
    if (lost(co_await deleting(path, false, std::nullopt))) {
      undeleted_.push_back(path);
    }
  }
  co_return ok;
}

base::Async<bool> ShareFormat::sync(filesystem::Reader &, filesystem::Inode file) {
  co_return co_await settle(file);
}

std::optional<smb::LeaseRequest> ShareFormat::leaseFor(filesystem::Inode inode, bool directory) {
  auto connection = tree_->session()->connection();
  if (!inode || !(directory ? connection->directoryLeasing() : connection->leasing())) {
    return std::nullopt;
  }
  auto &lease = leases_[inode];
  if ((lease.key == smb::LeaseKey{}) && !rekey(inode)) {
    return std::nullopt;
  }
  smb::LeaseRequest request;
  request.key = lease.key;
  request.state = directory ? kDirectoryLease : kFileLease;
  if (auto node = nodes_.find(inode); node != nodes_.end()) {
    if (auto parent = leases_.find(node->second.parent);
        (parent != leases_.end()) && (parent->second.key != smb::LeaseKey{})) {
      request.parent = parent->second.key;
    }
  }
  return request;
}

void ShareFormat::granted(filesystem::Inode inode, const smb::Opened &opened) {
  auto &lease = leases_[inode];
  lease.state = opened.lease;
  if (lease.breaking) {
    lease.state &= *lease.breaking;
  }
}

bool ShareFormat::freshKey(smb::LeaseKey &into) {
  for (int attempt = 0; attempt < 4; ++attempt) {
    if (getentropy(into.data(), into.size())) {
      break;
    }
    if ((into != smb::LeaseKey{}) && !leased_.count(into)) {
      return true;
    }
  }
  into = {};
  return false;
}

bool ShareFormat::rekey(filesystem::Inode inode) {
  auto &lease = leases_[inode];
  if (lease.key != smb::LeaseKey{}) {
    leased_.erase(lease.key);
  }
  lease.state = 0;
  if (!freshKey(lease.key)) {
    return false;
  }
  leased_[lease.key] = inode;
  return true;
}

void ShareFormat::forget(filesystem::Inode inode) {
  if (auto node = nodes_.find(inode); node != nodes_.end()) {
    if (auto name = names_.find(node->second);
        (name != names_.end()) && (name->second.inode == inode)) {
      names_.erase(name);
    }
    nodes_.erase(node);
  }
  entries_.erase(inode);
  owed_.erase(inode);
  if (auto lease = leases_.find(inode); lease != leases_.end()) {
    leased_.erase(lease->second.key);
    leases_.erase(lease);
  }
}

base::Async<smb::Status> ShareFormat::opening(std::shared_ptr<smb::Tree> tree, smb::Open &open,
                                              filesystem::Inode inode, bool directory,
                                              smb::Opened &into) {
  open.lease = leaseFor(inode, directory);
  auto status = co_await tree->create(open, into);
  if ((status == smb::kInvalidParameter) && open.lease && rekey(inode)) {
    open.lease = leaseFor(inode, directory);
    status = co_await tree->create(open, into);
  }
  if (!status && open.lease) {
    granted(inode, into);
  }
  co_return status;
}

void ShareFormat::leaseBroken(const smb::Connection *from, const smb::LeaseBreak &broken) {
  if (closed_ || (tree_->session()->connection().get() != from)) {
    return;
  }
  auto generation = generation_;
  // A key this format no longer knows is answered as it is, with nothing for the volume to do.
  Break done;
  done.token = nextBreak_++;
  if (auto found = leased_.find(broken.key); found != leased_.end()) {
    auto inode = found->second;
    auto &lease = leases_[inode];
    lease.state = broken.to;
    lease.breaking = broken.to;
    lease.breakingToken = done.token;
    auto directory = known(inode).directory();
    done.inode = inode;
    // Whatever is held is written, whichever part of the lease is taken back, since answering
    // closes the file, after which another client may have replaced it or given it another name.
    done.writeBack = !directory;
    done.stale = (broken.from & smb::kLeaseRead) && !(broken.to & smb::kLeaseRead);
  }
  breaks_[done.token] = Breaking{broken, generation};
  untaken_.push_back(done);
  breaking_.notify();
}

base::Async<std::optional<filesystem::Format::Break>>
ShareFormat::awaitBreak(filesystem::Reader &) {
  while (untaken_.empty() && !closed_) {
    co_await breaking_;
  }
  if (closed_) {
    co_return std::nullopt;
  }
  auto next = untaken_.front();
  untaken_.pop_front();
  co_return next;
}

base::Async<bool> ShareFormat::answer(filesystem::Reader &, const Break &done) {
  auto found = breaks_.find(done.token);
  if (found == breaks_.end()) {
    co_return true;
  }
  auto breaking = found->second;
  breaks_.erase(found);
  // A lease goes with the connection it was granted on.
  if (closed_ || (breaking.generation != generation_)) {
    co_return true;
  }
  auto tree = tree_;
  if (done.inode) {
    // What was kept open under the lease is closed, which ends the lease, and so the break; the
    // next use opens it again and asks for the lease afresh.
    if (known(done.inode).directory()) {
      (void)co_await closeListing(done.inode);
    } else {
      (void)co_await drop(done.inode);
    }
    if (auto lease = leases_.find(done.inode); lease != leases_.end()) {
      lease->second.state = 0;
    }
  }

  // Acknowledged as well, since an open under way when the break came holds the lease too, and the
  // server has every other client wait until it hears. With nothing left open the server knows of
  // no such lease, which it answers with an error.
  if (breaking.broken.acknowledge && (breaking.generation == generation_)) {
    if (auto status = co_await tree->acknowledge(breaking.broken.key, breaking.broken.to)) {
      base::logDebug("Acknowledging a lease break on %s was refused: 0x%08x.", identifier_.c_str(),
                     static_cast<unsigned>(status));
    }
  }

  // Until the server has heard, an open is told of the lease as it was before the break.
  if (auto lease = leases_.find(done.inode);
      (lease != leases_.end()) && (lease->second.breakingToken == done.token)) {
    lease->second.breaking.reset();
  }
  co_return true;
}

uint64_t ShareFormat::readAhead(filesystem::Inode file) const {
  // What is read ahead stays what the file holds only while the server would break the lease
  // before another client changed it; not while a break is being done.
  auto lease = leases_.find(file);
  if ((lease == leases_.end()) || !(lease->second.state & smb::kLeaseRead) ||
      lease->second.breaking) {
    return 0;
  }
  return kReadAhead;
}

bool ShareFormat::listingHeld(filesystem::Inode directory) const {
  auto lease = leases_.find(directory);
  if ((lease == leases_.end()) || !(lease->second.state & smb::kLeaseRead)) {
    return false;
  }
  return std::any_of(listings_.begin(), listings_.end(),
                     [&](const auto &listing) { return listing.first == directory; });
}

base::Async<bool> ShareFormat::keepListing(filesystem::Inode directory, smb::FileId id) {
  std::optional<smb::FileId> replaced;
  for (auto at = listings_.begin(); at != listings_.end(); ++at) {
    if (at->first == directory) {
      replaced = at->second;
      listings_.erase(at);
      break;
    }
  }
  listings_.emplace_front(directory, id);
  auto tree = tree_;
  while (listings_.size() > kListings) {
    auto [inode, victim] = listings_.back();
    listings_.pop_back();
    if (auto lease = leases_.find(inode); lease != leases_.end()) {
      lease->second.state = 0;
    }
    (void)co_await tree->close(victim);
  }
  // Closed after the one replacing it opened, so the lease both share lasts.
  if (replaced) {
    (void)co_await tree->close(*replaced);
  }
  co_return true;
}

base::Async<bool> ShareFormat::closeWatched(filesystem::Inode directory) {
  auto found = watched_.find(directory);
  if (found == watched_.end()) {
    co_return false;
  }
  auto watching = found->second;
  watched_.erase(found);
  if (watching.generation == generation_) {
    (void)co_await tree_->close(watching.id);
  }
  co_return true;
}

base::Async<bool> ShareFormat::closeBelow(filesystem::Inode directory) {
  auto below = [&](filesystem::Inode inode) {
    for (int depth = 0; (depth < 4096) && (inode != root_); ++depth) {
      auto node = nodes_.find(inode);
      if (node == nodes_.end()) {
        return false;
      }
      inode = node->second.parent;
      if (inode == directory) {
        return true;
      }
    }
    return false;
  };
  std::vector<filesystem::Inode> files;
  std::vector<filesystem::Inode> listings;
  std::vector<filesystem::Inode> watched;
  for (const auto &[inode, handle] : handles_) {
    if (below(inode)) {
      files.push_back(inode);
    }
  }
  for (const auto &[inode, id] : listings_) {
    if (below(inode)) {
      listings.push_back(inode);
    }
  }
  for (const auto &[inode, watching] : watched_) {
    if (below(inode)) {
      watched.push_back(inode);
    }
  }
  for (auto inode : files) {
    (void)co_await drop(inode);
  }
  for (auto inode : listings) {
    (void)co_await closeListing(inode);
  }
  for (auto inode : watched) {
    (void)co_await closeWatched(inode);
  }
  co_return true;
}

base::Async<bool> ShareFormat::closeListing(filesystem::Inode directory) {
  for (auto at = listings_.begin(); at != listings_.end(); ++at) {
    if (at->first == directory) {
      auto id = at->second;
      listings_.erase(at);
      if (auto lease = leases_.find(directory); lease != leases_.end()) {
        lease->second.state = 0;
      }
      (void)co_await tree_->close(id);
      co_return true;
    }
  }
  co_return false;
}

base::Async<bool> ShareFormat::closeAll() {
  closed_ = true;
  breaking_.notify();

  // Each answers the notification waiting on it with STATUS_NOTIFY_CLEANUP, which ends listening.
  auto watched = std::move(watched_);
  watched_.clear();
  for (const auto &[directory, watching] : watched) {
    (void)co_await tree_->close(watching.id);
  }
  auto listings = std::move(listings_);
  listings_.clear();
  for (const auto &[directory, id] : listings) {
    (void)co_await tree_->close(id);
  }
  while (!handles_.empty()) {
    auto handle = handles_.front().second;
    handles_.pop_front();
    if (!handle.flushed) {
      (void)co_await tree_->flush(handle.id);
    }
    (void)co_await tree_->close(handle.id);
  }

  // Nothing has a removed file once the share has gone, so none is left on it. The connection is
  // not made again for them: closed_ says so to relink().
  auto removed = std::move(removed_);
  removed_.clear();
  for (const auto &[inode, path] : removed) {
    if (!path.empty()) {
      undeleted_.push_back(path);
    }
  }
  for (const auto &path : std::exchange(undeleted_, {})) {
    (void)co_await deleting(path, false, std::nullopt);
  }
  co_return true;
}
} // namespace desktop::smbfs
