/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The host's folders shared with the guest
 *   Desktop Machines Service
 **********************************************************/
#include "files.h"
#include <algorithm>
#include <base/log.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <filesystem/name.h>
#include <filesystem/view.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <unordered_map>

namespace desktop::machines::monitor::virtio {
namespace view = filesystem::view;
namespace {

// Linux's FUSE protocol as its include/uapi/linux/fuse.h describes it, at the version answered:
// what this device takes and gives, and nothing it does not.
constexpr uint32_t kMajor = 7;
constexpr uint32_t kMinor = 31;

enum Opcode : uint32_t {
  kLookup = 1,
  kForget = 2,
  kGetAttributes = 3,
  kSetAttributes = 4,
  kReadLink = 5,
  kMakeLink = 6,
  kMakeNode = 8,
  kMakeDirectory = 9,
  kUnlink = 10,
  kRemoveDirectory = 11,
  kRename = 12,
  kHardLink = 13,
  kOpen = 14,
  kRead = 15,
  kWrite = 16,
  kSpace = 17,
  kRelease = 18,
  kSync = 20,
  kFlush = 25,
  kInit = 26,
  kOpenDirectory = 27,
  kReadDirectory = 28,
  kReleaseDirectory = 29,
  kSyncDirectory = 30,
  kCreate = 35,
  kDestroy = 38,
  kBatchForget = 42,
  kAllocate = 43,
  kRenameWithFlags = 45,
  kSyncAll = 50,
};

// What INIT offers, of what Linux asks for: reads in parallel, O_TRUNC passed to OPEN, writes of
// more than a page, cached pages dropped when a file's time or size changes, lookups in one
// directory in parallel, requests of up to kMostPages, and link targets cached.
constexpr uint32_t kOffered =
    (1u << 0) | (1u << 3) | (1u << 5) | (1u << 12) | (1u << 18) | (1u << 22) | (1u << 23);

// SETATTR's fields to change.
constexpr uint32_t kSetMode = 1u << 0;
constexpr uint32_t kSetUser = 1u << 1;
constexpr uint32_t kSetGroup = 1u << 2;
constexpr uint32_t kSetSize = 1u << 3;
constexpr uint32_t kSetModified = 1u << 5;
constexpr uint32_t kSetHandle = 1u << 6;
constexpr uint32_t kSetModifiedNow = 1u << 8;

// GETATTR names an open file, and RENAME2 refuses to replace.
constexpr uint32_t kAttributesOfHandle = 1;
constexpr uint32_t kNoReplace = 1;

// Linux's open flags, the same on both architectures.
constexpr uint32_t kAccessModes = 3;
constexpr uint32_t kExclusive = 0200;
constexpr uint32_t kTruncate = 01000;

// The node of the root, which Linux knows without looking it up.
constexpr uint64_t kRoot = 1;

// Every file is the guest's user's, whose number the agent gives it (../agent.md#user).
constexpr uint32_t kOwner = 1000;

// How long Linux keeps a name or attributes without asking again. Short, as files change on the
// host without Linux being told.
constexpr uint64_t kValidSeconds = 1;

// The most a READ or WRITE carries, and the arguments kept of any other request: two names and a
// link's target.
constexpr uint32_t kPage = 4096;
constexpr uint32_t kMostPages = 256;
constexpr uint32_t kMostTransfer = kMostPages * kPage;
constexpr size_t kMostArguments = 2 * kPage + 1024;

struct InHeader {
  uint32_t length;
  uint32_t opcode;
  uint64_t unique;
  uint64_t node;
  uint32_t user;
  uint32_t group;
  uint32_t process;
  uint16_t extensions;
  uint16_t padding;
};
static_assert(sizeof(InHeader) == 40);

struct OutHeader {
  uint32_t length;
  int32_t error;
  uint64_t unique;
};
static_assert(sizeof(OutHeader) == 16);

struct Attributes {
  uint64_t inode;
  uint64_t size;
  uint64_t blocks;
  uint64_t accessed;
  uint64_t modified;
  uint64_t changed;
  uint32_t accessedNanoseconds;
  uint32_t modifiedNanoseconds;
  uint32_t changedNanoseconds;
  uint32_t mode;
  uint32_t links;
  uint32_t user;
  uint32_t group;
  uint32_t device;
  uint32_t blockSize;
  uint32_t flags;
};
static_assert(sizeof(Attributes) == 88);

struct EntryOut {
  uint64_t node;
  uint64_t generation;
  uint64_t entryValid;
  uint64_t attributesValid;
  uint32_t entryValidNanoseconds;
  uint32_t attributesValidNanoseconds;
  Attributes attributes;
};
static_assert(sizeof(EntryOut) == 128);

struct AttributesOut {
  uint64_t valid;
  uint32_t validNanoseconds;
  uint32_t unused;
  Attributes attributes;
};
static_assert(sizeof(AttributesOut) == 104);

struct InitIn {
  uint32_t major;
  uint32_t minor;
  uint32_t readahead;
  uint32_t flags;
};

struct InitOut {
  uint32_t major;
  uint32_t minor;
  uint32_t readahead;
  uint32_t flags;
  uint16_t background;
  uint16_t congestion;
  uint32_t mostWrite;
  uint32_t timeGranularity;
  uint16_t mostPages;
  uint16_t mapAlignment;
  uint32_t flags2;
  uint32_t stackDepth;
  uint16_t timeout;
  uint16_t unused[11];
};
static_assert(sizeof(InitOut) == 64);

struct GetAttributesIn {
  uint32_t flags;
  uint32_t unused;
  uint64_t handle;
};

struct SetAttributesIn {
  uint32_t valid;
  uint32_t padding;
  uint64_t handle;
  uint64_t size;
  uint64_t lockOwner;
  uint64_t accessed;
  uint64_t modified;
  uint64_t changed;
  uint32_t accessedNanoseconds;
  uint32_t modifiedNanoseconds;
  uint32_t changedNanoseconds;
  uint32_t mode;
  uint32_t unused;
  uint32_t user;
  uint32_t group;
  uint32_t unused2;
};
static_assert(sizeof(SetAttributesIn) == 88);

struct OpenIn {
  uint32_t flags;
  uint32_t openFlags;
};

struct CreateIn {
  uint32_t flags;
  uint32_t mode;
  uint32_t umask;
  uint32_t openFlags;
};

struct OpenOut {
  uint64_t handle;
  uint32_t openFlags;
  int32_t backing;
};

// READ's, READDIR's and WRITE's.
struct TransferIn {
  uint64_t handle;
  uint64_t offset;
  uint32_t size;
  uint32_t transferFlags;
  uint64_t lockOwner;
  uint32_t flags;
  uint32_t padding;
};
static_assert(sizeof(TransferIn) == 40);

struct WriteOut {
  uint32_t size;
  uint32_t padding;
};

// RELEASE's, RELEASEDIR's, FSYNC's and FLUSH's start with the handle.
struct HandleIn {
  uint64_t handle;
  uint32_t flags;
};

struct MakeNodeIn {
  uint32_t mode;
  uint32_t device;
  uint32_t umask;
  uint32_t padding;
};

struct MakeDirectoryIn {
  uint32_t mode;
  uint32_t umask;
};

struct RenameIn {
  uint64_t directory;
  uint32_t flags;
  uint32_t padding;
};

struct SpaceOut {
  uint64_t blocks;
  uint64_t free;
  uint64_t available;
  uint64_t files;
  uint64_t freeFiles;
  uint32_t blockSize;
  uint32_t nameLength;
  uint32_t fragmentSize;
  uint32_t padding;
  uint32_t spare[6];
};
static_assert(sizeof(SpaceOut) == 80);

struct AllocateIn {
  uint64_t handle;
  uint64_t offset;
  uint64_t length;
  uint32_t mode;
  uint32_t padding;
};

struct ForgetOne {
  uint64_t node;
  uint64_t lookups;
};

struct DirectoryEntry {
  uint64_t inode;
  uint64_t offset;
  uint32_t nameLength;
  uint32_t type;
};
static_assert(sizeof(DirectoryEntry) == 24);

// What Linux mounts the folders by.
constexpr char kTag[] = "desktop";

struct [[gnu::packed]] Configuration {
  char tag[36];
  uint32_t requestQueues;
};

// Where a path is: in no shared folder and leading to none, in a directory above shared folders,
// which holds only the names leading to them, or in a shared folder, which may be changed or not.
enum class Kind { kMissing, kAbove, kShared };

struct Place {
  Kind kind = Kind::kMissing;
  bool write = false;
};

std::string join(std::string_view directory, std::string_view name) {
  std::string path(directory);
  if (path != "/") {
    path += '/';
  }
  path += name;
  return path;
}

// The error for a name Linux gives, or zero: one component, with neither "." nor ".." nor a slash.
int nameError(std::string_view name) {
  if (name.size() > 255) {
    return -ENAMETOOLONG;
  }
  return (name.empty() || (name == ".") || (name == "..") ||
          (name.find('/') != std::string_view::npos))
             ? -EINVAL
             : 0;
}

// The open flags of the host's for Linux's: how a file is opened and whether it is emptied. Linux
// gives a WRITE's offset whether or not the file appends, so O_APPEND is not passed on.
bool hostFlags(uint32_t flags, int &host) {
  switch (flags & kAccessModes) {
  case 0:
    host = O_RDONLY;
    break;
  case 1:
    host = O_WRONLY;
    break;
  case 2:
    host = O_RDWR;
    break;
  default:
    return false;
  }
  if (flags & kTruncate) {
    host |= O_TRUNC;
  }
  host |= O_CLOEXEC | O_NOFOLLOW;
  return true;
}

bool writes(uint32_t flags) { return (flags & kAccessModes) || (flags & kTruncate); }

// A file's number as Linux sees it, distinct across volumes. Numbers with the top bit set are the
// directories above the shared folders'.
uint64_t inodeOf(uint64_t device, uint64_t inode) {
  return (inode & ((uint64_t{1} << 48) - 1)) | ((device & 0x7fff) << 48);
}

uint64_t inodeAbove(std::string_view path) {
  uint64_t hash = 14695981039346656037ull;
  for (auto part : view::components(path)) {
    for (auto character : part) {
      hash = (hash ^ static_cast<uint8_t>(character)) * 1099511628211ull;
    }
    hash = (hash ^ '/') * 1099511628211ull;
  }
  return hash | (uint64_t{1} << 63);
}

Attributes attributesOf(const struct stat &status, bool write) {
  Attributes attributes = {};
  attributes.inode =
      inodeOf(static_cast<uint64_t>(status.st_dev), static_cast<uint64_t>(status.st_ino));
  attributes.size = static_cast<uint64_t>(status.st_size);
  attributes.blocks = static_cast<uint64_t>(status.st_blocks);
  attributes.modified = static_cast<uint64_t>(status.st_mtim.tv_sec);
  attributes.modifiedNanoseconds = static_cast<uint32_t>(status.st_mtim.tv_nsec);
  attributes.accessed = attributes.changed = attributes.modified;
  attributes.accessedNanoseconds = attributes.changedNanoseconds = attributes.modifiedNanoseconds;
  // What may not be changed says so to Linux's permission checks as well.
  attributes.mode = status.st_mode & (write ? ~0u : ~0222u);
  attributes.links = std::max<uint32_t>(static_cast<uint32_t>(status.st_nlink), 1);
  attributes.user = attributes.group = kOwner;
  attributes.blockSize = kPage;
  return attributes;
}
} // namespace

// The FUSE file system itself, on the device's thread: the nodes Linux holds and the files it has
// open. Nothing in it is shared with the machine's lock but the folders, which have a lock of
// their own.
//
// A node is a path, which Linux holds until it forgets it. Each name Linux gives is one component,
// and what Linux removes or renames through here changes the paths of the nodes it held at or below
// it, so a path stays the one Linux means and can only name what is in a shared folder. A node
// whose file was removed or replaced is gone: it is missing, so a link made where a directory was
// is not looked through. Paths are resolved by the host, which follows links in the directories
// above a file, but only within this process's own view: the folders and Linux's state
// (services/machines.md#shared-folders).
class FileServer {
public:
  explicit FileServer(std::vector<SharedFolder> folders) {
    share(std::move(folders));
    started_ = static_cast<uint64_t>(time(nullptr));
    forgetAll();
  }

