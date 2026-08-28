/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The descriptor table
 *   Desktop File Library
 **********************************************************/
#include "../../services/vfs/client.h"

#include <console.capnp.h>
#include <console.rpc.h>

#include <abi-bits/errno.h>
#include <abi-bits/fcntl.h>
#include <abi-bits/seek-whence.h>
#include <base/executor.h>
#include <base/files.h>
#include <base/handle.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/system/debug.h>
#include <base/vmar.h>
#include <dirent.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <limits.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// What open, read, seek, close, stat and mmap are built on.
//
// **There is nothing here that a file system had to be told about.** A file is a pageset, so
// opening one is a walk and a map, reading one is a memcpy out of that mapping, and seeking is
// arithmetic. Only open and stat send a message at all; the calls a program makes in a loop send
// none. See services/files.md.
//
// This is above the RPC stack and libbase is below it, so what connects the two is the table in
// <base/files.h>: this installs itself into it before a program's own code runs, and a program that
// does not link this library leaves it empty and gets ENOSYS from the C library instead.
namespace desktop::files {
namespace {

constexpr size_t kPageSize = 0x1000;

// The three the C library has before anything is opened. Nothing here owns them yet, so the first
// file a program opens is still the fourth.
constexpr int kFirstDescriptor = 3;

// The three above, which this answers for without owning yet: the C library asks the same questions
// of every descriptor, and a console told it was a bad one is a stream stdio stops using. Writing
// to one comes through here now rather than going straight to a system call, which is the seam a
// console gets attached to in phase 5 of services/output.md.
bool isConsole(int descriptor) { return (descriptor >= 0) && (descriptor < kFirstDescriptor); }

// One open file: the pages it lives in, where this process put them, and how far a reader has got.
//
// The channel it was opened on is not kept. What a descriptor is for is the bytes, and the bytes
// are the pageset; the file system holds the file for as long as anything holds a handle to its
// pages, so closing the channel here costs nothing and saves a channel per open file.
struct FileDescription {
  base::Pageset pages;
  base::Vmar reservation;
  const uint8_t *at = nullptr;

  // Where in the pageset the file begins, which is not always zero: the boot archive is one pageset
  // holding every file it has, and each of them is a window onto it.
  uint64_t window = 0;
  uint64_t size = 0;
  uint64_t position = 0;
  uint64_t device = 0;

  // What map() said about the file besides its bytes. Kept so that fstat() on an open descriptor
  // answers without a second message -- which is why File.map returns them at all.
  uint64_t modified = 0;
  uint64_t inode = 0;
  bool readOnly = false;
};

struct DirectoryEntry {
  std::string name;
  bool directory = false;
};

struct DirectoryDescription {
  std::vector<DirectoryEntry> entries;
  size_t position = 0;
  uint64_t device = 0;
  uint64_t modified = 0;
  uint64_t inode = 0;
  bool readOnly = false;
};

struct Descriptor {
  bool open = false;
  int stream = -1;
  std::shared_ptr<FileDescription> file;
  std::shared_ptr<DirectoryDescription> directory;

  // The canonical path this was opened as, which is what makes openat() and fstatat() possible.
  //
  // A path rather than a handle, because the namespace resolves one component per message from a
  // Directory capability and a descriptor does not keep the channel it was opened on -- see
  // FileDescription. Re-walking from the root costs a message per component, which is what a walk
  // pays today anyway; holding the directory channel open instead is the thing to do when a walk
  // is slow because of this, and it is a change to what a descriptor keeps rather than to what
  // openat() means.
  std::string path;
};

// Everything the process holds on behalf of its descriptors.
//
// One executor of its own rather than the program's. A system dependency is a synchronous call made
// from inside the C library, so the message it sends has to be waited for there and then; running a
// loop of this library's own is what that means, and it is on a port of its own so that a program
// running an executor of its own has nothing taken off it.
class Files {
public:
  Files();

  int open(const char *path, int flags, int *descriptor);
  int openAt(int directory, const char *path, int flags, int *descriptor);
  int read(int descriptor, void *buffer, size_t count, long *transferred);
  int write(int descriptor, const void *buffer, size_t count, long *transferred);
  int seek(int descriptor, int64_t offset, int whence, int64_t *position);
  int close(int descriptor);
  int measure(int descriptor, const char *path, base::FileInformation *into);
  int measureAt(int directory, const char *path, base::FileInformation *into);
  int pages(int descriptor, PagesetHandle *pages, uint64_t *offset, uint64_t *size);
  int openDirectory(const char *path, int *descriptor);
  int readEntries(int descriptor, void *buffer, size_t capacity, size_t *used);
  int access(const char *path, int mode);
  int getCwd(char *buffer, size_t size);
  int chdir(const char *path);
  int duplicate(int descriptor, int minimum, int *copy);
  int duplicateTo(int descriptor, int copy);
  int statusFlags(int descriptor, int *flags);

private:
  // The namespace, opened on the first call that needs it rather than at startup: opening it starts
  // the whole storage stack, and a program that never opens a file should not pay for that.
  bool reach();

