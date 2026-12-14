/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Temporary files held in memory
 *   Desktop Core Program
 **********************************************************/
#include <algorithm>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/system.h>
#include <base/system/time.h>
#include <base/vmar.h>
#include <coroutine>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/changes.h>
#include <filesystem/entry.h>
#include <filesystem/lockservice.h>
#include <filesystem/name.h>
#include <filesystem/served.h>
#include <filesystem/state.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <string.h>
#include <string>
#include <string_view>
#include <text/utf8.h>
#include <utility>
#include <vector>

// A file system with no device: every file is an anonymous pageset, and every directory a list in
// this program. The namespace mounts it at /tmp. See services/files.md#temporary-files.
//
// A file's pages are charged to the program that made it: each root is mounted for a caller of
// Vfs, whose payer comes with the mount, and the directories opened from it make files for the
// same one.
//
// A file's pages are the pageset's, so they are written by storing through a mapping like any other
// file's, and nothing here sees the bytes. There is no pager: an anonymous page is produced zeroed
// on first touch, kept until discarded, and compressed under memory pressure like any other
// anonymous memory. So unlike library/filesystem there is nothing to fill, write back or wait for,
// and no handler but Directory.watch ever suspends.
namespace desktop::filesystem {
namespace {

constexpr uint64_t kPageSize = 0x1000;

// The source this mounts. A name rather than a device, since there is no device, and what the
// namespace's mount table shows as the source. `tmpfs/<name>` is the private /tmp of that name,
// another tree in the same limit; see services/files.md#private-tmp.
constexpr const char *kSource = "tmpfs";
constexpr std::string_view kPrivatePrefix = "tmpfs/";
constexpr const char *kFormat = "tmpfs";

// The mount point the namespace gives it, which is what the namespace's mount table shows as its
// label before this program has been asked anything.
constexpr const char *kLabel = "tmp";

// The longest name, as POSIX's NAME_MAX. Nothing here needs a limit, but a program that sizes a
// buffer from NAME_MAX expects names to fit it.
constexpr size_t kLongestName = 255;

// The mode of a tree's root, the one /tmp has on every POSIX system: anyone may make names in it,
// and only a name's owner remove them. Here everything has the one owner, so the sticky bit changes
// nothing; the mode is what programs expect to find.
constexpr uint16_t kRootMode = 01777;

uint64_t roundUp(uint64_t value, uint64_t to) { return (value + to - 1) / to * to; }

uint64_t roundDown(uint64_t value, uint64_t to) { return value / to * to; }

// Seconds since the epoch, or zero, which means unknown, if the clock cannot say.
uint64_t now() {
  uint64_t nanoseconds = 0;
  if (base::clockGet(Clock::kRealtime, &nanoseconds) != SystemCallError::kSuccess) {
    return 0;
  }

  return nanoseconds / 1000000000;
}

// Whether a name can be stored. Any character but the separator and the terminator, except the two
// names every directory already means. Names that are not UTF-8 are refused before this, with their
// own error.
bool storable(const std::string &name) {
  return !name.empty() && (name.size() <= kLongestName) && (name != ".") && (name != "..") &&
         (name.find('/') == std::string::npos) && (name.find('\0') == std::string::npos);
}

class Volume;

// The process the files made through a channel are charged to; see FileSystem.mount. Null for a
// root Vfs mounted for itself, whose files this program pays for.
using Payer = std::shared_ptr<const base::Process>;

// A local socket listening on a name: the channel its connections are sent down, and its type. Held
// by the volume until the socket closes its end, so removing the name does not stop it accepting
// what was already sent. See services/local-sockets.md#names.
struct Listener {
  base::Channel channel;
  ::SocketType type = ::SocketType::STREAM;
};

// A file, a directory, a symbolic link or a socket's name. Shared, since a removed file lives on
// for as long as something holds it open, which is what lets a program create a temporary file,
// remove its name and keep using it.
struct Node {
  Node(Volume &owner, ::Kind what, uint64_t number) : volume(owner), kind(what), inode(number) {}
  ~Node();

  Node(const Node &) = delete;
  Node &operator=(const Node &) = delete;

  bool directory() const { return kind == ::Kind::DIRECTORY; }
  bool link() const { return kind == ::Kind::SYMLINK; }
  bool socket() const { return kind == ::Kind::SOCKET; }

  Volume &volume;
  const ::Kind kind;
  const uint64_t inode;
  uint64_t modified = now();

  // Permission bits, of which the owner's write bit decides who may write a file or name things in
  // a directory. See services/files.md#permissions.
  uint16_t mode = 0;
  bool writable() const { return (mode & kOwnerWrite) != 0; }

  // The directory naming this and the name it is given there, so a change to the file can be
  // reported to whoever watches that directory. Null for the root and once removed. A directory
  // holding a name cannot be removed, so while this is set the directory is alive.
  Node *parent = nullptr;
  std::string name;

  // A link's target, which its size is the length of.
  std::string target;

  // A socket's listener, once listen() has given one; expired once that socket has gone.
  std::weak_ptr<Listener> listener;

  // A file's length, and its pages. The pageset is at least a page, so an empty file can be mapped,
  // and can be larger than the file, since a pageset never shrinks; `claimed` is how much of it is
  // allocated, which every page a mapping can reach must be.
  uint64_t size = 0;
  base::Pageset pages;
  uint64_t claimed = 0;