  ~FileServer() { forgetAll(); }

  void share(std::vector<SharedFolder> folders) {
    std::vector<SharedFolder> kept;
    for (auto &folder : folders) {
      if (view::checkPath(folder.path) && !view::withheld(folder.path)) {
        kept.push_back({view::normal(folder.path), folder.write});
      }
    }
    std::lock_guard locked(sharing_);
    folders_ = std::make_shared<const std::vector<SharedFolder>>(std::move(kept));
  }

  // Forgets every node and closes every file Linux had open, as a reset of the device or DESTROY
  // does.
  void forgetAll() {
    for (auto &[handle, open] : opened_) {
      if (open.file >= 0) {
        close(open.file);
      }
    }
    opened_.clear();
    nodes_.clear();
    named_.clear();
    nodes_[kRoot] = Node{"/", 0, true, false};
    named_["/"] = kRoot;
  }

  // Answers a request, and says how many bytes that wrote into the chain: none for one Linux
  // expects no answer to.
  uint32_t carry(Chain &chain) {
    InHeader header;
    if (chain.read(0, &header, sizeof(header)) != sizeof(header)) {
      return 0;
    }
    arguments_.resize(std::min(chain.readableSize() - sizeof(header), kMostArguments));
    chain.read(sizeof(header), arguments_.data(), arguments_.size());
    {
      std::lock_guard locked(sharing_);
      current_ = folders_;
    }

    chain_ = &chain;
    written_ = sizeof(OutHeader);
    int error = 0;
    switch (header.opcode) {
    case kForget: {
      uint64_t lookups = 0;
      if (argument(lookups)) {
        forget(header.node, lookups);
      }
      return 0;
    }
    case kBatchForget:
      batchForget(chain);
      return 0;
    case kInit:
      error = init();
      break;
    case kDestroy:
      forgetAll();
      break;
    case kLookup:
      error = lookup(header.node);
      break;
    case kGetAttributes:
      error = getAttributes(header.node);
      break;
    case kSetAttributes:
      error = setAttributes(header.node);
      break;
    case kReadLink:
      error = readLink(header.node);
      break;
    case kMakeLink:
      error = makeLink(header.node);
      break;
    case kMakeNode:
      error = makeNode(header.node);
      break;
    case kMakeDirectory:
      error = makeDirectory(header.node);
      break;
    case kUnlink:
    case kRemoveDirectory:
      error = remove(header.node, header.opcode == kRemoveDirectory);
      break;
    case kRename:
    case kRenameWithFlags:
      error = rename(header.node, header.opcode == kRenameWithFlags);
      break;
    case kHardLink:
      error = -EPERM;
      break;
    case kOpen:
      error = open(header.node);
      break;
    case kCreate:
      error = create(header.node);
      break;
    case kRead:
      error = read();
      break;
    case kWrite:
      error = write();
      break;
    case kSpace:
      error = space(header.node);
      break;
    case kRelease:
    case kReleaseDirectory:
      release();
      break;
    case kSync:
      error = sync();
      break;
    case kFlush:
    case kSyncDirectory:
      break;
    case kOpenDirectory:
      error = openDirectory(header.node);
      break;
    case kReadDirectory:
      error = readDirectory();
      break;
    case kAllocate:
      error = allocate();
      break;
    case kSyncAll:
      ::sync();
      break;
    default:
      // Linux stops asking for what it is told is not implemented: extended attributes, locks,
      // SEEK_DATA and the rest.
      error = -ENOSYS;
      break;
    }

    OutHeader out = {};
    out.length = static_cast<uint32_t>(error ? sizeof(out) : written_);
    out.error = error;
    out.unique = header.unique;
    if (chain.write(0, &out, sizeof(out)) != sizeof(out)) {
      return 0;
    }
    return out.length;
  }

private:
  struct Node {
    std::string path;
    uint64_t lookups = 0;
    bool directory = false;
    bool gone = false;
  };