  // The console, opened once on first use. Separate from reach() because the two are independent:
  // a program that only prints never opens the namespace, and one that only reads files never
  // opens the console.
  bool reachConsole();

  // What one of the three descriptors writes to: the stream this process was given for it, or the
  // console when it was given none.
  rpc::Stream::Client *streamFor(int descriptor);

  Descriptor *find(int descriptor) {
    auto index = static_cast<size_t>(descriptor - kFirstDescriptor);
    if ((descriptor < kFirstDescriptor) || (index >= descriptors_.size()) ||
        !descriptors_[index].open) {
      return nullptr;
    }

    return &descriptors_[index];
  }

  int place(Descriptor opened, int minimum = kFirstDescriptor);

  // Walks to a path and maps what it names. The status is an errno.
  int locate(const char *path, FileDescription &into, bool &directory);
  int list(const char *path, DirectoryDescription &directory);
  int normalize(const char *path, std::string &normalized) const;

  // normalize(), but against a descriptor's directory instead of the working directory. An
  // absolute path and AT_FDCWD both mean the working directory, which is what the *at() family
  // says they mean.
  int resolveAt(int directory, const char *path, std::string &normalized);
  int streamOf(int descriptor);

  base::Executor executor_;
  bool reached_ = false;

  std::unique_ptr<base::rpc::Client> namespaceTransport_;
  std::unique_ptr<base::rpc::Client> rootTransport_;
  std::unique_ptr<rpc::Directory::Client> root_;
  uint64_t rootDevice_ = 0;

  // Held by pointer and never moved, because a mapping handed out names the pageset one holds.
  std::vector<Descriptor> descriptors_;
  std::string cwd_ = "/";

  bool consoleReached_ = false;
  std::unique_ptr<base::rpc::Client> consoleTransport_;
  std::unique_ptr<rpc::Stream::Client> console_;

  // One per descriptor a program starts with, resolved on first use.
  //
  // `client` is what writing goes through and is not always owned: a descriptor given a stream of
  // its own owns the two below it, and one that fell back to the console points at the console's,
  // which several descriptors share. Resolving once and keeping the answer is what stops every
  // write asking the service registry again.
  struct Stream {
    bool reached = false;
    rpc::Stream::Client *client = nullptr;
    std::unique_ptr<base::rpc::Client> transport;
    std::unique_ptr<rpc::Stream::Client> owned;
  };