  // A file's length and modification time, published to its descriptions while a File channel to
  // it is open, which `opened` counts. Of the length, what `shown` shows, which writes still
  // storing hold back.
  filesystem::PublishedState state;
  filesystem::ShownLength shown;
  unsigned opened = 0;
  void publish() { state.publish(shown, size, modified, allocated()); }

  // What it takes: a file or link its length in whole pages, as the limit counts it, so a hole
  // takes as much as data.
  uint64_t allocated() const { return directory() ? 0 : roundUp(size, kPageSize); }

  // Shows the ranges writers have reported stored in their pages since this was last looked at
  // (ShownLength::settle), and tells watchers if that shows more. Called wherever the length is
  // shown, so a description asking is shown everything stored.
  void settle() {
    auto before = shown.of(size);
    if (shown.settle()) {
      publish();
      if (shown.of(size) > before) {
        changed();
      }
    }
  }

  // A file's byte-range locks, made by the first File.openLocks. Each FileLocks channel keeps a
  // reference, so they last as long as one holds them.
  std::shared_ptr<LockState> locks;

  // A directory's names, in the order they were made, and what a watcher is told about them.
  std::vector<std::shared_ptr<Node>> entries;
  Changes changes;
  bool removed = false;

  // The entry holding `wanted`, matched as every format here matches names, ignoring case.
  std::vector<std::shared_ptr<Node>>::iterator find(const char *wanted) {
    return std::find_if(entries.begin(), entries.end(),
                        [wanted](const auto &entry) { return sameName(entry->name, wanted); });
  }

  // Tells watchers of the directory naming this that it changed.
  void changed() {
    if (parent) {
      parent->changes.record(name, ::ChangeKind::CHANGED);
    }
  }
};

class DirectoryService;
class FileService;

// Everything this program holds: the trees, what they may grow to, and the channels it serves.
//
// There is one, whose limit every tree shares. Nothing in it is destroyed before the program
// ends, a private tree included.
class Volume {
public:
  // Both defined after the services, which must be complete types to destroy the channels.
  Volume(base::Executor &executor, uint64_t limit);
  ~Volume();

  base::Executor &executor() { return executor_; }
  const std::shared_ptr<Node> &root() const { return root_; }

  // The root of the private tree named `name`, made empty the first time it is asked for.
  std::shared_ptr<Node> privateRoot(const std::string &name) {
    for (const auto &[known, root] : privateRoots_) {
      if (known == name) {
        return root;
      }
    }
    privateRoots_.emplace_back(name, make(true, kRootMode));
    return privateRoots_.back().second;
  }

  // A new FileLocks channel on a file's locks, made the first time one is asked for.
  ChannelHandle serveLocks(Node &file, uint64_t process) {
    if (!file.locks) {
      file.locks = std::make_shared<LockState>();
    }
    return lockChannels_.serve(executor_, file.locks, process);
  }

  // Whether nothing may be changed. Set by the first mount asking for it and never cleared, as for
  // a volume on a device: a later mount cannot widen what an earlier one narrowed.
  bool readOnly() const { return readOnly_; }
  void restrict() { readOnly_ = true; }

  // How much may be held, and how much is: the page-rounded lengths of every file still held,
  // whether named or only open. In bytes. Then how many files and directories are held, the root
  // included.
  uint64_t limit() const { return limit_; }
  uint64_t used() const { return used_; }
  uint64_t count() const { return count_; }

  // Counted before its pages are made, since a node that fails to get them is forgotten as it is
  // destroyed.
  std::shared_ptr<Node> make(bool isDirectory, uint16_t mode) {
    auto node =
        std::make_shared<Node>(*this, isDirectory ? ::Kind::DIRECTORY : ::Kind::FILE, nextInode_++);
    node->mode = mode;
    ++count_;

    if (!isDirectory) {
      node->pages = base::PagesetRef::create(kPageSize);
      node->pages.alloc(0, kPageSize);
      node->claimed = kPageSize;
    }

    return node;
  }

  // A link, counted against the limit as a file of its target's length would be, so links cannot
  // take more than the limit allows. Null if they would pass it.
  std::shared_ptr<Node> makeLink(std::string target) {
    auto charged = roundUp(target.size(), kPageSize);
    if (charged > limit_ - std::min(limit_, used_)) {
      return nullptr;
    }

    auto node = std::make_shared<Node>(*this, ::Kind::SYMLINK, nextInode_++);
    node->mode = kLinkMode;
    ++count_;
    used_ += charged;
    node->size = target.size();
    node->target = std::move(target);
    return node;
  }

  // A socket's name, which holds nothing until something listens on it.
  std::shared_ptr<Node> makeSocket() {
    auto node = std::make_shared<Node>(*this, ::Kind::SOCKET, nextInode_++);
    node->mode = kSocketMode;
    ++count_;
    return node;
  }

  // Keeps a listener until the socket holding its other end closes it.
  void listen(std::shared_ptr<Listener> listener) {
    listeners_.push_back(listener);
    executor_.spawn(endListening(std::move(listener)));
  }

  // A node is gone: neither named nor open.
  void forget(const Node &node) {
    used_ -= roundUp(node.size, kPageSize);
    --count_;
  }

  // Sets a file's length. kNoMemory, with nothing changed, if the length would take the volume past
  // its limit, and kBusy for shortening a program or library something is running.
  SystemCallError resize(Node &file, uint64_t size);