  struct Entry {
    std::string name;
    uint64_t inode;
    uint32_t type;
  };

  struct Open {
    int file = -1;
    bool write = false;
    bool directory = false;
    std::vector<Entry> entries;
  };

  // The arguments as the structure `T` starts them, false if they are shorter.
  template <typename T> bool argument(T &into) const {
    if (arguments_.size() < sizeof(T)) {
      return false;
    }
    memcpy(&into, arguments_.data(), sizeof(T));
    return true;
  }

  // The text ending in a zero at `at` in the arguments, moving `at` past it; empty if there is
  // none.
  std::string_view text(size_t &at) const {
    if (at >= arguments_.size()) {
      return {};
    }
    auto start = reinterpret_cast<const char *>(arguments_.data()) + at;
    auto end = static_cast<const char *>(memchr(start, 0, arguments_.size() - at));
    if (!end) {
      return {};
    }
    at += static_cast<size_t>(end - start) + 1;
    return {start, static_cast<size_t>(end - start)};
  }

  // Adds `size` bytes after the answer's header and what was added before, false if they do not
  // fit.
  bool add(const void *from, size_t size) {
    if (chain_->write(written_, from, size) != size) {
      return false;
    }
    written_ += size;
    return true;
  }

  size_t room() const {
    auto size = chain_->writableSize();
    return (size > written_) ? size - written_ : 0;
  }