  Stream streams_[kFirstDescriptor];
};

// Where a process starts.
//
// There is no kernel record of a working directory -- it is the string below and nothing else --
// so a child cannot inherit one the way it inherits a handle. What it inherits is its environment,
// and PWD is what a shell has always put the answer in; ports/zsh/launcher.cpp sets it from
// getcwd() on the way out. A program launched by something that sets nothing starts at the root,
// which is what every program did before this.
//
// It is not checked against the namespace. Doing so would mean opening it, and reach() is
// deliberately lazy so that a program which never touches a file never starts the storage stack.
// A PWD naming nothing costs a relative path ENOENT, which is what a Unix process whose directory
// was removed underneath it also gets.
Files::Files() {
  const auto *inherited = getenv("PWD");
  if (!inherited || (*inherited != '/')) {
    return;
  }

  std::string normalized;
  if (!normalize(inherited, normalized)) {
    cwd_ = std::move(normalized);
  }
}

Files &files() {
  // Built on first use rather than at startup, so that a program linking this library but never
  // opening a file makes no port and no executor.
  static Files instance;
  return instance;
}

// The one message this library sends that is not about a file: which channel the namespace is on.
base::Task reachNamespace(base::Executor &executor, ChannelHandle bootstrap, ChannelHandle &found) {
  base::rpc::Client transport(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId);
  rpc::ServiceRegistry::Client registry(transport);
  transport.start();

  auto request = registry.openRequest();
  request.setName("vfs");

  auto opened = co_await request.send();
  if (opened.ok()) {
    found = opened.handles.service;
  }

  transport.stop();
  executor.stop();
}

base::Task rootOf(base::Executor &executor, rpc::Vfs::Client &namespaces, ChannelHandle &found,
                  uint64_t &device) {
  auto rooted = co_await namespaces.rootRequest().send();
  if (rooted.ok()) {
    found = rooted.handles.root;
    device = rooted.results().getDevice();
  }

  executor.stop();
}

bool Files::reach() {
  if (reached_) {
    return root_ != nullptr;
  }

  reached_ = true;

  auto bootstrap = base::bootstrapChannel();
  if (!bootstrap.isValid() || !executor_.valid()) {
    return false;
  }

  ChannelHandle service;
  executor_.spawn(reachNamespace(executor_, bootstrap, service));
  executor_.run();

  if (!service.isValid()) {
    return false;
  }

  namespaceTransport_ =
      std::make_unique<base::rpc::Client>(executor_, service, rpc::Vfs::kInterfaceId);
  rpc::Vfs::Client namespaces(*namespaceTransport_);
  namespaceTransport_->start();

  ChannelHandle rooted;
  executor_.spawn(rootOf(executor_, namespaces, rooted, rootDevice_));
  executor_.run();

  if (!rooted.isValid()) {
    return false;
  }

  rootTransport_ =
      std::make_unique<base::rpc::Client>(executor_, rooted, rpc::Directory::kInterfaceId);
  root_ = std::make_unique<rpc::Directory::Client>(*rootTransport_);
  rootTransport_->start();
  return true;
}

// The one message the console needs before it can be written to: which channel it is on.
base::Task reachConsoleService(base::Executor &executor, ChannelHandle bootstrap,
                               ChannelHandle &found) {
  base::rpc::Client transport(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId);
  rpc::ServiceRegistry::Client registry(transport);
  transport.start();

  auto request = registry.openRequest();
  request.setName("console");

  auto opened = co_await request.send();
  if (opened.ok()) {
    found = opened.handles.service;
  }

  transport.stop();
  executor.stop();
}

// One write, which is a message and not a memcpy: a console is not a file and its bytes are not
// pages. See services/files.md on why the two are different in the type.
base::Task writeToConsole(base::Executor &executor, rpc::Stream::Client &console,
                          const void *buffer, size_t count, long &written, int &error) {
  auto request = console.writeRequest();
  request.setData(capnp::Data::Reader(static_cast<const kj::byte *>(buffer), count));

  auto sent = co_await request.send();
  if (!sent.ok()) {
    error = EIO;
  } else {
    written = static_cast<long>(sent.results().getWritten());
    error = 0;
  }

  executor.stop();
}

// One stream read. Unlike a file read this sends a message, because a stream has no pages to map;
// the service keeps the request pending for as long as it takes input to become available.
base::Task readFromStream(base::Executor &executor, rpc::Stream::Client &stream, void *buffer,
                          size_t count, long &read, int &error) {
  auto request = stream.readRequest();
  request.setCount(static_cast<uint32_t>(count > UINT32_MAX ? UINT32_MAX : count));

  auto received = co_await request.send();
  if (!received.ok()) {
    error = EIO;
  } else {
    auto data = received.results().getData();
    if (data.size() > count) {
      error = EIO;
    } else {
      memcpy(buffer, data.begin(), data.size());
      read = static_cast<long>(data.size());
      error = 0;
    }
  }

  executor.stop();
}

// Walks to a path, and maps what it named if it named a file.
// The root, which is the one directory nothing walks to: locate() short-circuits it because there
// are no components to resolve. It still has to say what it is, or stat("/") reports an inode of
// zero and every comparison against it succeeds.
base::Task describeRoot(base::Executor &executor, rpc::Directory::Client &root, uint64_t device,
                        FileDescription &into) {
  into.device = device;
  auto described = co_await root.infoRequest().send();
  if (described.ok()) {
    into.modified = described.results().getModified();
    into.readOnly = described.results().getReadOnly();
    into.inode = described.results().getInode();
  }

  executor.stop();
}

base::Task walk(base::Executor &executor, rpc::Directory::Client &root, std::string path,
                uint64_t device, FileDescription &into, bool &directory, int &error) {
  error = ENOENT;

  auto opened = co_await vfs::openPath(executor, root, path, device);
  if (!opened.ok()) {
    error = (opened.status == SystemCallError::kInvalid) ? EINVAL : ENOENT;
    executor.stop();
    co_return;
  }
  into.device = opened.device;

  if (opened.directory.isValid()) {
    directory = true;
    error = 0;

    // One more message, to ask the directory when it was written. It cannot come from the walk
    // that reached it: what a directory knows about itself is in the entry its parent holds, and
    // each component here was opened by name rather than listed. A backend that records nothing
    // answers zero, and one that does not answer at all leaves it zero -- neither is a reason to
    // fail an open. See Directory.info in services/filesystem/filesystem.capnp.
    base::rpc::Client transport(executor, opened.directory, rpc::Directory::kInterfaceId);
    rpc::Directory::Client asked(transport);
    transport.start();

    auto described = co_await asked.infoRequest().send();
    if (described.ok()) {
      into.modified = described.results().getModified();
      into.readOnly = described.results().getReadOnly();
      into.inode = described.results().getInode();
    }

    transport.stop();
    base::handleClose(opened.directory);
    executor.stop();
    co_return;
  }

  base::rpc::Client transport(executor, opened.file, rpc::File::kInterfaceId);
  rpc::File::Client file(transport);
  transport.start();

  auto placed = co_await file.mapRequest().send();
  transport.stop();
  base::handleClose(opened.file);

  if (!placed.ok()) {
    error = EIO;
    executor.stop();
    co_return;
  }

  into.window = placed.results().getOffset();
  into.size = placed.results().getSize();
  into.modified = placed.results().getModified();
  into.readOnly = placed.results().getReadOnly();
  into.inode = placed.results().getInode();

  auto extent = (into.window + into.size + kPageSize - 1) & ~uint64_t{kPageSize - 1};
  if (!extent) {
    extent = kPageSize;
  }

  try {
    // A pageset arriving over a channel says nothing about how large it is, so what it is adopted
    // as is what the window says it has to be. The whole of it is mapped rather than the file's own
    // pages, so that an offset into the pageset is an offset into this mapping too -- which is what
    // a read has to be arithmetic on.
    into.pages = base::Pageset(base::PagesetRef(placed.handles.pages, static_cast<size_t>(extent)));
    into.reservation = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(extent));
    into.at = reinterpret_cast<const uint8_t *>(into.reservation.map(
                  into.pages, static_cast<size_t>(extent), MemoryPermissions::kRead,
                  MemoryCache::kWriteBack, 0, into.reservation.start())) +
              into.window;
    error = 0;
  } catch (...) {
    error = ENOMEM;
  }

