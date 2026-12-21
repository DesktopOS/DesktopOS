/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The host's folders shared with the guest
 *   Desktop VM Manager
 **********************************************************/
#include "files.h"
#include "../agent.h"
#include <algorithm>
#include <base/files.h>
#include <base/log.h>
#include <base/system/handle.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <filesystem/name.h>
#include <filesystem/view.h>
#include <map>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <thread>
#include <time.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>

namespace desktop::vms::worker::virtio {
namespace view = filesystem::view;
namespace {

// Linux's FUSE protocol as its include/uapi/linux/fuse.h describes it, at the version answered:
// what this device takes and gives, and nothing it does not.
constexpr uint32_t kMajor = 7;
constexpr uint32_t kMinor = 34;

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
  kSetupMapping = 48,
  kRemoveMapping = 49,
  kSyncAll = 50,
};

// What INIT offers, of what Linux asks for: reads in parallel, O_TRUNC passed to OPEN, writes of
// more than a page, cached pages dropped when a file's time or size changes, lookups in one
// directory in parallel, requests of up to kMostPages, and link targets cached.
constexpr uint32_t kOffered =
    (1u << 0) | (1u << 3) | (1u << 5) | (1u << 12) | (1u << 18) | (1u << 22) | (1u << 23);

// With a window, INIT offers a second word of flags, and in it the choice of which files Linux
// maps (Window). An entry's attributes then say a file is mapped.
constexpr uint32_t kMoreFlags = 1u << 30;
constexpr uint32_t kMappedFiles = 1u << 1;
constexpr uint32_t kMapped = 1u << 1;

// The least length of a file Linux maps: a smaller one would take a whole range of the window.
constexpr uint64_t kLeastMapped = uint64_t{1} << 20;

// SETUPMAPPING's flag asking to write.
constexpr uint64_t kMapToWrite = 1u << 0;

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

// How long Linux keeps a name or attributes without asking again: a second where the host's changes
// are not replayed to it, and an hour where they are, in a watched directory. A directory's own
// attributes, which change with its names, always keep the short time.
constexpr uint64_t kValidSeconds = 1;
constexpr uint64_t kWatchedSeconds = 3600;

// The most directories watched at once. Names in any other keep the short time.
constexpr size_t kMostWatched = 4096;

// How long after Linux itself changed a file a report of its change, finding the length and time as
// Linux last saw them, is taken for Linux's own: a write is reported when writeback collects it,
// some seconds later (services/files.md#watching-directories).
constexpr uint64_t kOwnChangeSeconds = 10;

// OPEN's answer: Linux keeps what it cached of the file's pages.
constexpr uint32_t kKeepCache = 1u << 1;

// The most bytes of entries a Changes message carries.
constexpr size_t kMostChanges = agent::kMostPayload - 8;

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

// What follows InitIn where its flags have kMoreFlags.
struct InitMore {
  uint32_t flags2;
};

struct SetupMappingIn {
  uint64_t handle;
  uint64_t fileOffset;
  uint64_t length;
  uint64_t flags;
  uint64_t windowOffset;
};

struct RemoveMappingOne {
  uint64_t windowOffset;
  uint64_t length;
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

// The directory holding `path` and the name in it; the root has neither.
std::pair<std::string_view, std::string_view> split(std::string_view path) {
  auto slash = path.rfind('/');
  if ((slash == std::string_view::npos) || (path.size() < 2)) {
    return {};
  }
  return {slash ? path.substr(0, slash) : path.substr(0, 1), path.substr(slash + 1)};
}

// Names in the host's order, which folds case as its file systems do.
struct NameOrder {
  bool operator()(const std::string &left, const std::string &right) const {
    return filesystem::compareNames(left, right) < 0;
  }
};

uint64_t seconds() {
  timespec now = {};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return static_cast<uint64_t>(now.tv_sec);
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
// (services/vms.md#shared-folders).
//
// Each directory in a shared folder that Linux holds is watched, up to kMostWatched, and what Linux
// was told of each name in it is kept. A change on the host that leaves a name other than as Linux
// was told is sent to the agent, whose thread makes it again in Linux, and the requests that thread
// makes for it are answered as done without changing anything on the host. Linux then drops what
// it cached of the name and reports the change to inotify, so it may keep the names in a watched
// directory for kWatchedSeconds (services/vms.md#changes-on-the-host).
//
// With a window, Linux maps files of at least kLeastMapped on the user volume into it rather than
// reading copies (services/vms.md#mapped-files).
class FileServer {
public:
  FileServer(std::vector<SharedFolder> folders, std::function<void(DirectoryEvent)> report,
             Window *window)
      : watcher_(std::move(report)), window_(window) {
    share(std::move(folders));
    started_ = static_cast<uint64_t>(time(nullptr));
    struct stat status = {};
    if (window_ && (stat("/User", &status) == 0)) {
      mappable_ = static_cast<uint64_t>(status.st_dev);
      mapping_ = true;
    }
    forgetAll();
  }

  ~FileServer() { forgetAll(); }

  // Sends a message to the agent, false if it cannot be sent now.
  std::function<bool(const std::string &)> tell;

  // The agent's thread for making the host's changes in Linux, by its ID there, as the agent says
  // Hello: a new agent, which has made none of what was sent before. Zero for none. In a resumed
  // guest it is the same agent, connected again, which may not have been given the batch it was
  // making as the guest was saved, or may have said it made it on the connection that ended: the
  // batch is sent again, and what the agent already made fails as already made.
  void replayer(uint32_t thread) {
    auto resumed = std::exchange(resumed_, false);
    if (resumed && batch_ && (thread == replayer_) && tell && tell(sent_)) {
      return;
    }
    replayer_ = thread;
    batch_ = 0;
    sent_.clear();
    replaying_.clear();
  }

  // The agent made the changes `batch` sent, or failed to.
  void replayed(uint32_t batch) {
    if (batch && (batch == batch_)) {
      batch_ = 0;
      sent_.clear();
      replaying_.clear();
    }
    unscratch();
  }

  // What the watcher reported of a directory.
  void noted(const DirectoryEvent &event) {
    auto *directory = node(event.id);
    if (!directory || (directory->watch == Watch::kNone)) {
      return;
    }
    switch (event.kind) {
    case DirectoryEvent::Kind::kWatching:
      // What Linux was told before the watch began may have changed since.
      directory->watch = Watch::kWatching;
      for (auto &[name, told] : directory->names) {
        dirty_.try_emplace({event.id, name}, false);
      }
      break;
    case DirectoryEvent::Kind::kEnded:
      unwatch(event.id, *directory);
      break;
    case DirectoryEvent::Kind::kChanged:
      for (const auto &changed : event.names) {
        auto &reported = dirty_[{event.id, changed.name}];
        reported = reported || changed.changed;
      }
      if (!event.complete) {
        rescan(event.id, *directory);
      }
      break;
    }
  }

  // Sends the agent the next changes to make, unless it is still making those sent before.
  void replay() {
    if (!replayer_ || resumed_ || batch_ || dirty_.empty() || !tell) {
      return;
    }
    {
      std::lock_guard locked(sharing_);
      current_ = folders_;
    }
    // A change takes 28 bytes and its path, which is at most a page.
    std::vector<Change> changes;
    size_t size = 8;
    while (!dirty_.empty() && (size + 2 * (28 + kPage) <= kMostChanges)) {
      auto first = dirty_.begin();
      auto [id, name] = first->first;
      auto reported = first->second;
      dirty_.erase(first);
      auto before = changes.size();
      reconcile(id, name, reported, changes);
      for (auto index = before; index < changes.size(); ++index) {
        size += 28 + changes[index].path.size();
      }
    }
    if (changes.empty()) {
      return;
    }
    auto batch = nextBatch_++;
    if (!nextBatch_) {
      nextBatch_ = 1;
    }
    agent::Writer message(agent::Type::kChanges);
    message.u32(batch).u32(static_cast<uint32_t>(changes.size()));
    for (const auto &change : changes) {
      message.u32(change.kind)
          .u32(change.type)
          .u64(change.size)
          .i64(change.modified)
          .text(change.path);
    }
    auto sending = message.finish();
    if (tell(sending)) {
      batch_ = batch;
      sent_ = std::move(sending);
    } else {
      // The agent has gone. What it was to make is made by the next one, if it is told.
      replaying_.clear();
    }
  }

  void share(std::vector<SharedFolder> folders) {
    std::vector<SharedFolder> kept;
    for (auto &folder : folders) {
      if (view::checkPath(folder.path) && !view::withheld(folder.path)) {
        kept.push_back({view::normal(folder.path), folder.write, folder.file});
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
    if (window_) {
      window_->clear();
    }
    nodes_.clear();
    named_.clear();
    nodes_[kRoot] = Node{"/", 0, true, false};
    named_["/"] = kRoot;
    watcher_.unwatchAll();
    watched_ = 0;
    dirty_.clear();
    batch_ = 0;
    sent_.clear();
    replaying_.clear();
  }

  // What Linux holds and has open, what it was told of the names in watched directories, the
  // changes the agent is to make and the window's ranges, into a saved guest's record. Under the
  // machine's lock, with the device's thread waiting.
  void save(Saved &saved) {
    saved.put(started_).put(mapped_).put(nextNode_).put(nextOpen_);
    saved.put(replayer_).put(batch_).put(nextBatch_).text(sent_);
    saved.put(static_cast<uint64_t>(nodes_.size()));
    for (const auto &[id, held] : nodes_) {
      saved.put(id).text(held.path).put(held.lookups).put(held.directory).put(held.gone);
      // A watched directory's volume, by its number, which may differ when the computer has
      // started again since.
      auto watched = held.watch != Watch::kNone;
      struct stat status = {};
      auto device = (watched && (stat(held.path.c_str(), &status) == 0))
                        ? static_cast<uint64_t>(status.st_dev)
                        : ~uint64_t{0};
      saved.put(watched).put(device).put(static_cast<uint64_t>(held.names.size()));
      for (const auto &[name, told] : held.names) {
        saved.text(name).put(told);
      }
    }
    saved.put(static_cast<uint64_t>(named_.size()));
    for (const auto &[path, id] : named_) {
      saved.text(path).put(id);
    }
    saved.put(static_cast<uint64_t>(opened_.size()));
    for (const auto &[handle, open] : opened_) {
      saved.put(handle).put(open.node).put(open.write).put(open.directory).put(open.flags);
      saved.put(static_cast<uint64_t>(open.entries.size()));
      for (const auto &entry : open.entries) {
        saved.text(entry.name).put(entry.inode).put(entry.type);
      }
    }
    saved.put(static_cast<uint64_t>(dirty_.size()));
    for (const auto &[key, reported] : dirty_) {
      saved.put(key.first).text(key.second).put(reported);
    }
    saved.put(static_cast<uint64_t>(replaying_.size()));
    for (const auto &[path, replay] : replaying_) {
      saved.text(path).put(replay);
    }
    if (window_) {
      window_->save(saved);
    }
  }

  // Reads it back, in place of what Linux held, as the guest resumes: the files Linux had open and
  // mapped are opened again by their paths, and the directories it held are watched again, after
  // which what it was told of each name there is looked at again. A file that is no longer there,
  // or no longer shared, fails what Linux asks of it. False if the record does not fit.
  bool load(Loaded &loaded) {
    forgetAll();
    {
      std::lock_guard locked(sharing_);
      current_ = folders_;
    }
    nodes_.clear();
    named_.clear();
    uint64_t count = 0;
    if (!loaded.get(started_) || !loaded.get(mapped_) || (mapped_ && !window_) ||
        !loaded.get(nextNode_) || !loaded.get(nextOpen_) || !loaded.get(replayer_) ||
        !loaded.get(batch_) || !loaded.get(nextBatch_) || !loaded.text(sent_) ||
        !loaded.get(count)) {
      return false;
    }
    for (uint64_t loop = 0; loop < count; ++loop) {
      uint64_t id = 0;
      Node held;
      bool watched = false;
      uint64_t device = 0;
      uint64_t names = 0;
      if (!loaded.get(id) || !loaded.text(held.path) || !loaded.get(held.lookups) ||
          !loaded.get(held.directory) || !loaded.get(held.gone) || !loaded.get(watched) ||
          !loaded.get(device) || !loaded.get(names)) {
        return false;
      }
      for (uint64_t name = 0; name < names; ++name) {
        std::string text;
        Told told;
        if (!loaded.text(text) || !loaded.get(told)) {
          return false;
        }
        told.changedAt = 0;
        held.names.emplace(std::move(text), told);
      }
      if (watched && (watched_ < kMostWatched)) {
        // The numbers Linux was told carry the volume's, which follow it if it has another now.
        struct stat status = {};
        if ((device != ~uint64_t{0}) && (stat(held.path.c_str(), &status) == 0) &&
            (static_cast<uint64_t>(status.st_dev) != device)) {
          auto before = inodeOf(device, 0);
          auto after = inodeOf(static_cast<uint64_t>(status.st_dev), 0);
          for (auto &[name, told] : held.names) {
            if (told.inode && (inodeOf(0, told.inode) | before) == told.inode) {
              told.inode = inodeOf(0, told.inode) | after;
            }
          }
        }
        held.watch = Watch::kStarting;
        ++watched_;
        watcher_.watch(id, held.path);
      } else {
        held.names.clear();
      }
      nodes_[id] = std::move(held);
    }
    if (!nodes_.contains(kRoot) || !loaded.get(count)) {
      return false;
    }
    for (uint64_t loop = 0; loop < count; ++loop) {
      std::string path;
      uint64_t id = 0;
      if (!loaded.text(path) || !loaded.get(id)) {
        return false;
      }
      named_[std::move(path)] = id;
    }
    if (!loaded.get(count)) {
      return false;
    }
    size_t lost = 0;
    for (uint64_t loop = 0; loop < count; ++loop) {
      uint64_t handle = 0;
      Open open;
      uint64_t entries = 0;
      if (!loaded.get(handle) || !loaded.get(open.node) || !loaded.get(open.write) ||
          !loaded.get(open.directory) || !loaded.get(open.flags) || !loaded.get(entries)) {
        return false;
      }
      for (uint64_t index = 0; index < entries; ++index) {
        Entry entry;
        if (!loaded.text(entry.name) || !loaded.get(entry.inode) || !loaded.get(entry.type)) {
          return false;
        }
        open.entries.push_back(std::move(entry));
      }
      if (!open.directory) {
        auto *held = node(open.node);
        if (held && (place(held->path).kind == Kind::kShared)) {
          open.file = ::open(held->path.c_str(), open.flags);
        }
        lost += (open.file < 0) ? 1 : 0;
      }
      opened_[handle] = std::move(open);
    }
    if (!loaded.get(count)) {
      return false;
    }
    for (uint64_t loop = 0; loop < count; ++loop) {
      uint64_t id = 0;
      std::string name;
      bool reported = false;
      if (!loaded.get(id) || !loaded.text(name) || !loaded.get(reported)) {
        return false;
      }
      dirty_[{id, std::move(name)}] = reported;
    }
    if (!loaded.get(count)) {
      return false;
    }
    for (uint64_t loop = 0; loop < count; ++loop) {
      std::string path;
      Replay replay;
      if (!loaded.text(path) || !loaded.get(replay)) {
        return false;
      }
      replaying_[std::move(path)] = replay;
    }
    resumed_ = true;
    if (window_ && !window_->load(loaded, [this](uint64_t id, bool write, Window::Source &source) {
          auto *held = node(id);
          if (!held || held->directory) {
            return false;
          }
          auto where = place(held->path);
          if ((where.kind != Kind::kShared) || (write && !where.write)) {
            return false;
          }
          source.write = write;
          source.descriptor =
              ::open(held->path.c_str(), (write ? O_RDWR : O_RDONLY) | O_CLOEXEC | O_NOFOLLOW);
          if (source.descriptor < 0) {
            return false;
          }
          uint64_t size = 0;
          if (base::fileOperations()->pages(source.descriptor, &source.pages, &source.base,
                                            &size)) {
            close(source.descriptor);
            source = Window::Source();
            return false;
          }
          return true;
        })) {
      return false;
    }
    if (lost) {
      base::logInfo("%zu files Linux had open in its shared folders could not be opened again.",
                    lost);
    }
    return true;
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
    fromReplayer_ = replayer_ && (header.process == replayer_);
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
    case kSetupMapping:
      error = setupMapping(header.node);
      break;
    case kRemoveMapping:
      error = removeMapping();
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
  enum class Watch { kNone, kStarting, kWatching };

  // What Linux was last told of a name in a watched directory: whether it is there, and if so its
  // type (the mode's S_IFMT bits) and number, and its length and modification time once measured.
  struct Told {
    bool present = false;
    bool measured = false;
    uint32_t type = 0;
    uint64_t inode = 0;
    uint64_t size = 0;
    uint64_t modified = 0;

    // When Linux last changed it, in seconds of the monotonic clock.
    uint64_t changedAt = 0;
  };

  struct Node {
    std::string path;
    uint64_t lookups = 0;
    bool directory = false;
    bool gone = false;

    // For a directory in a shared folder: whether it is watched, and if so what Linux was told of
    // the names in it.
    Watch watch = Watch::kNone;
    std::map<std::string, Told, NameOrder> names;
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

    // The node it was opened through, and the host's flags it was opened with but those that make
    // or empty a file, with which a resumed guest's worker opens it again.
    uint64_t node = 0;
    int flags = 0;
  };

  // One change for the agent to make, as Changes carries it.
  struct Change {
    uint32_t kind = 0;
    uint32_t type = 0;
    uint64_t size = 0;
    int64_t modified = 0;
    std::string path;
  };

  // What the agent's thread is to do at a path in the batch it is making: remove what Linux was
  // told is there, add what the host has, and open and truncate it to its length.
  struct Replay {
    bool removing = false;
    Told removed;
    bool adding = false;
    uint32_t added = 0;
    bool changing = false;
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
    if (view::same(path, "/") || view::same(path, "/Desktop") || view::same(path, "/User") ||
        view::same(path, "/Volumes")) {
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

  // Linux holds the node at `path` once more, made if it held none. A directory in a shared folder
  // is watched while Linux holds it, unless `watch` says not to.
  uint64_t remember(const std::string &path, bool directory, bool watch = true) {
    auto found = named_.find(path);
    uint64_t id = 0;
    if (found != named_.end()) {
      id = found->second;
      auto &held = nodes_[id];
      ++held.lookups;
      held.directory = directory;
    } else {
      id = nextNode_++;
      nodes_[id] = Node{path, 1, directory, false};
      named_[path] = id;
    }
    auto &held = nodes_[id];
    if (watch && directory && (held.watch == Watch::kNone) && (watched_ < kMostWatched) &&
        (place(path).kind == Kind::kShared)) {
      held.watch = Watch::kStarting;
      ++watched_;
      watcher_.watch(id, path);
    }
    return id;
  }

  void unwatch(uint64_t id, Node &held) {
    if (held.watch == Watch::kNone) {
      return;
    }
    watcher_.unwatch(id);
    held.watch = Watch::kNone;
    held.names.clear();
    --watched_;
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
    unwatch(id, held);
    nodes_.erase(found);
  }

  // The directory node holding `path`, null if Linux holds none.
  Node *parentOf(std::string_view path) {
    auto [parent, name] = split(path);
    if (name.empty()) {
      return nullptr;
    }
    auto found = named_.find(std::string(parent));
    return (found == named_.end()) ? nullptr : node(found->second);
  }

  // Whether Linux is told when names in `directory` change on the host.
  bool replayed(const Node *directory) const {
    return replayer_ && directory && (directory->watch == Watch::kWatching);
  }

  // How long Linux may keep the name `path`.
  uint64_t entryValidity(std::string_view path) {
    return replayed(parentOf(path)) ? kWatchedSeconds : kValidSeconds;
  }

  // How long Linux may keep the attributes of `path`, of `type`.
  uint64_t attributesValidity(std::string_view path, uint32_t type) {
    return ((type & S_IFMT) != S_IFDIR) ? entryValidity(path) : kValidSeconds;
  }

  // What Linux was told of `path`, null where that is not kept.
  Told *toldOf(std::string_view path) {
    auto *directory = parentOf(path);
    if (!directory || (directory->watch == Watch::kNone)) {
      return nullptr;
    }
    return &directory->names[std::string(split(path).second)];
  }

  // Linux is told `path` has `attributes`, by its own change where `changed` says.
  void told(std::string_view path, const Attributes &attributes, bool changed) {
    auto *told = toldOf(path);
    if (!told) {
      return;
    }
    told->present = told->measured = true;
    told->type = attributes.mode & S_IFMT;
    told->inode = attributes.inode;
    told->size = attributes.size;
    told->modified = attributes.modified;
    if (changed) {
      told->changedAt = seconds();
    }
  }

  // Linux is told nothing is at `path`.
  void toldMissing(std::string_view path, bool changed) {
    auto *told = toldOf(path);
    if (!told) {
      return;
    }
    *told = Told{false, false, 0, 0, 0, 0, changed ? seconds() : told->changedAt};
  }

  // Linux is told what an open file is now, after changing it.
  void toldOpen(const Open &open) {
    auto *held = node(open.node);
    struct stat status = {};
    if (held && (fstat(open.file, &status) == 0)) {
      told(held->path, attributesOf(status, open.write), true);
    }
  }

  // The agent's thread is making changes at `path`, null if not.
  Replay *replaying(std::string_view path) {
    if (!fromReplayer_) {
      return nullptr;
    }
    auto found = replaying_.find(std::string(path));
    return (found == replaying_.end()) ? nullptr : &found->second;
  }

  // Every name in the directory is to be looked at: what Linux was told, and what is there now.
  void rescan(uint64_t id, Node &directory) {
    for (auto &[name, told] : directory.names) {
      dirty_.try_emplace({id, name}, false);
    }
    if (auto *listing = opendir(directory.path.c_str())) {
      while (auto *entry = readdir(listing)) {
        std::string_view name(entry->d_name);
        if ((name != ".") && (name != "..")) {
          dirty_.try_emplace({id, std::string(name)}, false);
        }
      }
      closedir(listing);
    }
  }

  // Adds to `changes` what the agent is to make for `name` in a watched directory to leave it as
  // the host has it, and takes Linux to be told so. `reported` says the host reported a change to
  // what it holds, which a change that keeps its length within the same second does not show.
  void reconcile(uint64_t id, const std::string &name, bool reported,
                 std::vector<Change> &changes) {
    auto *directory = node(id);
    if (!directory || (directory->watch == Watch::kNone)) {
      return;
    }
    auto path = join(directory->path, name);
    if (place(path).kind != Kind::kShared) {
      return;
    }
    auto found = directory->names.find(name);
    auto *told = (found == directory->names.end()) ? nullptr : &found->second;
    struct stat status = {};
    if (lstat(path.c_str(), &status) != 0) {
      if (told && told->present) {
        changes.push_back({agent::kChangeRemoved, told->type, 0, 0, path});
        auto &replay = replaying_[path];
        replay.removing = true;
        replay.removed = *told;
      }
      if (told) {
        *told = Told{false, false, 0, 0, 0, 0, told->changedAt};
      }
      return;
    }

    auto now = attributesOf(status, true);
    auto type = now.mode & S_IFMT;
    auto add = !told || !told->present;
    auto change = false;
    // A listing may not give a type or number, which then match any.
    if (!add &&
        ((told->inode && (told->inode != now.inode)) || (told->type && (told->type != type)))) {
      changes.push_back({agent::kChangeRemoved, told->type, 0, 0, path});
      auto &replay = replaying_[path];
      replay.removing = true;
      replay.removed = *told;
      add = true;
    } else if (!add && (type == S_IFREG)) {
      change = !told->measured || (told->size != now.size) || (told->modified != now.modified) ||
               (reported && (seconds() - told->changedAt >= kOwnChangeSeconds));
      // Linux stores to a file it maps writable without a request, so a change that keeps the
      // length may be its own. It reads the host's changes there as they are made.
      if (change && told->measured && (told->size == now.size) && writing(path)) {
        change = false;
      }
    }
    if (add || change) {
      changes.push_back({add ? agent::kChangeAdded : agent::kChangeChanged, type, now.size,
                         static_cast<int64_t>(now.modified), path});
      auto &replay = replaying_[path];
      replay.adding = add;
      replay.added = type;
      replay.changing = (type == S_IFREG);
    }
    if (!told) {
      told = &directory->names[name];
    }
    told->present = told->measured = true;
    told->type = type;
    told->inode = now.inode;
    told->size = now.size;
    told->modified = now.modified;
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
        unwatch(id, held);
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
      if (held.watch != Watch::kNone) {
        held.watch = Watch::kStarting;
        watcher_.watch(id, held.path);
      }
    }
  }

  Attributes above(std::string_view path) const {
    Attributes attributes = {};
    attributes.inode = inodeAbove(path);
    attributes.accessed = attributes.modified = attributes.changed = started_;
    // Linux checks a directory's mode before it asks to add to one, which changeable() answers.
    attributes.mode = S_IFDIR | 0755;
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
    into = described(status, where.write);
    return 0;
  }

  // Answers with the entry at `path`, which Linux holds once more and is told of, having changed it
  // where `changed` says.
  int enter(const std::string &path, bool changed = false) {
    unscratch();
    EntryOut entry = {};
    if (auto error = attributesAt(path, entry.attributes)) {
      return error;
    }
    entry.node = remember(path, S_ISDIR(entry.attributes.mode));
    entry.entryValid = entryValidity(path);
    entry.attributesValid = attributesValidity(path, entry.attributes.mode);
    told(path, entry.attributes, changed);
    add(&entry, sizeof(entry));
    return 0;
  }

  // Answers the agent's thread looking up what Linux was told is at `path`, to remove it: the host
  // no longer has it, so the entry is what Linux was told, for this request alone.
  int enterRemoved(const std::string &path, const Told &told) {
    EntryOut entry = {};
    auto &attributes = entry.attributes;
    attributes.inode = told.inode;
    attributes.size = told.size;
    attributes.accessed = attributes.modified = attributes.changed = told.modified;
    attributes.mode = told.type | ((told.type == S_IFDIR) ? 0755 : 0644);
    attributes.links = 1;
    attributes.user = attributes.group = kOwner;
    attributes.blockSize = kPage;
    entry.node = remember(path, told.type == S_IFDIR, false);
    add(&entry, sizeof(entry));
    return 0;
  }

  // The path of `name` in `parent` for the agent's thread, and what it is making there: null if it
  // is making nothing there.
  Replay *replayingAt(uint64_t parent, std::string_view name, std::string &path) {
    auto *directory = node(parent);
    if (!fromReplayer_ || !directory || !directory->directory || nameError(name)) {
      return nullptr;
    }
    path = join(directory->path, name);
    return replaying(path);
  }

  // The path of `name` in the directory `parent`, an error if it is not one Linux may add, remove
  // or rename: anywhere but in a folder shared to be changed, or a single file shared so.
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
    path = join(directory->path, name);
    if (where.kind == Kind::kAbove) {
      auto alone = std::ranges::any_of(*current_, [&](const SharedFolder &shared) {
        return shared.file && shared.write && view::same(shared.path, path);
      });
      return alone ? 0 : -EACCES;
    }
    if (where.kind != Kind::kShared) {
      return -ENOENT;
    }
    return where.write ? 0 : -EROFS;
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
    InitMore more = {};
    if (mapping_ && (in.flags & kMoreFlags) && (arguments_.size() >= sizeof(in) + sizeof(more))) {
      memcpy(&more, arguments_.data() + sizeof(in), sizeof(more));
    }
    mapped_ = mapping_ && (more.flags2 & kMappedFiles);
    if (mapped_) {
      out.flags |= kMoreFlags;
      out.flags2 = kMappedFiles;
    }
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
    auto path = join(directory->path, name);
    if (auto *replay = replaying(path)) {
      if (replay->removing) {
        return enterRemoved(path, replay->removed);
      }
      if (replay->adding) {
        return -ENOENT;
      }
    }
    auto error = enter(path);
    if (error != -ENOENT) {
      return error;
    }
    toldMissing(path, false);
    // Linux keeps that a name is missing for as long as it keeps a name, where it is told when that
    // changes.
    if (!replayed(directory)) {
      return error;
    }
    EntryOut entry = {};
    entry.entryValid = kWatchedSeconds;
    add(&entry, sizeof(entry));
    return 0;
  }

  int getAttributes(uint64_t id) {
    unscratch();
    GetAttributesIn in = {};
    (void)argument(in);
    AttributesOut out = {};
    auto *held = node(id);
    auto *open = (in.flags & kAttributesOfHandle) ? opened(in.handle, false) : nullptr;
    if (open) {
      struct stat status = {};
      if (fstat(open->file, &status) != 0) {
        return -errno;
      }
      out.attributes = described(status, open->write);
    } else {
      if (!held) {
        return -ENOENT;
      }
      if (auto error = attributesAt(held->path, out.attributes)) {
        return error;
      }
    }
    out.valid = held ? attributesValidity(held->path, out.attributes.mode) : kValidSeconds;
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
    if (fromReplayer_) {
      return replaySetAttributes(held);
    }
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
    if ((open ? fstat(open->file, &status) : lstat(path, &status)) != 0) {
      return -errno;
    }
    out.attributes = described(status, true);
    out.valid = held ? attributesValidity(held->path, out.attributes.mode) : kValidSeconds;
    if (held) {
      told(held->path, out.attributes, true);
    }
    add(&out, sizeof(out));
    return 0;
  }

  // The agent's thread truncating a file the host changed to the length it has: answered with what
  // the file is now, changing nothing.
  int replaySetAttributes(Node *held) {
    auto *replay = held ? replaying(held->path) : nullptr;
    if (!replay || replay->adding || replay->removing || !replay->changing) {
      return -EPERM;
    }
    AttributesOut out = {};
    if (auto error = attributesAt(held->path, out.attributes)) {
      return error;
    }
    out.valid = attributesValidity(held->path, out.attributes.mode);
    told(held->path, out.attributes, false);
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

  // The agent's thread making again what the host added: answered with what the host has, if it is
  // of the type made, changing nothing.
  int replayMake(uint64_t parent, std::string_view name, uint32_t type) {
    std::string path;
    auto *replay = replayingAt(parent, name, path);
    if (!replay || replay->removing || !replay->adding || (replay->added != type)) {
      return -EPERM;
    }
    replay->adding = false;
    struct stat status = {};
    if ((lstat(path.c_str(), &status) != 0) || ((status.st_mode & S_IFMT) != type)) {
      return -ENOENT;
    }
    return enter(path);
  }

  int makeLink(uint64_t parent) {
    size_t at = 0;
    auto name = text(at);
    auto target = text(at);
    if (fromReplayer_) {
      return replayMake(parent, name, S_IFLNK);
    }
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
    return enter(path, true);
  }

  // Only a regular file: the host keeps no devices or pipes in its folders. The agent's thread
  // makes what the host added of any other type, such as a socket.
  int makeNode(uint64_t parent) {
    MakeNodeIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    size_t at = sizeof(in);
    auto name = text(at);
    if (fromReplayer_) {
      return replayMake(parent, name, in.mode & S_IFMT);
    }
    std::string path;
    if (auto error = changeable(parent, name, path)) {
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
    return enter(path, true);
  }

  int makeDirectory(uint64_t parent) {
    MakeDirectoryIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    size_t at = sizeof(in);
    auto name = text(at);
    if (fromReplayer_) {
      return replayMake(parent, name, S_IFDIR);
    }
    std::string path;
    if (auto error = changeable(parent, name, path)) {
      return error;
    }
    if (mkdir(path.c_str(), in.mode & 07777) != 0) {
      return -errno;
    }
    return enter(path, true);
  }

  int remove(uint64_t parent, bool directory) {
    size_t at = 0;
    auto name = text(at);
    std::string path;
    if (fromReplayer_) {
      // The agent's thread removing what the host removed: nothing is left to remove.
      auto *replay = replayingAt(parent, name, path);
      if (!replay || !replay->removing) {
        return -EPERM;
      }
      replay->removing = false;
      gone(path);
      return 0;
    }
    if (auto error = changeable(parent, name, path)) {
      return error;
    }
    if ((directory ? rmdir(path.c_str()) : unlink(path.c_str())) != 0) {
      return -errno;
    }
    gone(path);
    toldMissing(path, true);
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
    if (fromReplayer_) {
      return -EPERM;
    }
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
    toldMissing(from, true);
    if (lstat(to.c_str(), &status) == 0) {
      told(to, attributesOf(status, true), true);
    }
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
    // The agent's thread opens a file the host changed only to truncate it to its length, which
    // changes nothing. What Linux cached of the file's pages is dropped as it opens.
    auto replaying = fromReplayer_;
    if (replaying) {
      flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW;
    } else if (writes(in.flags) && !where.write) {
      return -EROFS;
    }
    auto file = ::open(held->path.c_str(), flags);
    if (file < 0) {
      return -errno;
    }
    OpenOut out = {};
    out.handle = keep(Open{file, where.write && !replaying, false, {}, id, flags & ~O_TRUNC});
    out.openFlags = (!replaying && replayed(parentOf(held->path))) ? kKeepCache : 0;
    add(&out, sizeof(out));
    return 0;
  }

  int create(uint64_t parent) {
    CreateIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    size_t at = sizeof(in);
    auto name = text(at);
    std::string path;
    auto replaying = fromReplayer_;
    int flags = 0;
    if (replaying) {
      // The agent's thread making again a file the host added: it is opened as it is.
      auto *replay = replayingAt(parent, name, path);
      if (!replay || replay->removing || !replay->adding || (replay->added != S_IFREG)) {
        return -EPERM;
      }
      replay->adding = false;
      flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW;
    } else {
      if (auto error = changeable(parent, name, path)) {
        return error;
      }
      if (!hostFlags(in.flags, flags)) {
        return -EINVAL;
      }
      flags |= O_CREAT | ((in.flags & kExclusive) ? O_EXCL : 0);
    }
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
    if (!S_ISREG(status.st_mode)) {
      close(file);
      return -ENOENT;
    }
    EntryOut entry = {};
    entry.attributes = described(status, true);
    entry.node = remember(path, false);
    entry.entryValid = entryValidity(path);
    entry.attributesValid = attributesValidity(path, entry.attributes.mode);
    told(path, entry.attributes, !replaying);
    OpenOut out = {};
    out.handle =
        keep(Open{file, !replaying, false, {}, entry.node, flags & ~(O_CREAT | O_EXCL | O_TRUNC)});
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
    if (done) {
      toldOpen(*open);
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
    if (!open->write) {
      return -EBADF;
    }
    auto error =
        posix_fallocate(open->file, static_cast<off_t>(in.offset), static_cast<off_t>(in.length));
    if (!error) {
      toldOpen(*open);
    }
    return -error;
  }

  // Shows part of a file in the window. The window opens the file itself, as Linux names no open
  // file, to write as well once Linux asks to. A range to write has its blocks allocated first, so
  // a full volume fails Linux's write here rather than holding its processor at the store.
  int setupMapping(uint64_t id) {
    SetupMappingIn in = {};
    if (!argument(in)) {
      return -EINVAL;
    }
    if (!mapped_) {
      return -ENOSYS;
    }
    auto *held = node(id);
    if (!held) {
      return -ENOENT;
    }
    if (held->directory) {
      return -EISDIR;
    }
    auto write = (in.flags & kMapToWrite) != 0;
    std::optional<Window::Source> opened;
    if (!window_->holds(id, write)) {
      auto where = place(held->path);
      if (where.kind != Kind::kShared) {
        return -ENOENT;
      }
      if (write && !where.write) {
        return -EROFS;
      }
      Window::Source source;
      source.write = write;
      source.descriptor =
          ::open(held->path.c_str(), (write ? O_RDWR : O_RDONLY) | O_CLOEXEC | O_NOFOLLOW);
      if (source.descriptor < 0) {
        return -errno;
      }
      uint64_t size = 0;
      if (auto error = base::fileOperations()->pages(source.descriptor, &source.pages, &source.base,
                                                     &size)) {
        close(source.descriptor);
        return -error;
      }
      opened = source;
    }
    if (write) {
      if (auto error = reserve(opened ? opened->descriptor : window_->descriptor(id), in.fileOffset,
                               in.length)) {
        if (opened) {
          close(opened->descriptor);
          (void)base::handleClose(opened->pages);
        }
        return error;
      }
    }
    if (opened) {
      window_->hold(id, *opened);
    }
    return window_->map(id, in.fileOffset, in.windowOffset, in.length, write);
  }

  // Allocates the blocks of `length` bytes of `file` from `offset`, but only of what the file
  // holds: allocating past its end would lengthen it. 0, or a negative errno.
  static int reserve(int file, uint64_t offset, uint64_t length) {
    struct stat status = {};
    if (fstat(file, &status) != 0) {
      return -errno;
    }
    auto size = static_cast<uint64_t>(status.st_size);
    if (offset >= size) {
      return 0;
    }
    auto error = posix_fallocate(file, static_cast<off_t>(offset),
                                 static_cast<off_t>(std::min(length, size - offset)));
    return (error && (error != EOPNOTSUPP)) ? -error : 0;
  }

  int removeMapping() {
    uint32_t count = 0;
    if (!argument(count) || !mapped_) {
      return -EINVAL;
    }
    for (uint32_t index = 0; index < count; ++index) {
      RemoveMappingOne one = {};
      auto at = sizeof(count) + index * sizeof(one);
      if (arguments_.size() < at + sizeof(one)) {
        return -EINVAL;
      }
      memcpy(&one, arguments_.data() + at, sizeof(one));
      if (auto error = window_->unmap(one.windowOffset, one.length)) {
        return error;
      }
    }
    return 0;
  }

  // The attributes Linux is told a file has: mapped into the window where it is large enough and on
  // the user volume.
  Attributes described(const struct stat &status, bool write) const {
    auto attributes = attributesOf(status, write);
    if (mapped_ && S_ISREG(status.st_mode) && (static_cast<uint64_t>(status.st_dev) == mappable_) &&
        (static_cast<uint64_t>(status.st_size) >= kLeastMapped)) {
      attributes.flags |= kMapped;
    }
    return attributes;
  }

  // Whether the window shows the file at `path` to write.
  bool writing(const std::string &path) {
    if (!mapped_) {
      return false;
    }
    auto found = named_.find(path);
    return (found != named_.end()) && window_->writing(found->second);
  }

  // Shows the files' pages again where the window showed its own, now that Linux knows their
  // lengths.
  void unscratch() {
    if (mapped_ && window_->scratched()) {
      window_->unscratch();
    }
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

      // Linux is told the names listed, though not their lengths and times. One it was told is
      // missing stays so: it learns otherwise when the change that added it is made in it.
      if (held->watch != Watch::kNone) {
        for (const auto &entry : open.entries) {
          if ((entry.name != ".") && (entry.name != "..")) {
            held->names.try_emplace(entry.name, Told{true, false, entry.type << 12, entry.inode});
          }
        }
      }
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

  // The directories watched, and how many.
  Watcher watcher_;
  size_t watched_ = 0;

  // The window Linux maps files into, null for none; whether there is one and the user volume's
  // device, of the files Linux may map; and whether Linux maps them.
  Window *window_ = nullptr;
  bool mapping_ = false;
  uint64_t mappable_ = 0;
  bool mapped_ = false;

  // The agent's thread that makes the host's changes in Linux, by its ID there, and whether the
  // request being answered is that thread's.
  uint32_t replayer_ = 0;
  bool fromReplayer_ = false;

  // Names in watched directories, by the directory's node, that the host reported changed and that
  // are yet to be looked at, with whether what one holds was reported changed.
  std::map<std::pair<uint64_t, std::string>, bool> dirty_;

  // The batch of changes the agent is making, zero for none, the message that sent it, and what its
  // thread is to make at each path; and whether the guest resumed since the agent last said Hello.
  uint32_t batch_ = 0;
  uint32_t nextBatch_ = 1;
  std::string sent_;
  std::unordered_map<std::string, Replay> replaying_;
  bool resumed_ = false;
};

Files::Files(Memory &memory, std::function<void()> raise, std::mutex &lock,
             std::vector<SharedFolder> folders, Window *window)
    : Device(kFiles, 0, 2, memory, std::move(raise)), lock_(lock), window_(window),
      server_(std::make_unique<FileServer>(
          std::move(folders),
          [this](DirectoryEvent event) {
            std::lock_guard held(lock_);
            events_.push_back(std::move(event));
            wake_.notify_one();
          },
          window)) {}

bool Files::sharedMemory(uint32_t id, uint64_t &address, uint64_t &length) const {
  // The window is the cache region, the first.
  if (!window_ || id) {
    return false;
  }
  address = window_->address();
  length = window_->size();
  return true;
}

Files::~Files() = default;

void Files::start() {
  std::thread([this] { serve(); }).detach();
}

void Files::share(std::vector<SharedFolder> folders) { server_->share(std::move(folders)); }

void Files::tellWith(std::function<bool(const std::string &)> tell) {
  server_->tell = std::move(tell);
}

void Files::replayer(uint32_t thread) {
  replayer_ = thread;
  wake_.notify_one();
}

void Files::replayed(uint32_t batch) {
  replayed_.push_back(batch);
  wake_.notify_one();
}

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

bool Files::settle(std::unique_lock<std::mutex> &held) {
  auto quiet = [this] {
    return waiting_ && !pending_ && events_.empty() && !replayer_ && replayed_.empty();
  };
  if (!settled_.wait_for(held, kSettleWait, quiet)) {
    base::logWarning("Linux's shared folders are still busy.");
    return false;
  }
  return true;
}

bool Files::save(Saved &saved) {
  Device::save(saved);
  server_->save(saved);
  return true;
}

bool Files::load(Loaded &loaded) { return Device::load(loaded) && server_->load(loaded); }

void Files::serve() {
  std::unique_lock held(lock_);
  auto served = resets_;
  for (;;) {
    waiting_ = true;
    settled_.notify_all();
    wake_.wait(held,
               [this] { return pending_ || !events_.empty() || replayer_ || !replayed_.empty(); });
    waiting_ = false;
    pending_ = false;

    // What the watcher and the agent said, and then the changes the agent is to make next.
    {
      auto events = std::move(events_);
      events_.clear();
      auto replayer = replayer_;
      replayer_.reset();
      auto replayed = std::move(replayed_);
      replayed_.clear();
      auto resets = resets_;
      held.unlock();
      if (resets != served) {
        server_->forgetAll();
        served = resets;
      }
      if (replayer) {
        server_->replayer(*replayer);
      }
      for (auto batch : replayed) {
        server_->replayed(batch);
      }
      for (const auto &event : events) {
        server_->noted(event);
      }
      server_->replay();
      held.lock();
    }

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
} // namespace desktop::vms::worker::virtio