  Place place(std::string_view path) const {
    if (view::same(path, "/") || view::same(path, "/User") || view::same(path, "/Volumes")) {
      return {Kind::kAbove, false};
    }
    const SharedFolder *deepest = nullptr;
    auto above = false;
    for (const auto &folder : *current_) {
      if (view::holds(folder.path, path)) {
        if (!deepest || (folder.path.size() > deepest->path.size())) {
          deepest = &folder;
        }
      } else if (view::holds(path, folder.path)) {
        above = true;
      }
    }
    if (deepest) {
      return {Kind::kShared, deepest->write};
    }
    return {above ? Kind::kAbove : Kind::kMissing, false};
  }

  // The node Linux names, null if it does not hold it or it is gone.
  Node *node(uint64_t id) {
    auto found = nodes_.find(id);
    return ((found == nodes_.end()) || found->second.gone) ? nullptr : &found->second;
  }

  Open *opened(uint64_t handle, bool directory) {
    auto found = opened_.find(handle);
    return ((found == opened_.end()) || (found->second.directory != directory)) ? nullptr
                                                                                : &found->second;
  }

  // Linux holds the node at `path` once more, made if it held none.
  uint64_t remember(const std::string &path, bool directory) {
    auto found = named_.find(path);
    if (found != named_.end()) {
      auto &held = nodes_[found->second];
      ++held.lookups;
      held.directory = directory;
      return found->second;
    }
    auto id = nextNode_++;
    nodes_[id] = Node{path, 1, directory, false};
    named_[path] = id;
    return id;
  }

  void forget(uint64_t id, uint64_t lookups) {
    auto found = nodes_.find(id);
    if ((id == kRoot) || (found == nodes_.end())) {
      return;
    }
    auto &held = found->second;
    held.lookups -= std::min(lookups, held.lookups);
    if (held.lookups) {
      return;
    }
    auto name = named_.find(held.path);
    if ((name != named_.end()) && (name->second == id)) {
      named_.erase(name);
    }
    nodes_.erase(found);
  }

  void batchForget(const Chain &chain) {
    uint32_t count = 0;
    auto at = sizeof(InHeader) + 8;
    if (!argument(count)) {
      return;
    }
    for (uint32_t index = 0; index < count; ++index, at += sizeof(ForgetOne)) {
      ForgetOne one;
      if (chain.read(at, &one, sizeof(one)) != sizeof(one)) {
        return;
      }
      forget(one.node, one.lookups);
    }
  }

  // What was at `path`, and below it, was removed or replaced: its nodes are gone.
  void gone(std::string_view path) {
    for (auto &[id, held] : nodes_) {
      if ((id != kRoot) && !held.gone && view::holds(path, held.path)) {
        held.gone = true;
        auto name = named_.find(held.path);
        if ((name != named_.end()) && (name->second == id)) {
          named_.erase(name);
        }
      }
    }
  }