  executor.stop();
}

base::Task listDirectory(base::Executor &executor, rpc::Directory::Client &root,
                         uint64_t rootDevice, std::string path, DirectoryDescription &into,
                         int &error) {
  error = ENOENT;

  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Directory::Client> openedClient;
  ChannelHandle openedHandle;
  auto *directory = &root;
  into.device = rootDevice;

  if (path != "/") {
    auto opened = co_await vfs::openPath(executor, root, path, rootDevice);
    if (!opened.ok() || !opened.directory.isValid()) {
      error = opened.ok() ? ENOTDIR : ENOENT;
      executor.stop();
      co_return;
    }

    into.device = opened.device;
    openedHandle = opened.directory;
    transport =
        std::make_unique<base::rpc::Client>(executor, openedHandle, rpc::Directory::kInterfaceId);
    openedClient = std::make_unique<rpc::Directory::Client>(*transport);
    transport->start();
    directory = openedClient.get();
  }

  // A directory descriptor must retain the same identity and attributes stat(path) reports. The
  // listing itself describes the children, so ask the opened directory about itself once before
  // dropping its channel.
  auto described = co_await directory->infoRequest().send();
  if (described.ok()) {
    into.modified = described.results().getModified();
    into.readOnly = described.results().getReadOnly();
    into.inode = described.results().getInode();
  }

  uint32_t cursor = 0;
  bool more = true;
  error = 0;
  while (more) {
    auto request = directory->listRequest();
    request.setCursor(cursor);
    auto result = co_await request.send();
    if (!result.ok()) {
      error = EIO;
      break;
    }

    for (auto entry : result.results().getEntries()) {
      into.entries.push_back({entry.getName().cStr(), entry.getDirectory()});
    }
    cursor = result.results().getNext();
    more = result.results().getMore();
  }

  if (transport) {
    transport->stop();
    base::handleClose(openedHandle);
  }
  executor.stop();
}

int Files::normalize(const char *path, std::string &normalized) const {
  if (!path || !*path) {
    return ENOENT;
  }

  std::vector<std::string_view> components;
  auto append = [&](std::string_view value) {
    size_t at = 0;
    while (at < value.size()) {
      auto end = value.find('/', at);
      if (end == std::string_view::npos) {
        end = value.size();
      }
      auto component = value.substr(at, end - at);
      at = end + 1;
      if (component.empty() || (component == ".")) {
        continue;
      }
      if (component == "..") {
        if (!components.empty()) {
          components.pop_back();
        }
      } else {
        components.push_back(component);
      }
    }
  };

  std::string supplied(path);
  if (!supplied.starts_with('/')) {
    append(cwd_);
  }
  append(supplied);

  normalized = "/";
  for (size_t i = 0; i < components.size(); ++i) {
    if (i) {
      normalized += '/';
    }
    normalized.append(components[i]);
  }
  return 0;
}

int Files::locate(const char *path, FileDescription &into, bool &directory) {
  std::string normalized;
  if (auto error = normalize(path, normalized)) {
    return error;
  }

  if (!reach()) {
    return ENOSYS;
  }

  auto error = ENOENT;
  if (normalized == "/") {
    directory = true;
    executor_.spawn(describeRoot(executor_, *root_, rootDevice_, into));
    executor_.run();
    return 0;
  }

  executor_.spawn(walk(executor_, *root_, normalized, rootDevice_, into, directory, error));
  executor_.run();
  return error;
}

int Files::list(const char *path, DirectoryDescription &directory) {
  std::string normalized;
  if (auto error = normalize(path, normalized)) {
    return error;
  }
  if (!reach()) {
    return ENOSYS;
  }

  auto error = ENOENT;
  executor_.spawn(
      listDirectory(executor_, *root_, rootDevice_, std::move(normalized), directory, error));
  executor_.run();
  return error;
}

int Files::place(Descriptor opened, int minimum) {
  if (minimum < kFirstDescriptor) {
    minimum = kFirstDescriptor;
  }
  auto first = static_cast<size_t>(minimum - kFirstDescriptor);
  if (descriptors_.size() < first) {
    descriptors_.resize(first);
  }
  for (size_t index = first; index < descriptors_.size(); ++index) {
    if (!descriptors_[index].open) {
      descriptors_[index] = std::move(opened);
      return static_cast<int>(index) + kFirstDescriptor;
    }
  }

  descriptors_.push_back(std::move(opened));
  return static_cast<int>(descriptors_.size()) - 1 + kFirstDescriptor;
}

// open() is openat() against the working directory, and is not written out a second time here.
//
// It used to refuse a directory with EISDIR, which is not what POSIX says and not what callers
// expect: toybox's ls descends into a single directory named on the command line with a plain
// open(), and its dirtree walk descends with openat(), so the two spellings have to mean the same
// thing or the same walk works one way and fails the other. Reading such a descriptor is what
// gets EISDIR, in read() below.
int Files::open(const char *path, int flags, int *descriptor) {
  return openAt(AT_FDCWD, path, flags, descriptor);
}

// A file or a directory, whichever the name turns out to be. A walk descends by opening the
// directory it is about to read, and the descriptor it gets back is the one fdopendir() then reads
// entries from.
int Files::openAt(int directory, const char *path, int flags, int *descriptor) {
  std::string resolved;
  if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }

  if ((flags & O_ACCMODE) != O_RDONLY) {
    return EROFS;
  }

  if (flags & (O_CREAT | O_TRUNC | O_APPEND)) {
    return EROFS;
  }

  auto file = std::make_shared<FileDescription>();
  auto isDirectory = false;
  if (auto error = locate(resolved.c_str(), *file, isDirectory)) {
    return error;
  }

  if (isDirectory) {
    if (auto error = openDirectory(resolved.c_str(), descriptor)) {
      return error;
    }
    return 0;
  }

  if (flags & O_DIRECTORY) {
    return ENOTDIR;
  }

  Descriptor opened;
  opened.open = true;
  opened.file = std::move(file);
  opened.path = std::move(resolved);
  *descriptor = place(std::move(opened));
  return 0;
}

int Files::resolveAt(int directory, const char *path, std::string &normalized) {
  if (!path || !*path) {
    return ENOENT;
  }

  if ((directory == AT_FDCWD) || (path[0] == '/')) {
    return normalize(path, normalized);
  }

  auto *entry = find(directory);
  if (!entry) {
    return EBADF;
  }

  if (!entry->directory) {
    return ENOTDIR;
  }

  auto combined = entry->path;
  if (!combined.ends_with('/')) {
    combined += '/';
  }
  combined += path;
  return normalize(combined.c_str(), normalized);
}

int Files::streamOf(int descriptor) {
  if (isConsole(descriptor)) {
    return descriptor;
  }
  auto *entry = find(descriptor);
  return entry ? entry->stream : -1;
}

int Files::read(int descriptor, void *buffer, size_t count, long *transferred) {
  auto stream = streamOf(descriptor);
  if (stream >= 0) {
    if (stream != 0) {
      return EBADF;
    }

    if (!count) {
      *transferred = 0;
      return 0;
    }

    auto *client = streamFor(stream);
    if (!client) {
      return EIO;
    }

    long read = 0;
    int error = EIO;
    executor_.spawn(readFromStream(executor_, *client, buffer, count, read, error));
    executor_.run();
    if (!error) {
      *transferred = read;
    }
    return error;
  }

  auto *entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }

  // A directory is not read with read(); its entries come through readEntries(). This is where the
  // EISDIR that open() used to answer with belongs, which is what POSIX says too.
  if (entry->directory) {
    return EISDIR;
  }

  if (!entry->file) {
    return EBADF;
  }
  auto &file = *entry->file;

  // Which is the whole of reading a file: the pages are already here, and the first touch of one
  // that has not arrived is a fault the file system answers.
  auto left = (file.position < file.size) ? file.size - file.position : 0;
  auto moved = (count < left) ? count : static_cast<size_t>(left);
  if (moved) {
    memcpy(buffer, file.at + file.position, moved);
    file.position += moved;
  }

  *transferred = static_cast<long>(moved);
  return 0;
}

int Files::write(int descriptor, const void *buffer, size_t count, long *transferred) {
  // Writing a file is phase 9 of services/files.md and does not exist, so a descriptor that names
  // one cannot be written to any more than a closed one can. Standard input cannot either.
  auto stream = streamOf(descriptor);
  if ((stream < 0) || (stream == 0)) {
    return EBADF;
  }

  if (!count) {
    *transferred = 0;
    return 0;
  }

  if (auto *client = streamFor(stream)) {
    long written = 0;
    int error = EIO;
    executor_.spawn(writeToConsole(executor_, *client, buffer, count, written, error));
    executor_.run();

    if (!error) {
      *transferred = written;
      return 0;
    }
  }

  // The debug port, for a program whose console cannot be reached: before the Device Manager has
  // bound a display, or on a machine that has none. Output landing in the log is not where it
  // belongs, and it is better than a program that cannot say anything at all.
  size_t written = 0;
  auto error = base::debugWrite(buffer, count, &written);
  if (error != SystemCallError::kSuccess) {
    return static_cast<int>(error);
  }

  *transferred = static_cast<long>(written);
  return 0;
}