  // Frees a file's whole pages [offset, offset + length), which then read as zeroes, leaving its
  // length: File.punchHole. kBusy for a program or library something is running.
  SystemCallError punch(Node &file, uint64_t offset, uint64_t length);

  // A file's channels are destroyed once their callers have gone, which is what lets go of a
  // removed file's pages.
  // A restricted channel changes nothing; see Directory.restrict. Files made through it are charged
  // to `payer`.
  ChannelHandle serveDirectory(std::shared_ptr<Node> directory, Payer payer,
                               bool restricted = false);
  // A file's channel may not write if `restricted`, nor map anything unless `readable`.
  ChannelHandle serveFile(std::shared_ptr<Node> file, bool restricted = false,
                          bool readable = true);

  // The directory a channel leads to, if its far end is one served here: `peer` is the channel's
  // ChannelInfo.peerId. Null for anything else. `restricted` says whether the channel is read-only.
  std::shared_ptr<Node> servedDirectory(uint64_t peer, bool &restricted) const;

private:
  base::Task endListening(std::shared_ptr<Listener> listener);

  base::Executor &executor_;
  uint64_t limit_;
  uint64_t used_ = 0;
  uint64_t count_ = 0;
  bool readOnly_ = false;

  // Never reused, since an inode identifies a file to stat() for as long as anything holds it.
  uint64_t nextInode_ = 1;
  std::shared_ptr<Node> root_;
  std::vector<std::pair<std::string, std::shared_ptr<Node>>> privateRoots_;

  ServedChannels<DirectoryService, rpc::Directory::Server> directoryChannels_;
  ServedChannels<FileService, rpc::File::Server> fileChannels_;
  LockChannels lockChannels_;
  std::vector<std::shared_ptr<Listener>> listeners_;
};

Node::~Node() { volume.forget(*this); }

SystemCallError Volume::resize(Node &file, uint64_t size) {
  auto had = roundUp(file.size, kPageSize);
  auto wants = roundUp(size, kPageSize);
  if ((wants > had) && (wants - had > limit_ - std::min(limit_, used_))) {
    return SystemCallError::kNoMemory;
  }

  // A program or library something is running is not cut short under it. A writable mapping of the
  // pages, held while the length changes, is refused while one is (kernel/memory/memory.md#images),
  // and keeps it from starting meanwhile.
  base::Vmar fence;
  if ((size < file.size) && file.pages.valid()) {
    try {
      fence = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
      fence.map(file.pages, kPageSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
                fence.start());
    } catch (const BusyException &) {
      return SystemCallError::kBusy;
    } catch (const std::exception &) {
      return SystemCallError::kNoMemory;
    }
  }

  try {
    // Grown to exactly what is wanted: growing a pageset costs the kernel at most a table node per
    // level the table gains, so there is nothing to amortize.
    auto capacity = file.pages.size();
    if (wants > capacity) {
      file.pages.resize(wants);
      capacity = wants;
    }

    if (file.claimed < capacity) {
      file.pages.alloc(file.claimed, capacity - file.claimed);
      file.claimed = capacity;
    }

    if (size < file.size) {
      // The bytes past the new end in its last page, which would otherwise read back if the file
      // grew again. Through a mapping of that one page, since the pages are only reachable by
      // mapping them.
      auto page = roundDown(size, kPageSize);
      if ((size != page) && (page < file.size)) {
        auto reservation = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
        auto at = reservation.map(file.pages, kPageSize, MemoryPermissions::kReadWrite,
                                  MemoryCache::kWriteBack, page, reservation.start());
        auto end = std::min(file.size, page + kPageSize);
        memset(reinterpret_cast<uint8_t *>(at) + (size - page), 0, end - size);
      }

      // Every page past the new end, not just the old length's: a mapping from when the file was
      // longer can still store past its end, and those pages must read as zeroes if it grows back
      // over them. A store through such a mapping after this is not caught, and would reappear.
      if (wants < capacity) {
        file.pages.discard(wants, capacity - wants);
      }
    }
  } catch (const std::exception &thrown) {
    desktop::base::logWarning("Resizing a %llu-byte file to %llu failed: %s.",
                              static_cast<unsigned long long>(file.size),
                              static_cast<unsigned long long>(size), thrown.what());
    return SystemCallError::kNoMemory;
  }

  used_ = used_ - had + wants;
  file.size = size;
  file.publish();
  return SystemCallError::kSuccess;
}

SystemCallError Volume::punch(Node &file, uint64_t offset, uint64_t length) {
  auto end = std::min(offset + length, roundUp(file.size, kPageSize));
  if ((offset >= end) || !file.pages.valid()) {
    return SystemCallError::kSuccess;
  }

  // A program or library something is running keeps its pages, as in resize().
  try {
    auto fence = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
    fence.map(file.pages, kPageSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
              fence.start());
    file.pages.discard(offset, end - offset);
  } catch (const BusyException &) {
    return SystemCallError::kBusy;
  } catch (const std::exception &) {
    return SystemCallError::kNoMemory;
  }
  return SystemCallError::kSuccess;
}

// A directory, and everything a caller holding it can reach. A restricted one changes nothing and
// opens nothing that can; see Directory.restrict.
class DirectoryService : public rpc::Directory::Service {
public:
  DirectoryService(Volume &volume, std::shared_ptr<Node> directory, Payer payer, bool restricted)
      : volume_(volume), directory_(std::move(directory)), payer_(std::move(payer)),
        restricted_(restricted) {}