  // What was at `from` is at `to`, replacing what was there.
  void moved(const std::string &from, const std::string &to) {
    if (view::same(from, to)) {
      return;
    }
    gone(to);
    auto depth = view::components(from).size();
    for (auto &[id, held] : nodes_) {
      if (held.gone || !view::holds(from, held.path)) {
        continue;
      }
      auto name = named_.find(held.path);
      if ((name != named_.end()) && (name->second == id)) {
        named_.erase(name);
      }
      auto path = to;
      auto parts = view::components(held.path);
      for (auto index = depth; index < parts.size(); ++index) {
        path = join(path, parts[index]);
      }
      held.path = std::move(path);
      named_[held.path] = id;
    }
  }

  Attributes above(std::string_view path) const {
    Attributes attributes = {};
    attributes.inode = inodeAbove(path);
    attributes.accessed = attributes.modified = attributes.changed = started_;
    attributes.mode = S_IFDIR | 0555;
    attributes.links = 2;
    attributes.user = attributes.group = kOwner;
    attributes.blockSize = kPage;
    return attributes;
  }

  int attributesAt(const std::string &path, Attributes &into) {
    auto where = place(path);
    if (where.kind == Kind::kMissing) {
      return -ENOENT;
    }
    if (where.kind == Kind::kAbove) {
      into = above(path);
      return 0;
    }
    struct stat status = {};
    if (lstat(path.c_str(), &status) != 0) {
      return -errno;
    }
    into = attributesOf(status, where.write);
    return 0;
  }

  // Answers with the entry at `path`, which Linux holds once more.
  int enter(const std::string &path) {
    EntryOut entry = {};
    if (auto error = attributesAt(path, entry.attributes)) {
      return error;
    }
    entry.node = remember(path, S_ISDIR(entry.attributes.mode));
    entry.entryValid = entry.attributesValid = kValidSeconds;
    add(&entry, sizeof(entry));
    return 0;
  }

  // The path of `name` in the directory `parent`, an error if it is not one Linux may add, remove
  // or rename: anywhere but in a folder shared to be changed.
  int changeable(uint64_t parent, std::string_view name, std::string &path) {
    auto *directory = node(parent);
    if (!directory) {
      return -ENOENT;
    }
    if (!directory->directory) {
      return -ENOTDIR;
    }
    if (auto error = nameError(name)) {
      return error;
    }
    auto where = place(directory->path);
    if (where.kind != Kind::kShared) {
      return (where.kind == Kind::kAbove) ? -EACCES : -ENOENT;
    }
    if (!where.write) {
      return -EROFS;
    }
    path = join(directory->path, name);
    return 0;
  }

  int init() {
    InitIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    if (in.major < kMajor) {
      return -EPROTO;
    }
    InitOut out = {};
    out.major = kMajor;
    out.minor = kMinor;
    out.readahead = in.readahead;
    out.flags = in.flags & kOffered;
    out.background = 64;
    out.congestion = 48;
    out.mostWrite = kMostTransfer;
    out.timeGranularity = 1000000000;
    out.mostPages = kMostPages;
    add(&out, sizeof(out));
    return 0;
  }

  int lookup(uint64_t parent) {
    size_t at = 0;
    auto name = text(at);
    auto *directory = node(parent);
    if (!directory) {
      return -ENOENT;
    }
    if (!directory->directory) {
      return -ENOTDIR;
    }
    if (auto error = nameError(name)) {
      return error;
    }
    return enter(join(directory->path, name));
  }

  int getAttributes(uint64_t id) {
    GetAttributesIn in = {};
    (void)argument(in);
    AttributesOut out = {};
    out.valid = kValidSeconds;
    auto *open = (in.flags & kAttributesOfHandle) ? opened(in.handle, false) : nullptr;
    if (open) {
      struct stat status = {};
      if (fstat(open->file, &status) != 0) {
        return -errno;
      }
      out.attributes = attributesOf(status, open->write);
    } else {
      auto *held = node(id);
      if (!held) {
        return -ENOENT;
      }
      if (auto error = attributesAt(held->path, out.attributes)) {
        return error;
      }
    }
    add(&out, sizeof(out));
    return 0;
  }