// The Stream one of the three descriptors writes to, or null when there is none to be had.
//
// A stream this process was *given* wins over the console, and that is the whole of what
// redirecting is: whoever built the process chose a channel, and the descriptor is that channel.
// Given none, the console is opened by name and both output descriptors share it -- which is what
// makes the ordinary case cost the Loader nothing.
rpc::Stream::Client *Files::streamFor(int descriptor) {
  if ((descriptor < 0) || (descriptor >= kFirstDescriptor)) {
    return nullptr;
  }

  auto &stream = streams_[descriptor];
  if (stream.reached) {
    return stream.client;
  }

  stream.reached = true;

  if (!executor_.valid()) {
    return nullptr;
  }

  ChannelHandle given;
  switch (descriptor) {
  case 0:
    given = base::standardInChannel();
    break;
  case 1:
    given = base::standardOutChannel();
    break;
  default:
    given = base::standardErrorChannel();
    break;
  }

  if (!given.isValid()) {
    // Nobody chose one, so this is the console. Opened once however many descriptors want it: two
    // descriptors on one channel are two descriptors on one screen, which is what they were.
    if (!reachConsole()) {
      return nullptr;
    }

    stream.client = console_.get();
    return stream.client;
  }

  stream.transport =
      std::make_unique<base::rpc::Client>(executor_, given, rpc::Stream::kInterfaceId);
  stream.owned = std::make_unique<rpc::Stream::Client>(*stream.transport);
  stream.transport->start();
  stream.client = stream.owned.get();
  return stream.client;
}

bool Files::reachConsole() {
  if (consoleReached_) {
    return console_ != nullptr;
  }

  consoleReached_ = true;

  auto bootstrap = base::bootstrapChannel();
  if (!bootstrap.isValid()) {
    return false;
  }

  ChannelHandle service;
  executor_.spawn(reachConsoleService(executor_, bootstrap, service));
  executor_.run();

  if (!service.isValid()) {
    return false;
  }

  consoleTransport_ =
      std::make_unique<base::rpc::Client>(executor_, service, rpc::Stream::kInterfaceId);
  console_ = std::make_unique<rpc::Stream::Client>(*consoleTransport_);
  consoleTransport_->start();
  return true;
}

int Files::seek(int descriptor, int64_t offset, int whence, int64_t *position) {
  // ESPIPE, which is what stdio asks this to find out: a stream it cannot seek is one it buffers by
  // line rather than by position. EBADF instead would be a stream it stops writing to.
  if (streamOf(descriptor) >= 0) {
    return ESPIPE;
  }

  auto *entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }

  if (entry->directory) {
    int64_t from = 0;
    if (whence == SEEK_CUR) {
      from = static_cast<int64_t>(entry->directory->position);
    } else if (whence == SEEK_END) {
      from = static_cast<int64_t>(entry->directory->entries.size());
    } else if (whence != SEEK_SET) {
      return EINVAL;
    }
    auto reached = from + offset;
    if ((reached < 0) || (static_cast<uint64_t>(reached) > entry->directory->entries.size())) {
      return EINVAL;
    }
    entry->directory->position = static_cast<size_t>(reached);
    *position = reached;
    return 0;
  }

  if (!entry->file) {
    return EBADF;
  }
  auto &file = *entry->file;

  int64_t from = 0;
  switch (whence) {
  case SEEK_SET:
    from = 0;
    break;
  case SEEK_CUR:
    from = static_cast<int64_t>(file.position);
    break;
  case SEEK_END:
    from = static_cast<int64_t>(file.size);
    break;
  default:
    return EINVAL;
  }

  auto reached = from + offset;
  if (reached < 0) {
    return EINVAL;
  }

  // Past the end is allowed, as it is everywhere: a read from there answers nothing, and there is
  // nothing to write that would make a hole.
  file.position = static_cast<uint64_t>(reached);
  *position = reached;
  return 0;
}

int Files::close(int descriptor) {
  // Answered rather than refused, and it changes nothing: the console is not reached through a
  // descriptor, so there is nothing here for closing one to have closed.
  if (isConsole(descriptor)) {
    return 0;
  }

  auto *file = find(descriptor);
  if (!file) {
    return EBADF;
  }

  *file = Descriptor{};
  return 0;
}