  base::rpc::Handled restrict(RestrictContext context) override {
    context.handles.directory = base::Channel(volume_.serveDirectory(directory_, payer_, true));
    context.reply();
    co_return;
  }

  base::rpc::Handled open(OpenContext context) override {
    if (!searchable(context)) {
      co_return;
    }

    auto found = directory_->find(context.params().getName().cStr());
    if (found == directory_->entries.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Described rather than opened, so a walk can report it.
    if ((*found)->socket()) {
      context.results().setSocket(true);
      context.results().setModified((*found)->modified);
      context.results().setInode((*found)->inode);
      context.results().setMode((*found)->mode);
      context.reply();
      co_return;
    }

    // kInvalid, the answer every format gives for opening a directory or a link as a file. A walk
    // then asks readLink.
    if ((*found)->directory() || (*found)->link()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    // Readable and writable only as the owner may read and write the file now; see
    // Directory.open.
    context.handles.file = base::Channel(volume_.serveFile(
        *found, restricted_ || !(*found)->writable(), ((*found)->mode & kOwnerRead) != 0));
    context.reply();
    co_return;
  }

  base::rpc::Handled openDirectory(OpenDirectoryContext context) override {
    if (!searchable(context)) {
      co_return;
    }

    auto found = directory_->find(context.params().getName().cStr());
    if ((found == directory_->entries.end()) || !(*found)->directory()) {
      // A link is not a directory, and saying so lets a walk follow it.
      context.fail(((found != directory_->entries.end()) && (*found)->link())
                       ? SystemCallError::kInvalid
                       : SystemCallError::kNotFound);
      co_return;
    }

    context.handles.directory = base::Channel(volume_.serveDirectory(*found, payer_, restricted_));
    context.reply();
    co_return;
  }

  base::rpc::Handled readLink(ReadLinkContext context) override {
    if (!searchable(context)) {
      co_return;
    }

    auto found = directory_->find(context.params().getName().cStr());
    if ((found == directory_->entries.end()) || !(*found)->link()) {
      context.fail((found == directory_->entries.end()) ? SystemCallError::kNotFound
                                                        : SystemCallError::kInvalid);
      co_return;
    }

    const auto &link = **found;
    context.results().setTarget(link.target.c_str());
    context.results().setModified(link.modified);
    context.results().setReadOnly(readOnly());
    context.results().setInode(link.inode);
    context.reply();
    co_return;
  }

  base::rpc::Handled list(ListContext context) override {
    if (!(directory_->mode & kOwnerRead)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    const auto &entries = directory_->entries;
    auto cursor = context.params().getCursor();
    if (cursor > entries.size()) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto count = std::min<uint32_t>(static_cast<uint32_t>(entries.size()) - cursor, kListBatch);
    auto listed = context.results().initEntries(count);
    for (uint32_t index = 0; index < count; ++index) {
      const auto &entry = *entries[cursor + index];
      listed[index].setName(entry.name.c_str());
      listed[index].setSize(entry.size);
      listed[index].setKind(entry.kind);
      listed[index].setMode(entry.mode);
      listed[index].setModified(entry.modified);
      listed[index].setReadOnly(locked() || !entry.writable());
      listed[index].setInode(entry.inode);
      listed[index].setAllocated(entry.allocated());
    }

    context.results().setNext(cursor + count);
    context.results().setMore(cursor + count < entries.size());
    context.reply();
    co_return;
  }

  base::rpc::Handled info(InfoContext context) override {
    context.results().setModified(directory_->modified);
    context.results().setReadOnly(readOnly());
    context.results().setInode(directory_->inode);
    context.results().setChanges(directory_->changes.count());
    context.results().setMode(directory_->mode);
    context.reply();
    co_return;
  }

  base::rpc::Handled create(CreateContext context) override {
    if (!searchable(context)) {
      co_return;
    }

    std::string name = context.params().getName().cStr();
    auto isDirectory = context.params().getDirectory();
    if (auto refused = refuseName(name); refused != SystemCallError::kSuccess) {
      context.fail(refused);
      co_return;
    }

    std::shared_ptr<Node> made;
    try {
      made = volume_.make(isDirectory, context.params().getMode() & kModeBits);

      // The program making the file pays for it from now on, however long it is or whoever writes
      // it, and this program again once that one has ended with nothing else mapping the file.
      if (made->pages.valid() && payer_) {
        made->pages.chargeIfRunning(payer_->handle());
      }
    } catch (const std::exception &thrown) {
      desktop::base::logWarning("Creating %s failed: %s.", name.c_str(), thrown.what());
      context.fail(SystemCallError::kNoMemory);
      co_return;
    }

    made->parent = directory_.get();
    made->name = name;
    directory_->entries.push_back(made);
    directory_->modified = made->modified;
    directory_->changes.record(name, ::ChangeKind::ADDED);

    // A directory returns no handle; the caller then uses openDirectory. A file's channel may write
    // whatever its mode says, as the descriptor open(O_CREAT) returns can.
    if (!isDirectory) {
      context.handles.file = base::Channel(volume_.serveFile(std::move(made)));
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled createLink(CreateLinkContext context) override {
    if (!searchable(context)) {
      co_return;
    }

    std::string name = context.params().getName().cStr();
    std::string target = context.params().getTarget().cStr();

    if (readOnly()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    if (directory_->removed) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!text::valid(name) || !text::valid(target)) {
      context.fail(SystemCallError::kIllegalSequence);
      co_return;
    }

    if (!linkTargetFits(target)) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    if (!storable(name)) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    if (directory_->find(name.c_str()) != directory_->entries.end()) {
      context.fail(SystemCallError::kExists);
      co_return;
    }

    auto made = volume_.makeLink(std::move(target));
    if (!made) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    made->parent = directory_.get();
    made->name = name;
    directory_->entries.push_back(made);
    directory_->modified = made->modified;
    directory_->changes.record(name, ::ChangeKind::ADDED);
    context.reply();
    co_return;
  }

  base::rpc::Handled bind(BindContext context) override {
    if (!searchable(context)) {
      co_return;
    }

    std::string name = context.params().getName().cStr();
    if (auto refused = refuseName(name); refused != SystemCallError::kSuccess) {
      context.fail(refused);
      co_return;
    }

    auto made = volume_.makeSocket();
    made->parent = directory_.get();
    made->name = name;
    directory_->entries.push_back(made);
    directory_->modified = made->modified;
    directory_->changes.record(name, ::ChangeKind::ADDED);
    context.reply();
    co_return;
  }

  base::rpc::Handled listen(ListenContext context) override {
    if (!searchable(context)) {
      co_return;
    }

    // Answering a name's connections is acting as what it names, which a reader cannot.
    if (restricted_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto found = directory_->find(context.params().getName().cStr());
    if (found == directory_->entries.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!(*found)->socket()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (!(*found)->listener.expired()) {
      context.fail(SystemCallError::kExists);
      co_return;
    }

    auto listener = std::make_shared<Listener>();
    listener->channel = context.paramHandles.listener.take();
    listener->type = context.params().getType();
    (*found)->listener = listener;
    volume_.listen(std::move(listener));
    context.reply();
    co_return;
  }

  // Hands the connection to the listener. The queue of connections it has not yet accepted is its
  // end of the listener channel, so a full one refuses this as the channel refuses a write.
  base::rpc::Handled connect(ConnectContext context) override {
    if (!searchable(context)) {
      co_return;
    }

    auto found = directory_->find(context.params().getName().cStr());
    if (found == directory_->entries.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!(*found)->socket()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    auto listener = (*found)->listener.lock();
    if (!listener) {
      context.fail(SystemCallError::kPeerClosed);
      co_return;
    }
    if (listener->type != context.params().getType()) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    Handle connection = context.paramHandles.connection.handle();
    auto sent = base::channelWrite(listener->channel.handle(), nullptr, 0, &connection, 1);
    if (sent != SystemCallError::kSuccess) {
      context.fail((sent == SystemCallError::kNotReady) ? SystemCallError::kNotReady
                                                        : SystemCallError::kPeerClosed);
      co_return;
    }

    (void)context.paramHandles.connection.release();
    context.reply();
    co_return;
  }

  // Storage is let go once nothing holds the file open, rather than now, as POSIX asks of unlink().
  base::rpc::Handled remove(RemoveContext context) override {
    if (!searchable(context)) {
      co_return;
    }

    if (readOnly()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto found = directory_->find(context.params().getName().cStr());
    if (found == directory_->entries.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if ((*found)->directory() && !(*found)->entries.empty()) {
      context.fail(SystemCallError::kNotReady);
      co_return;
    }

    auto stored = (*found)->name;
    unlink(found);
    directory_->changes.record(stored, ::ChangeKind::REMOVED);
    context.reply();
    co_return;
  }

  base::rpc::Handled rename(RenameContext context) override {
    if (!searchable(context)) {
      co_return;
    }

    std::string name = context.params().getName().cStr();
    std::string to = context.params().getTo().cStr();

    // Where the name goes: this directory, or the one `into` leads to, which must be served here.
    auto into = directory_;
    if (context.paramHandles.into.valid()) {
      uint64_t peer = 0;
      try {
        peer = context.paramHandles.into.take().peerId();
      } catch (const std::exception &) {
      }

      auto intoRestricted = false;
      into = volume_.servedDirectory(peer, intoRestricted);
      if (into && (intoRestricted || !into->writable() || !(into->mode & kOwnerExecute))) {
        context.fail(SystemCallError::kAccessDenied);
        co_return;
      }
      if (!into) {
        context.fail(SystemCallError::kBadFile);
        co_return;
      }
      if (into->removed) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    }

    if (readOnly()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto source = directory_->find(name.c_str());
    if (source == directory_->entries.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!text::valid(to)) {
      context.fail(SystemCallError::kIllegalSequence);
      co_return;
    }

    if (!storable(to)) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }

    // A destination differing from the source only in case is the source itself, and the rename
    // only changes how its name is spelled. Renaming to the same spelling changes nothing, as POSIX
    // has it.
    auto moving = *source;
    auto from = moving->name;
    if ((into == directory_) && (from == to)) {
      context.reply();
      co_return;
    }

    auto existing = into->find(to.c_str());
    auto replaced = (existing != into->entries.end()) && (*existing != moving);
    if (replaced) {
      if (!context.params().getReplace()) {
        context.fail(SystemCallError::kExists);
        co_return;
      }

      if ((*existing)->directory() != moving->directory()) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }

      if ((*existing)->directory() && !(*existing)->entries.empty()) {
        context.fail(SystemCallError::kNotReady);
        co_return;
      }
    }

    // A directory cannot go inside itself, which would leave it and everything in it reachable
    // from nothing.
    if (moving->directory()) {
      for (const auto *at = into.get(); at; at = at->parent) {
        if (at == moving.get()) {
          context.fail(SystemCallError::kInvalid);
          co_return;
        }
      }
    }

    if (replaced) {
      unlink(*into, existing);
    }

    if (into != directory_) {
      directory_->entries.erase(source);
      into->entries.push_back(moving);
      moving->parent = into.get();
      into->modified = now();
    }

    moving->name = to;
    directory_->modified = now();
    directory_->changes.record(from, ::ChangeKind::REMOVED);
    into->changes.record(to, replaced ? ::ChangeKind::CHANGED : ::ChangeKind::ADDED);
    context.reply();
    co_return;
  }

  // The owner may date and change the mode of what it may not write, so only the volume and the
  // channel refuse these.
  base::rpc::Handled setModified(SetModifiedContext context) override {
    if (!searchable(context)) {
      co_return;
    }

    if (locked()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto found = directory_->find(context.params().getName().cStr());
    if (found == directory_->entries.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    (*found)->modified = context.params().getModified();
    (*found)->publish();
    (*found)->changed();
    context.reply();
    co_return;
  }

  base::rpc::Handled setMode(SetModeContext context) override {
    if (!searchable(context)) {
      co_return;
    }

    if (locked()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto found = directory_->find(context.params().getName().cStr());
    if (found == directory_->entries.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if ((*found)->link()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    (*found)->mode = context.params().getMode() & kModeBits;
    (*found)->changed();
    context.results().setMode((*found)->mode);
    context.reply();
    co_return;
  }

  base::rpc::Handled watch(WatchContext context) override {
    auto seen = context.params().getSeen();
    while ((directory_->changes.count() == seen) && !directory_->removed && !ended_) {
      auto parked = directory_->changes.park(this);
      (void)co_await base::Awaitable(volume_.executor(), parked.handle());
    }

    // Nobody to answer.
    if (ended_) {
      co_return;
    }

    if (directory_->removed) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    directory_->changes.answer(context.results(), seen);
    context.reply();
    co_return;
  }

  // The caller's channel closed. Resume its parked watches so their frames finish instead of
  // waiting for a change nobody will be told about.
  void end() {
    ended_ = true;
    directory_->changes.release(this);
  }

private:
  // Whether no name may be made, removed or renamed here: the volume's or the channel's
  // restriction, or the directory's mode.
  bool readOnly() const { return locked() || !directory_->writable(); }

  // Whether nothing may be changed through this channel, a name's time and mode included.
  bool locked() const { return volume_.readOnly() || restricted_; }

  // Whether the names here may be looked up, which the owner's execute bit allows a directory, as
  // POSIX's search permission. Answers kAccessDenied if not. Listing needs the read bit instead.
  template <typename Context> bool searchable(Context &context) const {
    if (directory_->mode & kOwnerExecute) {
      return true;
    }
    context.fail(SystemCallError::kAccessDenied);
    return false;
  }

  // Takes a name out of this directory. What it named lives on while anything holds it.
  // Why `name` cannot be made here, or kSuccess.
  SystemCallError refuseName(const std::string &name) {
    if (readOnly()) {
      return SystemCallError::kAccessDenied;
    }

    // A removed directory takes no names, since nothing could reach them.
    if (directory_->removed) {
      return SystemCallError::kNotFound;
    }
    if (!text::valid(name)) {
      return SystemCallError::kIllegalSequence;
    }
    if (!storable(name)) {
      return SystemCallError::kBadFormat;
    }
    if (directory_->find(name.c_str()) != directory_->entries.end()) {
      return SystemCallError::kExists;
    }
    return SystemCallError::kSuccess;
  }

  void unlink(std::vector<std::shared_ptr<Node>>::iterator found) { unlink(*directory_, found); }

  static void unlink(Node &directory, std::vector<std::shared_ptr<Node>>::iterator found) {
    auto node = *found;
    directory.entries.erase(found);
    directory.modified = now();
    node->parent = nullptr;

    // A removed directory's watchers are told it is gone.
    if (node->directory()) {
      node->removed = true;
      node->changes.wake();
    }
  }

  Volume &volume_;
  std::shared_ptr<Node> directory_;
  Payer payer_;
  bool restricted_ = false;
  bool ended_ = false;

public:
  const std::shared_ptr<Node> &directory() const { return directory_; }
  bool restricted() const { return restricted_; }
};

// A file: its pages and length.
class FileService : public rpc::File::Service {
public:
  FileService(Volume &volume, std::shared_ptr<Node> file, bool restricted, bool readable)
      : volume_(volume), file_(std::move(file)), restricted_(restricted), readable_(readable) {
    ++file_->opened;
  }

  // A name outlives its channels, so the page publishing its length goes with the last. What this
  // channel held is shown, since nothing can store into it now.
  ~FileService() {
    confirm(0, 0);
    if (!--file_->opened) {
      file_->state.release();
    }
  }

  base::rpc::Handled info(InfoContext context) override {
    file_->settle();
    context.results().setSize(file_->shown.of(file_->size));
    context.results().setAllocated(file_->allocated());
    context.results().setModified(file_->modified);
    context.results().setReadOnly(readOnly());
    context.results().setInode(file_->inode);
    context.results().setMode(file_->mode);
    context.reply();
    co_return;
  }

  // Every opener gets the same pages, so they share them: a store through one mapping is what the
  // next read through another finds, as for a file on a volume.
  base::rpc::Handled map(MapContext context) override {
    if (!readable_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    // Never kAlloc: the length is this program's to change, through setSize and allocate, and a
    // holder able to grow the pageset could reach pages beyond what the limit allows for.
    auto rights = PagesetRights::kDuplicate | PagesetRights::kTransfer | PagesetRights::kRead |
                  PagesetRights::kExecute;
    if (!readOnly()) {
      rights = rights | PagesetRights::kWrite;
    }

    context.handles.pages = file_->pages.duplicate(rights);
    file_->settle();
    auto shown = file_->shown.of(file_->size);
    if (!readOnly() &&
        file_->state.make(file_->shown, file_->size, file_->modified, file_->allocated())) {
      context.handles.state = file_->state.share();
    }
    context.results().setOffset(0);
    context.results().setSize(shown);
    context.results().setAllocated(file_->allocated());
    context.results().setModified(file_->modified);
    context.results().setReadOnly(readOnly());
    context.results().setInode(file_->inode);
    context.results().setMode(file_->mode);
    context.reply();
    co_return;
  }

  // There is nothing to write back, so this only says the file changed. A program calls it once it
  // has finished writing (libc's close and fsync both do), which makes it the moment to tell a
  // watcher of stores through a mapping, which nothing here sees, and to show what write() reported
  // stored. Nothing tells a watcher of a store through a mapping that is never flushed.
  base::rpc::Handled flush(FlushContext context) override {
    file_->settle();
    file_->changed();
    context.reply();
    co_return;
  }

  // Pages here are memory with no generations to count, so no version (File.version).
  base::rpc::Handled version(VersionContext context) override {
    context.results().setVersion(0);
    context.reply();
    co_return;
  }

  base::rpc::Handled setSize(SetSizeContext context) override {
    if (readOnly()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    // A length set outright is shown whole, whatever writes were storing into the old one.
    file_->shown.clear();
    if (auto status = volume_.resize(*file_, context.params().getSize());
        status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    file_->modified = now();
    file_->publish();
    file_->changed();
    context.results().setSize(file_->size);
    context.reply();
    co_return;
  }

  // The pages' memory is freed. The limit counts lengths, so it gives nothing back.
  base::rpc::Handled punchHole(PunchHoleContext context) override {
    auto offset = context.params().getOffset();
    auto length = context.params().getLength();
    if ((offset % kPageSize) || (length % kPageSize) || (offset + length < offset)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (readOnly()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    if (auto status = volume_.punch(*file_, offset, length); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    file_->modified = now();
    file_->publish();
    file_->changed();
    context.reply();
    co_return;
  }

  // The space is the limit's: nothing is set aside for the range, since its pages are produced when
  // stored to, and a full machine is found then, as for any other memory.
  base::rpc::Handled allocate(AllocateContext context) override {
    if (readOnly()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    // An append starts where the file ends now. Nothing here waits, so no other request changes
    // the length before this one has grown it.
    auto before = file_->size;
    auto offset = context.params().getAppend() ? before : context.params().getOffset();
    auto length = context.params().getLength();
    if (offset + length < offset) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    // What writers reported stored first, this channel's last write among them, so the ranges
    // held stay few.
    file_->settle();

    // Held before the length grows, so the growth is never shown before the store fills it. The
    // pending count published with it tells a description that the length may be behind.
    auto store = context.params().getStore();
    auto end = offset + length;
    uint64_t generation = (store && (end > file_->shown.of(before))) ? reports_.next() : 0;
    auto held = store && file_->shown.hold(offset, end, this, before, reports_.word(), generation);
    if (!held) {
      generation = 0;
    }
    if (end > before) {
      if (auto status = volume_.resize(*file_, end); status != SystemCallError::kSuccess) {
        if (held) {
          (void)file_->shown.confirm(offset, end, this);
          file_->publish();
        }
        context.fail(status);
        co_return;
      }
    }

    // Allocation comes before a write, so it is when the write is dated. Growth for a store is
    // reported once it is shown.
    file_->modified = now();
    file_->publish();
    if (!store && (file_->size != before)) {
      file_->changed();
    }

    context.results().setSize(file_->size);
    context.results().setOffset(offset);
    context.results().setHeld(held);
    context.results().setGeneration(generation);
    if (held) {
      context.handles.reports = reports_.handOut();
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled stored(StoredContext context) override {
    auto offset = context.params().getOffset();
    auto end = offset + context.params().getLength();
    if (end > offset) {
      confirm(offset, end);
    }
    context.reply();
    co_return;
  }

  // No reply: the method is one-way, and the page is what confirms; this only has it looked at now.
  base::rpc::Handled reported(ReportedContext context) override {
    file_->settle();
    co_return;
  }

  base::rpc::Handled openLocks(OpenLocksContext context) override {
    context.handles.locks =
        base::Channel(volume_.serveLocks(*file_, context.params().getProcess()));
    context.reply();
    co_return;
  }

  base::rpc::Handled clone(CloneContext context) override {
    context.handles.file = base::Channel(volume_.serveFile(file_, restricted_, readable_));
    context.reply();
    co_return;
  }

private:
  bool readOnly() const { return volume_.readOnly() || restricted_; }

  // Confirms a range this channel held, or every one with `end` zero, and shows what that reveals.
  void confirm(uint64_t start, uint64_t end) {
    auto before = file_->shown.of(file_->size);
    if (file_->shown.confirm(start, end, this)) {
      file_->publish();
      if (file_->shown.of(file_->size) > before) {
        file_->changed();
      }
    }
  }

  Volume &volume_;
  std::shared_ptr<Node> file_;
  bool restricted_ = false;

  // Whether the owner could read the file when this channel was opened, without which it maps
  // nothing. A file being made is readable whatever its mode, as its writer is writable.
  bool readable_ = true;

  // Where this channel's writer reports the ranges it held stored. Destroyed after the destructor
  // has confirmed whatever it still held.
  filesystem::StoredReports reports_;
};

Volume::Volume(base::Executor &executor, uint64_t limit)
    : executor_(executor), limit_(limit), directoryChannels_(executor), fileChannels_(executor) {
  root_ = make(true, kRootMode);
}

Volume::~Volume() = default;

ChannelHandle Volume::serveDirectory(std::shared_ptr<Node> directory, Payer payer,
                                     bool restricted) {
  return directoryChannels_.serve(std::make_unique<DirectoryService>(*this, std::move(directory),
                                                                     std::move(payer), restricted));
}

std::shared_ptr<Node> Volume::servedDirectory(uint64_t peer, bool &restricted) const {
  auto *found = directoryChannels_.find(peer);
  restricted = found && found->restricted();
  return found ? found->directory() : nullptr;
}

ChannelHandle Volume::serveFile(std::shared_ptr<Node> file, bool restricted, bool readable) {
  return fileChannels_.serve(
      std::make_unique<FileService>(*this, std::move(file), restricted, readable));
}

base::Task Volume::endListening(std::shared_ptr<Listener> listener) {
  co_await base::Awaitable(executor_, listener->channel.handle(), kSignalPeerClosed);
  std::erase(listeners_, listener);
}

class Mounter : public rpc::FileSystem::Service {
public:
  explicit Mounter(Volume &volume) : volume_(volume) {}

  base::rpc::Handled probe(ProbeContext context) override {
    auto recognised = ours(context);

    context.results().setRecognised(recognised);
    context.results().setLabel(recognised ? kLabel : "");
    context.results().setIdentifier(recognised ? kSource : "");
    context.results().setFormat(recognised ? kFormat : "");
    context.reply();
    co_return;
  }

  base::rpc::Handled mount(MountContext context) override {
    if (!ours(context)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (context.params().getReadOnly()) {
      volume_.restrict();
    }

    std::string_view source = context.params().getSource().cStr();
    auto root = source.starts_with(kPrivatePrefix)
                    ? volume_.privateRoot(std::string(source.substr(kPrivatePrefix.size())))
                    : volume_.root();
    base::Process payer = context.paramHandles.payer.take();
    context.handles.root = base::Channel(volume_.serveDirectory(
        std::move(root),
        payer.valid() ? std::make_shared<const base::Process>(std::move(payer)) : nullptr));
    context.results().setLabel(kLabel);
    context.results().setIdentifier(kSource);
    context.results().setFormat(kFormat);
    context.results().setReadOnly(volume_.readOnly());
    context.reply();
    co_return;
  }

  // Nothing to write: there is no device, and the pages are already where every reader finds them.
  base::rpc::Handled flush(FlushContext context) override {
    if (!ours(context)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.reply();
    co_return;
  }

  // In pages, against the limit rather than the machine's free memory, which the limit is set from
  // but which other programs also take from.
  base::rpc::Handled space(SpaceContext context) override {
    if (!ours(context)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.results().setBlockSize(kPageSize);
    context.results().setTotalBlocks(volume_.limit() / kPageSize);
    context.results().setFreeBlocks((volume_.limit() - std::min(volume_.limit(), volume_.used())) /
                                    kPageSize);
    context.results().setFiles(volume_.count());
    context.reply();
    co_return;
  }

private:
  // The shared source, or a private one with a name after the prefix.
  template <typename Context> static bool ours(Context &context) {
    std::string_view source = context.params().getSource().cStr();
    return (source == kSource) ||
           (source.starts_with(kPrivatePrefix) && (source.size() > kPrivatePrefix.size()));
  }

  Volume &volume_;
};

// Half the machine's memory, as Linux's tmpfs takes by default. The pages are no process's, so
// ending one does not recover them, and an unlimited /tmp could fill the machine with memory that
// nothing would give back. See services/files.md#temporary-files.
uint64_t limitFromMemory() {
  SystemMemoryInfo memory = {};
  if (base::systemMemoryInfo(&memory) != SystemCallError::kSuccess) {
    return 0;
  }

  return roundDown(memory.totalPages * memory.pageSize / 2, kPageSize);
}
} // namespace
} // namespace desktop::filesystem

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  if (!provider.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  auto limit = desktop::filesystem::limitFromMemory();
  if (!limit) {
    desktop::base::logError("The machine's memory size is unknown, so nothing can be held.");
    return 1;
  }

  desktop::base::logInfo("Temporary files may take %llu MB.",
                         static_cast<unsigned long long>(limit >> 20));

  try {
    desktop::filesystem::Volume volume(executor, limit);
    desktop::filesystem::Mounter mounter(volume);
    desktop::filesystem::FileSystemProvider answering(executor, mounter);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);
    server.start();
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not start: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