  int setAttributes(uint64_t id) {
    SetAttributesIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    auto *held = node(id);
    auto *open = (in.valid & kSetHandle) ? opened(in.handle, false) : nullptr;
    if (!held && !open) {
      return -ENOENT;
    }
    auto where = held ? place(held->path) : Place{Kind::kShared, open->write};
    if (where.kind != Kind::kShared) {
      return (where.kind == Kind::kAbove) ? -EACCES : -ENOENT;
    }
    if (!where.write) {
      return -EROFS;
    }
    // Linux checks that only root gives a file away; there is no one else's to give it to.
    if (((in.valid & kSetUser) && (in.user != kOwner)) ||
        ((in.valid & kSetGroup) && (in.group != kOwner))) {
      return -EPERM;
    }
    // A link's mode and size are not its own to change: the host would change its target's.
    auto path = held ? held->path.c_str() : nullptr;
    struct stat status = {};
    if (!open && (in.valid & (kSetMode | kSetSize)) &&
        ((lstat(path, &status) != 0) || S_ISLNK(status.st_mode))) {
      return S_ISLNK(status.st_mode) ? -EINVAL : -errno;
    }
    if ((in.valid & kSetMode) &&
        ((open ? fchmod(open->file, in.mode & 07777) : chmod(path, in.mode & 07777)) != 0)) {
      return -errno;
    }
    if ((in.valid & kSetSize) && ((open ? ftruncate(open->file, static_cast<off_t>(in.size))
                                        : truncate(path, static_cast<off_t>(in.size))) != 0)) {
      return -errno;
    }
    // The host keeps when a file was changed, and nothing of when it was read.
    if (in.valid & (kSetModified | kSetModifiedNow)) {
      timespec times[2] = {{0, UTIME_OMIT}, {0, UTIME_NOW}};
      if (!(in.valid & kSetModifiedNow)) {
        times[1] = {static_cast<time_t>(in.modified), static_cast<long>(in.modifiedNanoseconds)};
      }
      if ((open ? futimens(open->file, times)
                : utimensat(AT_FDCWD, path, times, AT_SYMLINK_NOFOLLOW)) != 0) {
        return -errno;
      }
    }

    AttributesOut out = {};
    out.valid = kValidSeconds;
    if ((open ? fstat(open->file, &status) : lstat(path, &status)) != 0) {
      return -errno;
    }
    out.attributes = attributesOf(status, true);
    add(&out, sizeof(out));
    return 0;
  }

  int readLink(uint64_t id) {
    auto *held = node(id);
    if (!held || (place(held->path).kind != Kind::kShared)) {
      return -ENOENT;
    }
    char target[kPage];
    auto length = readlink(held->path.c_str(), target, sizeof(target));
    if (length < 0) {
      return -errno;
    }
    add(target, static_cast<size_t>(length));
    return 0;
  }

  int makeLink(uint64_t parent) {
    size_t at = 0;
    auto name = text(at);
    auto target = text(at);
    std::string path;
    if (auto error = changeable(parent, name, path)) {
      return error;
    }
    if (target.empty()) {
      return -EINVAL;
    }
    if (symlink(std::string(target).c_str(), path.c_str()) != 0) {
      return -errno;
    }
    return enter(path);
  }

  // Only a regular file: the host keeps no devices, pipes or sockets in its folders.
  int makeNode(uint64_t parent) {
    MakeNodeIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    size_t at = sizeof(in);
    std::string path;
    if (auto error = changeable(parent, text(at), path)) {
      return error;
    }
    if (!S_ISREG(in.mode)) {
      return -EPERM;
    }
    auto file = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, in.mode & 07777);
    if (file < 0) {
      return -errno;
    }
    close(file);
    return enter(path);
  }

  int makeDirectory(uint64_t parent) {
    MakeDirectoryIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    size_t at = sizeof(in);
    std::string path;
    if (auto error = changeable(parent, text(at), path)) {
      return error;
    }
    if (mkdir(path.c_str(), in.mode & 07777) != 0) {
      return -errno;
    }
    return enter(path);
  }

  int remove(uint64_t parent, bool directory) {
    size_t at = 0;
    std::string path;
    if (auto error = changeable(parent, text(at), path)) {
      return error;
    }
    if ((directory ? rmdir(path.c_str()) : unlink(path.c_str())) != 0) {
      return -errno;
    }
    gone(path);
    return 0;
  }

  // RENAME2 may refuse to replace, but cannot exchange two names or leave a whiteout: the host
  // has neither.
  int rename(uint64_t parent, bool flagged) {
    RenameIn in = {};
    size_t at = flagged ? sizeof(RenameIn) : sizeof(uint64_t);
    if (arguments_.size() < at) {
      return -EINVAL;
    }
    memcpy(&in, arguments_.data(), at);
    if (in.flags & ~kNoReplace) {
      return -EINVAL;
    }
    auto name = text(at);
    auto newName = text(at);
    std::string from, to;
    if (auto error = changeable(parent, name, from)) {
      return error;
    }
    if (auto error = changeable(in.directory, newName, to)) {
      return error;
    }
    struct stat status = {};
    if ((in.flags & kNoReplace) && (lstat(to.c_str(), &status) == 0)) {
      return -EEXIST;
    }
    if (::rename(from.c_str(), to.c_str()) != 0) {
      return -errno;
    }
    moved(from, to);
    return 0;
  }

  uint64_t keep(Open open) {
    auto handle = nextOpen_++;
    opened_[handle] = std::move(open);
    return handle;
  }

  int open(uint64_t id) {
    OpenIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    auto *held = node(id);
    if (!held) {
      return -ENOENT;
    }
    if (held->directory) {
      return -EISDIR;
    }
    auto where = place(held->path);
    if (where.kind != Kind::kShared) {
      return -ENOENT;
    }
    int flags = 0;
    if (!hostFlags(in.flags, flags)) {
      return -EINVAL;
    }
    if (writes(in.flags) && !where.write) {
      return -EROFS;
    }
    auto file = ::open(held->path.c_str(), flags);
    if (file < 0) {
      return -errno;
    }
    OpenOut out = {};
    out.handle = keep(Open{file, where.write, false, {}});
    add(&out, sizeof(out));
    return 0;
  }

