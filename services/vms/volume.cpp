/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Linux's files on the host
 *   Desktop VM Manager
 **********************************************************/
#include "volume.h"
#include <algorithm>
#include <base/log.h>
#include <base/system/channel.h>
#include <base/system/object.h>
#include <errno.h>
#include <filesystem/mode.h>
#include <filesystem/name.h>
#include <string.h>
#include <sys/stat.h>
#include <utility>

namespace desktop::vms::manager {
namespace {

// Handles kept open at once.
constexpr size_t kHandles = 32;

// The most bytes one Write carries, after its own fields.
constexpr uint64_t kMostWrite = agent::kMostPayload - 16;

// What the channel is read in.
constexpr size_t kReadSize = 64 << 10;

std::string joined(const std::string &directory, const std::string &name) {
  return directory.empty() ? name : directory + "/" + name;
}

// A request's message, with a zero for FilesLink::ask to put its ID in.
agent::Writer request(agent::Type type) {
  agent::Writer writer(type);
  writer.u32(0);
  return writer;
}

agent::Reader readerOf(const std::string &payload) {
  return agent::Reader(reinterpret_cast<const uint8_t *>(payload.data()), payload.size());
}

// Why Linux refused a change, from the errno it answered with, as the volume library says it
// (filesystem/format.h).
SystemCallError reasonOf(uint32_t error) {
  switch (error) {
  case ENOENT:
  case ENOTDIR:
    return SystemCallError::kNotFound;
  case EACCES:
  case EPERM:
  case EROFS:
    return SystemCallError::kAccessDenied;
  case EEXIST:
    return SystemCallError::kExists;
  case ENOTEMPTY:
    return SystemCallError::kNotReady;
  case ENOSPC:
  case EDQUOT:
    return SystemCallError::kNoMemory;
  case EINVAL:
  case ENAMETOOLONG:
    return SystemCallError::kBadFormat;
  case EFBIG:
    return SystemCallError::kInvalid;
  case EBUSY:
  case ETXTBSY:
    return SystemCallError::kBusy;
  default:
    return SystemCallError::kUnexpected;
  }
}
} // namespace

FilesLink::FilesLink(base::Executor &executor, base::Channel channel)
    : executor_(executor), channel_(std::move(channel)) {}

void FilesLink::start() { executor_.spawn(read(shared_from_this())); }

base::Async<FilesLink::Answer> FilesLink::ask(std::string message) {
  if (lost_ || (message.size() < 12)) {
    co_return Answer{kLost, {}};
  }
  auto id = ++next_;
  if (!id) {
    id = ++next_;
  }
  memcpy(message.data() + 8, &id, sizeof(id));
  auto waiting = std::make_shared<Waiting>(executor_);
  waiting_[id] = waiting;
  for (;;) {
    auto error = base::channelWrite(channel_.handle(), message.data(), message.size(), nullptr, 0);
    if (error == SystemCallError::kSuccess) {
      break;
    }
    if (error == SystemCallError::kNotReady) {
      (void)co_await base::Awaitable(executor_, channel_.handle(),
                                     kSignalWritable | kSignalPeerClosed);
      if (!lost_) {
        continue;
      }
    }
    waiting_.erase(id);
    lose();
    co_return Answer{kLost, {}};
  }
  while (!waiting->done) {
    co_await waiting->answered;
  }
  co_return std::move(waiting->answer);
}

void FilesLink::close() {
  channel_ = base::Channel();
  lose();
}

void FilesLink::lose() {
  if (lost_) {
    return;
  }
  lost_ = true;
  for (auto &[id, waiting] : std::exchange(waiting_, {})) {
    waiting->answer.error = kLost;
    waiting->answer.payloads.clear();
    waiting->done = true;
    waiting->answered.notify();
  }
}

void FilesLink::received(const std::string &payload) {
  auto reader = readerOf(payload);
  auto id = reader.u32();
  auto error = reader.u32();
  auto flags = reader.u32();
  if (reader.failed()) {
    return;
  }
  auto found = waiting_.find(id);
  if (found == waiting_.end()) {
    return;
  }
  auto waiting = found->second;
  if (error) {
    waiting->answer.error = error;
    waiting->answer.payloads.clear();
  } else {
    waiting->answer.payloads.emplace_back(reader.rest());
    if (flags & agent::kAnswerMore) {
      return;
    }
  }
  waiting_.erase(found);
  waiting->done = true;
  waiting->answered.notify();
}

base::Task FilesLink::read(std::shared_ptr<FilesLink> self) {
  agent::Framer framer;
  std::vector<uint8_t> buffer(kReadSize);
  while (!lost_) {
    ChannelReceiveArguments arguments = {};
    arguments.bytes = buffer.data();
    arguments.size = buffer.size();
    arguments.mode = ChannelReadMode::kPartial;
    auto error = base::channelReceive(channel_.handle(), &arguments);
    if (error == SystemCallError::kNotReady) {
      if (co_await base::Awaitable(executor_, channel_.handle()) != SystemCallError::kSuccess) {
        break;
      }
      continue;
    }
    if ((error != SystemCallError::kSuccess) || !arguments.size) {
      break;
    }
    framer.add(buffer.data(), arguments.size);
    agent::Type type;
    std::string payload;
    bool malformed = false;
    while (framer.next(type, payload, malformed)) {
      if (type == agent::Type::kAnswer) {
        received(payload);
      }
    }
    if (malformed) {
      base::logWarning("Linux's agent sent a message too long to be one about its files.");
      break;
    }
  }
  lose();
  (void)self;
}

HomeFormat::HomeFormat(base::Executor &executor, Connect connect, Room room)
    : connect_(std::move(connect)), room_(std::move(room)), linking_(executor), opening_(executor),
      started_(executor) {}

base::Async<bool> HomeFormat::probe(filesystem::Reader &) {
  // Answered without the guest, which is started when something is first read.
  nodes_[kRoot] = Node{0, std::string()};
  filesystem::Entry root;
  root.inode = kRoot;
  root.kind = filesystem::Kind::kDirectory;
  root.mode = rootMode();
  entries_[kRoot] = root;
  co_return true;
}

void HomeFormat::guestStarted() {
  ++starts_;
  started_.notify();
}

bool HomeFormat::pathOf(filesystem::Inode inode, std::string &into) const {
  into.clear();
  // Bounded, so that a cycle ends rather than loops.
  for (int depth = 0; depth < 4096; ++depth) {
    if (inode == kRoot) {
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

std::optional<filesystem::Inode> HomeFormat::named(filesystem::Inode directory,
                                                   const std::string &name) const {
  for (const auto &[inode, node] : nodes_) {
    if ((node.parent == directory) && (node.name == name)) {
      return inode;
    }
  }
  return std::nullopt;
}

filesystem::Entry HomeFormat::entryOf(agent::Reader &reader) {
  filesystem::Entry entry;
  entry.inode = reader.u64();
  auto mode = reader.u32();
  entry.size = reader.u64();
  auto modified = reader.i64();
  entry.kind = S_ISDIR(mode)   ? filesystem::Kind::kDirectory
               : S_ISLNK(mode) ? filesystem::Kind::kSymlink
                               : filesystem::Kind::kFile;
  if (entry.directory()) {
    entry.size = 0;
  }

  // The agent's entry has no allocated size, so a file is taken to fill its length.
  entry.allocated = entry.size;
  entry.mode = static_cast<uint16_t>(mode & filesystem::kModeBits);
  entry.modified = (modified > 0) ? static_cast<uint64_t>(modified) : 0;
  return entry;
}

filesystem::Entry HomeFormat::record(filesystem::Entry entry, filesystem::Inode directory,
                                     const std::string &name) {
  entry.name = name;
  if (entry.inode && (entry.inode != kRoot)) {
    if (!name.empty()) {
      nodes_[entry.inode] = Node{directory, name};
    }
    entries_[entry.inode] = entry;
  }
  return entry;
}

void HomeFormat::forget(filesystem::Inode inode) {
  nodes_.erase(inode);
  entries_.erase(inode);
}

base::Async<std::shared_ptr<FilesLink>> HomeFormat::link(bool start) {
  if (link_ && !link_->lost()) {
    co_return link_;
  }
  auto held = co_await linking_.lock();
  if (link_ && !link_->lost()) {
    co_return link_;
  }
  auto made = co_await connect_(start);
  if (!made) {
    co_return nullptr;
  }
  // Handles were the old session's, and what they kept open, orphans included, has gone with it.
  link_ = std::move(made);
  ++links_;
  handles_.clear();
  orphans_.clear();
  written_.clear();
  guestStarted();
  co_return link_;
}

base::Async<FilesLink::Answer> HomeFormat::ask(const std::string &message) {
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto session = co_await link();
    if (!session) {
      break;
    }
    auto answer = co_await session->ask(message);
    if (answer.error != FilesLink::kLost) {
      co_return answer;
    }
  }
  co_return FilesLink::Answer{FilesLink::kLost, {}};
}

base::Async<SystemCallError> HomeFormat::list(filesystem::Reader &, filesystem::Inode directory,
                                              std::vector<filesystem::Entry> &into) {
  std::string path;
  if (!pathOf(directory, path)) {
    co_return SystemCallError::kNotFound;
  }
  // The volume lists its root as it is mounted, which starts no guest: with none running, the root
  // is empty until it is next used, which is a second or more later and lists it again.
  if (!std::exchange(mounted_, true) && !co_await link(false)) {
    into.clear();
    co_return SystemCallError::kSuccess;
  }
  auto answer = co_await ask(request(agent::Type::kList).text(path).finish());
  if (!answer.ok()) {
    base::logDebug("Listing %s in Linux failed (%u).", path.c_str(), answer.error);
    co_return reasonOf(answer.error);
  }
  into.clear();
  // Names no longer listed are forgotten, but for orphans, which only their handles reach.
  std::set<filesystem::Inode> listed;
  for (const auto &payload : answer.payloads) {
    auto reader = readerOf(payload);
    auto count = reader.u32();
    for (uint32_t index = 0; (index < count) && !reader.failed(); ++index) {
      auto entry = entryOf(reader);
      std::string name(reader.text());
      if (reader.failed() || name.empty()) {
        break;
      }
      into.push_back(record(entry, directory, name));
      listed.insert(into.back().inode);
    }
  }
  std::vector<filesystem::Inode> gone;
  for (const auto &[inode, node] : nodes_) {
    if ((node.parent == directory) && !listed.count(inode) && !orphans_.count(inode)) {
      gone.push_back(inode);
    }
  }
  for (auto inode : gone) {
    forget(inode);
  }
  co_return SystemCallError::kSuccess;
}

base::Async<bool> HomeFormat::readLink(filesystem::Reader &, filesystem::Inode link,
                                       std::string &into) {
  std::string path;
  if (!pathOf(link, path)) {
    co_return false;
  }
  auto answer = co_await ask(request(agent::Type::kReadLink).text(path).finish());
  if (!answer.ok()) {
    co_return false;
  }
  auto reader = readerOf(answer.payload());
  into = std::string(reader.text());
  co_return !reader.failed();
}

base::Async<filesystem::Extent> HomeFormat::extent(filesystem::Reader &, filesystem::Inode,
                                                   uint64_t) {
  // Never asked: a format that moves bytes itself is read through fetch() and written through
  // store().
  co_return filesystem::Extent{};
}

base::Async<std::optional<HomeFormat::Handle>> HomeFormat::handle(filesystem::Inode file,
                                                                  bool writing) {
  auto held = co_await opening_.lock();
  if (auto orphan = orphans_.find(file); orphan != orphans_.end()) {
    if (orphan->second.link != links_) {
      co_return std::nullopt;
    }
    co_return orphan->second;
  }
  std::optional<Handle> reading;
  for (auto at = handles_.begin(); at != handles_.end(); ++at) {
    if (at->first != file) {
      continue;
    }
    if (!writing || at->second.writable) {
      handles_.splice(handles_.begin(), handles_, at);
      co_return handles_.front().second;
    }
    // Kept for reading only: closed once one for writing is open.
    reading = at->second;
    handles_.erase(at);
    break;
  }
  std::string path;
  if (!pathOf(file, path)) {
    co_return std::nullopt;
  }
  auto answer = co_await ask(
      request(agent::Type::kOpen).u32(writing ? agent::kOpenWrite : 0).text(path).finish());
  if (reading) {
    (void)co_await closeHandle(reading->id, reading->link);
  }
  if (!answer.ok()) {
    base::logDebug("Opening %s in Linux failed (%u).", path.c_str(), answer.error);
    co_return std::nullopt;
  }
  auto reader = readerOf(answer.payload());
  Handle opened{reader.u32(), writing, links_};
  if (reader.failed()) {
    co_return std::nullopt;
  }
  (void)co_await keep(file, opened);
  co_return opened;
}

base::Async<bool> HomeFormat::keep(filesystem::Inode file, Handle handle) {
  handles_.emplace_front(file, handle);
  while (handles_.size() > kHandles) {
    auto victim = handles_.back().second;
    handles_.pop_back();
    (void)co_await closeHandle(victim.id, victim.link);
  }
  co_return true;
}

base::Async<bool> HomeFormat::closeHandle(uint32_t id, uint64_t link) {
  if (!id || (link != links_) || !link_ || link_->lost()) {
    co_return true;
  }
  auto session = link_;
  if (written_.erase(id)) {
    (void)co_await session->ask(request(agent::Type::kSync).u32(id).finish());
  }
  auto answer = co_await session->ask(request(agent::Type::kClose).u32(id).finish());
  co_return answer.ok();
}

base::Async<bool> HomeFormat::drop(filesystem::Inode file) {
  for (auto at = handles_.begin(); at != handles_.end(); ++at) {
    if (at->first == file) {
      auto handle = at->second;
      handles_.erase(at);
      co_return co_await closeHandle(handle.id, handle.link);
    }
  }
  co_return false;
}

base::Async<bool> HomeFormat::fetch(filesystem::Reader &, filesystem::Inode file, uint64_t offset,
                                    uint64_t length, uint8_t *into) {
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto kept = co_await handle(file, false);
    auto session = link_;
    if (!kept || !session || (kept->link != links_)) {
      co_return false;
    }
    uint32_t error = 0;
    for (uint64_t done = 0; done < length;) {
      auto want = static_cast<uint32_t>(std::min<uint64_t>(length - done, agent::kMostRead));
      auto answer = co_await session->ask(
          request(agent::Type::kRead).u32(kept->id).u64(offset + done).u32(want).finish());
      error = answer.error;
      if (error) {
        break;
      }
      const auto &bytes = answer.payload();
      auto taken = std::min<uint64_t>(bytes.size(), length - done);
      memcpy(into + done, bytes.data(), taken);
      done += taken;
      // The file ends here; the rest is already zeroes.
      if (bytes.size() < want) {
        break;
      }
    }
    if (!error) {
      co_return true;
    }
    // A session that ended, or a handle closed meanwhile, is opened again once.
    if ((error != FilesLink::kLost) && (error != EBADF)) {
      base::logDebug("Reading a file in Linux failed (%u).", error);
      co_return false;
    }
    (void)co_await drop(file);
  }
  co_return false;
}

base::Async<bool> HomeFormat::store(filesystem::Reader &, filesystem::Inode file, uint64_t offset,
                                    const uint8_t *bytes, uint64_t length) {
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto kept = co_await handle(file, true);
    auto session = link_;
    if (!kept || !session || (kept->link != links_)) {
      co_return false;
    }
    uint32_t error = 0;
    for (uint64_t done = 0; done < length;) {
      auto want = std::min<uint64_t>(length - done, kMostWrite);
      auto answer = co_await session->ask(request(agent::Type::kWrite)
                                              .u32(kept->id)
                                              .u64(offset + done)
                                              .bytes(bytes + done, static_cast<size_t>(want))
                                              .finish());
      error = answer.error;
      if (error) {
        break;
      }
      done += want;
    }
    if (!error) {
      written_.insert(kept->id);
      co_return true;
    }
    if ((error != FilesLink::kLost) && (error != EBADF)) {
      base::logWarning("Writing %llu bytes of a file in Linux failed (%u).",
                       static_cast<unsigned long long>(length), error);
      co_return false;
    }
    (void)co_await drop(file);
  }
  co_return false;
}

base::Async<bool> HomeFormat::space(filesystem::Reader &, filesystem::Space &into) {
  // Linux's own figures while it runs, and otherwise the room its disk has to grow into, rather
  // than starting it to ask.
  auto session = co_await link(false);
  if (session) {
    auto answer = co_await session->ask(request(agent::Type::kSpace).finish());
    if (answer.ok()) {
      auto reader = readerOf(answer.payload());
      into.blockSize = reader.u64();
      into.totalBlocks = reader.u64();
      into.freeBlocks = reader.u64();
      if (!reader.failed() && into.blockSize) {
        co_return true;
      }
    }
  }
  co_return room_(into);
}

base::Async<bool> HomeFormat::allocate(filesystem::Reader &, const filesystem::Place &file,
                                       uint64_t, uint64_t, uint64_t modified,
                                       filesystem::Entry &into) {
  // Nothing is reserved in Linux: a full disk is reported when the bytes are written back.
  auto &entry = entries_[file.inode];
  entry.modified = modified;
  into = entry;
  into.inode = file.inode;
  into.name = file.name;
  co_return true;
}

base::Async<SystemCallError> HomeFormat::change(const filesystem::Place &target, uint32_t what,
                                                uint64_t length, uint64_t modified, uint16_t mode,
                                                filesystem::Entry &into) {
  std::string path;
  uint32_t kept = 0;
  std::shared_ptr<FilesLink> session;
  if (target.orphan()) {
    auto handle = co_await this->handle(target.inode, false);
    if (!handle || (handle->link != links_)) {
      co_return SystemCallError::kUnexpected;
    }
    kept = handle->id;
    session = link_;
  } else if (!pathOf(target.inode, path) || path.empty()) {
    co_return SystemCallError::kUnexpected;
  }
  auto message = request(agent::Type::kChange)
                     .u32(what)
                     .u64(length)
                     .i64(static_cast<int64_t>(modified))
                     .u32(mode)
                     .u32(kept)
                     .text(path)
                     .finish();
  auto answer = session ? co_await session->ask(message) : co_await ask(message);
  if (!answer.ok()) {
    base::logDebug("Changing %s in Linux failed (%u).", path.c_str(), answer.error);
    co_return reasonOf(answer.error);
  }
  auto reader = readerOf(answer.payload());
  auto entry = entryOf(reader);
  if (reader.failed()) {
    co_return SystemCallError::kUnexpected;
  }
  entry.inode = target.inode;
  into = record(entry, target.orphan() ? filesystem::Inode{0} : target.directory, target.name);
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> HomeFormat::truncate(filesystem::Reader &,
                                                  const filesystem::Place &file, uint64_t size,
                                                  uint64_t modified, filesystem::Entry &into) {
  co_return co_await change(file, agent::kChangeLength | agent::kChangeTime, size, modified, 0,
                            into);
}

base::Async<SystemCallError> HomeFormat::setModified(filesystem::Reader &,
                                                     const filesystem::Place &target,
                                                     uint64_t modified, filesystem::Entry &into) {
  co_return co_await change(target, agent::kChangeTime, 0, modified, 0, into);
}

base::Async<SystemCallError> HomeFormat::setMode(filesystem::Reader &,
                                                 const filesystem::Place &target, uint16_t mode,
                                                 filesystem::Entry &into) {
  co_return co_await change(target, agent::kChangeMode, 0, 0, mode, into);
}

base::Async<SystemCallError> HomeFormat::make(filesystem::Inode directory, const std::string &name,
                                              uint32_t type, uint16_t mode,
                                              const std::string &target, filesystem::Entry &into) {
  std::string parent;
  if (!pathOf(directory, parent)) {
    co_return SystemCallError::kNotFound;
  }
  auto path = joined(parent, name);
  auto answer = co_await ask(
      request(agent::Type::kMake).u32(type).u32(mode).text(path).text(target).finish());
  if (!answer.ok()) {
    base::logDebug("Making %s in Linux failed (%u).", path.c_str(), answer.error);
    co_return reasonOf(answer.error);
  }
  auto reader = readerOf(answer.payload());
  auto entry = entryOf(reader);
  auto kept = reader.u32();
  if (reader.failed()) {
    co_return SystemCallError::kUnexpected;
  }
  into = record(entry, directory, name);
  // A new file is written next, so its handle is kept for that.
  if (kept) {
    auto held = co_await opening_.lock();
    (void)co_await keep(into.inode, Handle{kept, true, links_});
  }
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> HomeFormat::create(filesystem::Reader &, filesystem::Inode directory,
                                                const std::string &name, bool isDirectory,
                                                uint16_t mode, uint64_t, filesystem::Entry &into) {
  co_return co_await make(directory, name, isDirectory ? S_IFDIR : S_IFREG, mode, std::string(),
                          into);
}

base::Async<SystemCallError>
HomeFormat::createLink(filesystem::Reader &, filesystem::Inode directory, const std::string &name,
                       const std::string &target, uint64_t, filesystem::Entry &into) {
  co_return co_await make(directory, name, S_IFLNK, filesystem::kLinkMode, target, into);
}

base::Async<SystemCallError> HomeFormat::remove(filesystem::Reader &, filesystem::Inode directory,
                                                const std::string &name) {
  auto inode = named(directory, name);
  std::string parent;
  if (!inode || !pathOf(directory, parent)) {
    co_return SystemCallError::kNotFound;
  }
  (void)co_await drop(*inode);
  auto isDirectory = entries_[*inode].directory();
  auto answer = co_await ask(request(agent::Type::kRemove)
                                 .u32(isDirectory ? agent::kRemoveDirectory : 0)
                                 .text(joined(parent, name))
                                 .finish());
  if (!answer.ok()) {
    base::logDebug("Removing %s in Linux failed (%u).", name.c_str(), answer.error);
    co_return reasonOf(answer.error);
  }
  forget(*inode);
  co_return SystemCallError::kSuccess;
}

base::Async<SystemCallError> HomeFormat::orphan(filesystem::Reader &, filesystem::Inode directory,
                                                const std::string &name, filesystem::Inode &into) {
  auto inode = named(directory, name);
  std::string parent;
  if (!inode || !pathOf(directory, parent)) {
    co_return SystemCallError::kNotFound;
  }
  (void)co_await drop(*inode);
  auto answer = co_await ask(
      request(agent::Type::kRemove).u32(agent::kRemoveKeep).text(joined(parent, name)).finish());
  if (!answer.ok()) {
    co_return reasonOf(answer.error);
  }
  auto reader = readerOf(answer.payload());
  auto kept = reader.u32();
  nodes_[*inode] = Node{0, std::string()};
  if (kept && !reader.failed()) {
    orphans_[*inode] = Handle{kept, true, links_};
  }
  into = *inode;
  co_return SystemCallError::kSuccess;
}

base::Async<bool> HomeFormat::release(filesystem::Reader &, filesystem::Inode orphan) {
  auto found = orphans_.find(orphan);
  if (found != orphans_.end()) {
    auto handle = found->second;
    orphans_.erase(found);
    (void)co_await closeHandle(handle.id, handle.link);
  }
  forget(orphan);
  co_return true;
}

base::Async<SystemCallError> HomeFormat::rename(filesystem::Reader &, filesystem::Inode directory,
                                                const std::string &name, filesystem::Inode into,
                                                const std::string &to, bool replace,
                                                filesystem::Entry &renamed,
                                                filesystem::Inode &displaced) {
  auto inode = named(directory, name);
  std::string from;
  std::string destination;
  if (!inode || !pathOf(*inode, from) || !pathOf(into, destination)) {
    co_return SystemCallError::kNotFound;
  }
  destination = joined(destination, to);
  auto replaced = replace ? named(into, to) : std::nullopt;
  auto answer = co_await ask(request(agent::Type::kRename)
                                 .u32(replace ? agent::kRenameReplace : 0)
                                 .text(from)
                                 .text(destination)
                                 .finish());
  if (!answer.ok()) {
    base::logDebug("Renaming %s to %s in Linux failed (%u).", from.c_str(), destination.c_str(),
                   answer.error);
    co_return reasonOf(answer.error);
  }
  auto reader = readerOf(answer.payload());
  auto kept = reader.u32();

  // What the rename replaced: a file goes on for whoever has it, as an orphan its handle reaches;
  // anything else is gone.
  displaced = 0;
  if (replaced && (*replaced != *inode)) {
    (void)co_await drop(*replaced);
    if (!entries_[*replaced].directory() && kept) {
      displaced = *replaced;
      orphans_[*replaced] = Handle{kept, true, links_};
      nodes_[*replaced] = Node{0, std::string()};
      kept = 0;
    } else {
      forget(*replaced);
    }
  }
  if (kept) {
    (void)co_await closeHandle(kept, links_);
  }
  nodes_[*inode] = Node{into, to};
  renamed = entries_[*inode];
  renamed.inode = *inode;
  renamed.name = to;
  co_return SystemCallError::kSuccess;
}

base::Async<bool> HomeFormat::awaitChange(filesystem::Reader &, filesystem::Inode directory) {
  stopped_.erase(directory);
  for (;;) {
    std::string path;
    if (!pathOf(directory, path)) {
      co_return false;
    }
    // Waiting starts no guest: one that is not running is waited for, and having started, may hold
    // changes made while it ran without the volume.
    auto session = co_await link(false);
    if (!session) {
      auto seen = starts_;
      while ((starts_ == seen) && !stopped_.count(directory)) {
        co_await started_;
      }
      co_return !stopped_.erase(directory);
    }
    auto answer = co_await session->ask(request(agent::Type::kWatch).text(path).finish());
    if (answer.ok()) {
      co_return true;
    }
    if (answer.error != FilesLink::kLost) {
      co_return false;
    }
  }
}

base::Async<bool> HomeFormat::stopAwaiting(filesystem::Reader &, filesystem::Inode directory) {
  stopped_.insert(directory);
  started_.notify();
  std::string path;
  if (link_ && !link_->lost() && pathOf(directory, path)) {
    (void)co_await link_->ask(request(agent::Type::kUnwatch).text(path).finish());
  }
  co_return true;
}

base::Async<bool> HomeFormat::commit(filesystem::Reader &) {
  // What was written since the last commit goes to Linux's disk. Nothing is asked of a guest the
  // host has not written to.
  auto session = link_;
  auto written = std::exchange(written_, {});
  auto ok = true;
  for (auto id : written) {
    if (!session || session->lost()) {
      break;
    }
    auto answer = co_await session->ask(request(agent::Type::kSync).u32(id).finish());
    if (!answer.ok() && (answer.error != EBADF)) {
      ok = false;
      written_.insert(id);
    }
  }
  co_return ok;
}

base::Async<bool> HomeFormat::sync(filesystem::Reader &, filesystem::Inode file) {
  std::optional<Handle> kept;
  if (auto orphan = orphans_.find(file); orphan != orphans_.end()) {
    kept = orphan->second;
  }
  for (const auto &[inode, handle] : handles_) {
    if ((inode == file) && handle.writable) {
      kept = handle;
    }
  }
  if (!kept || (kept->link != links_) || !link_ || link_->lost() || !written_.erase(kept->id)) {
    co_return true;
  }
  auto answer = co_await link_->ask(request(agent::Type::kSync).u32(kept->id).finish());
  if (!answer.ok() && (answer.error != EBADF)) {
    written_.insert(kept->id);
    co_return false;
  }
  co_return true;
}
} // namespace desktop::vms::manager