int Files::measure(int descriptor, const char *path, base::FileInformation *into) {
  *into = {};

  if (descriptor >= 0) {
    // The three a program starts with. Nothing here answers for them, but the C library asks: stdio
    // calls fstat on every stream it opens to decide how to buffer it, and a console told it was a
    // regular file of no length is a console stdio would try to seek.
    if (descriptor < kFirstDescriptor) {
      into->kind = base::FileKind::kCharacter;
      return 0;
    }

    auto *entry = find(descriptor);
    if (!entry) {
      return EBADF;
    }

    if (entry->directory) {
      into->kind = base::FileKind::kDirectory;
      into->device = entry->directory->device;
      into->modified = entry->directory->modified;
      into->readOnly = entry->directory->readOnly;
      into->inode = entry->directory->inode;
    } else if (entry->file) {
      into->size = entry->file->size;
      into->kind = base::FileKind::kRegular;
      into->device = entry->file->device;
      into->modified = entry->file->modified;
      into->readOnly = entry->file->readOnly;
      into->inode = entry->file->inode;
    } else if (entry->stream >= 0) {
      into->kind = base::FileKind::kCharacter;
    } else {
      return EBADF;
    }
    return 0;
  }

  // By path, which means walking to it and mapping it to find out about it. The mapping is dropped
  // again: what was asked for is the description, and a program that wants the bytes opens it.
  FileDescription measured;
  auto directory = false;
  if (auto error = locate(path, measured, directory)) {
    return error;
  }

  // A directory reports no size -- its length is not something the formats agree on, and
  // DirectoryEntry says zero for one too -- but it does report when it was written, which walk()
  // asked it for.
  into->kind = directory ? base::FileKind::kDirectory : base::FileKind::kRegular;
  into->size = directory ? 0 : measured.size;
  into->device = measured.device;
  into->modified = measured.modified;
  into->readOnly = measured.readOnly;
  into->inode = measured.inode;
  return 0;
}

int Files::pages(int descriptor, PagesetHandle *pages, uint64_t *offset, uint64_t *size) {
  if (streamOf(descriptor) >= 0) {
    return ENODEV;
  }

  auto *entry = find(descriptor);
  if (!entry || !entry->file) {
    return EBADF;
  }
  auto &file = *entry->file;

  try {
    // A duplicate, because a mapping made from this outlives the descriptor and closing one must
    // not take the other's pages with it.
    auto shared = file.pages.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                       PagesetRights::kRead | PagesetRights::kExecute);
    *pages = shared.release();
  } catch (...) {
    return ENOMEM;
  }

  *offset = file.window;
  *size = file.size;
  return 0;
}

int Files::openDirectory(const char *path, int *descriptor) {
  auto directory = std::make_shared<DirectoryDescription>();
  if (auto error = list(path, *directory)) {
    return error;
  }

  Descriptor opened;
  opened.open = true;
  opened.directory = std::move(directory);
  normalize(path, opened.path);
  *descriptor = place(std::move(opened));
  return 0;
}

int Files::measureAt(int directory, const char *path, base::FileInformation *into) {
  std::string resolved;
  if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }

  return measure(-1, resolved.c_str(), into);
}

int Files::readEntries(int descriptor, void *buffer, size_t capacity, size_t *used) {
  auto *entry = find(descriptor);
  if (!entry || !entry->directory) {
    return EBADF;
  }

  auto &directory = *entry->directory;
  auto *bytes = static_cast<uint8_t *>(buffer);
  size_t written = 0;
  while (directory.position < directory.entries.size()) {
    const auto &source = directory.entries[directory.position];
    auto recordSize = offsetof(struct dirent, d_name) + source.name.size() + 1;
    recordSize = (recordSize + alignof(struct dirent) - 1) & ~(alignof(struct dirent) - 1);
    if (recordSize > capacity - written) {
      if (!written) {
        return EINVAL;
      }
      break;
    }

    auto *record = reinterpret_cast<struct dirent *>(bytes + written);
    memset(record, 0, recordSize);
    record->d_ino = static_cast<ino_t>(directory.position + 1);
    record->d_off = static_cast<off_t>(directory.position + 1);
    record->d_reclen = static_cast<reclen_t>(recordSize);
    record->d_type = source.directory ? DT_DIR : DT_REG;
    memcpy(record->d_name, source.name.c_str(), source.name.size() + 1);

    ++directory.position;
    written += recordSize;
  }

  *used = written;
  return 0;
}

int Files::access(const char *path, int mode) {
  if (mode & ~(F_OK | R_OK | W_OK | X_OK)) {
    return EINVAL;
  }

  FileDescription found;
  bool directory = false;
  if (auto error = locate(path, found, directory)) {
    return error;
  }

  // The mounted namespace is read-only. Everything reachable is readable; files in it may be
  // launched, so execute checks are existence checks until filesystem permissions exist.
  return (mode & W_OK) ? EROFS : 0;
}

int Files::getCwd(char *buffer, size_t size) {
  if (!buffer || (size <= cwd_.size())) {
    return ERANGE;
  }
  memcpy(buffer, cwd_.c_str(), cwd_.size() + 1);
  return 0;
}