  int create(uint64_t parent) {
    CreateIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    size_t at = sizeof(in);
    std::string path;
    if (auto error = changeable(parent, text(at), path)) {
      return error;
    }
    int flags = 0;
    if (!hostFlags(in.flags, flags)) {
      return -EINVAL;
    }
    flags |= O_CREAT | ((in.flags & kExclusive) ? O_EXCL : 0);
    auto file = ::open(path.c_str(), flags, in.mode & 07777);
    if (file < 0) {
      return -errno;
    }
    struct stat status = {};
    if (fstat(file, &status) != 0) {
      auto error = errno;
      close(file);
      return -error;
    }
    EntryOut entry = {};
    entry.attributes = attributesOf(status, true);
    entry.node = remember(path, false);
    entry.entryValid = entry.attributesValid = kValidSeconds;
    OpenOut out = {};
    out.handle = keep(Open{file, true, false, {}});
    add(&entry, sizeof(entry));
    add(&out, sizeof(out));
    return 0;
  }

  // Reads straight into the chain's buffers after the answer's header.
  int read() {
    TransferIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    auto *open = opened(in.handle, false);
    if (!open) {
      return -EBADF;
    }
    size_t wanted = std::min(in.size, kMostTransfer);
    size_t done = 0;
    size_t skip = written_;
    for (auto &buffer : chain_->writable) {
      if (done == wanted) {
        break;
      }
      if (skip >= buffer.size) {
        skip -= buffer.size;
        continue;
      }
      auto count = std::min<size_t>(buffer.size - skip, wanted - done);
      auto got = pread(open->file, buffer.data + skip, count, static_cast<off_t>(in.offset + done));
      if (got < 0) {
        if (!done) {
          return -errno;
        }
        break;
      }
      done += static_cast<size_t>(got);
      skip = 0;
      if (static_cast<size_t>(got) < count) {
        break;
      }
    }
    written_ += done;
    return 0;
  }

  // Writes straight from the chain's buffers after the request's arguments.
  int write() {
    TransferIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    auto *open = opened(in.handle, false);
    if (!open) {
      return -EBADF;
    }
    if (!open->write) {
      return -EROFS;
    }
    size_t wanted = std::min(in.size, kMostTransfer);
    size_t done = 0;
    size_t skip = sizeof(InHeader) + sizeof(in);
    for (auto &buffer : chain_->readable) {
      if (done == wanted) {
        break;
      }
      if (skip >= buffer.size) {
        skip -= buffer.size;
        continue;
      }
      auto count = std::min<size_t>(buffer.size - skip, wanted - done);
      auto put =
          pwrite(open->file, buffer.data + skip, count, static_cast<off_t>(in.offset + done));
      if (put < 0) {
        if (!done) {
          return -errno;
        }
        break;
      }
      done += static_cast<size_t>(put);
      skip = 0;
      if (static_cast<size_t>(put) < count) {
        break;
      }
    }
    WriteOut out = {static_cast<uint32_t>(done), 0};
    add(&out, sizeof(out));
    return 0;
  }

  int space(uint64_t id) {
    auto *held = node(id);
    if (!held) {
      return -ENOENT;
    }
    SpaceOut out = {};
    out.blockSize = out.fragmentSize = kPage;
    out.nameLength = 255;
    if (place(held->path).kind == Kind::kShared) {
      struct statvfs volume = {};
      if (statvfs(held->path.c_str(), &volume) != 0) {
        return -errno;
      }
      out.blocks = volume.f_blocks;
      out.free = volume.f_bfree;
      out.available = volume.f_bavail;
      out.files = volume.f_files;
      out.freeFiles = volume.f_ffree;
      out.blockSize = static_cast<uint32_t>(volume.f_bsize);
      out.fragmentSize = static_cast<uint32_t>(volume.f_frsize);
    }
    add(&out, sizeof(out));
    return 0;
  }

  void release() {
    HandleIn in = {};
    if (!argument(in)) {
      return;
    }
    auto found = opened_.find(in.handle);
    if (found == opened_.end()) {
      return;
    }
    if (found->second.file >= 0) {
      close(found->second.file);
    }
    opened_.erase(found);
  }

  int sync() {
    HandleIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    auto *open = opened(in.handle, false);
    if (!open) {
      return -EBADF;
    }
    return (fsync(open->file) == 0) ? 0 : -errno;
  }

  int allocate() {
    AllocateIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    auto *open = opened(in.handle, false);
    if (!open) {
      return -EBADF;
    }
    if (in.mode) {
      return -EOPNOTSUPP;
    }
    return -posix_fallocate(open->file, static_cast<off_t>(in.offset),
                            static_cast<off_t>(in.length));
  }

  // Lists the directory once, as it is opened: in a shared folder what the host lists, and above
  // the folders the names leading to them that are there.
  int openDirectory(uint64_t id) {
    auto *held = node(id);
    if (!held) {
      return -ENOENT;
    }
    if (!held->directory) {
      return -ENOTDIR;
    }
    auto path = held->path;
    Attributes self = {};
    if (auto error = attributesAt(path, self)) {
      return error;
    }
    Open open;
    open.directory = true;
    open.entries.push_back({".", self.inode, DT_DIR});
    open.entries.push_back({"..", self.inode, DT_DIR});
    if (place(path).kind == Kind::kAbove) {
      std::vector<std::string> names;
      if (view::same(path, "/")) {
        names = {"User", "Volumes"};
      }
      auto depth = view::components(path).size();
      for (const auto &folder : *current_) {
        auto parts = view::components(folder.path);
        if ((parts.size() > depth) && view::holds(path, folder.path)) {
          std::string name(parts[depth]);
          if (std::ranges::none_of(names,
                                   [&](auto &had) { return filesystem::sameName(had, name); })) {
            names.push_back(std::move(name));
          }
        }
      }
      for (auto &name : names) {
        Attributes child = {};
        if (attributesAt(join(path, name), child) == 0) {
          open.entries.push_back({std::move(name), child.inode, (child.mode & S_IFMT) >> 12});
        }
      }
    } else {
      struct stat status = {};
      auto *directory = opendir(path.c_str());
      if (!directory || (lstat(path.c_str(), &status) != 0)) {
        auto error = errno;
        if (directory) {
          closedir(directory);
        }
        return -error;
      }
      while (auto *entry = readdir(directory)) {
        std::string_view name(entry->d_name);
        if ((name != ".") && (name != "..")) {
          open.entries.push_back(
              {std::string(name),
               inodeOf(static_cast<uint64_t>(status.st_dev), static_cast<uint64_t>(entry->d_ino)),
               entry->d_type});
        }
      }
      closedir(directory);
    }
    OpenOut out = {};
    out.handle = keep(std::move(open));
    add(&out, sizeof(out));
    return 0;
  }

  // As many entries from the offset as fit in what Linux asked for, each giving the offset of the
  // next.
  int readDirectory() {
    TransferIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    auto *open = opened(in.handle, true);
    if (!open) {
      return -EBADF;
    }
    size_t filled = 0;
    for (auto index = in.offset; index < open->entries.size(); ++index) {
      const auto &entry = open->entries[index];
      auto size = (sizeof(DirectoryEntry) + entry.name.size() + 7) & ~size_t{7};
      if ((filled + size > in.size) || (size > room())) {
        break;
      }
      DirectoryEntry record = {entry.inode, index + 1, static_cast<uint32_t>(entry.name.size()),
                               entry.type};
      static constexpr uint8_t kZeroes[8] = {};
      add(&record, sizeof(record));
      add(entry.name.data(), entry.name.size());
      add(kZeroes, size - sizeof(record) - entry.name.size());
      filled += size;
    }
    return 0;
  }

  std::mutex sharing_;
  std::shared_ptr<const std::vector<SharedFolder>> folders_;

  // What the request being answered sees of the folders, and where its answer goes.
  std::shared_ptr<const std::vector<SharedFolder>> current_;
  Chain *chain_ = nullptr;
  size_t written_ = 0;
  std::vector<uint8_t> arguments_;

  std::unordered_map<uint64_t, Node> nodes_;
  std::unordered_map<std::string, uint64_t> named_;
  uint64_t nextNode_ = kRoot + 1;
  std::unordered_map<uint64_t, Open> opened_;
  uint64_t nextOpen_ = 1;

  // The time the directories above the folders give, as they are of no file's.
  uint64_t started_ = 0;
};

Files::Files(Memory &memory, std::function<void()> raise, std::mutex &lock,
             std::vector<SharedFolder> folders)
    : Device(kFiles, 0, 2, memory, std::move(raise)), lock_(lock),
      server_(std::make_unique<FileServer>(std::move(folders))) {}

Files::~Files() = default;

void Files::start() {
  std::thread([this] { serve(); }).detach();
}

void Files::share(std::vector<SharedFolder> folders) { server_->share(std::move(folders)); }

uint32_t Files::configuration(uint64_t offset, unsigned size) {
  Configuration configuration = {};
  memcpy(configuration.tag, kTag, sizeof(kTag) - 1);
  configuration.requestQueues = 1;
  return field(&configuration, sizeof(configuration), offset, size);
}

void Files::notified(unsigned) {
  pending_ = true;
  wake_.notify_one();
}

void Files::reset() { ++resets_; }

void Files::serve() {
  std::unique_lock held(lock_);
  auto served = resets_;
  for (;;) {
    wake_.wait(held, [this] { return pending_; });
    pending_ = false;

    // Each queue in turn, the high-priority one first, until neither has a request: Linux's
    // forgetting what it no longer holds comes on the first, everything else on the second. A
    // chain taken before the driver reset the device is no longer the driver's to be given back,
    // and nothing Linux held is held after.
    for (auto taken = true; taken;) {
      taken = false;
      for (unsigned index = 0; index < 2; ++index) {
        auto &requests = queue(index);
        Chain chain;
        if (!running() || !requests.take(memory_, chain)) {
          continue;
        }
        taken = true;
        auto resets = resets_;
        held.unlock();
        if (resets != served) {
          server_->forgetAll();
          served = resets;
        }
        auto written = server_->carry(chain);
        held.lock();
        if (resets != resets_) {
          continue;
        }
        requests.give(memory_, chain.head, written);
        if (requests.interrupts(memory_)) {
          used();
        }
      }
    }
  }
}
} // namespace desktop::machines::monitor::virtio