int Files::chdir(const char *path) {
  std::string normalized;
  if (auto error = normalize(path, normalized)) {
    return error;
  }

  FileDescription found;
  bool directory = false;
  if (auto error = locate(normalized.c_str(), found, directory)) {
    return error;
  }
  if (!directory) {
    return ENOTDIR;
  }

  cwd_ = std::move(normalized);
  return 0;
}

int Files::duplicate(int descriptor, int minimum, int *copy) {
  Descriptor duplicated;
  if (isConsole(descriptor)) {
    duplicated.open = true;
    duplicated.stream = descriptor;
  } else {
    auto *source = find(descriptor);
    if (!source) {
      return EBADF;
    }
    duplicated = *source;
  }

  *copy = place(std::move(duplicated), minimum);
  return 0;
}

int Files::duplicateTo(int descriptor, int copy) {
  if (descriptor == copy) {
    return (isConsole(descriptor) || find(descriptor)) ? 0 : EBADF;
  }
  if (copy < kFirstDescriptor) {
    return ENOSYS;
  }

  Descriptor duplicated;
  if (isConsole(descriptor)) {
    duplicated.open = true;
    duplicated.stream = descriptor;
  } else {
    auto *source = find(descriptor);
    if (!source) {
      return EBADF;
    }
    duplicated = *source;
  }

  auto index = static_cast<size_t>(copy - kFirstDescriptor);
  if (descriptors_.size() <= index) {
    descriptors_.resize(index + 1);
  }
  descriptors_[index] = std::move(duplicated);
  return 0;
}

int Files::statusFlags(int descriptor, int *flags) {
  auto stream = streamOf(descriptor);
  if (stream >= 0) {
    *flags = (stream == 0) ? O_RDONLY : O_WRONLY;
    return 0;
  }
  auto *entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  *flags = O_RDONLY | (entry->directory ? O_DIRECTORY : 0);
  return 0;
}

int openFile(const char *path, int flags, int *descriptor) {
  return files().open(path, flags, descriptor);
}

int openFileAt(int directory, const char *path, int flags, int *descriptor) {
  return files().openAt(directory, path, flags, descriptor);
}

int readFile(int descriptor, void *buffer, size_t count, long *transferred) {
  return files().read(descriptor, buffer, count, transferred);
}

int writeFile(int descriptor, const void *buffer, size_t count, long *transferred) {
  return files().write(descriptor, buffer, count, transferred);
}

int seekFile(int descriptor, int64_t offset, int whence, int64_t *position) {
  return files().seek(descriptor, offset, whence, position);
}

int closeFile(int descriptor) { return files().close(descriptor); }

int measureFile(int descriptor, const char *path, base::FileInformation *into) {
  return files().measure(descriptor, path, into);
}

int measureFileAt(int directory, const char *path, base::FileInformation *into) {
  return files().measureAt(directory, path, into);
}

int filePages(int descriptor, PagesetHandle *pages, uint64_t *offset, uint64_t *size) {
  return files().pages(descriptor, pages, offset, size);
}

int openDirectory(const char *path, int *descriptor) {
  return files().openDirectory(path, descriptor);
}

int readEntries(int descriptor, void *buffer, size_t capacity, size_t *used) {
  return files().readEntries(descriptor, buffer, capacity, used);
}

int accessPath(const char *path, int mode) { return files().access(path, mode); }
int getCwd(char *buffer, size_t size) { return files().getCwd(buffer, size); }
int changeDirectory(const char *path) { return files().chdir(path); }
int duplicateFile(int descriptor, int minimum, int *copy) {
  return files().duplicate(descriptor, minimum, copy);
}
int duplicateFileTo(int descriptor, int copy) { return files().duplicateTo(descriptor, copy); }
int fileStatusFlags(int descriptor, int *flags) { return files().statusFlags(descriptor, flags); }

// Designated rather than positional. The table is a list of function pointers of similar shape, so
// a member inserted in the middle of a positional initialiser moves every entry after it onto the
// wrong slot -- and several of them would still compile.
constexpr base::FileOperations kOperations = {.open = openFile,
                                              .openAt = openFileAt,
                                              .read = readFile,
                                              .write = writeFile,
                                              .seek = seekFile,
                                              .close = closeFile,
                                              .measure = measureFile,
                                              .measureAt = measureFileAt,
                                              .pages = filePages,
                                              .openDirectory = openDirectory,
                                              .readEntries = readEntries,
                                              .access = accessPath,
                                              .getCwd = getCwd,
                                              .chdir = changeDirectory,
                                              .duplicate = duplicateFile,
                                              .duplicateTo = duplicateFileTo,
                                              .statusFlags = fileStatusFlags};

// Installed before the program's own code runs, which is what linking this library means. A static
// constructor is the only place with that timing, and all it does is write one pointer -- which is
// what lets it be noexcept, there being nothing here that could fail on the way to main.
struct Install {
  Install() noexcept { base::setFileOperations(&kOperations); }
};

const Install kInstalled;
} // namespace
} // namespace desktop::files
