/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#include "counters.h"
#include "localsockets.h"
#include "memoryfiles.h"
#include "pipes.h"
#include "sockets.h"
#include "terminals.h"
#include "watchset.h"

#include <terminal.capnp.h>
#include <terminal.rpc.h>

#include <abi-bits/errno.h>
#include <abi-bits/fcntl.h>
#include <abi-bits/seek-whence.h>
#include <algorithm>
#include <atomic>
#include <base/event.h>
#include <base/files.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/mapped.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/readiness.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/signal.h>
#include <base/spawn.h>
#include <base/stats.h>
#include <base/system/debug.h>
#include <base/vfs.h>
#include <base/vmar.h>
#include <condition_variable>
#include <deque>
#include <dirent.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/mode.h>
#include <filesystem/name.h>
#include <filesystem/state.h>
#include <limits.h>
#include <map>
#include <memory>
#include <mutex>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <string_view>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/un.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// Descriptor operations installed into libbase through <base/files.h>. Regular-file
// reads use mapped pager pages; metadata and stream operations use RPC. See services/files.md.
namespace desktop::files {
namespace {

constexpr size_t kPageSize = 0x1000;

// The longest file written or sized here, as ext4 bounds one with 4 KB blocks: 16 TB. A
// description maps its whole file, so the bound keeps that mapping well within a process's
// addresses.
constexpr uint64_t kLongestFile = uint64_t{1} << 44;

// Initial stdin, stdout and stderr slots. They are ordinary descriptors and may
// be closed or replaced by dup2(). See services/output.md.
constexpr int kStandardStreams = 3;

// The most bytes one Stream message carries in either direction, below the kernel's 64 KB message
// limit with room for the envelope. A larger write is sent as several; a larger read asks for this
// much, which a read may always return less than.
constexpr size_t kStreamChunk = 32 * 1024;

// Maximum descriptors per process: RLIMIT_NOFILE's ceiling, and where its soft limit starts.
// Nothing underneath runs out; the limit exists to refuse things like dup2(fd, 1 << 30) rather than
// sizing a table for them.
constexpr int kDescriptorLimit = 4096;

// How many of the namespace's links one path may pass through before the walker is left to judge
// it, which has its own limit. The links it makes lead to mounts, so any path needs few.
constexpr unsigned kNamespaceLinks = 8;

// Where hidden descriptors are numbered (Files::duplicateHidden): at the hard limit and above,
// which no limit can be raised past, so open(), dup(), dup2() and fcntl() never reach them.
constexpr int kHiddenDescriptors = kDescriptorLimit;

bool isTerminalPath(std::string_view path) {
  return (path == "/dev/tty") || (path == "/dev/console");
}

// Where a pseudoterminal's slave end opens by name (see Files::openTerminal): a name only the
// process that made it can use.
constexpr std::string_view kSlavePrefix = "/dev/pts/";

// The pseudoterminal a slave name names, or zero.
uint64_t slaveNamed(std::string_view path) {
  if (!path.starts_with(kSlavePrefix) || (path.size() == kSlavePrefix.size())) {
    return 0;
  }
  uint64_t identity = 0;
  for (auto digit : path.substr(kSlavePrefix.size())) {
    if ((digit < '0') || (digit > '9')) {
      return 0;
    }
    identity = identity * 10 + static_cast<uint64_t>(digit - '0');
  }
  return identity;
}

// The kind of stream the pages a process was given hold, read from a mapping of their first page
// made for the purpose, or zero if they cannot be read.
base::SharedStreamKind sharedStreamKind(PagesetHandle pages) {
  try {
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
    base::PagesetRef ref(pages);
    const auto *kind = reinterpret_cast<const base::SharedStreamKind *>(mapping.map(
        ref, kPageSize, MemoryPermissions::kRead, MemoryCache::kWriteBack, 0, mapping.start()));
    return *kind;
  } catch (...) {
    return base::SharedStreamKind{};
  }
}

// A directory kept open: by a descriptor, so a walk relative to it starts there, or by the
// namespace table, so a walk through a mount point does not ask for the mount again.
struct HeldDirectory {
  HeldDirectory(base::Channel channel, uint64_t device, std::string path)
      : transport(std::move(channel), rpc::Directory::kInterfaceId), client(transport),
        device(device), path(std::move(path)) {}

  base::rpc::Client transport;
  rpc::Directory::Client client;
  uint64_t device;

  // Where it is from the root, with the links on the way replaced by their targets, so a relative
  // link met below it finds its parents.
  std::string path;
};

// Where a walk starts other than the root. A null `directory` means the root. `path` is the whole
// walk from the root, with the links already passed replaced; see vfs::Resume.
struct WalkStart {
  std::shared_ptr<HeldDirectory> directory;
  std::string path;
};

// One open file: its pageset, where it is mapped, and the position.
struct FileDescription {
  base::Pageset pages;
  base::Vmar reservation;
  const uint8_t *at = nullptr;

  // The file, as a blocking client any thread may call through. Reading needs only the pageset, but
  // the length is the file system's: setting it and writing back are requests to it, and another
  // description can change it (see refresh). Byte-range locks are asked for through it too.
  std::unique_ptr<base::rpc::Client> transport;

  // Where the file system publishes the length, modification time and allocated size, mapped
  // read-only: how a description learns of another's change without asking. Null when it gave no
  // page, for a file whose length cannot change or from a file system that does not publish.
  base::Pageset statePages;
  base::Vmar stateMapping;
  const filesystem::FileState *state = nullptr;
  bool writable = false;

  // Where this description reports that a range File.allocate held for its write is stored, by
  // storing the range's generation, rather than calling File.stored: the page the file system gives
  // with the first range it holds, mapped for writing. Null until then, and if it could not be
  // mapped, when File.stored is called instead. See StoredReports in <filesystem/state.h>.
  base::Pageset reportPages;
  base::Vmar reportMapping;
  std::atomic<uint64_t> *reported = nullptr;

  // Whether anything was written since the last flush, so closing an unwritten descriptor sends no
  // message.
  bool dirty = false;

  // Whether the pages were lent for writing, to a MAP_SHARED mapping. What is stored through one is
  // not seen here, so every flush from then on asks the file system.
  bool lentWritable = false;

  // flock()'s FileLocks channel, opened by the first flock() and closed with this description, so
  // its whole-file lock belongs to the description and its duplicates, not the process. Its own
  // channel, so it conflicts with the process's fcntl() locks as with any other owner's. Guarded
  // by flockLock, which is held only to open or find it.
  std::mutex flockLock;
  std::shared_ptr<base::rpc::Client> flockOwner;

  // Guards what reads, writes, seeks and length changes use and change: the position, the length,
  // the mapping, `dirty` and `modified`. Held for a copy into or out of the pages, so one waiting
  // on the pager holds up only this description, and across the call that allocates or sets the
  // length. Duplicates share it as they share the position.
  std::mutex lock;

  // The file's offset within the pageset, not always zero: the boot archive is one pageset holding
  // every file, each a window onto it.
  uint64_t window = 0;
  uint64_t size = 0;
  uint64_t device = 0;

  // The position: `ownPosition` until the description is first passed to another process, and
  // from then on a word in `positionPages`, which every process holding the description maps, so
  // that a child given the file as its standard output moves the position this process and its
  // other children use, as processes sharing one open file description do on Linux. Another
  // process moves it without this lock, so it is read and moved atomically: a read or write takes
  // its bytes from the position before copying them (Files::read and Files::write), so one sharing
  // the description from another process at once goes on from after them. The pointer changes
  // only under the lock.
  std::atomic<uint64_t> ownPosition{0};
  std::atomic<uint64_t> *position = &ownPosition;
  base::Pageset positionPages;
  base::Vmar positionMapping;

  // Metadata map() returned with the pages, kept so fstat() on an open descriptor needs no second
  // message (which is why File.map returns it). `mode` is the permission bits; see
  // services/files.md#permissions.
  uint64_t modified = 0;
  uint64_t inode = 0;
  bool readOnly = false;
  uint16_t mode = 0;

  // Bytes of the volume the file takes, which st_blocks reports; kept current from the published
  // state, as the length is.
  uint64_t allocated = 0;

  // Set when the file's owner may not read it, so the file system mapped nothing: the fields above
  // came from File.info, which stat() reports, and opening it fails with EACCES.
  bool unreadable = false;

  // Only for a walk told to stop at a symbolic link. A link is not opened as a file and has no
  // pages; its bytes are the target Directory.readLink returned.
  bool symbolic = false;
  std::string target;

  // Only for a name that opens as a Stream, such as /dev/null: the channel, in place of pages.
  // open() keeps it for a DeviceDescription; stat() closes it with this.
  base::Channel stream;

  // Only for a local socket's name, which has nothing to open: stat() reports it, open() refuses
  // it.
  bool socket = false;

  // Only for a directory: the channel the walk ended with, so opening one uses it rather than
  // walking there again. Null for the root.
  std::shared_ptr<HeldDirectory> heldDirectory;
};

// A descriptor over a fixed run of caller-supplied bytes, read once.
//
// This is what a here-document needs. Upstream zsh writes a temporary file, opens and unlinks it,
// which needs a writable temporary directory; here it is given the bytes directly instead.
struct MemoryDescription {
  std::vector<uint8_t> bytes;

  // Guarded by `lock`. The bytes never change.
  uint64_t position = 0;
  std::mutex lock;
};

// A device: a name in /dev that opened as a Stream rather than a File. Reads and writes are
// messages, as for a standard stream, but it is never a terminal and has no readiness event, so it
// is always ready. See services/files.md#devices.
//
// Destroying it closes the channel, which tells the device's service the caller has gone.
struct DeviceDescription {
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Stream::Client> client;

  // What stat() reports, from the walk, since a Stream cannot describe itself.
  uint64_t device = 0;
  uint64_t modified = 0;
  uint64_t inode = 0;
  uint16_t mode = 0;
};

struct DirectoryEntry {
  std::string name;

  // readdir's d_type, kept as the schema's value rather than flags: the kinds are exclusive, and
  // the translation belongs in one place.
  ::Kind kind = ::Kind::FILE;

  // readdir's d_ino. Zero for backends without inode numbers; readEntries substitutes a value.
  uint64_t inode = 0;
};

struct DirectoryDescription {
  std::vector<DirectoryEntry> entries;
  uint64_t device = 0;
  uint64_t inode = 0;
  bool readOnly = false;
  uint16_t mode = 0;

  // Guarded by `lock`: readdir() and seeking move the position, and setting the time changes
  // `modified`. The entries are listed once, at open.
  size_t position = 0;
  uint64_t modified = 0;
  std::mutex lock;

  // The directory itself, which walks relative to the descriptor start from, so they need not
  // pass through what led here again and still reach it if it has been renamed. Null for the root.
  std::shared_ptr<HeldDirectory> held;
};

// A kernel handle behind a descriptor: the DesktopOS form of what Linux gives as a dma-buf or other
// object descriptor. Duplicates share it, and the last to close releases the handle. The rights
// are recorded as wrapHandle was given them, which readHandle duplicates with and reports.
struct HandleDescription {
  HandleDescription(Handle held, HandleRights rights, uint64_t inode)
      : held(held), rights(rights), inode(inode) {}
  HandleDescription(const HandleDescription &) = delete;
  HandleDescription &operator=(const HandleDescription &) = delete;
  ~HandleDescription() { (void)base::handleClose(held); }

  Handle held;
  HandleRights rights;
  // Reported as st_ino, so every descriptor over this one compares equal and no other does.
  uint64_t inode;

  // For a memory file (memfd_create), whose bytes are the pageset `held`: what reads, writes,
  // seeks and sizes it. Null for any other handle.
  std::unique_ptr<MemoryFile> file;
};

// An open file description: what open() made, which every duplicate of it shares, as POSIX has
// it. The table maps descriptor numbers to these.
//
// Its own fields are set before it is placed and never change, except `slots` and `watchers`, which
// the table lock guards, so a thread holding one needs no lock to read the rest. What it points at
// synchronizes itself: a file, directory or memory description has a lock of its own, a pipe end
// has the locks in its shared pages, devices and sockets are blocking clients any thread may call
// through, a local socket makes only system calls, and a watch set has its lock.
struct OpenFile {
  int stream = -1;

  // The open flags, reported by fcntl(F_GETFL) and recording O_APPEND.
  int flags = 0;

  std::shared_ptr<FileDescription> file;
  std::shared_ptr<DirectoryDescription> directory;
  std::shared_ptr<MemoryDescription> memory;
  std::shared_ptr<DeviceDescription> device;

  // One end of a pipe, shared with other processes holding it. See pipes.h.
  std::shared_ptr<PipeEnd> pipe;

  // One end of a pseudoterminal, the same. See terminals.h.
  std::shared_ptr<TerminalEnd> terminal;

  // An eventfd() counter. See counters.h.
  std::shared_ptr<Counter> counter;

  std::shared_ptr<HandleDescription> handle;

  // A socket: a control side making calls and a data side sending and receiving. See sockets.h.
  std::shared_ptr<SocketControl> socket;

  // An AF_UNIX socket. See localsockets.h.
  std::shared_ptr<LocalSocket> local;

  // An epoll descriptor. See watchset.h.
  std::shared_ptr<WatchSet> watchSet;

  // The watch sets this has been registered with, told when its last descriptor closes so they
  // drop it, as Linux drops a registration once its file is closed. A set it was removed from finds
  // nothing to drop; one already destroyed has expired. Guarded by the table lock.
  std::vector<std::weak_ptr<WatchSet>> watchers;

  // The canonical path this was opened as, which enables openat() and fstatat().
  //
  // A path rather than a handle because the namespace resolves one component per message from a
  // Directory capability, and a descriptor does not keep its channel (see FileDescription).
  // Re-walking from the root costs a message per component, the same as any walk. If this becomes
  // slow, keeping the directory channel open is the fix; it changes what a descriptor stores, not
  // what openat() means.
  std::string path;

  // How many descriptor numbers name this, counted under the table lock. The last one closed writes
  // a file back. A thread still using it after that keeps it alive, but the write back has
  // happened.
  int slots = 0;
};

// Everything the process holds for its descriptors.
//
// Every connection it holds is a blocking RPC client (see base::rpc::Client), so a message is a
// channelCall on whichever thread needs it, and nothing here runs or shares an executor with the
// program. System dependencies are synchronous calls from inside the C library, which is what a
// blocking call is.
//
// Every method may be called from any thread, and takes what it needs:
// - The table lock covers only the numbers: finding what one names, placing, duplicating and
//   closing. Nothing waits, faults on a mapping or sends a message while holding it, so one thread
//   blocked on a stream, a pipe, a page or a slow service holds up no other thread's descriptors.
// - Each open file description synchronizes itself; see OpenFile.
// - The connection lock covers reaching the namespace and the standard streams, the first time each
//   is needed, and what is asked about each once. Those connections are never
//   destroyed, so once reached a client is used without it.
// - The working directory has a lock of its own.
// None of them is taken while holding another.
class Files {
public:
  Files();

  int open(const char *path, int flags, uint16_t mode, int *descriptor);
  int openMemory(const void *bytes, size_t length, int *descriptor);
  int makePipe(int descriptors[2]);
  int makeCounter(unsigned int initial, int flags, int *descriptor);
  int ringEnd(int descriptor, PagesetHandle *pages, EventHandle *event);
  int makeTerminal(int descriptors[2]);
  int openTerminal(int flags, int *descriptor);
  int terminalName(int descriptor, char *buffer, size_t size);
  int wrapHandle(Handle handle, HandleRights rights, int *descriptor);
  int readHandle(int descriptor, Handle *duplicate, HandleRights *rights);
  int makeMemoryFile(bool sealable, int *descriptor);
  int seal(int descriptor, int adding, int *seals);

  int openAt(int directory, const char *path, int flags, uint16_t mode, int *descriptor);
  // A read that a terminal event ended returns EINTR with `signal` set to the signal it is owed as,
  // for the caller to deliver. See readFile.
  int read(int descriptor, void *buffer, size_t count, long *transferred);
  int write(int descriptor, const void *buffer, size_t count, long *transferred);
  int readAt(int descriptor, void *buffer, size_t count, int64_t offset, long *transferred);
  int writeAt(int descriptor, const void *buffer, size_t count, int64_t offset, long *transferred);
  int seek(int descriptor, int64_t offset, int whence, int64_t *position);
  int close(int descriptor);
  int measure(int descriptor, const char *path, bool follow, base::FileInformation *into,
              const WalkStart &start = {});
  int measureAt(int directory, const char *path, bool follow, base::FileInformation *into);
  int pages(int descriptor, PagesetHandle *pages, uint64_t *offset, uint64_t *size);
  int openDirectory(const char *path, int *descriptor);
  int readEntries(int descriptor, void *buffer, size_t capacity, size_t *used);
  int access(int directory, const char *path, int mode);
  int getCwd(char *buffer, size_t size);
  int chdir(const char *path);
  int fchdir(int descriptor);
  int duplicate(int descriptor, int minimum, int *copy);
  int duplicateTo(int descriptor, int copy);
  int duplicateHidden(int descriptor, int *copy);
  int statusFlags(int descriptor, int *flags);
  int terminalMode(int descriptor, base::TerminalSettings *mode);
  int setTerminalMode(int descriptor, const base::TerminalSettings *mode);
  int windowSize(int descriptor, uint16_t *columns, uint16_t *rows);
  int setWindowSize(int descriptor, uint16_t columns, uint16_t rows);
  bool terminalDescribes(int descriptor);
  int resize(int descriptor, const char *path, uint64_t length);
  int allocate(int descriptor, uint64_t offset, uint64_t length);
  int remove(int directory, const char *path, bool isDirectory);
  int makeDirectory(int directory, const char *path, uint16_t mode);
  int rename(int fromDirectory, const char *from, int toDirectory, const char *to);
  int makeLink(const char *target, int directory, const char *path);
  int sync(int descriptor);
  int syncAll();

  // fdraft(), fexchange(), fclone() and copy_file_range(); see services/files.md#safe-saves,
  // #clones and #copying-within-a-file-system.
  int draft(int descriptor, int *copy);
  int exchange(int descriptor, int other);
  int clone(int descriptor, int from);
  int copyRange(int from, const uint64_t *fromOffset, int into, const uint64_t *intoOffset,
                uint64_t length, uint64_t *copied);
  int descriptorLimits(uint64_t *soft, uint64_t *hard);
  int setDescriptorLimits(uint64_t soft, uint64_t hard);
  int setTimes(int directory, const char *path, bool follow, bool updateModified,
               uint64_t modified);
  int setMode(int directory, const char *path, bool follow, uint16_t mode);
  int readLink(int directory, const char *path, void *buffer, size_t capacity, size_t *used);
  int readinessEvent(int descriptor, EventHandle *event);
  int readinessSource(int descriptor, Handle *source);
  int streamIndex(int descriptor, int *stream);
  int setTerminalSession(int descriptor, ProcessHandle process);
  int space(int descriptor, const char *path, base::FileSpace *into);

  int makeSocket(int family, int type, int protocol, int *descriptor);
  // Places an accepted socket, nonblocking if `flags` has SOCK_NONBLOCK.
  int placeSocket(std::shared_ptr<SocketControl> socket, int flags, int *descriptor);

  // The socket behind a descriptor: EBADF if closed, ENOTSOCK if not a socket.
  int socketFor(int descriptor, std::shared_ptr<SocketControl> &socket);

  // socketpair(): two local sockets connected to each other.
  int makeSocketPair(int family, int type, int protocol, int descriptors[2]);

  // The local socket behind a descriptor: EBADF if closed, ENOTSOCK if not one.
  int localFor(int descriptor, std::shared_ptr<LocalSocket> &socket);
  // The pipe end behind a descriptor; EINVAL for any other kind.
  int pipeFor(int descriptor, std::shared_ptr<PipeEnd> &pipe);

  // The pseudoterminal end behind a descriptor, or null.
  std::shared_ptr<TerminalEnd> terminalFor(int descriptor) {
    auto entry = find(descriptor);
    return entry ? entry->terminal : nullptr;
  }

  // Places a local socket, nonblocking if `flags` has SOCK_NONBLOCK.
  int placeLocal(std::shared_ptr<LocalSocket> socket, int flags, int *descriptor);

  // bind(), connect() and listen() on a local socket, which name a path. See
  // services/local-sockets.md#names.
  int bindLocal(LocalSocket &socket, const sockaddr *address, socklen_t length);
  int connectLocal(LocalSocket &socket, const sockaddr *address, socklen_t length);
  int listenLocal(LocalSocket &socket, int backlog);

  // A descriptor as it travels over a local socket, and one that arrived placed. See
  // localsockets.h.
  int passDescriptor(int descriptor, PassedDescriptor &into);
  int placePassed(PassedDescriptor &&passed, int *descriptor);

  // A new channel to the standard stream this process was given. See localsockets.h.
  int cloneStream(int stream, base::Channel &into);

  // The pageset a file description's position is kept in once it is shared, as a new handle for
  // another process: made, with the position moved into it, the first time the description is
  // passed. Returns an errno.
  int sharePosition(FileDescription &file, Handle *into);

  // A passed descriptor's open file description, not yet placed.
  int openPassed(PassedDescriptor &&passed, std::shared_ptr<OpenFile> &opened);

  // Places the descriptors posix_spawn gave this process, each at its own number: those above
  // standard error, and those given as standard streams. See writeSpawned in localsockets.h.
  void adoptSpawned();
  int setStatusFlags(int descriptor, int flags);
  int lock(int descriptor, struct flock *request, bool wait);
  int testLock(int descriptor, struct flock *request);
  int lockDescription(int descriptor, int operation);

  int makeWatchSet(int *descriptor);
  int watchSetControl(int set, int operation, int descriptor, const epoll_event *event);
  int watchSetWait(int set, epoll_event *events, int capacity, uint64_t deadline, int *count);

  // A second channel to the root open() walks from. See desktop::vfs::openRoot.
  SystemCallError openRoot(base::Channel &root, uint64_t &device);

private:
  // Connects to the namespace on first need rather than at startup: opening it starts the whole
  // storage stack, which a program that never opens a file should not pay for.
  bool reach();

  // Where one of the standard descriptors goes: the stream this process was given, or null if none,
  // for writes to fall back to the debug port.
  rpc::Stream::Client *streamFor(int descriptor);

  // The channel this process was created with for a standard descriptor; invalid if none was given.
  static ChannelHandle givenChannelFor(int descriptor);

  // Writes to a stream, a standard one or a device. Returns an errno.
  int writeStream(rpc::Stream::Client &client, const void *buffer, size_t count, long *transferred);

  // The transport behind what streamFor() resolved. Used to tell whether a failed call means the
  // far end has gone.
  base::rpc::Client *transportFor(int stream);

  // Whether a standard descriptor given as a stream counts as a terminal: only one given nothing,
  // which writes to the debug port, a serial console. A Stream is never a terminal; a
  // terminal is a pseudoterminal's slave end.
  bool isTerminal(int stream);

  // Which standard stream is this process's terminal when it was given no pseudoterminal, or -1.
  int terminalStream();

  // Opens the slave end a name from terminalName() names, if this process made it and it is still
  // there. Returns an errno.
  int openSlave(uint64_t identity, int flags, const std::string &path, int *descriptor);

  // Gives a slave end this process made a name, held until it is first opened if `unopened`, and
  // forgets names whose slave ends have gone.
  void name(std::shared_ptr<TerminalEnd> slave, bool unopened);

  // What a descriptor names, or null. Found under the table lock and used after it, so a descriptor
  // closed meanwhile only loses its number: what it named lives as long as this reference.
  std::shared_ptr<OpenFile> find(int descriptor) {
    std::lock_guard held(tableLock_);
    auto *entry = slot(descriptor);
    return entry ? *entry : nullptr;
  }

  // Where a number's entry is kept, in descriptors_ or hidden_, or null for one past either. Called
  // with the table lock held.
  std::shared_ptr<OpenFile> *slot(int descriptor) {
    if (descriptor < 0) {
      return nullptr;
    }
    if (descriptor >= kHiddenDescriptors) {
      auto index = static_cast<size_t>(descriptor - kHiddenDescriptors);
      return (index < hidden_.size()) ? &hidden_[index] : nullptr;
    }
    auto index = static_cast<size_t>(descriptor);
    return (index < descriptors_.size()) ? &descriptors_[index] : nullptr;
  }

  // Every open entry, hidden ones included. Called with the table lock held.
  template <typename Visit> void forEachEntry(Visit &&visit) {
    for (const auto &entry : descriptors_) {
      if (entry) {
        visit(entry);
      }
    }
    for (const auto &entry : hidden_) {
      if (entry) {
        visit(entry);
      }
    }
  }

  int place(std::shared_ptr<OpenFile> opened, int minimum, int *descriptor);

  // A description whose last descriptor was closed: writes a file back. Returns an errno.
  int release(const std::shared_ptr<OpenFile> &closed);

  // Tells the watch sets `closed` was registered with that its last descriptor has closed. The
  // table lock must be held, which orders this against watchSetControl adding it to another.
  static void forgetWatched(OpenFile &closed);

  // Walks to a path and maps what it names, from `start` if it has a directory, and otherwise as
  // far along the path as the namespace table reaches. Returns an errno.
  int locate(const char *path, FileDescription &into, bool &directory, bool followLast = true,
             const WalkStart &start = {});

  // One walk from where `start` says. ESTALE if what it held has gone.
  int walkFrom(const WalkStart &start, FileDescription &into, bool &directory, bool followLast);

  // The namespace's own names: how far along `normalized` a walk can skip, and the names once its
  // links are replaced. A walk that is not told where to start asks here.
  WalkStart startInNamespace(const std::string &normalized, bool followLast);

  // Where a path relative to a directory descriptor can be walked from: the directory the
  // descriptor holds. No directory if the path's own ".." takes it elsewhere.
  WalkStart startAt(int directory, const char *path);

  // Makes a descriptor for a directory a walk found, listing it. `path` is normalized.
  int placeDirectory(FileDescription &found, const std::string &path, int *descriptor);

  int normalize(const char *path, std::string &normalized) const;

  // Creates a name in its parent directory, as O_CREAT and mkdir() do, with permission bits
  // `mode`. Takes an already resolved path, unlike makeDirectory. With `followLast`, a link at the
  // path is followed and what it names is created, as O_CREAT does for a link to a missing file.
  // A file's channel goes to `made`, and the device it is on to `device`, when given.
  int create(const std::string &resolved, bool directory, uint16_t mode, bool followLast = false,
             base::Channel *made = nullptr, uint64_t *device = nullptr);

  // Sets a file's length, remapping if it grew past its pages. A mapping keeps its window, so
  // reaching the new part means mapping again. Takes the file's lock.
  int setLength(FileDescription &file, uint64_t length);

  // Records a file's new length, remapping it if it grew past its mapping. The file's lock must be
  // held.
  int remap(FileDescription &file, uint64_t size);

  // The FileLocks channel this process holds on one file. There is one per file, shared by every
  // description on it, so the process owns its locks, as POSIX has it.
  struct LockOwner {
    uint64_t device = 0;
    uint64_t inode = 0;
    std::unique_ptr<base::rpc::Client> transport;
  };

  // The range a struct flock names, as FileLocks.set takes it: a start and a length, zero for
  // everything from the start on. Takes the file's lock for SEEK_CUR and SEEK_END. An errno value.
  int lockRange(FileDescription &file, const struct flock &request, uint64_t &start,
                uint64_t &length);

  // The process's FileLocks channel on a file, opened with File.openLocks the first time one is
  // needed if `open`. Leaves `owner` empty when there is none and `open` is false. An errno value.
  int lockOwner(FileDescription &file, bool open, std::shared_ptr<LockOwner> &owner);

  // Called when a description on a file closes: if no other descriptor in the table is on the
  // same file, closes the process's FileLocks channel there, which releases its locks.
  void forgetLocks(const FileDescription &closed);

  // Takes up the length and modification time the file system has for a file now, which another
  // description, in this process or another, may have changed. The file's lock must be held. Reads
  // the page the file system publishes them in, unless writes hold ranges of the file and `wanted`,
  // how far the caller needs the length to reach, is past the length there; asks it otherwise, and
  // where it gave no page. Does nothing for a read-only file, whose length cannot change, and keeps
  // what it had if the file system does not answer.
  void refresh(FileDescription &file, uint64_t wanted = UINT64_MAX);

  // Copies `count` bytes into a file at `offset`, with pagesetWrite once the volume has allocated
  // them. With `append`, the file system chooses the offset, its end, and returns it in `offset`.
  // The file's lock must be held. Returns an errno.
  int store(FileDescription &file, const void *buffer, size_t count, uint64_t &offset,
            bool append = false);

  // Writes back what was written through a file's pages. Takes the file's lock. `durable`, as fsync
  // asks, also has the volume make the file durable, and asks even of a description that wrote
  // nothing since its last flush, or cannot write: what another description wrote is the file's
  // too. Closing asks only for writing back, and only of a description that wrote, so closing an
  // unwritten descriptor sends no message and closing a written one commits nothing.
  int flush(FileDescription &file, bool durable = false);

  // normalize(), relative to a directory descriptor instead of the working directory. Absolute
  // paths and AT_FDCWD mean the working directory, as the *at() functions specify.
  int resolveAt(int directory, const char *path, std::string &normalized);
  int streamOf(int descriptor);

  // The numbers and what they name. Guards descriptors_ and every OpenFile's `slots`.
  std::mutex tableLock_;

  // Guards reaching each connection below and the standard streams' answers, from reached_ to
  // streams_. Recursive, since streamReadiness() resolves a standard stream while holding it.
  std::recursive_mutex connectLock_;

  // Guards cwd_ and resolvedCwd_.
  mutable std::mutex cwdLock_;

  // Guards lockOwners_. Held across File.openLocks, so two threads cannot open two owners for one
  // file, and never with another of these locks.
  std::mutex lockOwnersLock_;
  std::vector<std::shared_ptr<LockOwner>> lockOwners_;

  bool reached_ = false;

  // Opened on the first socket(), and locked by itself.
  NetworkConnection network_;

  std::unique_ptr<base::rpc::Client> namespaceTransport_;
  std::unique_ptr<base::rpc::Client> rootTransport_;
  std::unique_ptr<rpc::Directory::Client> root_;
  uint64_t rootDevice_ = 0;

  // What this process has learned about the namespace's own names, its mount points and the links
  // it makes, keyed by their paths without a leading slash. Each is asked for once, so a path
  // under one costs what a path on the volume costs. A name the namespace does not have is not
  // recorded. See services/files.md#the-namespace-table.
  struct NamespaceEntry {
    // A link's target. Empty for a directory.
    std::string target;
    std::shared_ptr<HeldDirectory> directory;
    bool mount = false;
  };
  using NamespaceTable = std::map<std::string, NamespaceEntry, std::less<>>;
  NamespaceTable::iterator learnName(const std::string &key, const std::string &name,
                                     HeldDirectory *parent);

  // Held across the one call that learns a name, so two threads do not both ask for it.
  std::mutex namespaceLock_;
  NamespaceTable namespace_;

  // Null for a closed number.
  std::vector<std::shared_ptr<OpenFile>> descriptors_;

  // The same for hidden descriptors, numbered from kHiddenDescriptors.
  std::vector<std::shared_ptr<OpenFile>> hidden_;

  // RLIMIT_NOFILE. New numbers are below the soft limit, which never exceeds the hard one. Guarded
  // by the table lock.
  int softLimit_ = kDescriptorLimit;
  int hardLimit_ = kDescriptorLimit;

  // The working directory by the name it was changed to, which relative paths are walked from, and
  // that name with its links resolved, as getcwd() reports it, or empty until it is asked for.
  std::string cwd_ = "/";
  std::string resolvedCwd_;

  // The standard descriptors, resolved on first use.
  //
  // `client` is what writes use, owned by the two members below; null for a descriptor given no
  // stream.
  struct Stream {
    bool reached = false;
    rpc::Stream::Client *client = nullptr;
    std::unique_ptr<base::rpc::Client> transport;
    std::unique_ptr<rpc::Stream::Client> owned;

    // The event the service reports readiness on, asked for once. Invalid after asking means the
    // stream is always ready: the service gave none, or it had already gone.
    bool readinessAsked = false;
    base::Event readiness;

    // O_NONBLOCK, which the descriptor's duplicates share. A read then fails with EAGAIN rather
    // than waiting when the readiness event says nothing is buffered. It is this process's: the
    // stream's other holders, such as the shell that started it, never see it.
    std::atomic<bool> nonblocking = false;
  };

  // The readiness event of standard stream `stream`, asked for on first use; invalid if it is
  // always ready.
  int streamReadiness(int stream, base::EventRef &source);

  Stream streams_[kStandardStreams];

  // The standard streams this process was given as something other than a Stream channel: a ring,
  // or a descriptor posix_spawn passed. Set as the table is built and never changed. Such a stream
  // was given, so it is not the debug port that one given nothing writes to (isTerminal).
  bool givenOtherwise_[kStandardStreams] = {};

  // The slave end of the pseudoterminal this process was given as a standard stream, if any: its
  // terminal, which /dev/tty opens. There are no sessions, so it is the first standard stream that
  // is one, set as the table is built and never changed.
  //
  // /dev/tty is the terminal, not descriptor zero: `command | more` gives the pager a pipe on
  // descriptor zero, while the keyboard it reads keypresses from via /dev/tty is the one it prints
  // to.
  std::shared_ptr<TerminalEnd> controlling_;

  // The slave ends of pseudoterminals this process made with openTerminal(), by name, until each is
  // opened, and then weakly, so the name opens it again while some descriptor still has it.
  struct NamedSlave {
    uint64_t identity = 0;
    std::shared_ptr<TerminalEnd> unopened;
    std::weak_ptr<TerminalEnd> opened;
  };
  std::mutex namedLock_;
  std::vector<NamedSlave> named_;
};

// Initial working directory comes from PWD, defaulting to root. Do not resolve it
// until file access is needed, so constructing the descriptor table stays independent
// of storage startup. An invalid PWD causes relative-path lookup to fail.
Files::Files() {
  // The standard descriptors are ordinary entries, so closing one closes it and dup2() can replace
  // one with a file, as shells do to redirect. Their targets are resolved on first use; see
  // streamFor().
  descriptors_.resize(kStandardStreams);
  for (int stream = 0; stream < kStandardStreams; ++stream) {
    auto entry = std::make_shared<OpenFile>();
    entry->slots = 1;

    // A ring given in place of a channel is a pipe or pseudoterminal descriptor like one pipe() or
    // openpty() made: the bytes go through the ring, and the stream index says it is not one of the
    // given streams. Pages that hold neither are closed, and the descriptor is then a stream given
    // no channel.
    //
    // A terminal is normally given as all three, each its own handles to the same end. They become
    // one end here, as the three descriptors of a shell started on a terminal share one open file
    // description elsewhere, so the process maps it once and hears of each interrupt once.
    if (auto given = base::standardRing(stream); given.pages.isValid() && given.event.isValid()) {
      base::Pageset pages(given.pages);
      base::Event event(given.event);
      if (sharedStreamKind(pages.handle()) == base::SharedStreamKind::kTerminal) {
        ObjectInfo about{};
        auto identity =
            (base::objectInfo(pages.handle(), &about) == SystemCallError::kSuccess) ? about.id : 0;
        for (int earlier = 0; earlier < stream; ++earlier) {
          const auto &other = descriptors_[static_cast<size_t>(earlier)]->terminal;
          ObjectInfo side{};
          ObjectInfo otherSide{};
          if (other && (other->identity() == identity) &&
              (base::objectInfo(event.handle(), &side) == SystemCallError::kSuccess) &&
              (base::objectInfo(other->event().handle(), &otherSide) ==
               SystemCallError::kSuccess) &&
              (side.id == otherSide.id)) {
            entry->terminal = other;
            break;
          }
        }
        if (!entry->terminal) {
          entry->terminal = TerminalEnd::adopt(std::move(pages), std::move(event));
        }
      } else {
        entry->pipe = PipeEnd::adopt(std::move(pages), std::move(event));
      }
      givenOtherwise_[stream] = entry->terminal || entry->pipe;
    }
    if (entry->terminal) {
      entry->flags = O_RDWR;
      if (!controlling_ && !entry->terminal->master()) {
        controlling_ = entry->terminal;
      }
    } else if (entry->pipe) {
      entry->flags = entry->pipe->writer() ? O_WRONLY : O_RDONLY;
    } else {
      // Read and write for all three: a terminal is one object read and written through the same
      // channel, and duplicates must agree. See services/terminal.md for how zsh uses this.
      entry->stream = stream;
      entry->flags = O_RDWR;
    }
    descriptors_[static_cast<size_t>(stream)] = std::move(entry);
  }

  // Any posix_spawn placed above them, before anything can open another descriptor in their way.
  adoptSpawned();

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
  // Created on first use, so a program linking this library but never opening a file connects to
  // nothing.
  //
  // Never destroyed: mlibc's exit flushes stdio after static destructors have run, and that flush
  // writes through this. Exiting closes every handle it holds.
  [[clang::no_destroy]] static Files instance;
  return instance;
}

// A channel to the namespace's root and its device.
SystemCallError rootOf(rpc::Vfs::Client &namespaces, base::Channel &found, uint64_t &device) {
  auto rooted = namespaces.rootRequest().send().wait();
  if (!rooted.ok()) {
    return rooted.status();
  }

  found = rooted.handles.root.take();
  device = rooted.results().getDevice();
  return found.valid() ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
}

bool Files::reach() {
  std::lock_guard held(connectLock_);
  if (reached_) {
    return root_ != nullptr;
  }

  reached_ = true;

  if (!base::bootstrapChannel().isValid()) {
    return false;
  }

  // The namespace, the only service this library reaches for files.
  auto opened = base::openService("vfs");
  if (!opened.ok()) {
    return false;
  }

  namespaceTransport_ =
      std::make_unique<base::rpc::Client>(opened.handles.service.take(), rpc::Vfs::kInterfaceId);
  rpc::Vfs::Client namespaces(*namespaceTransport_);

  base::Channel rooted;
  if (rootOf(namespaces, rooted, rootDevice_) != SystemCallError::kSuccess) {
    return false;
  }

  rootTransport_ =
      std::make_unique<base::rpc::Client>(std::move(rooted), rpc::Directory::kInterfaceId);
  root_ = std::make_unique<rpc::Directory::Client>(*rootTransport_);
  return true;
}

SystemCallError Files::openRoot(base::Channel &root, uint64_t &device) {
  if (!reach()) {
    return SystemCallError::kNotFound;
  }

  rpc::Vfs::Client namespaces(*namespaceTransport_);
  return rootOf(namespaces, root, device);
}

// Whether a failed call means the far end is gone rather than one call failing.
//
// kPeerClosed is what writing to a closed channel returns, kCanceled is how pending calls fail when
// the reader ends, and a finished transport has seen the close. The first two cover the first call
// after a hangup, before the reader has run, when finished() alone would be wrong.
bool streamGone(SystemCallError status, const base::rpc::Client &transport) {
  return (status == SystemCallError::kPeerClosed) || (status == SystemCallError::kCanceled) ||
         transport.finished();
}

// One write, a message rather than a memcpy: a stream is not a file and has no pages. See
// services/files.md. Returns an errno.
int writeToStream(rpc::Stream::Client &stream, const void *buffer, size_t count, long &written) {
  auto request = stream.writeRequest();
  request.setData(capnp::Data::Reader(static_cast<const kj::byte *>(buffer), count));

  auto sent = request.send().wait();
  if (!sent.ok()) {
    return EIO;
  }

  written = static_cast<long>(sent.results().getWritten());
  return 0;
}

// One stream read. Unlike a file read this sends a message, since a stream has no pages; the
// service holds the request until input is available, which may be never, so nothing is locked
// while it waits. Returns an errno.
int readFromStream(rpc::Stream::Client &stream, const base::rpc::Client &transport, void *buffer,
                   size_t count, long &read) {
  auto request = stream.readRequest();
  request.setCount(static_cast<uint32_t>(count > kStreamChunk ? kStreamChunk : count));

  auto received = request.send().wait();
  if (!received.ok()) {
    // A terminal that has gone means the end of its input, reported as zero bytes. EIO would make a
    // reader retry; end of input makes it stop, which is what closing the window meant.
    if (streamGone(received.status(), transport)) {
      read = 0;
      return 0;
    }
    return EIO;
  }

  auto data = received.results().getData();
  if (data.size() > count) {
    return EIO;
  }

  memcpy(buffer, data.begin(), data.size());
  read = static_cast<long>(data.size());
  return 0;
}

int readinessEventOfStream(rpc::Stream::Client &stream, const base::rpc::Client &transport,
                           base::Event &event) {
  auto answered = stream.readinessEventRequest().send().wait();
  if (!answered.ok()) {
    // A stream that has gone is ready both ways, since the read reporting its end and the failing
    // write both complete immediately, so it is answered as one with no event. Returning an error
    // would fail poll(), and a caller polling around a delay would lose the delay.
    return streamGone(answered.status(), transport) ? 0 : EIO;
  }

  event = answered.handles.event.take();
  return 0;
}

// Describes a directory a walk ended at, and the root, which locate() handles without walking since
// it has no components. stat("/") must still report its attributes, or it gives inode zero and
// every comparison against it matches.
//
// A directory's own attributes are in its parent's entry, and a walk opens each component by name
// rather than listing it, so they take a message of their own. A backend that records nothing
// returns zero, and one that does not answer leaves zero; neither fails the walk. See
// Directory.info in services/filesystem.capnp. The answer is whether the directory could be asked.
SystemCallError describeDirectory(rpc::Directory::Client &directory, uint64_t device,
                                  FileDescription &into) {
  into.device = device;
  auto described = directory.infoRequest().send().wait();
  if (described.ok()) {
    into.modified = described.results().getModified();
    into.readOnly = described.results().getReadOnly();
    into.inode = described.results().getInode();
    into.mode = described.results().getMode();
  }
  return described.status();
}

// Maps the file a File channel is open on into `into`, whose `writable` says how. Returns an errno.
int mapFile(base::Channel channel, FileDescription &into) {
  auto transport = std::make_unique<base::rpc::Client>(std::move(channel), rpc::File::kInterfaceId);
  rpc::File::Client file(*transport);
  auto placed = file.mapRequest().send().wait();

  // A file its owner may not read is still described, which stat() needs and File.info gives.
  if (placed.status() == SystemCallError::kAccessDenied) {
    auto described = file.infoRequest().send().wait();
    into.transport = std::move(transport);
    if (!described.ok()) {
      return EACCES;
    }
    into.size = described.results().getSize();
    into.allocated = described.results().getAllocated();
    into.modified = described.results().getModified();
    into.readOnly = described.results().getReadOnly();
    into.inode = described.results().getInode();
    into.mode = described.results().getMode();
    into.unreadable = true;
    return EACCES;
  }

  into.transport = std::move(transport);

  if (!placed.ok()) {
    return EIO;
  }

  // Without the page, the length is asked for instead; see refresh.
  auto published = placed.handles.state.release();
  if (published.isValid()) {
    try {
      into.statePages = base::Pageset(published);
      into.stateMapping = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
      into.state = reinterpret_cast<const filesystem::FileState *>(
          into.stateMapping.map(into.statePages, kPageSize, MemoryPermissions::kRead,
                                MemoryCache::kWriteBack, 0, into.stateMapping.start()));
    } catch (...) {
      into.state = nullptr;
    }
  }

  into.window = placed.results().getOffset();
  into.size = placed.results().getSize();
  into.allocated = placed.results().getAllocated();
  into.modified = placed.results().getModified();
  into.readOnly = placed.results().getReadOnly();
  into.inode = placed.results().getInode();
  into.mode = placed.results().getMode();

  auto extent = (into.window + into.size + kPageSize - 1) & ~uint64_t{kPageSize - 1};
  if (!extent) {
    extent = kPageSize;
  }

  try {
    // Mapped from the start of the pageset, not from the file's first page, so an offset in the
    // pageset is an offset in this mapping too, which reads rely on.
    into.pages = base::Pageset(placed.handles.pages.release());
    into.reservation = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(extent));

    // A writable mapping for a writable descriptor. The kernel refuses one over a handle without
    // write rights, which read-only mounts give out, so opening a file on the system volume for
    // writing fails here; and one over a program or library something is running, which is busy
    // until it ends (see library/loader.md#code-files).
    auto protection = into.writable ? MemoryPermissions::kReadWrite : MemoryPermissions::kRead;

    into.at = reinterpret_cast<const uint8_t *>(
                  into.reservation.map(into.pages, static_cast<size_t>(extent), protection,
                                       MemoryCache::kWriteBack, 0, into.reservation.start())) +
              into.window;
  } catch (const BusyException &) {
    return ETXTBSY;
  } catch (...) {
    return into.writable ? EACCES : ENOMEM;
  }

  return 0;
}

// A path's components, without empty ones.
std::vector<std::string> pathNames(std::string_view path) {
  std::vector<std::string> names;
  size_t at = 0;
  while (at < path.size()) {
    auto end = std::min(path.find('/', at), path.size());
    if (end != at) {
      names.emplace_back(path.substr(at, end - at));
    }
    at = end + 1;
  }
  return names;
}

// Walks to a path, and maps what it names if it is a file. Returns an errno. ESTALE, which locate
// answers for, says the channel the walk went through has gone.
int walk(rpc::Directory::Client &root, const std::string &path, uint64_t device,
         FileDescription &into, bool &directory, bool followLast,
         const vfs::Resume *resume = nullptr) {
  auto opened = vfs::openPath(root, path, device, followLast, resume);
  if (!opened.ok()) {
    return (opened.status == SystemCallError::kInvalid)        ? EINVAL
           : (opened.status == SystemCallError::kTooManyLinks) ? ELOOP
           : (opened.status == SystemCallError::kAccessDenied) ? EACCES
           : (opened.status == SystemCallError::kUnexpected)   ? EIO
           : (opened.status == SystemCallError::kPeerClosed) ||
                   (opened.status == SystemCallError::kCanceled)
               ? ESTALE
               : ENOENT;
  }
  into.device = opened.device;

  if (opened.stream.valid()) {
    into.stream = std::move(opened.stream);
    into.modified = opened.modified;
    into.inode = opened.inode;
    into.mode = opened.mode;
    return 0;
  }

  if (opened.socket) {
    into.socket = true;
    into.modified = opened.modified;
    into.inode = opened.inode;
    into.mode = opened.mode;
    return 0;
  }

  if (opened.symbolic) {
    into.symbolic = true;
    into.target = std::move(opened.target);
    into.size = into.target.size();
    into.modified = opened.modified;
    into.readOnly = opened.readOnly;
    into.inode = opened.inode;
    into.mode = opened.mode;
    return 0;
  }

  if (opened.directory.valid()) {
    directory = true;
    into.heldDirectory = std::make_shared<HeldDirectory>(std::move(opened.directory), opened.device,
                                                         std::move(opened.path));
    (void)describeDirectory(into.heldDirectory->client, opened.device, into);
    return 0;
  }

  // A file its owner may not read is found and described, which is what everything but opening it
  // needs; opening it sees `unreadable`.
  auto error = mapFile(std::move(opened.file), into);
  return ((error == EACCES) && into.unreadable) ? 0 : error;
}

// The directory a name is in, as a client: the one openParent returned, or the root for a
// one-component path, which openParent returns no directory for.
struct ParentClient {
  ParentClient(rpc::Directory::Client &root, base::Channel directory) : held(&root) {
    if (directory.valid()) {
      transport =
          std::make_unique<base::rpc::Client>(std::move(directory), rpc::Directory::kInterfaceId);
      owned = std::make_unique<rpc::Directory::Client>(*transport);
      held = owned.get();
    }
  }

  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Directory::Client> owned;
  rpc::Directory::Client *held;
};

// Why a directory refused a change to its names, which a refusal does not say itself: EROFS if the
// mount or the channel does not allow it, or EACCES if the directory's mode does not let its owner
// write it, or if nothing here forbids the change and so a server the files are on does.
int refusalIn(rpc::Directory::Client &directory) {
  auto described = directory.infoRequest().send().wait();
  if (!described.ok()) {
    return EROFS;
  }
  auto writable = described.results().getMode() & filesystem::kOwnerWrite;
  return (!writable || !described.results().getReadOnly()) ? EACCES : EROFS;
}

// Which of the two a refusal to change a file, to change a name's time or mode, or to make a link
// is: EROFS wherever nothing may be written here, whatever kept it from being, or EACCES from a
// server.
template <typename Client> int refusalOf(Client &served) {
  auto described = served.infoRequest().send().wait();
  return (described.ok() && !described.results().getReadOnly()) ? EACCES : EROFS;
}

// What a file system answers a change it could not make with, for those that mean the same whatever
// the change was. Zero for the rest.
int changeError(SystemCallError status) {
  switch (status) {
  case SystemCallError::kNotFound:
    return ENOENT;
  case SystemCallError::kExists:
    return EEXIST;
  case SystemCallError::kNotReady:
    return ENOTEMPTY;
  case SystemCallError::kNoMemory:
    return ENOSPC;
  case SystemCallError::kBusy:
    return EBUSY;
  case SystemCallError::kIllegalSequence:
    return EILSEQ;

  // A name the file system cannot hold.
  case SystemCallError::kBadFormat:
    return EINVAL;
  default:
    return 0;
  }
}

// Creating and removing a name, which are calls on the containing directory rather than on a path.
// openParent finds that directory. Returns an errno. Files::rename makes its own call, since it
// involves two directories.
//
// A file is created with permission bits `mode`, already masked with the umask, and its channel is
// returned in `made`, with the device it is on, if the caller asks: one opened again by name may
// not write a file whose mode says its owner may not, which a file just made may be written
// whatever its mode says.
enum class NameChange { kCreate, kRemove };

int changeName(rpc::Directory::Client &root, uint64_t rootDevice, const std::string &path,
               NameChange operation, bool directory, bool followLast = false, uint16_t mode = 0,
               base::Channel *made = nullptr, uint64_t *madeDevice = nullptr) {
  auto parent = vfs::openParent(root, path, rootDevice, followLast);
  if (!parent.ok()) {
    return (parent.status == SystemCallError::kInvalid)        ? EINVAL
           : (parent.status == SystemCallError::kTooManyLinks) ? ELOOP
           : (parent.status == SystemCallError::kAccessDenied) ? EACCES
                                                               : ENOENT;
  }

  ParentClient in(root, std::move(parent.directory));
  auto answer = SystemCallError::kSuccess;

  if (operation == NameChange::kCreate) {
    auto request = in.held->createRequest();
    request.setName(parent.name.c_str());
    request.setDirectory(directory);
    request.setMode(mode);

    auto created = request.send().wait();
    answer = created.status();
    if (created.ok() && made) {
      *made = created.handles.file.take();
      if (madeDevice) {
        *madeDevice = parent.device;
      }
    }
  } else {
    auto request = in.held->removeRequest();
    request.setName(parent.name.c_str());
    answer = request.send().wait().status();
  }

  switch (answer) {
  case SystemCallError::kSuccess:
    return 0;
  case SystemCallError::kAccessDenied:
    return refusalIn(*in.held);
  case SystemCallError::kInvalid:
    return EINVAL;
  case SystemCallError::kNoCall:
    return ENOSYS;
  default: {
    auto error = changeError(answer);
    return error ? error : EIO;
  }
  }
}

int changeModified(rpc::Directory::Client &root, uint64_t rootDevice, const std::string &path,
                   bool follow, uint64_t modified) {
  auto parent = vfs::openParent(root, path, rootDevice, follow);
  if (!parent.ok()) {
    return (parent.status == SystemCallError::kInvalid)        ? EINVAL
           : (parent.status == SystemCallError::kTooManyLinks) ? ELOOP
           : (parent.status == SystemCallError::kAccessDenied) ? EACCES
                                                               : ENOENT;
  }

  ParentClient in(root, std::move(parent.directory));
  auto request = in.held->setModifiedRequest();
  request.setName(parent.name.c_str());
  request.setModified(modified);
  auto answer = request.send().wait().status();

  if (answer == SystemCallError::kSuccess) {
    return 0;
  }
  auto error = changeError(answer);
  return error                                        ? error
         : (answer == SystemCallError::kAccessDenied) ? refusalOf(*in.held)
         : (answer == SystemCallError::kNoCall)       ? ENOSYS
                                                      : EIO;
}

// Sets a name's permission bits through its parent, as changeModified sets its time. A symbolic
// link's mode is fixed, which lchmod() reports as EOPNOTSUPP, and a file system whose modes are
// fixed refuses as POSIX refuses a user who does not own the file, with EPERM.
int changeMode(rpc::Directory::Client &root, uint64_t rootDevice, const std::string &path,
               bool follow, uint16_t mode) {
  auto parent = vfs::openParent(root, path, rootDevice, follow);
  if (!parent.ok()) {
    return (parent.status == SystemCallError::kInvalid)        ? EINVAL
           : (parent.status == SystemCallError::kTooManyLinks) ? ELOOP
           : (parent.status == SystemCallError::kAccessDenied) ? EACCES
                                                               : ENOENT;
  }

  ParentClient in(root, std::move(parent.directory));
  auto request = in.held->setModeRequest();
  request.setName(parent.name.c_str());
  request.setMode(mode);
  auto answer = request.send().wait().status();

  if (answer == SystemCallError::kSuccess) {
    return 0;
  }
  auto error = changeError(answer);
  return error                                        ? error
         : (answer == SystemCallError::kAccessDenied) ? refusalOf(*in.held)
         : (answer == SystemCallError::kInvalid)      ? EOPNOTSUPP
         : (answer == SystemCallError::kNoCall)       ? EPERM
                                                      : EIO;
}

// Sets a file's length or writes back what was written, making it durable too if `durable`. Both
// are requests to the file, not its pages, which is why writable descriptors keep their client.
// Returns an errno.
int changeFile(base::rpc::Client *transport, bool flushing, bool durable, uint64_t length,
               uint64_t &size) {
  if (!transport) {
    return EBADF;
  }

  rpc::File::Client file(*transport);
  if (flushing) {
    auto request = file.flushRequest();
    request.setDurable(durable);
    return request.send().wait().ok() ? 0 : EIO;
  }

  auto request = file.setSizeRequest();
  request.setSize(length);

  auto sized = request.send().wait();
  switch (sized.status()) {
  case SystemCallError::kSuccess:
    break;
  case SystemCallError::kAccessDenied:
    return refusalOf(file);
  case SystemCallError::kBusy:
    return ETXTBSY;
  case SystemCallError::kInvalid:
    return EFBIG;
  case SystemCallError::kNotFound:
  case SystemCallError::kUnexpected:
    return EIO;
  default:
    return ENOSPC;
  }

  size = sized.results().getSize();
  return 0;
}

// A range of a file the file system prepared: where it starts, the file's length, and for a store,
// what File.allocate in services/filesystem.capnp says of each of the rest.
struct Prepared {
  uint64_t offset = 0;
  uint64_t size = 0;
  bool held = false;
  uint64_t generation = 0;
  base::Pageset reports;
  uint64_t rest = 0;
  uint64_t past = 0;
};

// Prepares `length` bytes of a file from `into.offset`: grows the file to reach them and has the
// volume allocate them, so a full volume fails here rather than when the pages are written. `store`
// says the caller stores into them next; `held` then says the file system keeps the growth from
// every description until the caller reports it stored, by storing `generation` in the page
// `reports` gives the first time, or with storedFile; and all but the last `rest` bytes may be
// stored now, which prepareMore then asks for. Returns an errno.
int allocateFile(base::rpc::Client *transport, uint64_t length, bool append, bool store,
                 Prepared &into) {
  if (!transport) {
    return EBADF;
  }

  rpc::File::Client file(*transport);
  auto request = file.allocateRequest();
  request.setOffset(into.offset);
  request.setLength(length);
  request.setAppend(append);
  request.setStore(store);

  auto allocated = request.send().wait();
  if (!allocated.ok()) {
    switch (allocated.status()) {
    case SystemCallError::kAccessDenied:
      return refusalOf(file);
    case SystemCallError::kInvalid:
      return EFBIG;
    case SystemCallError::kUnexpected:
      return EIO;
    default:
      return ENOSPC;
    }
  }

  auto results = allocated.results();
  into.offset = results.getOffset();
  into.size = results.getSize();
  into.held = results.getHeld();
  into.generation = results.getGeneration();
  into.reports = allocated.handles.reports.take();
  into.rest = results.getRest();
  into.past = results.getPast();
  return 0;
}

// Asks for the last `rest` bytes of a range ending at `end`, those before them stored. kOutOfBounds
// if the file was shortened to before the end meanwhile.
SystemCallError prepareMore(base::rpc::Client *transport, uint64_t end, Prepared &range) {
  rpc::File::Client file(*transport);
  auto request = file.allocateRequest();
  request.setOffset(end - range.rest);
  request.setLength(range.rest);
  request.setStore(true);
  request.setMore(true);
  request.setPast(range.past);

  auto allocated = request.send().wait();
  if (allocated.ok()) {
    // Never as much again, which a file system that prepared nothing would have this ask forever.
    auto rest = allocated.results().getRest();
    if (rest >= range.rest) {
      return SystemCallError::kUnexpected;
    }
    range.rest = rest;
  }
  return allocated.status();
}

// Confirms that a range allocateFile held is stored, so other descriptions are shown it. A failure
// leaves it held until the description's channel closes, which confirms it.
void storedFile(base::rpc::Client *transport, uint64_t offset, uint64_t length) {
  rpc::File::Client file(*transport);
  auto request = file.storedRequest();
  request.setOffset(offset);
  request.setLength(length);
  (void)request.send().wait();
}

// Maps the page the file system gave with the first range it held for `file`, where the
// description reports the ranges it holds stored from then on. Left unmapped if that fails, and
// storedFile reports them instead.
void mapReports(FileDescription &file, base::Pageset pages) {
  try {
    auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
    auto *word = reinterpret_cast<std::atomic<uint64_t> *>(
        mapping.map(pages, kPageSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
                    mapping.start()));
    file.reportPages = std::move(pages);
    file.reportMapping = std::move(mapping);
    file.reported = word;
  } catch (...) {
    file.reported = nullptr;
  }
}

// The end of `count` bytes from `offset`, which a read wants the length to reach.
uint64_t endOf(uint64_t offset, size_t count) {
  return (count > UINT64_MAX - offset) ? UINT64_MAX : offset + count;
}

// The parent of a normalized path (what ".." names), or the root itself. Textual, since normalize()
// resolves ".." textually and this must match what a program reaches by walking the name.
std::string parentOf(const std::string &path) {
  auto slash = path.rfind('/');
  return slash ? path.substr(0, slash) : "/";
}

// Whether a path names a directory by how it is written: ending in a slash, ".", or "..". POSIX
// resolves such a path as if "." were appended, so its last component is never a symbolic link,
// which makes lstat(".") describe the directory rather than a link followed to reach it.
//
// normalize() removes these components, so this must check the path as the caller wrote it.
bool namesDirectory(const char *path) {
  std::string_view text(path ? path : "");
  if (text.empty()) {
    return false;
  }
  if (text.ends_with('/')) {
    return true;
  }

  auto slash = text.rfind('/');
  auto last = (slash == std::string_view::npos) ? text : text.substr(slash + 1);
  return (last == ".") || (last == "..");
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
  std::string cwd;
  if (!supplied.starts_with('/')) {
    std::lock_guard held(cwdLock_);
    cwd = cwd_;
  }
  append(cwd);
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

int Files::locate(const char *path, FileDescription &into, bool &directory, bool followLast,
                  const WalkStart &start) {
  std::string normalized;
  if (auto error = normalize(path, normalized)) {
    return error;
  }

  if (!reach()) {
    return ENOSYS;
  }

  if (normalized == "/") {
    directory = true;
    (void)describeDirectory(*root_, rootDevice_, into);
    return 0;
  }

  auto from = start.directory ? start : startInNamespace(normalized, followLast);
  if (from.directory) {
    auto error = walkFrom(from, into, directory, followLast);

    // What was held is gone, because its volume has, or sees less than the walk needs, because the
    // view it was opened under has been widened since (see Vfs.extend). Either way the namespace
    // knows better now, so start over at the root.
    if ((error != ESTALE) && (error != EACCES)) {
      return error;
    }

    std::lock_guard held(namespaceLock_);
    namespace_.clear();
  }

  auto error = walk(*root_, normalized, rootDevice_, into, directory, followLast);
  return (error == ESTALE) ? ENOENT : error;
}

int Files::walkFrom(const WalkStart &start, FileDescription &into, bool &directory,
                    bool followLast) {
  auto &held = *start.directory;
  if (start.path == held.path) {
    directory = true;
    into.heldDirectory = start.directory;
    return streamGone(describeDirectory(held.client, held.device, into), held.transport) ? ESTALE
                                                                                         : 0;
  }

  vfs::Resume resume{&held.client, static_cast<size_t>(std::ranges::count(held.path, '/')),
                     held.device};
  return walk(*root_, start.path, rootDevice_, into, directory, followLast, &resume);
}

// Asks the namespace what a name is, and records what it says. The end of the table for a name that
// is neither, which the walk that follows will report on.
Files::NamespaceTable::iterator Files::learnName(const std::string &key, const std::string &name,
                                                 HeldDirectory *parent) {
  auto &at = parent ? parent->client : *root_;
  auto request = at.openDirectoryRequest();
  request.setName(name.c_str());

  auto opened = request.send().wait();
  if (opened.ok()) {
    auto reported = opened.results().getDevice();
    auto device = reported ? reported : (parent ? parent->device : rootDevice_);
    NamespaceEntry entry;
    entry.directory =
        std::make_shared<HeldDirectory>(opened.handles.directory.take(), device, "/" + key);
    entry.mount = reported != 0;
    return namespace_.insert_or_assign(key, std::move(entry)).first;
  }

  if (opened.status() != SystemCallError::kInvalid) {
    return namespace_.end();
  }

  auto linkRequest = at.readLinkRequest();
  linkRequest.setName(name.c_str());
  auto link = linkRequest.send().wait();
  if (!link.ok()) {
    return namespace_.end();
  }

  NamespaceEntry entry;
  entry.target = link.results().getTarget().cStr();
  return namespace_.insert_or_assign(key, std::move(entry)).first;
}

WalkStart Files::startInNamespace(const std::string &normalized, bool followLast) {
  auto names = pathNames(normalized);
  std::shared_ptr<HeldDirectory> at;
  std::string prefix;
  unsigned follows = 0;

  std::lock_guard held(namespaceLock_);
  for (size_t index = 0; index < names.size();) {
    auto key = prefix + names[index];
    auto found = namespace_.find(key);
    if (found == namespace_.end()) {
      found = learnName(key, names[index], at.get());
      if (found == namespace_.end()) {
        break;
      }
    }

    const auto &entry = found->second;
    if (!entry.target.empty()) {
      // The walk reports this link itself, or follows one the namespace did not make absolute, and
      // holds to the walker's limit on one that leads back here.
      if (((index + 1 == names.size()) && !followLast) || (entry.target.front() != '/') ||
          (++follows > kNamespaceLinks)) {
        break;
      }

      auto rest = pathNames(entry.target);
      rest.insert(rest.end(), names.begin() + static_cast<long>(index) + 1, names.end());
      names = std::move(rest);
      index = 0;
      prefix.clear();
      at = nullptr;
      continue;
    }

    at = entry.directory;
    ++index;
    prefix = key + "/";

    // Everything after a mount point is the file system's, which can change without the namespace
    // knowing, so it is walked.
    if (entry.mount) {
      break;
    }
  }

  WalkStart start;
  start.directory = std::move(at);
  for (const auto &name : names) {
    start.path += '/';
    start.path += name;
  }
  return start;
}

WalkStart Files::startAt(int directory, const char *path) {
  if ((directory == AT_FDCWD) || !path || (path[0] == '/')) {
    return {};
  }

  auto entry = find(directory);
  if (!entry || !entry->directory || !entry->directory->held) {
    return {};
  }

  // A ".." in the path is removed as text, which goes by the name the directory was opened with
  // and leaves the walk nowhere to start but the root.
  for (const auto &name : pathNames(path)) {
    if (name == "..") {
      return {};
    }
  }

  WalkStart start;
  start.directory = entry->directory->held;
  if (normalize((start.directory->path + "/" + path).c_str(), start.path)) {
    return {};
  }
  return start;
}

// Places a descriptor in the lowest free slot at or above `minimum`, as open() requires, which
// makes a shell's close-then-open redirection land where intended.
//
// A nonzero minimum at or above the limit is EINVAL, as fcntl(F_DUPFD) reports it; no free number
// below the limit is EMFILE.
int Files::place(std::shared_ptr<OpenFile> opened, int minimum, int *descriptor) {
  if (minimum < 0) {
    minimum = 0;
  }

  std::lock_guard held(tableLock_);
  if (minimum >= softLimit_) {
    return minimum ? EINVAL : EMFILE;
  }
  auto first = static_cast<size_t>(minimum);
  if (descriptors_.size() < first) {
    descriptors_.resize(first);
  }

  auto index = first;
  while ((index < descriptors_.size()) && descriptors_[index]) {
    ++index;
  }
  if (index >= static_cast<size_t>(softLimit_)) {
    return EMFILE;
  }
  if (index == descriptors_.size()) {
    descriptors_.emplace_back();
  }

  ++opened->slots;
  descriptors_[index] = std::move(opened);
  *descriptor = static_cast<int>(index);
  return 0;
}

int Files::release(const std::shared_ptr<OpenFile> &closed) {
  if (!closed->file) {
    return 0;
  }

  auto error = flush(*closed->file);
  forgetLocks(*closed->file);
  return error;
}

void Files::forgetWatched(OpenFile &closed) {
  for (auto &watcher : closed.watchers) {
    if (auto set = watcher.lock()) {
      set->forget(&closed);
    }
  }
  closed.watchers.clear();
}

// open() is openat() relative to the working directory.
//
// Directories may be opened, as POSIX allows: toybox's ls opens a directory named on its command
// line with open(), and its dirtree walk uses openat(), so both must behave the same. Reading such
// a descriptor returns EISDIR, in read() below.
int Files::open(const char *path, int flags, uint16_t mode, int *descriptor) {
  return openAt(AT_FDCWD, path, flags, mode, descriptor);
}

// Opens a file or directory. Walks open each directory they descend into, and fdopendir() reads
// entries from the result. `mode` is what O_CREAT gives a file it makes, already masked with the
// umask.
int Files::openAt(int directory, const char *path, int flags, uint16_t mode, int *descriptor) {
  std::string resolved;
  if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }

  // Process-local views of the terminal this process was created with, for applications opening
  // their controlling tty, answered before the walk: the terminal is this process's, so the device
  // file system cannot serve it. As stream descriptors, fstat, termios and readiness behave exactly
  // as for descriptor zero.
  if (isTerminalPath(resolved)) {
    if ((flags & O_DIRECTORY) || ((flags & O_CREAT) && (flags & O_EXCL))) {
      return (flags & O_DIRECTORY) ? ENOTDIR : EEXIST;
    }

    auto opened = std::make_shared<OpenFile>();
    opened->flags = flags;
    opened->path = std::move(resolved);
    if (controlling_) {
      opened->flags = O_RDWR;
      opened->terminal = controlling_;
      return place(std::move(opened), 0, descriptor);
    }

    auto stream = terminalStream();
    if (stream < 0) {
      return ENXIO;
    }
    opened->stream = stream;
    return place(std::move(opened), 0, descriptor);
  }
  if (auto identity = slaveNamed(resolved)) {
    return openSlave(identity, flags, resolved, descriptor);
  }

  // O_PATH is one of O_ACCMODE's bits, and asks for neither reading nor writing: toybox's
  // readlink -f opens "/" that way to walk from.
  auto writable = !(flags & O_PATH) && ((flags & O_ACCMODE) != O_RDONLY);

  auto file = std::make_shared<FileDescription>();
  file->writable = writable;

  // O_NOFOLLOW refuses a final link, and O_CREAT with O_EXCL counts one as the name existing, even
  // when what it leads to does not. Both ask about the name rather than what it leads to, so the
  // walk stops at it, unless the path is written as a directory.
  auto exclusive = (flags & O_CREAT) && (flags & O_EXCL);
  auto follow = !(flags & O_NOFOLLOW) && !exclusive;

  auto start = startAt(directory, path);
  auto isDirectory = false;
  auto error = locate(resolved.c_str(), *file, isDirectory, follow || namesDirectory(path), start);
  if (!error && file->symbolic) {
    return exclusive ? EEXIST : ELOOP;
  }

  // Creating the file, a call on the containing directory. O_EXCL distinguishes "ensure this
  // exists" from "create this, failing if it exists".
  if (error && (flags & O_CREAT)) {
    if (error != ENOENT) {
      return error;
    }

    // A name that exists although the walk found nothing is a link to a missing file. O_CREAT
    // makes that file, as POSIX has it. EEXIST again means another program made it meanwhile, and
    // the walk below opens it.
    //
    // The file just made is opened through the channel creating it gave, which may write it
    // whatever its mode says, as POSIX has the descriptor O_CREAT returns.
    base::Channel channel;
    uint64_t device = 0;
    auto made = create(resolved, false, mode, false, &channel, &device);
    if ((made == EEXIST) && follow) {
      made = create(resolved, false, mode, true, &channel, &device);
      made = (made == EEXIST) ? 0 : made;
    }
    if (made) {
      return made;
    }

    isDirectory = false;
    if (channel.valid()) {
      file->device = device;
      error = mapFile(std::move(channel), *file);
    } else {
      error = locate(resolved.c_str(), *file, isDirectory, true, start);
    }
  } else if (!error && exclusive) {
    return EEXIST;
  }

  if (error) {
    return error;
  }

  if (isDirectory) {
    if (writable) {
      return EISDIR;
    }

    return placeDirectory(*file, resolved, descriptor);
  }

  if (flags & O_DIRECTORY) {
    return ENOTDIR;
  }

  // Found and described, but the file system mapped nothing, since its owner may not read it.
  // O_PATH asks for neither reading nor writing.
  if (file->unreadable && !(flags & O_PATH)) {
    return EACCES;
  }

  // A socket's name is reached with connect(), as POSIX has open() refuse it.
  if (file->socket) {
    return ENXIO;
  }

  auto opened = std::make_shared<OpenFile>();
  opened->flags = flags;
  opened->path = std::move(resolved);

  // A device. O_TRUNC and O_APPEND mean nothing to it, as POSIX has it for a character device.
  if (file->stream.valid()) {
    auto device = std::make_shared<DeviceDescription>();
    device->transport =
        std::make_unique<base::rpc::Client>(std::move(file->stream), rpc::Stream::kInterfaceId);
    device->client = std::make_unique<rpc::Stream::Client>(*device->transport);
    device->device = file->device;
    device->modified = file->modified;
    device->inode = file->inode;
    device->mode = file->mode;
    opened->device = std::move(device);
    return place(std::move(opened), 0, descriptor);
  }

  // Truncate before anything is written, as O_TRUNC specifies. Done after mapping, since the file
  // was opened for writing, which permits setting the length. Nothing else has the description
  // yet, so its fields need no lock until it is placed.
  if (writable && (flags & O_TRUNC) && file->size) {
    if (auto error = setLength(*file, 0)) {
      return error;
    }
  }

  if (flags & O_APPEND) {
    file->position->store(file->size);
  }

  opened->file = std::move(file);
  return place(std::move(opened), 0, descriptor);
}

// A descriptor over caller-supplied bytes. Read-only, unnamed, and not a file: nothing on a volume
// corresponds to it, so it needs no messages or cleanup.
int Files::openMemory(const void *bytes, size_t length, int *descriptor) {
  auto opened = std::make_shared<OpenFile>();
  opened->flags = O_RDONLY;
  opened->memory = std::make_shared<MemoryDescription>();
  if (length) {
    const auto *from = static_cast<const uint8_t *>(bytes);
    opened->memory->bytes.assign(from, from + length);
  }

  return place(std::move(opened), 0, descriptor);
}

// eventfd(): a counter in this process, readable while it is above zero. EFD_CLOEXEC changes
// nothing, since no program image replaces another. See services/files.md#event-counters.
int Files::makeCounter(unsigned int initial, int flags, int *descriptor) {
  if (flags & ~(EFD_CLOEXEC | EFD_NONBLOCK | EFD_SEMAPHORE)) {
    return EINVAL;
  }

  std::shared_ptr<Counter> counter;
  if (auto error = Counter::create(initial, (flags & EFD_SEMAPHORE) != 0, counter)) {
    return error;
  }
  counter->nonblocking = (flags & EFD_NONBLOCK) != 0;

  auto opened = std::make_shared<OpenFile>();
  opened->flags = O_RDWR;
  opened->counter = std::move(counter);
  return place(std::move(opened), 0, descriptor);
}

// pipe(): two descriptors over one ring. Each end is placed as its own description, holding its
// own end of the pipe's event pair, so closing the last descriptor on one end closes that end.
//
// Read end first, as pipe() reports them: descriptors[0] reads and descriptors[1] writes.
int Files::makePipe(int descriptors[2]) {
  std::shared_ptr<PipeEnd> readEnd;
  std::shared_ptr<PipeEnd> writeEnd;
  if (auto error = PipeEnd::create(readEnd, writeEnd)) {
    return error;
  }

  auto reader = std::make_shared<OpenFile>();
  reader->flags = O_RDONLY;
  reader->pipe = std::move(readEnd);

  int read = -1;
  if (auto error = place(std::move(reader), 0, &read)) {
    return error;
  }

  auto writer = std::make_shared<OpenFile>();
  writer->flags = O_WRONLY;
  writer->pipe = std::move(writeEnd);

  int written = -1;
  if (auto error = place(std::move(writer), 0, &written)) {
    // The read end is already placed, and a one-ended pipe is useless.
    close(read);
    return error;
  }

  descriptors[0] = read;
  descriptors[1] = written;
  return 0;
}

int Files::ringEnd(int descriptor, PagesetHandle *pages, EventHandle *event) {
  *pages = PagesetHandle();
  *event = EventHandle();

  if (auto terminal = terminalFor(descriptor)) {
    return terminal->duplicate(pages, event);
  }
  std::shared_ptr<PipeEnd> pipe;
  if (auto error = pipeFor(descriptor, pipe)) {
    return error;
  }
  return pipe->duplicate(pages, event);
}

// openpty(): both ends as descriptors, each its own description, so closing every descriptor on the
// slave end is a hangup the master sees.
int Files::makeTerminal(int descriptors[2]) {
  std::shared_ptr<TerminalEnd> masterEnd;
  std::shared_ptr<TerminalEnd> slaveEnd;
  if (auto error = TerminalEnd::create(masterEnd, slaveEnd)) {
    return error;
  }

  auto master = std::make_shared<OpenFile>();
  master->flags = O_RDWR;
  master->terminal = std::move(masterEnd);
  int first = -1;
  if (auto error = place(std::move(master), 0, &first)) {
    return error;
  }

  auto slave = std::make_shared<OpenFile>();
  slave->flags = O_RDWR;
  slave->terminal = slaveEnd;
  int second = -1;
  if (auto error = place(std::move(slave), 0, &second)) {
    close(first);
    return error;
  }

  // Named too, so ptsname() on the master works as it does after posix_openpt().
  name(slaveEnd, false);
  descriptors[0] = first;
  descriptors[1] = second;
  return 0;
}

// posix_openpt(): the master end, with the slave end kept by name until it is opened.
int Files::openTerminal(int flags, int *descriptor) {
  std::shared_ptr<TerminalEnd> masterEnd;
  std::shared_ptr<TerminalEnd> slaveEnd;
  if (auto error = TerminalEnd::create(masterEnd, slaveEnd)) {
    return error;
  }

  auto master = std::make_shared<OpenFile>();
  master->flags = O_RDWR;
  master->terminal = std::move(masterEnd);
  master->terminal->nonblocking = (flags & O_NONBLOCK) != 0;
  if (auto error = place(std::move(master), 0, descriptor)) {
    return error;
  }

  name(std::move(slaveEnd), true);
  return 0;
}

void Files::name(std::shared_ptr<TerminalEnd> slave, bool unopened) {
  std::lock_guard held(namedLock_);
  std::erase_if(named_,
                [](const NamedSlave &named) { return !named.unopened && named.opened.expired(); });
  NamedSlave named{slave->identity(), nullptr, slave};
  if (unopened) {
    named.unopened = std::move(slave);
  }
  named_.push_back(std::move(named));
}

int Files::terminalName(int descriptor, char *buffer, size_t size) {
  auto terminal = terminalFor(descriptor);
  if (!terminal || !terminal->master()) {
    return ENOTTY;
  }
  auto name = std::string(kSlavePrefix) + std::to_string(terminal->identity());
  if (name.size() + 1 > size) {
    return ERANGE;
  }
  memcpy(buffer, name.c_str(), name.size() + 1);
  return 0;
}

int Files::openSlave(uint64_t identity, int flags, const std::string &path, int *descriptor) {
  if (flags & O_DIRECTORY) {
    return ENOTDIR;
  }

  std::shared_ptr<TerminalEnd> slave;
  {
    std::lock_guard held(namedLock_);
    for (auto &named : named_) {
      if (named.identity != identity) {
        continue;
      }
      if (named.unopened) {
        named.opened = named.unopened;
        slave = std::move(named.unopened);
      } else {
        slave = named.opened.lock();
      }
      break;
    }
  }
  if (!slave) {
    return ENOENT;
  }

  auto opened = std::make_shared<OpenFile>();
  opened->flags = O_RDWR;
  opened->path = path;
  opened->terminal = std::move(slave);
  return place(std::move(opened), 0, descriptor);
}

// A descriptor holding a kernel handle, which it now owns. Neither readable nor writable: what the
// handle refers to is used through its own interface, reached by readHandle().
namespace {
// The open file description of a descriptor wrapping `handle`, which it then owns.
std::shared_ptr<OpenFile> handleFile(Handle handle, HandleRights rights) {
  static std::atomic<uint64_t> lastInode{0};
  auto opened = std::make_shared<OpenFile>();
  opened->flags = O_RDWR;
  opened->handle = std::make_shared<HandleDescription>(handle, rights, ++lastInode);
  return opened;
}
} // namespace

int Files::wrapHandle(Handle handle, HandleRights rights, int *descriptor) {
  return place(handleFile(handle, rights), 0, descriptor);
}

// memfd_create(): a handle descriptor over a new pageset, which reads and writes as a file. See
// services/files.md#memory-files.
int Files::makeMemoryFile(bool sealable, int *descriptor) {
  base::Pageset pages;
  std::unique_ptr<MemoryFile> file;
  if (auto error = MemoryFile::create(sealable, pages, file)) {
    return error;
  }

  ObjectInfo about{};
  if (base::objectInfo(pages.handle(), &about) != SystemCallError::kSuccess) {
    return ENOMEM;
  }
  auto opened = handleFile(pages.release(), about.rights);
  opened->handle->file = std::move(file);
  return place(std::move(opened), 0, descriptor);
}

// fcntl(F_ADD_SEALS) and F_GET_SEALS: EINVAL for a descriptor that is not a memory file, as Linux
// reports it for a file that cannot be sealed.
int Files::seal(int descriptor, int adding, int *seals) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (!entry->handle || !entry->handle->file) {
    return EINVAL;
  }
  return entry->handle->file->seal(adding, seals);
}

// A new handle to what a descriptor holds, with the rights it was given. EBADF for a descriptor
// that holds none, and the kernel's refusal if the handle cannot be duplicated.
int Files::readHandle(int descriptor, Handle *duplicate, HandleRights *rights) {
  auto entry = find(descriptor);
  if (!entry || !entry->handle) {
    return EBADF;
  }
  if (auto error = base::handleDuplicate(entry->handle->held, entry->handle->rights, duplicate);
      error != SystemCallError::kSuccess) {
    return static_cast<int>(error);
  }
  *rights = entry->handle->rights;
  return 0;
}

int Files::resolveAt(int directory, const char *path, std::string &normalized) {
  if (!path || !*path) {
    return ENOENT;
  }

  if ((directory == AT_FDCWD) || (path[0] == '/')) {
    return normalize(path, normalized);
  }

  auto entry = find(directory);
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

// Which standard stream is behind a descriptor, or -1 for a file. Duplicates carry the answer, so
// this concerns the entry rather than the number: after `> file` descriptor 1 is a file, and after
// `exec 3>&1` descriptor 3 is not.
int Files::streamOf(int descriptor) {
  auto entry = find(descriptor);
  return entry ? entry->stream : -1;
}

// How many of `count` bytes from `offset` the file holds: fewer at its end, and none past it. The
// file's lock must be held.
size_t within(const FileDescription &file, size_t count, uint64_t offset) {
  auto left = (offset < file.size) ? file.size - offset : 0;
  return (count < left) ? count : static_cast<size_t>(left);
}

// Reading a file is just this: the pages are mapped, and touching one not yet present faults to the
// file system, holding up only this description. The file's lock must be held.
//
// Sets `moved` to how many bytes were copied: as many as within() counts, or, when the file system
// cannot supply them all, those before the first page it cannot, as a read on Linux returns.
// Returns an errno, and only if none were: EIO, or EFAULT for a buffer that is itself a mapped file
// whose page could not be had.
int load(const FileDescription &file, void *buffer, size_t count, uint64_t offset, size_t &moved) {
  moved = 0;
  auto wanted = within(file, count, offset);
  if (!wanted) {
    return 0;
  }

  auto status = base::copyMapped(buffer, file.at + offset, wanted, &moved);
  if (moved || (status == SystemCallError::kSuccess)) {
    return 0;
  }
  return (status == SystemCallError::kFault) ? EFAULT : EIO;
}

int Files::read(int descriptor, void *buffer, size_t count, long *transferred) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (entry->watchSet) {
    return EINVAL;
  }

  if (entry->socket || entry->local) {
    iovec vector{buffer, count};
    msghdr message{};
    message.msg_iov = &vector;
    message.msg_iovlen = 1;
    ssize_t received = 0;
    auto error = entry->local ? entry->local->receive(message, 0, &received)
                              : entry->socket->data()->receive(message, 0, &received);
    *transferred = received;
    return error;
  }

  // Reading the write end, as happens when the wrong descriptor is passed, is EBADF.
  if (entry->pipe) {
    return entry->pipe->read(buffer, count, transferred);
  }
  if (entry->terminal) {
    return entry->terminal->read(buffer, count, transferred);
  }
  if (entry->counter) {
    return entry->counter->read(buffer, count, transferred);
  }
  if (entry->handle && entry->handle->file) {
    return entry->handle->file->read(buffer, count, transferred);
  }

  // A stream's service holds the read until input arrives, which may be never; nothing is locked
  // while it does.
  rpc::Stream::Client *client = nullptr;
  const base::rpc::Client *transport = nullptr;
  if (entry->stream >= 0) {
    // Nothing to read now is EAGAIN for a nonblocking stream. Readable covers end of input, and a
    // service that has gone takes the read below to report it.
    if (streams_[entry->stream].nonblocking) {
      base::EventRef source;
      if (auto error = streamReadiness(entry->stream, source)) {
        return error;
      }
      if (source.valid() && !(source.signals() & (base::kReadinessReadable |
                                                  base::kReadinessHangup | kSignalPeerClosed))) {
        return EAGAIN;
      }
    }

    // Any of the three, in either direction, as for a terminal, so direction is the caller's
    // choice. A failed read reports the failure; a stream that has gone reads as end of input.
    client = streamFor(entry->stream);
    transport = transportFor(entry->stream);
    if (!client || !transport) {
      return EIO;
    }
  } else if (entry->device) {
    // Read like a standard stream, although no device here makes a reader wait. `entry` keeps the
    // device for as long as the read takes, whoever closes the descriptor meanwhile.
    if ((entry->flags & O_ACCMODE) == O_WRONLY) {
      return EBADF;
    }
    client = entry->device->client.get();
    transport = entry->device->transport.get();
  }

  if (client) {
    if (!count) {
      *transferred = 0;
      return 0;
    }

    long read = 0;
    auto error = readFromStream(*client, *transport, buffer, count, read);
    if (!error) {
      *transferred = read;
    }
    return error;
  }

  // Directories are read through readEntries(), not read(); POSIX says reading one gives EISDIR.
  if (entry->directory) {
    return EISDIR;
  }

  if (entry->memory) {
    auto &memory = *entry->memory;
    std::lock_guard held(memory.lock);
    auto left = (memory.position < memory.bytes.size()) ? memory.bytes.size() - memory.position : 0;
    auto moved = (count < left) ? count : left;
    if (moved) {
      memcpy(buffer, memory.bytes.data() + memory.position, moved);
      memory.position += moved;
    }

    *transferred = static_cast<long>(moved);
    return 0;
  }

  if (!entry->file) {
    return EBADF;
  }
  auto &file = *entry->file;

  std::lock_guard held(file.lock);
  auto at = file.position->load();
  size_t moved = 0;
  for (;;) {
    // With the published page, every read looks, since it costs a load: a file another description
    // shortened reads to its new end. Without it, only a read past the end asks, and with it only
    // one past what is shown while a write may have stored more.
    if (file.state || (endOf(at, count) > file.size)) {
      refresh(file, endOf(at, count));
    }

    // The bytes are taken from the position before they are copied, so a process reading the same
    // description at once reads on from after them rather than reading them too.
    moved = within(file, count, at);
    if (!moved || file.position->compare_exchange_weak(at, at + moved)) {
      break;
    }
  }

  // What could not be read is given back, unless the position has moved on since, so that the next
  // read tries the page that failed and reports it.
  size_t copied = 0;
  auto error = load(file, buffer, moved, at, copied);
  if (copied < moved) {
    auto taken = at + moved;
    (void)file.position->compare_exchange_strong(taken, at + copied);
  }
  if (!error) {
    *transferred = static_cast<long>(copied);
  }
  return error;
}

int Files::write(int descriptor, const void *buffer, size_t count, long *transferred) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (entry->watchSet) {
    return EINVAL;
  }

  if (entry->socket || entry->local) {
    iovec vector{const_cast<void *>(buffer), count};
    msghdr message{};
    message.msg_iov = &vector;
    message.msg_iovlen = 1;
    ssize_t sent = 0;
    auto error = entry->local ? entry->local->send(message, 0, &sent)
                              : entry->socket->data()->send(message, 0, &sent);
    *transferred = sent;
    return error;
  }

  if (entry->pipe) {
    return entry->pipe->write(buffer, count, transferred);
  }
  if (entry->terminal) {
    return entry->terminal->write(buffer, count, transferred);
  }
  if (entry->counter) {
    return entry->counter->write(buffer, count, transferred);
  }
  if (entry->handle && entry->handle->file) {
    return entry->handle->file->write(buffer, count, transferred);
  }

  auto stream = entry->stream;

  // A file: a copy into its pages, like reading in reverse, once the file system has allocated
  // space for them.
  if (stream < 0) {
    if (entry->directory) {
      return EBADF;
    }

    if (entry->device) {
      if ((entry->flags & O_ACCMODE) == O_RDONLY) {
        return EBADF;
      }
      return writeStream(*entry->device->client, buffer, count, transferred);
    }

    if (!entry->file || !entry->file->writable) {
      return EBADF;
    }

    auto &file = *entry->file;
    if (!count) {
      *transferred = 0;
      return 0;
    }

    std::lock_guard held(file.lock);

    // O_APPEND writes at the end of the file rather than at this descriptor's position. The file
    // system finds the end and allocates the bytes there in one step, so appends from other
    // descriptions, in this process or another, never land on the same bytes. Any other write takes
    // its bytes from the position before copying them, so one from a process sharing the
    // description goes after them, and gives them back if it fails, unless the position has moved
    // on since.
    auto append = (entry->flags & O_APPEND) != 0;
    uint64_t at = append ? 0 : file.position->fetch_add(count);
    if (auto error = store(file, buffer, count, at, append)) {
      if (!append) {
        auto taken = at + count;
        (void)file.position->compare_exchange_strong(taken, at);
      }
      return error;
    }
    if (append) {
      file.position->store(at + count);
    }
    *transferred = static_cast<long>(count);
    return 0;
  }

  if (!count) {
    *transferred = 0;
    return 0;
  }

  // A stream this process was given is where its bytes go, and one that stops answering is a
  // terminal that has gone, not a reason to write elsewhere. Report it: falling back to the log
  // would leave a program whose terminal was closed writing to the debug port indefinitely, as a
  // redraw loop would.
  if (auto *client = streamFor(stream)) {
    return writeStream(*client, buffer, count, transferred);
  }

  // The debug port, for programs given no stream: services, and programs started with no terminal,
  // such as windowed applications launched from the desktop. It reaches the log.
  size_t written = 0;
  auto error = base::debugWrite(buffer, count, &written);
  if (error != SystemCallError::kSuccess) {
    return static_cast<int>(error);
  }

  *transferred = static_cast<long>(written);
  return 0;
}

int Files::store(FileDescription &file, const void *buffer, size_t count, uint64_t &offset,
                 bool append) {
  // An append is checked against the end this description last knew, since the file system
  // chooses where it goes.
  auto from = append ? file.size : offset;
  auto end = from + count;
  if ((end < from) || (end > kLongestFile)) {
    return EFBIG;
  }

  // Allocate first: the volume grows the file to reach the range, since its pages do not exist
  // until it does, and allocates space for it. A full volume is reported here as ENOSPC, rather
  // than as a refusal of the pages' first write.
  //
  // Then the kernel copies the bytes in with pagesetWrite, rather than a memcpy through the
  // mapping. Another description, in this process or another, can shorten the file between the two,
  // and the volume refuses a page past the new end: through the mapping that is a fault that ends
  // the process, where pagesetWrite reports it. The whole range is then allocated again, which
  // grows the file back over it, and copied again, so the write lands as if made just after the
  // file was shortened, as on Linux, where a write and a truncation take turns.
  //
  // A long write is copied in the parts the file system lets it have, waiting for each while the
  // volume has too much still to write.
  constexpr unsigned kAttempts = 8;
  for (unsigned attempt = 1;; ++attempt) {
    Prepared range{.offset = offset};
    if (auto error = allocateFile(file.transport.get(), count, append, true, range)) {
      return error;
    }
    offset = range.offset;
    if (range.reports.valid() && !file.reported) {
      mapReports(file, std::move(range.reports));
    }

    // A held range is confirmed even when the copy cannot be made, since nothing else would show
    // it.
    auto failed = remap(file, range.size);
    auto shortened = false;
    for (size_t done = 0; !failed;) {
      auto part = count - static_cast<size_t>(range.rest) - done;
      size_t copied = part;
      auto status = base::pagesetWrite(file.pages.handle(), file.window + offset + done,
                                       static_cast<const uint8_t *>(buffer) + done, &copied);
      file.dirty = file.dirty || copied;
      done += part;
      if ((status == SystemCallError::kSuccess) && range.rest) {
        status = prepareMore(file.transport.get(), offset + count, range);
        if (status == SystemCallError::kSuccess) {
          continue;
        }
      }
      shortened = status == SystemCallError::kOutOfBounds;
      failed = (status == SystemCallError::kSuccess || shortened) ? 0
               : (status == SystemCallError::kNoMemory)           ? ENOSPC
               : (status == SystemCallError::kAccessDenied)       ? EROFS
               : (status == SystemCallError::kFault)              ? EFAULT
                                                                  : EIO;
      break;
    }

    // Growth is shown to other descriptions only now, so none reads the range before it is stored.
    // Reported in the page, it is shown once the file system looks, which File.reported asks it
    // to do without this waiting, and which it does before answering a description that asks
    // sooner, as the published length's pending count tells one to.
    if (range.held) {
      if (file.reported && range.generation) {
        file.reported->store(range.generation, std::memory_order_release);
        rpc::File::Client client(*file.transport);
        (void)client.reportedRequest().send();
      } else {
        storedFile(file.transport.get(), offset, count);
      }
    }

    if (!shortened) {
      return failed;
    }
    if (attempt == kAttempts) {
      return EIO;
    }

    // An append goes where the file system put it the first time.
    append = false;
  }
}

int Files::readAt(int descriptor, void *buffer, size_t count, int64_t offset, long *transferred) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (entry->directory) {
    return EISDIR;
  }
  if (entry->handle && entry->handle->file) {
    return (offset < 0) ? EINVAL
                        : entry->handle->file->readAt(buffer, count, static_cast<uint64_t>(offset),
                                                      transferred);
  }
  if (!entry->file && !entry->memory) {
    return ESPIPE;
  }
  if (offset < 0) {
    return EINVAL;
  }
  auto from = static_cast<uint64_t>(offset);

  if (entry->memory) {
    auto &memory = *entry->memory;
    auto left = (from < memory.bytes.size()) ? memory.bytes.size() - from : 0;
    auto moved = (count < left) ? count : static_cast<size_t>(left);
    if (moved) {
      memcpy(buffer, memory.bytes.data() + from, moved);
    }
    *transferred = static_cast<long>(moved);
    return 0;
  }

  auto &file = *entry->file;
  std::lock_guard held(file.lock);
  if (file.state || (endOf(from, count) > file.size)) {
    refresh(file, endOf(from, count));
  }
  size_t copied = 0;
  auto error = load(file, buffer, count, from, copied);
  if (!error) {
    *transferred = static_cast<long>(copied);
  }
  return error;
}

int Files::writeAt(int descriptor, const void *buffer, size_t count, int64_t offset,
                   long *transferred) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (entry->directory || entry->memory) {
    return EBADF;
  }
  if (entry->handle && entry->handle->file) {
    return (offset < 0) ? EINVAL
                        : entry->handle->file->writeAt(buffer, count, static_cast<uint64_t>(offset),
                                                       transferred);
  }
  if (!entry->file) {
    return ESPIPE;
  }
  if (!entry->file->writable) {
    return EBADF;
  }
  if (offset < 0) {
    return EINVAL;
  }
  if (!count) {
    *transferred = 0;
    return 0;
  }

  auto &file = *entry->file;
  std::lock_guard held(file.lock);
  auto at = static_cast<uint64_t>(offset);
  if (auto error = store(file, buffer, count, at)) {
    return error;
  }
  *transferred = static_cast<long>(count);
  return 0;
}

// A blocking write writes everything, in messages the channel can carry; a stream taking less of
// one ends it there.
int Files::writeStream(rpc::Stream::Client &client, const void *buffer, size_t count,
                       long *transferred) {
  const auto *from = static_cast<const uint8_t *>(buffer);
  size_t done = 0;
  while (done < count) {
    auto chunk = (count - done < kStreamChunk) ? count - done : kStreamChunk;
    long written = 0;
    if (auto error = writeToStream(client, from + done, chunk, written)) {
      if (!done) {
        return error;
      }
      break;
    }

    done += static_cast<size_t>(written);
    if (static_cast<size_t>(written) < chunk) {
      break;
    }
  }

  *transferred = static_cast<long>(done);
  return 0;
}

ChannelHandle Files::givenChannelFor(int descriptor) {
  switch (descriptor) {
  case 0:
    return base::standardInChannel();
  case 1:
    return base::standardOutChannel();
  default:
    return base::standardErrorChannel();
  }
}

// The stream this process was given for a standard descriptor, or null. The process's creator chose
// the channel; a process given none has no terminal, and writes to the debug port instead. See
// services/output.md#standard-streams.
//
// Used when reading, writing and polling.
rpc::Stream::Client *Files::streamFor(int descriptor) {
  if ((descriptor < 0) || (descriptor >= kStandardStreams)) {
    return nullptr;
  }

  std::lock_guard held(connectLock_);
  auto &stream = streams_[descriptor];
  if (stream.reached) {
    return stream.client;
  }

  auto given = givenChannelFor(descriptor);
  if (!given.isValid()) {
    return nullptr;
  }

  stream.reached = true;
  // The client owns the process's standard channel from here. It is never replaced, and this
  // library's state is never destroyed, so the channel stays open until the process exits.
  stream.transport =
      std::make_unique<base::rpc::Client>(base::Channel(given), rpc::Stream::kInterfaceId);
  stream.owned = std::make_unique<rpc::Stream::Client>(*stream.transport);
  stream.client = stream.owned.get();
  return stream.client;
}

base::rpc::Client *Files::transportFor(int stream) {
  if ((stream < 0) || (stream >= kStandardStreams)) {
    return nullptr;
  }

  std::lock_guard held(connectLock_);
  auto &entry = streams_[stream];
  return entry.transport.get();
}

int Files::seek(int descriptor, int64_t offset, int whence, int64_t *position) {
  // ESPIPE, which stdio checks: a stream it cannot seek is line buffered. EBADF would make it stop
  // writing.
  if (streamOf(descriptor) >= 0) {
    return ESPIPE;
  }

  auto entry = find(descriptor);
  if (entry && entry->handle && entry->handle->file) {
    return entry->handle->file->seek(offset, whence, position);
  }
  if (entry && (entry->pipe || entry->terminal || entry->counter || entry->handle ||
                entry->device || entry->socket || entry->local)) {
    return ESPIPE;
  }
  if (!entry) {
    return EBADF;
  }

  if (entry->directory) {
    std::lock_guard held(entry->directory->lock);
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

  if (entry->memory) {
    auto &memory = *entry->memory;
    std::lock_guard held(memory.lock);
    int64_t from = 0;
    if (whence == SEEK_CUR) {
      from = static_cast<int64_t>(memory.position);
    } else if (whence == SEEK_END) {
      from = static_cast<int64_t>(memory.bytes.size());
    } else if (whence != SEEK_SET) {
      return EINVAL;
    }
    auto reached = from + offset;
    if (reached < 0) {
      return EINVAL;
    }
    memory.position = static_cast<uint64_t>(reached);
    *position = reached;
    return 0;
  }

  if (!entry->file) {
    return EBADF;
  }
  auto &file = *entry->file;
  std::lock_guard held(file.lock);
  if ((whence != SEEK_SET) && (whence != SEEK_CUR) && (whence != SEEK_END)) {
    return EINVAL;
  }
  if (whence == SEEK_END) {
    refresh(file);
  }

  // SEEK_CUR moves on from the position as it is when it moves, which a process sharing the
  // description may have moved meanwhile. Seeking past the end is allowed, as everywhere: reads
  // there return nothing, and nothing is written that would create a hole.
  auto current = file.position->load();
  int64_t reached = 0;
  do {
    auto from = (whence == SEEK_SET)   ? 0
                : (whence == SEEK_CUR) ? static_cast<int64_t>(current)
                                       : static_cast<int64_t>(file.size);
    reached = from + offset;
    if (reached < 0) {
      return EINVAL;
    }
  } while (!file.position->compare_exchange_weak(current, static_cast<uint64_t>(reached)));

  *position = reached;
  return 0;
}

int Files::close(int descriptor) {
  std::shared_ptr<OpenFile> closed;
  {
    std::lock_guard held(tableLock_);
    auto *entry = slot(descriptor);
    if (!entry || !*entry) {
      return EBADF;
    }

    closed = std::move(*entry);
    if (--closed->slots) {
      return 0;
    }
    forgetWatched(*closed);
  }

  // The last descriptor on the description, so a written file is written back. Duplicates share it,
  // so a close that leaves one leaves the write back to that one.
  return release(closed);
}

int Files::measure(int descriptor, const char *path, bool follow, base::FileInformation *into,
                   const WalkStart &start) {
  *into = {};

  if (descriptor >= 0) {
    auto entry = find(descriptor);
    if (!entry) {
      return EBADF;
    }

    // A stream rather than a file. stdio calls fstat on every stream to choose buffering, and a
    // terminal reported as an empty regular file would get seeked. The entry is asked, not the
    // number, so a descriptor redirected to a file reports the file, which is what isatty() reads.
    //
    // A stream is not a terminal, so a program reading from one is not told it has a screen, unless
    // it was given none and writes to the debug port.
    if (entry->stream >= 0) {
      into->kind = isTerminal(entry->stream) ? base::FileKind::kCharacter : base::FileKind::kFifo;
      return 0;
    }

    // A counter has no length, as Linux's anonymous inode reports none.
    if (entry->counter) {
      into->kind = base::FileKind::kRegular;
      return 0;
    }

    // Either end of a pseudoterminal is a terminal, as on other systems, and identifies which.
    if (entry->terminal) {
      into->kind = base::FileKind::kCharacter;
      into->inode = entry->terminal->identity();
      return 0;
    }

    // Pipes must also fail isatty() and be unseekable. A pipe holds bytes in flight rather than a
    // length, so it reports none.
    if (entry->pipe) {
      into->kind = base::FileKind::kFifo;
      return 0;
    }

    if (entry->memory) {
      into->kind = base::FileKind::kRegular;
      into->size = entry->memory->bytes.size();
      into->allocated = into->size;
      return 0;
    }

    if (entry->device) {
      into->kind = base::FileKind::kDevice;
      into->device = entry->device->device;
      into->modified = entry->device->modified;
      into->inode = entry->device->inode;
      into->mode = entry->device->mode;
      into->described = true;
      return 0;
    }

    if (entry->socket || entry->local) {
      into->kind = base::FileKind::kSocket;
      return 0;
    }

    // Nor does a watch set, as Linux's anonymous inode reports none.
    if (entry->watchSet) {
      into->kind = base::FileKind::kRegular;
      return 0;
    }

    // A handle has no bytes to measure, only an identity, unless it is a memory file, whose length
    // is its own, or a pageset, whose size is what mmap can map.
    if (entry->handle) {
      into->kind = base::FileKind::kRegular;
      into->inode = entry->handle->inode;
      if (entry->handle->file) {
        into->size = entry->handle->file->length();
        into->allocated = into->size;
        return 0;
      }
      ObjectInfo about{};
      if ((base::objectInfo(entry->handle->held, &about) == SystemCallError::kSuccess) &&
          (about.type == ObjectType::kPageset)) {
        into->size = about.pageset.size;
        into->allocated = into->size;
      }
      return 0;
    }

    if (entry->directory) {
      auto &directory = *entry->directory;
      std::lock_guard held(directory.lock);
      into->kind = base::FileKind::kDirectory;
      into->device = directory.device;
      into->modified = directory.modified;
      into->readOnly = directory.readOnly;
      into->inode = directory.inode;
      into->mode = directory.mode;
      into->described = true;
    } else if (entry->file) {
      auto &file = *entry->file;
      std::lock_guard held(file.lock);
      refresh(file);
      into->size = file.size;
      into->allocated = file.allocated;
      into->kind = base::FileKind::kRegular;
      into->device = file.device;
      into->modified = file.modified;
      into->readOnly = file.readOnly;
      into->inode = file.inode;
      into->mode = file.mode;
      into->described = true;
    } else {
      return EBADF;
    }
    return 0;
  }

  // By path: walk and map to learn about it, then drop the mapping, since only the description was
  // asked for.
  std::string resolved;
  if (auto error = normalize(path, resolved)) {
    return error;
  }
  follow = follow || namesDirectory(path);
  if (isTerminalPath(resolved)) {
    into->kind = base::FileKind::kCharacter;
    return 0;
  }
  if (auto identity = slaveNamed(resolved)) {
    std::lock_guard held(namedLock_);
    for (const auto &named : named_) {
      if ((named.identity == identity) && (named.unopened || !named.opened.expired())) {
        into->kind = base::FileKind::kCharacter;
        into->inode = identity;
        return 0;
      }
    }
    return ENOENT;
  }

  FileDescription measured;
  auto directory = false;
  if (auto error = locate(resolved.c_str(), measured, directory, follow, start)) {
    return error;
  }

  // Directories report no size (the formats do not agree on one, and DirectoryEntry reports zero),
  // but do report their modification time, which walk() requested.
  into->kind = measured.symbolic         ? base::FileKind::kSymbolic
               : directory               ? base::FileKind::kDirectory
               : measured.stream.valid() ? base::FileKind::kDevice
               : measured.socket         ? base::FileKind::kSocket
                                         : base::FileKind::kRegular;
  into->size = directory ? 0 : measured.size;
  into->allocated = directory ? 0 : measured.allocated;
  into->device = measured.device;
  into->modified = measured.modified;
  into->readOnly = measured.readOnly;
  into->inode = measured.inode;
  into->mode = measured.mode;
  into->described = true;
  return 0;
}

int Files::pages(int descriptor, PagesetHandle *pages, uint64_t *offset, uint64_t *size) {
  if (streamOf(descriptor) >= 0) {
    return ENODEV;
  }

  auto entry = find(descriptor);
  if (entry && entry->device) {
    return ENODEV;
  }

  // A handle descriptor holding a pageset maps the pageset, with what the handle allows: how
  // shared memory travels between processes as a descriptor (services/files.md#handle-descriptors).
  if (entry && entry->handle) {
    ObjectInfo about{};
    if ((base::objectInfo(entry->handle->held, &about) != SystemCallError::kSuccess) ||
        (about.type != ObjectType::kPageset)) {
      return ENODEV;
    }
    // A memory file sealed against writes lends its pages to read alone, so a shared mapping
    // cannot write them.
    auto allowed = PagesetRights::kDuplicate | PagesetRights::kTransfer | PagesetRights::kRead |
                   PagesetRights::kExecute;
    if (!entry->handle->file || !entry->handle->file->writeSealed()) {
      allowed = allowed | PagesetRights::kWrite;
    }
    auto rights = HandleRights(static_cast<uint64_t>(entry->handle->rights) &
                               static_cast<uint64_t>(HandleRights(allowed)));
    Handle duplicate;
    if (base::handleDuplicate(entry->handle->held, rights, &duplicate) !=
        SystemCallError::kSuccess) {
      return ENOMEM;
    }
    *pages = PagesetHandle(static_cast<uint64_t>(duplicate));
    *offset = 0;
    *size = about.pageset.size;
    return 0;
  }

  if (!entry || !entry->file) {
    return EBADF;
  }
  auto &file = *entry->file;
  std::lock_guard held(file.lock);

  try {
    // A duplicate, because a mapping outlives the descriptor, and closing one must not release the
    // other's pages.
    //
    // Write access when the descriptor has it, so a MAP_SHARED, PROT_WRITE mapping writes the file:
    // the pages are the cache.
    auto rights = PagesetRights::kDuplicate | PagesetRights::kTransfer | PagesetRights::kRead |
                  PagesetRights::kExecute;
    if (file.writable) {
      rights = rights | PagesetRights::kWrite;
      file.lentWritable = true;
    }

    auto shared = file.pages.duplicate(rights);
    *pages = shared.release();
  } catch (...) {
    return ENOMEM;
  }

  *offset = file.window;
  *size = file.size;
  return 0;
}

int Files::create(const std::string &resolved, bool directory, uint16_t mode, bool followLast,
                  base::Channel *made, uint64_t *device) {
  if (!reach()) {
    return ENOSYS;
  }

  return changeName(*root_, rootDevice_, resolved, NameChange::kCreate, directory, followLast, mode,
                    made, device);
}

int Files::remove(int directory, const char *path, bool isDirectory) {
  std::string resolved;
  if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }

  if (!reach()) {
    return ENOSYS;
  }

  // The name's kind must match the request: rmdir() of a file and unlink() of a directory are both
  // errors, and the service removes a name regardless of kind. A link is neither, whatever it
  // leads to, since what is removed is the link: unlink() takes it, and rmdir() refuses it.
  //
  // Looking maps a file, so the description is closed before the removal is asked for: a file
  // still mapped here would be one this process holds, which the volume keeps until it is unmapped
  // rather than freeing at once.
  auto found_directory = false;
  {
    FileDescription found;
    if (auto error = locate(resolved.c_str(), found, found_directory, false)) {
      return error;
    }
  }

  if (found_directory != isDirectory) {
    return isDirectory ? ENOTDIR : EISDIR;
  }

  // Written as a directory, which normalize() no longer shows: "file/" names nothing, nor does
  // "link/" name the link.
  if (!found_directory && namesDirectory(path)) {
    return ENOTDIR;
  }

  return changeName(*root_, rootDevice_, resolved, NameChange::kRemove, isDirectory);
}

int Files::makeDirectory(int directory, const char *path, uint16_t mode) {
  std::string resolved;
  if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }

  // Namespace directories such as /Volumes are not owned by any mounted file system, but mkdir()
  // must still report them as existing. changeName() cannot check that for the synthetic root, so
  // check existence first, as POSIX requires.
  FileDescription found;
  auto isDirectory = false;
  auto error = locate(resolved.c_str(), found, isDirectory);
  if (!error) {
    return EEXIST;
  }
  if (error != ENOENT) {
    return error;
  }

  return create(resolved, true, mode);
}

int Files::rename(int fromDirectory, const char *from, int toDirectory, const char *to) {
  std::string source;
  std::string destination;
  if (auto error = resolveAt(fromDirectory, from, source)) {
    return error;
  }
  if (auto error = resolveAt(toDirectory, to, destination)) {
    return error;
  }

  if (!reach()) {
    return ENOSYS;
  }

  if (source == destination) {
    return 0;
  }

  auto slash = destination.rfind('/');
  auto name = (slash == std::string::npos) ? destination : destination.substr(slash + 1);
  if (name.empty()) {
    return EINVAL;
  }

  auto parentError = [](SystemCallError status) {
    return (status == SystemCallError::kInvalid)        ? EINVAL
           : (status == SystemCallError::kTooManyLinks) ? ELOOP
           : (status == SystemCallError::kAccessDenied) ? EACCES
                                                        : ENOENT;
  };

  auto sourceParent = vfs::openParent(*root_, source, rootDevice_);
  if (!sourceParent.ok()) {
    return parentError(sourceParent.status);
  }
  auto destinationParent = vfs::openParent(*root_, destination, rootDevice_);
  if (!destinationParent.ok()) {
    return parentError(destinationParent.status);
  }

  // Names on different mounts cannot be moved between. Callers handle EXDEV by copying and
  // removing, as mv does.
  if (sourceParent.device != destinationParent.device) {
    return EXDEV;
  }

  // The destination's directory goes with the request, whether or not it is the source's: two
  // paths can reach one directory, as /Home/x and the volume's own path to it do, and the service
  // is what knows. A one-component path's directory is the root, which openParent leaves to us.
  ParentClient in(*root_, std::move(sourceParent.directory));
  auto request = in.held->renameRequest();
  request.setName(sourceParent.name.c_str());
  request.setTo(name.c_str());
  request.setReplace(true);
  try {
    request.handles.into = destinationParent.directory.valid()
                               ? std::move(destinationParent.directory)
                               : base::ChannelRef(rootTransport_->channel()).duplicate();
  } catch (const std::exception &) {
    return ENOMEM;
  }

  // The service replaces a destination of the same kind atomically, as POSIX rename() does, so
  // nothing sees it missing in between. Editors and the settings library rely on this: write
  // FILE.tmp completely, then rename it over FILE.
  switch (auto status = request.send().wait().status()) {
  case SystemCallError::kSuccess:
    return 0;
  case SystemCallError::kAccessDenied: {
    // Either directory may have refused. The destination's went with the request, so it is found
    // again, which only a refusal costs.
    if (auto error = refusalIn(*in.held); error == EACCES) {
      return error;
    }
    auto again = vfs::openParent(*root_, destination, rootDevice_);
    if (!again.ok()) {
      return EROFS;
    }
    ParentClient there(*root_, std::move(again.directory));
    return refusalIn(*there.held);
  }

  // The destination's directory is not one the source's service can move into, or that service
  // cannot move between directories at all.
  case SystemCallError::kBadFile:
  case SystemCallError::kNoCall:
    return EXDEV;

  // The destination is of the other kind, or a directory is being moved into itself.
  case SystemCallError::kInvalid: {
    FileDescription described;
    auto sourceDirectory = false;
    if (auto found = locate(source.c_str(), described, sourceDirectory, false)) {
      return found;
    }
    if (!sourceDirectory) {
      return EISDIR;
    }

    auto destinationDirectory = false;
    auto missing = locate(destination.c_str(), described, destinationDirectory, false);
    return (!missing && !destinationDirectory) ? ENOTDIR : EINVAL;
  }
  default: {
    auto error = changeError(status);
    return error ? error : EIO;
  }
  }
}

int Files::makeLink(const char *target, int directory, const char *path) {
  if (!target || !*target) {
    return ENOENT;
  }
  if (strlen(target) > filesystem::kMaximumLinkLength) {
    return ENAMETOOLONG;
  }

  std::string resolved;
  if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }

  if (!reach()) {
    return ENOSYS;
  }

  // A link is made where the path says, even where a link already is: that is EEXIST, not a link
  // made at what it leads to.
  auto parent = vfs::openParent(*root_, resolved, rootDevice_);
  if (!parent.ok()) {
    return (parent.status == SystemCallError::kInvalid)        ? EINVAL
           : (parent.status == SystemCallError::kTooManyLinks) ? ELOOP
           : (parent.status == SystemCallError::kAccessDenied) ? EACCES
                                                               : ENOENT;
  }

  ParentClient in(*root_, std::move(parent.directory));
  auto request = in.held->createLinkRequest();
  request.setName(parent.name.c_str());
  request.setTarget(target);

  switch (auto status = request.send().wait().status()) {
  case SystemCallError::kSuccess:
    return 0;
  case SystemCallError::kAccessDenied:
    return refusalOf(*in.held);
  case SystemCallError::kOutOfBounds:
    return ENAMETOOLONG;

  // A file system with no links, which POSIX reports this way.
  case SystemCallError::kNoCall:
    return EPERM;
  default: {
    auto error = changeError(status);
    return error ? error : EIO;
  }
  }
}

int Files::setLength(FileDescription &file, uint64_t length) {
  if (!file.writable) {
    return EBADF;
  }

  std::lock_guard held(file.lock);
  uint64_t size = 0;
  if (auto error = changeFile(file.transport.get(), false, false, length, size)) {
    return error;
  }

  return remap(file, size);
}

int Files::remap(FileDescription &file, uint64_t size) {
  // A mapping keeps its window, so a file that grew past it must be remapped. The old mapping goes
  // with its reservation. The length is recorded only once the mapping reaches it, since reads
  // copy up to it.
  auto extent = (file.window + size + kPageSize - 1) & ~uint64_t{kPageSize - 1};
  if (!extent) {
    extent = kPageSize;
  }

  if (extent <= file.reservation.size()) {
    file.size = size;
    return 0;
  }

  try {
    auto protection = file.writable ? MemoryPermissions::kReadWrite : MemoryPermissions::kRead;
    auto reservation = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(extent));
    auto at = reinterpret_cast<const uint8_t *>(
                  reservation.map(file.pages, static_cast<size_t>(extent), protection,
                                  MemoryCache::kWriteBack, 0, reservation.start())) +
              file.window;

    file.reservation = std::move(reservation);
    file.at = at;
  } catch (...) {
    return ENOMEM;
  }

  file.size = size;
  return 0;
}

void Files::refresh(FileDescription &file, uint64_t wanted) {
  if (file.state) {
    uint64_t size = 0;
    uint64_t modified = 0;
    uint64_t pending = 0;
    uint64_t allocated = 0;
    file.state->read(size, modified, pending, allocated);
    file.allocated = allocated;

    // A write holding a range may have stored and reported it without the file system having
    // looked yet, so a caller wanting more than is shown asks, which has it look. Anything up to
    // the length shown is there, so a read within it asks nothing.
    if (!pending || (wanted <= size)) {
      if ((size == file.size) || !remap(file, size)) {
        file.modified = modified;
      }
      return;
    }
  }

  if (file.readOnly || !file.transport) {
    return;
  }

  rpc::File::Client client(*file.transport);
  auto described = client.infoRequest().send().wait();
  if (!described.ok()) {
    return;
  }

  file.allocated = described.results().getAllocated();
  if (!remap(file, described.results().getSize())) {
    file.modified = described.results().getModified();
  }
}

int Files::lockRange(FileDescription &file, const struct flock &request, uint64_t &start,
                     uint64_t &length) {
  int64_t from = 0;
  if ((request.l_whence == SEEK_CUR) || (request.l_whence == SEEK_END)) {
    std::lock_guard held(file.lock);
    if (request.l_whence == SEEK_END) {
      refresh(file);
    }
    from = static_cast<int64_t>((request.l_whence == SEEK_END) ? file.size : file.position->load());
  } else if (request.l_whence != SEEK_SET) {
    return EINVAL;
  }

  int64_t first = 0;
  if (__builtin_add_overflow(from, static_cast<int64_t>(request.l_start), &first)) {
    return EOVERFLOW;
  }

  // A negative length is the bytes before the start, as POSIX has it.
  int64_t span = request.l_len;
  if (span < 0) {
    if (__builtin_add_overflow(first, span, &first) || (first < 0)) {
      return EINVAL;
    }
    span = -span;
  }
  if (first < 0) {
    return EINVAL;
  }

  int64_t last = 0;
  if (span && __builtin_add_overflow(first, span, &last)) {
    return EOVERFLOW;
  }

  start = static_cast<uint64_t>(first);
  length = static_cast<uint64_t>(span);
  return 0;
}

namespace {
// A new FileLocks channel on a file, owning nothing yet, or null if the file system would not open
// one.
std::unique_ptr<base::rpc::Client> openLockChannel(FileDescription &file) {
  rpc::File::Client client(*file.transport);
  auto request = client.openLocksRequest();
  request.setProcess(static_cast<uint64_t>(getpid()));
  auto opened = request.send().wait();
  if (!opened.ok()) {
    return nullptr;
  }
  return std::make_unique<base::rpc::Client>(opened.handles.locks.take(),
                                             rpc::FileLocks::kInterfaceId);
}

// Makes a FileLocks channel hold [start, start + length) as `kind`. EAGAIN when another channel's
// lock is in the way and `wait` is false; with `wait`, the reply comes once nothing is, which holds
// up only this thread.
int setLockRange(base::rpc::Client &transport, uint64_t start, uint64_t length, ::LockKind kind,
                 bool wait) {
  rpc::FileLocks::Client client(transport);
  auto asked = client.setRequest();
  asked.setStart(start);
  asked.setLength(length);
  asked.setKind(kind);
  asked.setWait(wait);
  auto answered = asked.send().wait();
  if (!answered.ok()) {
    return (answered.status() == SystemCallError::kNoMemory) ? ENOLCK : EIO;
  }
  return answered.results().getGranted() ? 0 : EAGAIN;
}
} // namespace

int Files::lockOwner(FileDescription &file, bool open, std::shared_ptr<LockOwner> &owner) {
  std::lock_guard held(lockOwnersLock_);
  for (const auto &known : lockOwners_) {
    if ((known->device == file.device) && (known->inode == file.inode)) {
      owner = known;
      return 0;
    }
  }

  if (!open) {
    return 0;
  }

  auto transport = openLockChannel(file);
  if (!transport) {
    return ENOLCK;
  }

  auto made = std::make_shared<LockOwner>();
  made->device = file.device;
  made->inode = file.inode;
  made->transport = std::move(transport);
  lockOwners_.push_back(made);
  owner = std::move(made);
  return 0;
}

void Files::forgetLocks(const FileDescription &closed) {
  auto same = [&closed](const auto &other) {
    return (other.device == closed.device) && (other.inode == closed.inode);
  };

  {
    std::lock_guard held(lockOwnersLock_);
    if (std::none_of(lockOwners_.begin(), lockOwners_.end(),
                     [&same](const auto &owner) { return same(*owner); })) {
      return;
    }
  }

  {
    std::lock_guard held(tableLock_);
    auto stillOpen = false;
    forEachEntry(
        [&](const auto &entry) { stillOpen = stillOpen || (entry->file && same(*entry->file)); });
    if (stillOpen) {
      return;
    }
  }

  // Closed once the lock is released: a thread still using the channel holds its own reference,
  // and the channel closes when that goes.
  std::shared_ptr<LockOwner> dropped;
  std::lock_guard held(lockOwnersLock_);
  for (auto owner = lockOwners_.begin(); owner != lockOwners_.end(); ++owner) {
    if (same(**owner)) {
      dropped = std::move(*owner);
      lockOwners_.erase(owner);
      break;
    }
  }
}

int Files::lock(int descriptor, struct flock *request, bool wait) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (!entry->file || !entry->file->transport) {
    return EINVAL;
  }
  auto &file = *entry->file;

  // A lock needs the access it guards: reading for a shared one and writing for an exclusive one.
  auto kind = ::LockKind::NONE;
  switch (request->l_type) {
  case F_RDLCK:
    if ((entry->flags & O_ACCMODE) == O_WRONLY) {
      return EBADF;
    }
    kind = ::LockKind::SHARED;
    break;
  case F_WRLCK:
    if (!file.writable) {
      return EBADF;
    }
    kind = ::LockKind::EXCLUSIVE;
    break;
  case F_UNLCK:
    break;
  default:
    return EINVAL;
  }

  uint64_t start = 0;
  uint64_t length = 0;
  if (auto error = lockRange(file, *request, start, length)) {
    return error;
  }

  // Nothing to unlock on a file this process has never locked.
  std::shared_ptr<LockOwner> owner;
  if (auto error = lockOwner(file, kind != ::LockKind::NONE, owner)) {
    return error;
  }
  if (!owner) {
    return 0;
  }

  return setLockRange(*owner->transport, start, length, kind, wait);
}

// flock(): the whole file, through the description's own channel. Unlike a record lock it needs no
// particular access, and changing its kind replaces it in one step, so nothing can come between.
int Files::lockDescription(int descriptor, int operation) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (!entry->file || !entry->file->transport) {
    return EINVAL;
  }
  auto &file = *entry->file;

  auto kind = ::LockKind::NONE;
  switch (operation & ~LOCK_NB) {
  case LOCK_SH:
    kind = ::LockKind::SHARED;
    break;
  case LOCK_EX:
    kind = ::LockKind::EXCLUSIVE;
    break;
  case LOCK_UN:
    break;
  default:
    return EINVAL;
  }

  // Nothing to unlock through a description that has never locked.
  std::shared_ptr<base::rpc::Client> owner;
  {
    std::lock_guard held(file.flockLock);
    if (!file.flockOwner && (kind != ::LockKind::NONE)) {
      file.flockOwner = openLockChannel(file);
      if (!file.flockOwner) {
        return ENOLCK;
      }
    }
    owner = file.flockOwner;
  }
  if (!owner) {
    return 0;
  }

  return setLockRange(*owner, 0, 0, kind, !(operation & LOCK_NB));
}

int Files::testLock(int descriptor, struct flock *request) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (!entry->file || !entry->file->transport) {
    return EINVAL;
  }
  auto &file = *entry->file;

  auto kind = ::LockKind::NONE;
  switch (request->l_type) {
  case F_RDLCK:
    kind = ::LockKind::SHARED;
    break;
  case F_WRLCK:
    kind = ::LockKind::EXCLUSIVE;
    break;
  default:
    return EINVAL;
  }

  uint64_t start = 0;
  uint64_t length = 0;
  if (auto error = lockRange(file, *request, start, length)) {
    return error;
  }

  // Asked through the process's own channel, since its own locks are never in its way.
  std::shared_ptr<LockOwner> owner;
  if (auto error = lockOwner(file, true, owner)) {
    return error;
  }

  rpc::FileLocks::Client client(*owner->transport);
  auto asked = client.testRequest();
  asked.setStart(start);
  asked.setLength(length);
  asked.setKind(kind);
  auto answered = asked.send().wait();
  if (!answered.ok()) {
    return EIO;
  }

  auto results = answered.results();
  if (!results.getConflict()) {
    request->l_type = F_UNLCK;
    return 0;
  }

  request->l_type = (results.getKind() == ::LockKind::EXCLUSIVE) ? F_WRLCK : F_RDLCK;
  request->l_whence = SEEK_SET;
  request->l_start = static_cast<off_t>(results.getStart());
  request->l_len = static_cast<off_t>(results.getLength());
  request->l_pid = static_cast<pid_t>(results.getProcess());
  return 0;
}

int Files::flush(FileDescription &file, bool durable) {
  if (!file.writable && !durable) {
    return 0;
  }

  std::lock_guard held(file.lock);
  if (!file.dirty && !file.lentWritable && !durable) {
    return 0;
  }

  uint64_t size = 0;
  auto error = changeFile(file.transport.get(), true, durable, 0, size);
  if (!error) {
    file.dirty = false;
  }

  return error;
}

int Files::resize(int descriptor, const char *path, uint64_t length) {
  if (descriptor >= 0) {
    if (streamOf(descriptor) >= 0) {
      return EINVAL;
    }

    auto entry = find(descriptor);
    if (entry && entry->device) {
      return EINVAL;
    }
    if (entry && entry->handle && entry->handle->file) {
      return entry->handle->file->resize(length);
    }
    if (!entry || !entry->file) {
      return EBADF;
    }
    if (length > kLongestFile) {
      return EFBIG;
    }

    return setLength(*entry->file, length);
  }

  // By path (truncate() rather than ftruncate()): open, resize, close, since only the file system
  // can shorten a file and reaching it requires opening it.
  int opened = -1;
  if (auto error = open(path, O_WRONLY, 0, &opened)) {
    return error;
  }

  auto error = resize(opened, nullptr, length);
  close(opened);
  return error;
}

// posix_fallocate(): File.allocate, as a write reaching the range would ask, without the store.
int Files::allocate(int descriptor, uint64_t offset, uint64_t length) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (entry->pipe) {
    return ESPIPE;
  }
  if (entry->handle && entry->handle->file) {
    auto end = offset + length;
    return (end < offset) ? EFBIG : entry->handle->file->allocate(end);
  }
  if ((entry->stream >= 0) || !entry->file || !entry->file->transport || entry->file->symbolic) {
    return ENODEV;
  }

  auto &file = *entry->file;
  if (!file.writable) {
    return EBADF;
  }

  // The same bound a write has.
  auto end = offset + length;
  if ((end < offset) || (end > kLongestFile)) {
    return EFBIG;
  }

  std::lock_guard held(file.lock);
  Prepared range{.offset = offset};
  if (auto error = allocateFile(file.transport.get(), length, false, false, range)) {
    return error;
  }
  return remap(file, range.size);
}

int Files::sync(int descriptor) {
  if (streamOf(descriptor) >= 0) {
    return 0;
  }

  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }

  // A directory's names, which a program syncs after creating or renaming in it. The root's
  // descriptor holds no channel of its own.
  if (entry->directory) {
    auto *directory = entry->directory->held ? &entry->directory->held->client : root_.get();
    if (!directory) {
      return 0;
    }

    // kNotFound from a directory nothing stores, or one since removed, as Linux syncs both.
    auto answer = directory->flushRequest().send().wait().status();
    return ((answer == SystemCallError::kSuccess) || (answer == SystemCallError::kNotFound)) ? 0
                                                                                             : EIO;
  }

  if (!entry->file) {
    return 0;
  }

  return flush(*entry->file, true);
}

// A draft beside a file open for writing (File.draft), placed as a descriptor that reads and
// writes it. Nothing names it: it goes once the last descriptor and mapping of it do.
int Files::draft(int descriptor, int *copy) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (!entry->file || !entry->file->transport || entry->file->symbolic || entry->device) {
    return EINVAL;
  }
  if (!entry->file->writable) {
    return EBADF;
  }

  rpc::File::Client client(*entry->file->transport);
  auto answer = client.draftRequest().send().wait();
  switch (answer.status()) {
  case SystemCallError::kSuccess:
    break;
  case SystemCallError::kAccessDenied:
    return EROFS;
  // A file system with no drafts, and one whose files predate them, which answers kNotFound for a
  // call it does not serve.
  case SystemCallError::kNoCall:
  case SystemCallError::kNotFound:
    return EOPNOTSUPP;
  case SystemCallError::kNoMemory:
    return ENOSPC;
  default:
    return EIO;
  }

  auto file = std::make_shared<FileDescription>();
  file->writable = true;
  file->device = entry->file->device;
  if (auto error = mapFile(answer.handles.file.take(), *file)) {
    return error;
  }
  auto opened = std::make_shared<OpenFile>();
  opened->flags = O_RDWR;
  opened->file = std::move(file);
  return place(std::move(opened), 0, copy);
}

// File.exchange between the files two descriptors open for writing. Each description learns its
// file's new length as it would another description's change to it, from what the file system
// publishes.
int Files::exchange(int descriptor, int other) {
  auto one = find(descriptor);
  auto two = find(other);
  if (!one || !two) {
    return EBADF;
  }
  for (const auto *entry : {one.get(), two.get()}) {
    if (!entry->file || !entry->file->transport || entry->file->symbolic || entry->device) {
      return EINVAL;
    }
    if (!entry->file->writable) {
      return EBADF;
    }
  }
  if (one->file->device && two->file->device && (one->file->device != two->file->device)) {
    return EXDEV;
  }

  // A channel of the other's, sent so the file system recognizes the file it leads to.
  rpc::File::Client theirs(*two->file->transport);
  auto cloned = theirs.cloneRequest().send().wait();
  if (!cloned.ok()) {
    return EIO;
  }
  rpc::File::Client ours(*one->file->transport);
  auto request = ours.exchangeRequest();
  request.handles.other = cloned.handles.file.take();
  auto status = request.send().wait().status();
  for (const auto *entry : {one.get(), two.get()}) {
    std::lock_guard held(entry->file->lock);
    refresh(*entry->file);
  }

  switch (status) {
  case SystemCallError::kSuccess:
    return 0;
  case SystemCallError::kBadFile:
    return EXDEV;
  case SystemCallError::kAccessDenied:
    return EROFS;
  case SystemCallError::kNoCall:
  case SystemCallError::kNotFound:
    return EOPNOTSUPP;
  case SystemCallError::kInvalid:
    return EINVAL;
  case SystemCallError::kNoMemory:
    return ENOSPC;
  default:
    return EIO;
  }
}

// File.cloneFrom: the file a descriptor open for writing has made to hold what another's does. The
// description learns its file's new length as it would another description's change to it.
int Files::clone(int descriptor, int from) {
  auto into = find(descriptor);
  auto source = find(from);
  if (!into || !source) {
    return EBADF;
  }
  for (const auto *entry : {into.get(), source.get()}) {
    if (!entry->file || !entry->file->transport || entry->file->symbolic || entry->device) {
      return EINVAL;
    }
  }
  if (!into->file->writable) {
    return EBADF;
  }

  // Two mounts, which no file system serves both of, whichever it asks.
  if (into->file->device && source->file->device && (into->file->device != source->file->device)) {
    return EXDEV;
  }

  rpc::File::Client theirs(*source->file->transport);
  auto cloned = theirs.cloneRequest().send().wait();
  if (!cloned.ok()) {
    return EIO;
  }
  rpc::File::Client ours(*into->file->transport);
  auto request = ours.cloneFromRequest();
  request.handles.from = cloned.handles.file.take();
  auto status = request.send().wait().status();
  {
    std::lock_guard held(into->file->lock);
    refresh(*into->file);
  }

  switch (status) {
  case SystemCallError::kSuccess:
    return 0;
  case SystemCallError::kBadFile:
    return EXDEV;
  case SystemCallError::kAccessDenied:
    return EROFS;
  // A file system that cannot clone, and one whose files predate clones, which answers kNotFound
  // for a call it does not serve.
  case SystemCallError::kNoCall:
  case SystemCallError::kNotFound:
    return EOPNOTSUPP;
  case SystemCallError::kInvalid:
    return EINVAL;
  case SystemCallError::kNoMemory:
    return ENOSPC;
  default:
    return EIO;
  }
}

// File.copyRange: the file system asked to copy, whichever mounts the two are on, since one that
// serves both may copy between them. Neither description is locked while it does, so that a long
// copy holds up nothing else that uses them.
int Files::copyRange(int from, const uint64_t *fromOffset, int into, const uint64_t *intoOffset,
                     uint64_t length, uint64_t *copied) {
  *copied = 0;
  auto source = find(from);
  auto target = find(into);
  if (!source || !target) {
    return EBADF;
  }
  for (const auto *entry : {source.get(), target.get()}) {
    if (!entry->file || !entry->file->transport || entry->file->symbolic || entry->device) {
      return EINVAL;
    }
  }
  if (!target->file->writable || (target->flags & O_APPEND)) {
    return EBADF;
  }

  auto &reading = *source->file;
  auto &writing = *target->file;
  auto start = fromOffset ? *fromOffset : reading.position->load();
  auto at = intoOffset ? *intoOffset : writing.position->load();
  if ((start + length < start) || (at + length < at) || (at + length > kLongestFile)) {
    return EFBIG;
  }
  if (!length) {
    return 0;
  }

  rpc::File::Client theirs(*reading.transport);
  auto channel = theirs.cloneRequest().send().wait();
  if (!channel.ok()) {
    return EIO;
  }
  rpc::File::Client ours(*writing.transport);
  auto request = ours.copyRangeRequest();
  request.handles.from = channel.handles.file.take();
  request.setFromOffset(start);
  request.setOffset(at);
  request.setLength(length);
  auto answered = request.send().wait();
  auto status = answered.status();
  if (status == SystemCallError::kSuccess) {
    *copied = std::min<uint64_t>(answered.results().getCopied(), length);
    if (!fromOffset) {
      reading.position->fetch_add(*copied);
    }
    if (!intoOffset) {
      writing.position->fetch_add(*copied);
    }
  }
  {
    std::lock_guard held(writing.lock);
    refresh(writing);
  }

  switch (status) {
  case SystemCallError::kSuccess:
    return 0;
  case SystemCallError::kBadFile:
    return EXDEV;
  // A file system that does not copy, and one that does not know the call.
  case SystemCallError::kNoCall:
  case SystemCallError::kNotFound:
    return EOPNOTSUPP;
  case SystemCallError::kInvalid:
    return EINVAL;
  case SystemCallError::kAccessDenied:
    return refusalOf(ours);
  default: {
    auto error = changeError(status);
    return error ? error : EIO;
  }
  }
}

// Every volume, through the namespace, which alone has the mount table: what the clean stop asks
// too (services/power.md).
int Files::syncAll() {
  if (!reach()) {
    return ENOSYS;
  }

  rpc::Vfs::Client namespaces(*namespaceTransport_);
  auto answer = namespaces.flushRequest().send().wait();
  return (answer.ok() && !answer.results().getFailed()) ? 0 : EIO;
}

int Files::descriptorLimits(uint64_t *soft, uint64_t *hard) {
  std::lock_guard held(tableLock_);
  *soft = static_cast<uint64_t>(softLimit_);
  *hard = static_cast<uint64_t>(hardLimit_);
  return 0;
}

// Lowering the hard limit cannot be undone, as for an unprivileged process elsewhere: nothing here
// holds the privilege raising it would need.
int Files::setDescriptorLimits(uint64_t soft, uint64_t hard) {
  std::lock_guard held(tableLock_);
  if (soft > hard) {
    return EINVAL;
  }
  if (hard > static_cast<uint64_t>(hardLimit_)) {
    return EPERM;
  }

  softLimit_ = static_cast<int>(soft);
  hardLimit_ = static_cast<int>(hard);
  return 0;
}

int Files::setTimes(int directory, const char *path, bool follow, bool updateModified,
                    uint64_t modified) {
  std::string resolved;
  if (!path || !*path) {
    if (streamOf(directory) >= 0) {
      return EINVAL;
    }
    auto entry = find(directory);
    if (!entry) {
      return EBADF;
    }
    resolved = entry->path;
  } else if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }
  follow = follow || namesDirectory(path);

  // Access times are not recorded, but this is still a metadata update, so validate that the target
  // exists and its mount is writable instead of succeeding for a missing or read-only name.
  if (!updateModified) {
    FileDescription found;
    auto isDirectory = false;
    if (auto error = locate(resolved.c_str(), found, isDirectory, follow)) {
      return error;
    }
    return found.readOnly ? EROFS : 0;
  }

  if (!reach()) {
    return ENOSYS;
  }

  auto error = changeModified(*root_, rootDevice_, resolved, follow, modified);
  if (!error) {
    FileDescription refreshed;
    auto isDirectory = false;
    if (!locate(resolved.c_str(), refreshed, isDirectory, follow)) {
      // Found under the table lock and updated after it, each under its own lock.
      std::vector<std::shared_ptr<OpenFile>> named;
      {
        std::lock_guard held(tableLock_);
        forEachEntry([&](const auto &entry) {
          if (entry->path == resolved) {
            named.push_back(entry);
          }
        });
      }

      for (const auto &entry : named) {
        if (entry->file) {
          std::lock_guard held(entry->file->lock);
          entry->file->modified = refreshed.modified;
        } else if (entry->directory) {
          std::lock_guard held(entry->directory->lock);
          entry->directory->modified = refreshed.modified;
        }
      }
    }
  }
  return error;
}

// chmod and its forms: a path resolved against `directory`, or the descriptor itself when `path` is
// null or empty, by the name it was opened with, as setTimes finds one. Open descriptions of the
// name learn the mode, so fstat() agrees with stat(). A pipe or socket has no mode to set: EINVAL,
// as POSIX allows fchmod() of a pipe to fail.
int Files::setMode(int directory, const char *path, bool follow, uint16_t mode) {
  std::string resolved;
  if (!path || !*path) {
    if (streamOf(directory) >= 0) {
      return EINVAL;
    }
    auto entry = find(directory);
    if (!entry) {
      return EBADF;
    }
    if (!entry->file && !entry->directory && !entry->device) {
      return EINVAL;
    }
    resolved = entry->path;
  } else if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }
  follow = follow || namesDirectory(path);

  if (!reach()) {
    return ENOSYS;
  }

  if (auto error = changeMode(*root_, rootDevice_, resolved, follow, mode)) {
    return error;
  }

  // What the file system kept, which may be less than was asked for (FAT keeps one bit).
  FileDescription changed;
  auto isDirectory = false;
  if (locate(resolved.c_str(), changed, isDirectory, follow)) {
    return 0;
  }

  std::vector<std::shared_ptr<OpenFile>> named;
  {
    std::lock_guard held(tableLock_);
    forEachEntry([&](const auto &entry) {
      if (entry->path == resolved) {
        named.push_back(entry);
      }
    });
  }

  for (const auto &entry : named) {
    if (entry->file) {
      std::lock_guard held(entry->file->lock);
      entry->file->mode = changed.mode;
    } else if (entry->directory) {
      std::lock_guard held(entry->directory->lock);
      entry->directory->mode = changed.mode;
    } else if (entry->device) {
      entry->device->mode = changed.mode;
    }
  }
  return 0;
}

int Files::openDirectory(const char *path, int *descriptor) {
  std::string normalized;
  if (auto error = normalize(path, normalized)) {
    return error;
  }

  FileDescription found;
  auto isDirectory = false;
  if (auto error = locate(normalized.c_str(), found, isDirectory)) {
    return error;
  }

  if (!isDirectory) {
    return ENOTDIR;
  }

  return placeDirectory(found, normalized, descriptor);
}

int Files::placeDirectory(FileDescription &found, const std::string &path, int *descriptor) {
  auto directory = std::make_shared<DirectoryDescription>();
  directory->device = found.device;
  directory->modified = found.modified;
  directory->readOnly = found.readOnly;
  directory->inode = found.inode;
  directory->mode = found.mode;
  directory->held = std::move(found.heldDirectory);
  auto &client = directory->held ? directory->held->client : *root_;

  // The two entries every directory has and no backend records. Added here so the namespace's own
  // directories and mount points have them too, and so backends checking whether a directory is
  // empty still see it as empty. Zero if the parent cannot be reached or has no inode numbers;
  // readEntries substitutes a value.
  auto above = parentOf(path);
  auto aboveInode = directory->inode;
  if (above != path) {
    FileDescription parent;
    auto parentIsDirectory = false;
    aboveInode = (!locate(above.c_str(), parent, parentIsDirectory) && parentIsDirectory)
                     ? parent.inode
                     : uint64_t{0};
  }

  directory->entries.push_back({".", ::Kind::DIRECTORY, directory->inode});
  directory->entries.push_back({"..", ::Kind::DIRECTORY, aboveInode});

  uint32_t cursor = 0;
  for (;;) {
    auto request = client.listRequest();
    request.setCursor(cursor);
    auto result = request.send().wait();
    if (!result.ok()) {
      return (result.status() == SystemCallError::kAccessDenied) ? EACCES : EIO;
    }

    for (auto entry : result.results().getEntries()) {
      directory->entries.push_back({entry.getName().cStr(), entry.getKind(), entry.getInode()});
    }
    cursor = result.results().getNext();
    if (!result.results().getMore()) {
      break;
    }
  }

  auto opened = std::make_shared<OpenFile>();
  opened->directory = std::move(directory);
  opened->path = path;
  return place(std::move(opened), 0, descriptor);
}

int Files::measureAt(int directory, const char *path, bool follow, base::FileInformation *into) {
  std::string resolved;
  if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }

  return measure(-1, resolved.c_str(), follow || namesDirectory(path), into,
                 startAt(directory, path));
}

int Files::readLink(int directory, const char *path, void *buffer, size_t capacity, size_t *used) {
  std::string resolved;
  if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }

  FileDescription found;
  auto isDirectory = false;
  if (auto error = locate(resolved.c_str(), found, isDirectory, namesDirectory(path),
                          startAt(directory, path))) {
    return error;
  }
  if (!found.symbolic) {
    return EINVAL;
  }

  *used = std::min(capacity, found.target.size());
  if (*used) {
    memcpy(buffer, found.target.data(), *used);
  }
  return 0;
}

int Files::readEntries(int descriptor, void *buffer, size_t capacity, size_t *used) {
  auto entry = find(descriptor);
  if (!entry || !entry->directory) {
    return EBADF;
  }

  auto &directory = *entry->directory;
  std::lock_guard held(directory.lock);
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

    // The caller's buffer may be at any address, as Linux's getdents64 allows, and a Go program's
    // byte slice often is, so each field is copied in rather than stored through a dirent.
    auto *record = bytes + written;
    memset(record, 0, recordSize);
    auto inode = static_cast<ino_t>(source.inode ? source.inode : directory.position + 1);
    auto offset = static_cast<off_t>(directory.position + 1);
    auto length = static_cast<reclen_t>(recordSize);
    unsigned char type = (source.kind == ::Kind::DIRECTORY) ? DT_DIR
                         : (source.kind == ::Kind::SYMLINK) ? DT_LNK
                         : (source.kind == ::Kind::STREAM)  ? DT_CHR
                         : (source.kind == ::Kind::SOCKET)  ? DT_SOCK
                                                            : DT_REG;
    memcpy(record + offsetof(struct dirent, d_ino), &inode, sizeof(inode));
    memcpy(record + offsetof(struct dirent, d_off), &offset, sizeof(offset));
    memcpy(record + offsetof(struct dirent, d_reclen), &length, sizeof(length));
    memcpy(record + offsetof(struct dirent, d_type), &type, sizeof(type));
    memcpy(record + offsetof(struct dirent, d_name), source.name.c_str(), source.name.size() + 1);

    ++directory.position;
    written += recordSize;
  }

  *used = written;
  return 0;
}

int Files::access(int directory, const char *path, int mode) {
  if (mode & ~(F_OK | R_OK | W_OK | X_OK)) {
    return EINVAL;
  }

  std::string resolved;
  if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }
  if (isTerminalPath(resolved)) {
    return 0;
  }

  FileDescription found;
  bool isDirectory = false;
  if (auto error = locate(resolved.c_str(), found, isDirectory, true, startAt(directory, path))) {
    return error;
  }

  // The owner's bits, which are the ones checked (services/files.md#permissions): execute is
  // search for a directory. W_OK follows whether a write would succeed, EACCES if the owner's write
  // bit is what refuses it and EROFS if the mount or the view does.
  if (((mode & R_OK) && !(found.mode & filesystem::kOwnerRead)) ||
      ((mode & X_OK) && !(found.mode & filesystem::kOwnerExecute))) {
    return EACCES;
  }
  if ((mode & W_OK) && found.readOnly) {
    return (found.mode & filesystem::kOwnerWrite) ? EROFS : EACCES;
  }
  return 0;
}

// The working directory with its symbolic links resolved, as POSIX's getcwd() reports the
// directory itself rather than a name for it: /Home/repo is /User/Home/repo. Programs such
// as Git take what getcwd() returns as already resolved and compare it with other resolved paths.
// Resolved on first use after a change, so constructing the table from PWD needs no storage, and
// kept as named if resolving fails.
int Files::getCwd(char *buffer, size_t size) {
  std::string named;
  std::string current;
  {
    std::lock_guard held(cwdLock_);
    named = cwd_;
    current = resolvedCwd_;
  }

  // Resolved without the lock, since realpath() comes back here for each link it reads.
  if (current.empty()) {
    char resolved[PATH_MAX];
    current = ::realpath(named.c_str(), resolved) ? resolved : named;
    std::lock_guard held(cwdLock_);
    if (cwd_ == named) {
      resolvedCwd_ = current;
    }
  }

  if (!buffer || (size <= current.size())) {
    return ERANGE;
  }
  memcpy(buffer, current.c_str(), current.size() + 1);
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

  // A directory its owner may not search is not one to work in, as POSIX has chdir().
  if (!(found.mode & filesystem::kOwnerExecute)) {
    return EACCES;
  }

  std::lock_guard held(cwdLock_);
  cwd_ = std::move(normalized);
  resolvedCwd_.clear();
  return 0;
}

// The directory a descriptor was opened as, by the path it was opened under: the working directory
// is a path here, not an open directory, so one renamed since is not followed.
int Files::fchdir(int descriptor) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (!entry->directory) {
    return ENOTDIR;
  }

  std::lock_guard held(cwdLock_);
  cwd_ = entry->path;
  resolvedCwd_.clear();
  return 0;
}

// Another number for the same description, so a duplicate shares the position and flags as well as
// the file, as in POSIX.
int Files::duplicate(int descriptor, int minimum, int *copy) {
  auto source = find(descriptor);
  if (!source) {
    return EBADF;
  }

  return place(std::move(source), minimum, copy);
}

// A duplicate at a number no POSIX call can reach, for a library holding a descriptor behind its
// program's back: the program can neither close it nor dup2() over it, which would otherwise leave
// the library reading, writing and finally closing whatever the program put there.
int Files::duplicateHidden(int descriptor, int *copy) {
  auto source = find(descriptor);
  if (!source) {
    return EBADF;
  }

  std::lock_guard held(tableLock_);
  auto index = std::find(hidden_.begin(), hidden_.end(), nullptr) - hidden_.begin();
  if (static_cast<size_t>(index) == hidden_.size()) {
    hidden_.emplace_back();
  }

  ++source->slots;
  hidden_[static_cast<size_t>(index)] = std::move(source);
  *copy = kHiddenDescriptors + static_cast<int>(index);
  return 0;
}

// Like duplicate, onto a chosen number rather than the lowest free one: dup2(). This is how shells
// redirect: open the file, place it where the command will look, then restore what was saved.
int Files::duplicateTo(int descriptor, int copy) {
  if (copy < 0) {
    return EBADF;
  }

  std::shared_ptr<OpenFile> replaced;
  {
    std::lock_guard held(tableLock_);
    if (copy >= softLimit_) {
      return EBADF;
    }
    auto from = static_cast<size_t>(descriptor);
    if ((descriptor < 0) || (from >= descriptors_.size()) || !descriptors_[from]) {
      return EBADF;
    }
    if (descriptor == copy) {
      return 0;
    }

    auto index = static_cast<size_t>(copy);
    if (descriptors_.size() <= index) {
      descriptors_.resize(index + 1);
    }

    // Closing the existing entry exactly as close() does, but in the same critical section that
    // fills the number, so no thread sees it closed between.
    replaced = std::move(descriptors_[index]);
    if (replaced) {
      if (--replaced->slots) {
        replaced.reset();
      } else {
        forgetWatched(*replaced);
      }
    }

    auto &source = descriptors_[from];
    ++source->slots;
    descriptors_[index] = source;
  }

  // The last descriptor on a written file writes it back, and dropping the entry without that would
  // silently lose data. dup2() has nowhere to report a failure for the number it closed.
  if (replaced) {
    (void)release(replaced);
  }
  return 0;
}

// streamOf() for the C library: fails for a closed descriptor, so callers can tell closed from a
// file, which a shell needs since >&- and > file mean different things to a child.
int Files::streamIndex(int descriptor, int *stream) {
  if (!find(descriptor)) {
    return EBADF;
  }

  *stream = streamOf(descriptor);
  return 0;
}

int Files::statusFlags(int descriptor, int *flags) {
  auto stream = streamOf(descriptor);
  if (stream >= 0) {
    // Read and write for all three: a terminal is read and written through one channel, and zsh
    // only takes its tty from descriptor 0 when this says so. See services/terminal.md.
    *flags = O_RDWR | (streams_[stream].nonblocking ? O_NONBLOCK : 0);
    return 0;
  }
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  // The open flags, plus O_DIRECTORY for a directory and O_NONBLOCK for a nonblocking socket or
  // pipe end, which its duplicates share.
  *flags = entry->flags | (entry->directory ? O_DIRECTORY : 0);
  if ((entry->socket && entry->socket->data()->nonblocking) ||
      (entry->local && entry->local->nonblocking) || (entry->pipe && entry->pipe->nonblocking) ||
      (entry->terminal && entry->terminal->nonblocking) ||
      (entry->counter && entry->counter->nonblocking)) {
    *flags |= O_NONBLOCK;
  }
  return 0;
}

int Files::setStatusFlags(int descriptor, int flags) {
  if (auto stream = streamOf(descriptor); stream >= 0) {
    streams_[stream].nonblocking = (flags & O_NONBLOCK) != 0;
    return 0;
  }
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (entry->socket) {
    entry->socket->data()->nonblocking = (flags & O_NONBLOCK) != 0;
  }
  if (entry->local) {
    entry->local->nonblocking = (flags & O_NONBLOCK) != 0;
  }
  if (entry->pipe) {
    entry->pipe->nonblocking = (flags & O_NONBLOCK) != 0;
  }
  if (entry->terminal) {
    entry->terminal->nonblocking = (flags & O_NONBLOCK) != 0;
  }
  if (entry->counter) {
    entry->counter->nonblocking = (flags & O_NONBLOCK) != 0;
  }
  return 0;
}

namespace {
// The SOCK_ type of a local socket's socket() or socketpair() arguments, and whether it starts
// nonblocking. SOCK_CLOEXEC means nothing here, since no program image replaces another.
int localType(int type, int protocol, int &kind, bool &nonblocking) {
  nonblocking = (type & SOCK_NONBLOCK) != 0;
  kind = type & ~(SOCK_NONBLOCK | SOCK_CLOEXEC);
  if ((kind != SOCK_STREAM) && (kind != SOCK_DGRAM) && (kind != SOCK_SEQPACKET)) {
    return ESOCKTNOSUPPORT;
  }
  if (protocol && (protocol != PF_UNIX)) {
    return EPROTONOSUPPORT;
  }
  return 0;
}
} // namespace

int Files::makeSocket(int family, int type, int protocol, int *descriptor) {
  if (family == AF_UNIX) {
    int kind = 0;
    bool nonblocking = false;
    if (auto error = localType(type, protocol, kind, nonblocking)) {
      return error;
    }
    return placeLocal(std::make_shared<LocalSocket>(kind), nonblocking ? SOCK_NONBLOCK : 0,
                      descriptor);
  }

  if (!base::bootstrapChannel().isValid()) {
    return ENETDOWN;
  }

  std::shared_ptr<SocketControl> opened;
  if (auto error = network_.open(family, type, protocol, opened)) {
    return error;
  }

  auto entry = std::make_shared<OpenFile>();
  entry->flags = O_RDWR;
  entry->socket = std::move(opened);
  return place(std::move(entry), 0, descriptor);
}

int Files::placeSocket(std::shared_ptr<SocketControl> socket, int flags, int *descriptor) {
  socket->data()->nonblocking = (flags & SOCK_NONBLOCK) != 0;

  auto entry = std::make_shared<OpenFile>();
  entry->flags = O_RDWR;
  entry->socket = std::move(socket);
  return place(std::move(entry), 0, descriptor);
}

int Files::socketFor(int descriptor, std::shared_ptr<SocketControl> &socket) {
  socket.reset();
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (!entry->socket) {
    return ENOTSOCK;
  }
  socket = entry->socket;
  return 0;
}

int Files::makeSocketPair(int family, int type, int protocol, int descriptors[2]) {
  if (family != AF_UNIX) {
    return EOPNOTSUPP;
  }

  int kind = 0;
  bool nonblocking = false;
  if (auto error = localType(type, protocol, kind, nonblocking)) {
    return error;
  }

  std::shared_ptr<LocalSocket> first;
  std::shared_ptr<LocalSocket> second;
  if (auto error = LocalSocket::pair(kind, first, second)) {
    return error;
  }

  auto flags = nonblocking ? SOCK_NONBLOCK : 0;
  if (auto error = placeLocal(std::move(first), flags, &descriptors[0])) {
    return error;
  }
  if (auto error = placeLocal(std::move(second), flags, &descriptors[1])) {
    (void)close(descriptors[0]);
    return error;
  }
  return 0;
}

int Files::pipeFor(int descriptor, std::shared_ptr<PipeEnd> &pipe) {
  pipe.reset();
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (!entry->pipe) {
    return EINVAL;
  }
  pipe = entry->pipe;
  return 0;
}

int Files::localFor(int descriptor, std::shared_ptr<LocalSocket> &socket) {
  socket.reset();
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (!entry->local) {
    return ENOTSOCK;
  }
  socket = entry->local;
  return 0;
}

int Files::placeLocal(std::shared_ptr<LocalSocket> socket, int flags, int *descriptor) {
  socket->nonblocking = (flags & SOCK_NONBLOCK) != 0;

  auto entry = std::make_shared<OpenFile>();
  entry->flags = O_RDWR;
  entry->local = std::move(socket);
  return place(std::move(entry), 0, descriptor);
}

namespace {
// The path an AF_UNIX address names, as given. Linux's abstract names, which begin with a zero
// byte, name nothing in the file system and are refused.
int localPath(const sockaddr *address, socklen_t length, std::string &path) {
  if (!address) {
    return EFAULT;
  }
  constexpr auto kPathAt = offsetof(sockaddr_un, sun_path);
  if ((length <= static_cast<socklen_t>(kPathAt)) ||
      (length > static_cast<socklen_t>(sizeof(sockaddr_un)))) {
    return EINVAL;
  }
  if (address->sa_family != AF_UNIX) {
    return EAFNOSUPPORT;
  }

  const auto *bytes = reinterpret_cast<const char *>(address) + kPathAt;
  auto most = static_cast<size_t>(length) - kPathAt;
  if (!bytes[0]) {
    return EOPNOTSUPP;
  }
  path.assign(bytes, strnlen(bytes, most));
  return 0;
}

::SocketType schemaType(int type) {
  return (type == SOCK_DGRAM)       ? ::SocketType::DATAGRAM
         : (type == SOCK_SEQPACKET) ? ::SocketType::SEQUENCED
                                    : ::SocketType::STREAM;
}

int parentError(SystemCallError status) {
  return (status == SystemCallError::kInvalid)        ? EINVAL
         : (status == SystemCallError::kTooManyLinks) ? ELOOP
         : (status == SystemCallError::kAccessDenied) ? EACCES
                                                      : ENOENT;
}
} // namespace

// Makes the name. The socket listens on it only once listen() asks, so a connection before then is
// refused, as on Linux.
int Files::bindLocal(LocalSocket &socket, const sockaddr *address, socklen_t length) {
  // A datagram socket would receive from every sender that named it, which needs a channel from
  // each; only connections are supported. See services/local-sockets.md#names.
  if (socket.type() == SOCK_DGRAM) {
    return EOPNOTSUPP;
  }
  if (!socket.fresh()) {
    return EINVAL;
  }

  std::string given;
  std::string resolved;
  if (auto error = localPath(address, length, given)) {
    return error;
  }
  if (auto error = normalize(given.c_str(), resolved)) {
    return error;
  }
  if (!reach()) {
    return ENOSYS;
  }

  auto parent = vfs::openParent(*root_, resolved, rootDevice_);
  if (!parent.ok()) {
    return parentError(parent.status);
  }

  ParentClient in(*root_, std::move(parent.directory));
  auto request = in.held->bindRequest();
  request.setName(parent.name.c_str());

  switch (request.send().wait().status()) {
  case SystemCallError::kSuccess:
    return socket.bindTo(std::move(given), std::move(resolved));
  case SystemCallError::kExists:
    return EADDRINUSE;
  case SystemCallError::kAccessDenied:
    return EROFS;
  case SystemCallError::kNotFound:
    return ENOENT;
  case SystemCallError::kIllegalSequence:
    return EILSEQ;
  case SystemCallError::kBadFormat:
    return EINVAL;

  // A file system that cannot hold a socket's name.
  case SystemCallError::kNoCall:
    return EOPNOTSUPP;
  default:
    return EIO;
  }
}

// Gives the file system holding the name one end of a new channel, which connections come down. A
// name in /dev instead names a service, which this opens as itself, so the service knows who
// listens, and connections come down its channel (services/local-sockets.md#application-sockets).
int Files::listenLocal(LocalSocket &socket, int backlog) {
  (void)backlog;
  if (socket.listening()) {
    return 0;
  }
  if (socket.type() == SOCK_DGRAM) {
    return EOPNOTSUPP;
  }

  auto path = socket.boundPath();
  if (path.empty() || socket.connected()) {
    return EINVAL;
  }
  if (!reach()) {
    return ENOSYS;
  }

  auto parent = vfs::openParent(*root_, path, rootDevice_);
  if (!parent.ok()) {
    return parentError(parent.status);
  }

  auto pair = base::Channel::create();
  ParentClient in(*root_, std::move(parent.directory));
  auto request = in.held->listenRequest();
  request.setName(parent.name.c_str());
  request.setType(schemaType(socket.type()));
  request.handles.listener = std::move(pair.second);

  auto answer = request.send().wait();
  auto status = answer.status();
  auto listener = std::move(pair.first);
  if ((status == SystemCallError::kSuccess) && answer.results().hasService() &&
      (answer.results().getService().size() > 0)) {
    auto opened =
        base::openService(answer.results().getService().cStr(), answer.results().getFacet().cStr());
    status = opened.status();
    if (opened.ok()) {
      listener = opened.handles.service.take();
    }
  }

  switch (status) {
  case SystemCallError::kSuccess:
    return socket.listenOn(std::move(listener), ChannelRights::kAll);
  case SystemCallError::kExists:
    return EADDRINUSE;
  case SystemCallError::kAccessDenied:
    return EACCES;

  // A type of socket the name's file system does not take.
  case SystemCallError::kNoCall:
    return EOPNOTSUPP;

  // The name was removed or replaced since bind() made it.
  case SystemCallError::kNotFound:
  case SystemCallError::kInvalid:
    return EINVAL;
  default:
    return EIO;
  }
}

// Makes a channel, keeps one end and has the file system holding the name send the other to the
// socket listening there. The connection is complete when this returns; the listener accepts it
// later. A service socket instead names a service, which this opens as itself, so the service knows
// who connected (services/local-sockets.md#service-sockets).
int Files::connectLocal(LocalSocket &socket, const sockaddr *address, socklen_t length) {
  if (socket.connected()) {
    return EISCONN;
  }
  if (socket.listening()) {
    return EINVAL;
  }
  if (socket.type() == SOCK_DGRAM) {
    return EOPNOTSUPP;
  }

  std::string given;
  std::string resolved;
  if (auto error = localPath(address, length, given)) {
    return error;
  }
  if (auto error = normalize(given.c_str(), resolved)) {
    return error;
  }
  if (!reach()) {
    return ENOSYS;
  }

  auto parent = vfs::openParent(*root_, resolved, rootDevice_);
  if (!parent.ok()) {
    return parentError(parent.status);
  }

  auto pair = base::Channel::create();
  ParentClient in(*root_, std::move(parent.directory));
  auto request = in.held->connectRequest();
  request.setName(parent.name.c_str());
  request.setType(schemaType(socket.type()));
  request.handles.connection = std::move(pair.second);

  auto answer = request.send().wait();
  switch (answer.status()) {
  case SystemCallError::kSuccess:
    if (answer.results().hasService() && (answer.results().getService().size() > 0)) {
      auto opened = base::openService(answer.results().getService().cStr(),
                                      answer.results().getFacet().cStr());
      if (!opened.ok()) {
        return (opened.status() == SystemCallError::kAccessDenied) ? EACCES
               : (opened.status() == SystemCallError::kNotReady)   ? EAGAIN
                                                                   : ECONNREFUSED;
      }
      return socket.attach(opened.handles.service.take(), ChannelRights::kAll, std::move(given));
    }
    return socket.attach(std::move(pair.first), ChannelRights::kAll, std::move(given));
  case SystemCallError::kNotFound:
    return ENOENT;

  // Not a socket, nothing listening on it, or a file system that holds no sockets.
  case SystemCallError::kInvalid:
  case SystemCallError::kPeerClosed:
  case SystemCallError::kNoCall:
    return ECONNREFUSED;
  case SystemCallError::kBadFormat:
    return EPROTOTYPE;

  // The listener has as many connections waiting as its channel holds.
  case SystemCallError::kNotReady:
    return EAGAIN;
  case SystemCallError::kAccessDenied:
    return EACCES;
  default:
    return EIO;
  }
}

// What a pageset holding a description's position allows the processes it is passed to: mapping it
// to read and write, and passing it on.
constexpr auto kPositionRights = PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                 PagesetRights::kObserve | PagesetRights::kRead |
                                 PagesetRights::kWrite;

int Files::sharePosition(FileDescription &file, Handle *into) {
  std::lock_guard held(file.lock);
  if (!file.positionPages.valid()) {
    try {
      auto pages = base::PagesetRef::create(kPageSize);
      pages.alloc(0, kPageSize);
      auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
      auto *at =
          reinterpret_cast<void *>(mapping.map(pages, kPageSize, MemoryPermissions::kReadWrite,
                                               MemoryCache::kWriteBack, 0, mapping.start()));
      file.position = new (at) std::atomic<uint64_t>(file.ownPosition.load());
      file.positionPages = std::move(pages);
      file.positionMapping = std::move(mapping);
    } catch (...) {
      return ENOMEM;
    }
  }

  PagesetHandle duplicate;
  if (base::handleDuplicate(file.positionPages.handle(), kPositionRights, &duplicate) !=
      SystemCallError::kSuccess) {
    return ENOMEM;
  }
  *into = duplicate;
  return 0;
}

// Local sockets, handle descriptors, regular files and devices can be passed; each travels as the
// handles that carry it. Anything else is refused rather than sent as something it is not. See
// services/local-sockets.md#what-can-be-passed.
int Files::passDescriptor(int descriptor, PassedDescriptor &into) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (entry->local) {
    return entry->local->pass(into);
  }
  if (entry->file && entry->file->transport) {
    // A channel of the receiver's own, since the file system holds what a channel allocated and
    // locked for that channel alone, and the position, which the receiver shares.
    auto &file = *entry->file;
    rpc::File::Client client(*file.transport);
    auto cloned = client.cloneRequest().send().wait();
    if (!cloned.ok()) {
      return ((cloned.status() == SystemCallError::kNoCall) ||
              (cloned.status() == SystemCallError::kNotFound))
                 ? EOPNOTSUPP
                 : EIO;
    }
    into.kind = PassedDescriptor::Kind::kFile;
    into.handle = cloned.handles.file.release();
    into.flags = static_cast<uint32_t>(entry->flags & (O_ACCMODE | O_APPEND));
    into.device = file.device;
    return sharePosition(file, &into.position);
  }
  if (entry->device) {
    // A channel of the receiver's own too: one shared by two processes could take the other's
    // replies, since each numbers its own calls.
    auto &device = *entry->device;
    auto cloned = device.client->cloneRequest().send().wait();
    if (!cloned.ok()) {
      return ((cloned.status() == SystemCallError::kNoCall) ||
              (cloned.status() == SystemCallError::kNotFound))
                 ? EOPNOTSUPP
                 : EIO;
    }
    into.kind = PassedDescriptor::Kind::kDevice;
    into.handle = cloned.handles.stream.release();
    into.flags = static_cast<uint32_t>(entry->flags & O_ACCMODE);
    into.device = device.device;
    into.inode = device.inode;
    into.modified = device.modified;
    into.mode = device.mode;
    return 0;
  }
  if (entry->handle) {
    Handle duplicate;
    if (auto error = base::handleDuplicate(entry->handle->held, entry->handle->rights, &duplicate);
        error != SystemCallError::kSuccess) {
      return (error == SystemCallError::kNoMemory) ? ENOMEM : EMFILE;
    }
    into.kind = PassedDescriptor::Kind::kHandle;
    into.handle = duplicate;
    into.rights = entry->handle->rights;

    // A memory file's length, position and seals, which the receiver shares.
    return entry->handle->file ? entry->handle->file->share(&into.position) : 0;
  }
  return EOPNOTSUPP;
}

int Files::cloneStream(int stream, base::Channel &into) {
  auto *client = streamFor(stream);
  if (!client) {
    return ENOENT;
  }
  auto cloned = client->cloneRequest().send().wait();
  if (!cloned.ok()) {
    return ((cloned.status() == SystemCallError::kNoCall) ||
            (cloned.status() == SystemCallError::kNotFound))
               ? EOPNOTSUPP
               : EIO;
  }
  into = cloned.handles.stream.take();
  return into.valid() ? 0 : EIO;
}

int Files::placePassed(PassedDescriptor &&passed, int *descriptor) {
  std::shared_ptr<OpenFile> opened;
  if (auto error = openPassed(std::move(passed), opened)) {
    return error;
  }
  return place(std::move(opened), 0, descriptor);
}

int Files::openPassed(PassedDescriptor &&passed, std::shared_ptr<OpenFile> &opened) {
  if (passed.kind == PassedDescriptor::Kind::kFile) {
    if (!passed.handle.isValid() || (passed.object != ObjectType::kChannel) ||
        !passed.position.isValid() || (passed.positionObject != ObjectType::kPageset)) {
      return EINVAL;
    }
    auto flags = static_cast<int>(passed.flags);
    auto file = std::make_shared<FileDescription>();
    file->writable = !(flags & O_PATH) && ((flags & O_ACCMODE) != O_RDONLY);
    if (auto error =
            mapFile(base::Channel(ChannelHandle(static_cast<uint64_t>(passed.release()))), *file)) {
      return error;
    }
    file->device = passed.device;

    // The sender's position, shared from here on. The pages are checked to hold it before they are
    // mapped: a smaller pageset would fault on the first read.
    base::Pageset pages{PagesetHandle(static_cast<uint64_t>(passed.releasePosition()))};
    ObjectInfo about{};
    if ((base::objectInfo(pages.handle(), &about) != SystemCallError::kSuccess) ||
        (about.pageset.size < kPageSize)) {
      return EINVAL;
    }
    try {
      auto mapping = base::Vmar::reserve(kCurrentAddressSpace, kPageSize);
      file->position = reinterpret_cast<std::atomic<uint64_t> *>(
          mapping.map(pages, kPageSize, MemoryPermissions::kReadWrite, MemoryCache::kWriteBack, 0,
                      mapping.start()));
      file->positionPages = std::move(pages);
      file->positionMapping = std::move(mapping);
    } catch (...) {
      return ENOMEM;
    }

    opened = std::make_shared<OpenFile>();
    opened->flags = flags;
    opened->file = std::move(file);
    return 0;
  }

  if (passed.kind == PassedDescriptor::Kind::kDevice) {
    if (!passed.handle.isValid() || (passed.object != ObjectType::kChannel)) {
      return EINVAL;
    }
    auto device = std::make_shared<DeviceDescription>();
    device->transport = std::make_unique<base::rpc::Client>(
        base::Channel(ChannelHandle(static_cast<uint64_t>(passed.release()))),
        rpc::Stream::kInterfaceId);
    device->client = std::make_unique<rpc::Stream::Client>(*device->transport);
    device->device = passed.device;
    device->modified = passed.modified;
    device->inode = passed.inode;
    device->mode = passed.mode;

    opened = std::make_shared<OpenFile>();
    opened->flags = static_cast<int>(passed.flags & O_ACCMODE);
    opened->device = std::move(device);
    return 0;
  }

  if (passed.kind == PassedDescriptor::Kind::kHandle) {
    if (!passed.handle.isValid()) {
      return EINVAL;
    }
    auto rights = passed.rights;
    auto memory = passed.position.isValid();
    base::Pageset state{PagesetHandle(static_cast<uint64_t>(passed.releasePosition()))};
    opened = handleFile(passed.release(), rights);

    // A memory file's: the pageset holding its length, position and seals beside its own.
    if (memory) {
      auto &held = *opened->handle;
      return MemoryFile::open(PagesetHandle(static_cast<uint64_t>(held.held)), rights,
                              std::move(state), held.file);
    }
    return 0;
  }

  int kind = 0;
  bool nonblocking = false;
  if (((passed.kind != PassedDescriptor::Kind::kSocket) &&
       (passed.kind != PassedDescriptor::Kind::kListener)) ||
      localType(passed.type, 0, kind, nonblocking) ||
      (passed.handle.isValid() && (passed.object != ObjectType::kChannel))) {
    return EINVAL;
  }

  auto socket = std::make_shared<LocalSocket>(kind);
  if (passed.handle.isValid()) {
    auto rights = ChannelRights(static_cast<uint64_t>(passed.rights));
    base::Channel channel(ChannelHandle(static_cast<uint64_t>(passed.release())));
    auto error = (passed.kind == PassedDescriptor::Kind::kListener)
                     ? socket->listenOn(std::move(channel), rights)
                     : socket->attach(std::move(channel), rights, {});
    if (error) {
      return error;
    }
  }

  opened = std::make_shared<OpenFile>();
  opened->flags = O_RDWR;
  opened->local = std::move(socket);
  return 0;
}

void Files::adoptSpawned() {
  auto channel = base::takeStartupHandle(base::kDescriptorsStartupHandle);
  if (!channel.isValid()) {
    return;
  }

  std::vector<PassedDescriptor> passed;
  std::vector<int> at;
  (void)readSpawned(channel, passed, at);
  (void)base::handleClose(channel);

  // One at 0, 1 or 2 is a descriptor given as that stream, for which spawn sends no channel, and
  // replaces the stream's entry. Any other replaces nothing.
  for (size_t index = 0; index < passed.size(); ++index) {
    auto descriptor = at[index];
    std::shared_ptr<OpenFile> opened;
    auto place = static_cast<size_t>(descriptor);
    auto standard = (descriptor >= 0) && (descriptor < kStandardStreams);
    if ((descriptor < 0) || (descriptor >= kDescriptorLimit) ||
        (standard && (descriptors_[place]->stream < 0)) ||
        (!standard && (place < descriptors_.size()) && descriptors_[place]) ||
        openPassed(std::move(passed[index]), opened)) {
      continue;
    }

    if (descriptors_.size() <= place) {
      descriptors_.resize(place + 1);
    }
    ++opened->slots;
    descriptors_[place] = std::move(opened);
    if (standard) {
      givenOtherwise_[place] = true;
    }
  }
}

bool Files::isTerminal(int stream) {
  if ((stream < 0) || (stream >= kStandardStreams)) {
    return false;
  }

  // No stream was given, so this descriptor writes to the debug port, a serial console. Answering
  // yes keeps stdio's output line buffered there, so a program that fails still leaves its last
  // lines. Asking nothing matters too: the C library asks before flushing at exit, when a message
  // to whatever serves the stream could wait on a process that is itself waiting.
  return !givenOtherwise_[stream] && !givenChannelFor(stream).isValid();
}

int Files::terminalStream() {
  for (int stream = 0; stream < kStandardStreams; ++stream) {
    if (isTerminal(stream)) {
      return stream;
    }
  }

  return -1;
}

int Files::terminalMode(int descriptor, base::TerminalSettings *mode) {
  auto terminal = terminalFor(descriptor);
  if (!terminal) {
    return find(descriptor) ? ENOTTY : EBADF;
  }
  *mode = terminal->mode();
  return 0;
}

int Files::setTerminalMode(int descriptor, const base::TerminalSettings *mode) {
  auto terminal = terminalFor(descriptor);
  if (!terminal) {
    return find(descriptor) ? ENOTTY : EBADF;
  }
  terminal->setMode(*mode);
  return 0;
}

int Files::windowSize(int descriptor, uint16_t *columns, uint16_t *rows) {
  auto terminal = terminalFor(descriptor);
  if (!terminal) {
    return find(descriptor) ? ENOTTY : EBADF;
  }
  terminal->windowSize(*columns, *rows);
  return 0;
}

int Files::setWindowSize(int descriptor, uint16_t columns, uint16_t rows) {
  auto terminal = terminalFor(descriptor);
  if (!terminal) {
    return find(descriptor) ? ENOTTY : EBADF;
  }
  terminal->setWindowSize(columns, rows);
  return 0;
}

bool Files::terminalDescribes(int descriptor) {
  auto terminal = terminalFor(descriptor);
  return terminal && !terminal->master() && terminal->describes();
}

int Files::setTerminalSession(int descriptor, ProcessHandle process) {
  auto terminal = terminalFor(descriptor);
  if (!terminal || !terminal->master()) {
    return find(descriptor) ? ENOTTY : EBADF;
  }
  return process.isValid() ? terminal->setSession(process) : ESRCH;
}

int Files::streamReadiness(int stream, base::EventRef &source) {
  std::lock_guard held(connectLock_);
  auto &record = streams_[stream];
  if (!record.readinessAsked) {
    auto *client = streamFor(stream);
    auto *transport = transportFor(stream);
    if (!client || !transport) {
      return EIO;
    }

    if (auto error = readinessEventOfStream(*client, *transport, record.readiness)) {
      return error;
    }
    record.readinessAsked = true;
  }

  source = record.readiness;
  return 0;
}

int Files::readinessEvent(int descriptor, EventHandle *event) {
  *event = EventHandle();
  base::EventRef source;

  auto stream = streamOf(descriptor);
  if (stream >= 0) {
    if (auto error = streamReadiness(stream, source)) {
      return error;
    }
  } else {
    auto entry = find(descriptor);
    if (!entry) {
      return EBADF;
    }

    if (entry->pipe) {
      source = entry->pipe->event();
    } else if (entry->terminal) {
      source = entry->terminal->event();
    } else if (entry->counter) {
      source = entry->counter->event();
    } else if (entry->socket) {
      source = entry->socket->data()->event();
    } else if (entry->handle && !entry->handle->file) {
      // An event end is watched on itself, whoever sets its bits, as a sync file's is (see
      // library/gpu/README.md#sync-files). No other object a descriptor holds has readiness.
      ObjectInfo about{};
      if ((base::objectInfo(entry->handle->held, &about) != SystemCallError::kSuccess) ||
          (about.type != ObjectType::kEvent)) {
        return ENOSYS;
      }
      source = base::EventRef(EventHandle(static_cast<uint64_t>(entry->handle->held)));
    } else if (!entry->file && !entry->memory && !entry->device && !entry->handle) {
      return ENOSYS;
    }
  }

  // Regular files and memory files never wait, nor do devices or a stream with no event. End of
  // file counts as readable, since the read reporting it completes immediately.
  if (!source.valid()) {
    return 0;
  }

  if (auto error = base::handleDuplicate(source.handle(), base::kReadinessWatchRights, event);
      error != SystemCallError::kSuccess) {
    return (error == SystemCallError::kNoMemory) ? ENOMEM : EMFILE;
  }
  return 0;
}

// The readiness event, or a watch set's port or local socket's channel, which have no event end:
// nothing could set one's bits as packets and messages arrive without a thread watching them.
int Files::readinessSource(int descriptor, Handle *source) {
  *source = Handle();

  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (entry->watchSet) {
    return entry->watchSet->source(source);
  }
  if (entry->local) {
    return entry->local->readinessSource(source);
  }

  EventHandle event;
  auto error = readinessEvent(descriptor, &event);
  *source = event;
  return error;
}

int Files::makeWatchSet(int *descriptor) {
  auto set = std::make_shared<WatchSet>();
  if (auto error = set->start()) {
    return error;
  }

  auto opened = std::make_shared<OpenFile>();
  opened->flags = O_RDWR;
  opened->watchSet = std::move(set);
  return place(std::move(opened), 0, descriptor);
}

int Files::watchSetControl(int set, int operation, int descriptor, const epoll_event *event) {
  auto holder = find(set);
  if (!holder) {
    return EBADF;
  }
  if (!holder->watchSet) {
    return EINVAL;
  }

  auto target = find(descriptor);
  if (!target) {
    return EBADF;
  }

  // A set cannot watch itself, through any of its descriptors.
  if (target == holder) {
    return EINVAL;
  }
  if ((operation != EPOLL_CTL_DEL) && !event) {
    return EFAULT;
  }

  auto &watchSet = *holder->watchSet;
  switch (operation) {
  case EPOLL_CTL_ADD: {
    // Asked for before the table lock is taken, since a stream's first answer is a message.
    Handle source;
    auto error = readinessSource(descriptor, &source);

    // A descriptor that is always ready, or has no readiness, is refused as Linux refuses regular
    // files: there would never be anything to wait for.
    if ((error == ENOSYS) || (!error && !source.isValid())) {
      return EPERM;
    }
    if (error) {
      return error;
    }

    // Registered under the table lock, after checking the number still names what was asked about,
    // so the description's last close either comes before this and is seen here, or comes after
    // and finds this set among its watchers.
    std::lock_guard held(tableLock_);
    auto *entry = slot(descriptor);
    if (!entry || (*entry != target)) {
      (void)base::handleClose(source);
      return EBADF;
    }
    if (auto added = watchSet.add(descriptor, target.get(), source, *event)) {
      return added;
    }

    auto &watchers = target->watchers;
    std::erase_if(watchers,
                  [](const std::weak_ptr<WatchSet> &watcher) { return watcher.expired(); });
    if (std::none_of(watchers.begin(), watchers.end(), [&](const std::weak_ptr<WatchSet> &watcher) {
          return watcher.lock() == holder->watchSet;
        })) {
      watchers.push_back(holder->watchSet);
    }
    return 0;
  }

  case EPOLL_CTL_MOD:
    return watchSet.modify(descriptor, target.get(), *event);

  case EPOLL_CTL_DEL:
    return watchSet.remove(descriptor, target.get());

  default:
    return EINVAL;
  }
}

int Files::watchSetWait(int set, epoll_event *events, int capacity, uint64_t deadline, int *count) {
  // Held for the wait, so a close of the set's last descriptor meanwhile leaves it waiting on a
  // set that still exists, as Linux does.
  auto holder = find(set);
  if (!holder) {
    return EBADF;
  }
  if (!holder->watchSet) {
    return EINVAL;
  }
  return holder->watchSet->wait(events, capacity, deadline, count);
}

int resizeFile(int descriptor, const char *path, uint64_t length) {
  return files().resize(descriptor, path, length);
}

int allocateFileRange(int descriptor, uint64_t offset, uint64_t length) {
  return files().allocate(descriptor, offset, length);
}

int removePath(int directory, const char *path, bool isDirectory) {
  return files().remove(directory, path, isDirectory);
}

int makeDirectoryAt(int directory, const char *path, uint16_t mode) {
  return files().makeDirectory(directory, path, mode);
}

int renamePath(int fromDirectory, const char *from, int toDirectory, const char *to) {
  return files().rename(fromDirectory, from, toDirectory, to);
}

int makeLinkAt(const char *target, int directory, const char *path) {
  return files().makeLink(target, directory, path);
}
int syncFile(int descriptor) { return files().sync(descriptor); }
int syncFiles() { return files().syncAll(); }
int draftFile(int descriptor, int *copy) { return files().draft(descriptor, copy); }
int exchangeFiles(int descriptor, int other) { return files().exchange(descriptor, other); }
int cloneFile(int descriptor, int from) { return files().clone(descriptor, from); }

int copyFileRange(int from, const uint64_t *fromOffset, int into, const uint64_t *intoOffset,
                  uint64_t length, uint64_t *copied) {
  return files().copyRange(from, fromOffset, into, intoOffset, length, copied);
}

int descriptorLimits(uint64_t *soft, uint64_t *hard) {
  return files().descriptorLimits(soft, hard);
}

int setDescriptorLimits(uint64_t soft, uint64_t hard) {
  return files().setDescriptorLimits(soft, hard);
}

int setFileTimes(int directory, const char *path, bool follow, bool updateModified,
                 uint64_t modified) {
  return files().setTimes(directory, path, follow, updateModified, modified);
}

int setFileMode(int directory, const char *path, bool follow, uint16_t mode) {
  return files().setMode(directory, path, follow, mode);
}

int openFile(const char *path, int flags, uint16_t mode, int *descriptor) {
  return files().open(path, flags, mode, descriptor);
}

int openMemoryFile(const void *bytes, size_t length, int *descriptor) {
  return files().openMemory(bytes, length, descriptor);
}
int openFileAt(int directory, const char *path, int flags, uint16_t mode, int *descriptor) {
  return files().openAt(directory, path, flags, mode, descriptor);
}

int readFile(int descriptor, void *buffer, size_t count, long *transferred) {
  return files().read(descriptor, buffer, count, transferred);
}

int writeFile(int descriptor, const void *buffer, size_t count, long *transferred) {
  auto error = files().write(descriptor, buffer, count, transferred);

  // A pipe with no reader left raises SIGPIPE in the writer, as POSIX has it, whose default action
  // ends the program with 141; one that ignores or handles it is told EPIPE. So `yes | head` ends
  // yes the same way however its last write and head's exit fall. Raised here, synchronously, since
  // nothing delivers signals to a program from outside. See services/files.md#pipes.
  if (error == EPIPE) {
    if (std::shared_ptr<PipeEnd> pipe; !files().pipeFor(descriptor, pipe)) {
      (void)raise(SIGPIPE);
    }
  }
  return error;
}

int readFileAt(int descriptor, void *buffer, size_t count, int64_t offset, long *transferred) {
  return files().readAt(descriptor, buffer, count, offset, transferred);
}

int writeFileAt(int descriptor, const void *buffer, size_t count, int64_t offset,
                long *transferred) {
  return files().writeAt(descriptor, buffer, count, offset, transferred);
}

int wrapHandle(Handle handle, HandleRights rights, int *descriptor) {
  return files().wrapHandle(handle, rights, descriptor);
}
int readHandle(int descriptor, Handle *duplicate, HandleRights *rights) {
  return files().readHandle(descriptor, duplicate, rights);
}
int makeMemoryFile(bool sealable, int *descriptor) {
  return files().makeMemoryFile(sealable, descriptor);
}
int sealFile(int descriptor, int adding, int *seals) {
  return files().seal(descriptor, adding, seals);
}

int makePipe(int descriptors[2]) { return files().makePipe(descriptors); }

int makeCounter(unsigned int initial, int flags, int *descriptor) {
  return files().makeCounter(initial, flags, descriptor);
}

int ringEndOf(int descriptor, PagesetHandle *pages, EventHandle *event) {
  return files().ringEnd(descriptor, pages, event);
}

int makeTerminal(int descriptors[2]) { return files().makeTerminal(descriptors); }

int openTerminal(int flags, int *descriptor) { return files().openTerminal(flags, descriptor); }

int terminalName(int descriptor, char *buffer, size_t size) {
  return files().terminalName(descriptor, buffer, size);
}

int seekFile(int descriptor, int64_t offset, int whence, int64_t *position) {
  return files().seek(descriptor, offset, whence, position);
}

int closeFile(int descriptor) { return files().close(descriptor); }

int measureFile(int descriptor, const char *path, bool follow, base::FileInformation *into) {
  return files().measure(descriptor, path, follow, into);
}

int measureFileAt(int directory, const char *path, bool follow, base::FileInformation *into) {
  return files().measureAt(directory, path, follow, into);
}

int readLink(int directory, const char *path, void *buffer, size_t capacity, size_t *used) {
  return files().readLink(directory, path, buffer, capacity, used);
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

int accessPath(int directory, const char *path, int mode) {
  return files().access(directory, path, mode);
}
int getCwd(char *buffer, size_t size) { return files().getCwd(buffer, size); }
int changeDirectory(const char *path) { return files().chdir(path); }
int changeDirectoryTo(int descriptor) { return files().fchdir(descriptor); }
int duplicateFile(int descriptor, int minimum, int *copy) {
  return files().duplicate(descriptor, minimum, copy);
}
int duplicateFileTo(int descriptor, int copy) { return files().duplicateTo(descriptor, copy); }
int duplicateFileHidden(int descriptor, int *copy) {
  return files().duplicateHidden(descriptor, copy);
}
int fileStatusFlags(int descriptor, int *flags) { return files().statusFlags(descriptor, flags); }
// The mount containing a path: the longest mount point covering it.
//
// Compared by whole components, so "/Volumes/DataOther" is not under "/Volumes/Data". The root
// needs no special case: no mount point is "/" (the namespace's own directories are served, not
// mounted), so a path under no mount point finds nothing.
static std::string mountOf(const std::string &path, const std::vector<stats::Mount> &mounts) {
  std::string best;

  for (const auto &mount : mounts) {
    const auto &target = mount.target;
    if (path.compare(0, target.size(), target) != 0) {
      continue;
    }

    if ((path.size() != target.size()) && (path[target.size()] != '/')) {
      continue;
    }

    if (target.size() > best.size()) {
      best = target;
    }
  }

  return best;
}

int Files::space(int descriptor, const char *path, base::FileSpace *into) {
  if (!into) {
    return EFAULT;
  }

  std::string resolved;
  if (descriptor >= 0) {
    // Descriptors remember their path, so fstatvfs can be answered without the file knowing its
    // volume.
    const auto entry = find(descriptor);
    if (!entry) {
      return EBADF;
    }

    resolved = entry->path;
  } else if (!path) {
    return EFAULT;
  } else if (auto error = resolveAt(AT_FDCWD, path, resolved)) {
    return error;
  }

  // A descriptor without a path is a standard stream, not on any volume.
  if (resolved.empty()) {
    return ENOSYS;
  }

  // No mount point is under the namespace's links, /Home, /usr and /bin, so the path is matched
  // with its links resolved: /Home is /User/Home, on the volume mounted at /User. A path
  // that no longer resolves, such as an open file's after its removal, is matched as named.
  char real[PATH_MAX];
  if (::realpath(resolved.c_str(), real)) {
    resolved = real;
  }

  // Only the mount table knows which volume a path is on, so look it up there rather than asking
  // the file.
  std::vector<stats::Mount> mounts;
  if (!stats::readMounts(mounts)) {
    return ENOSYS;
  }

  auto target = mountOf(resolved, mounts);
  if (target.empty()) {
    return ENOENT;
  }

  stats::Space room;
  if (!stats::readSpace(target.c_str(), room)) {
    return ENOSYS;
  }

  into->blockSize = room.blockSize;
  into->totalBlocks = room.totalBlocks;
  into->freeBlocks = room.freeBlocks;
  into->files = room.files;
  return 0;
}

int fileSpace(int descriptor, const char *path, base::FileSpace *into) {
  return files().space(descriptor, path, into);
}

int fileStreamIndex(int descriptor, int *stream) { return files().streamIndex(descriptor, stream); }
int terminalMode(int descriptor, base::TerminalSettings *mode) {
  return files().terminalMode(descriptor, mode);
}
int setTerminalMode(int descriptor, const base::TerminalSettings *mode) {
  return files().setTerminalMode(descriptor, mode);
}
int terminalWindowSize(int descriptor, uint16_t *columns, uint16_t *rows) {
  return files().windowSize(descriptor, columns, rows);
}
int setTerminalWindowSize(int descriptor, uint16_t columns, uint16_t rows) {
  return files().setWindowSize(descriptor, columns, rows);
}
int fileReadinessEvent(int descriptor, EventHandle *event) {
  return files().readinessEvent(descriptor, event);
}
int fileReadinessSource(int descriptor, Handle *source) {
  return files().readinessSource(descriptor, source);
}
int makeWatchSet(int *descriptor) { return files().makeWatchSet(descriptor); }
int watchSetControl(int set, int operation, int descriptor, const epoll_event *event) {
  return files().watchSetControl(set, operation, descriptor, event);
}
int watchSetWait(int set, epoll_event *events, int capacity, uint64_t deadline, int *count) {
  return files().watchSetWait(set, events, capacity, deadline, count);
}
int setTerminalSession(int descriptor, ProcessHandle process) {
  return files().setTerminalSession(descriptor, process);
}

int openSocket(int family, int type, int protocol, int *descriptor) {
  return files().makeSocket(family, type, protocol, descriptor);
}

int makeSocketPair(int family, int type, int protocol, int descriptors[2]) {
  return files().makeSocketPair(family, type, protocol, descriptors);
}

int bindSocket(int descriptor, const sockaddr *address, socklen_t length) {
  if (std::shared_ptr<LocalSocket> local; !files().localFor(descriptor, local)) {
    return files().bindLocal(*local, address, length);
  }
  std::shared_ptr<SocketControl> socket;
  if (auto error = files().socketFor(descriptor, socket)) {
    return error;
  }
  return socket->bind(address, length);
}

// The call, then the wait for the connection on the data side.
int connectSocket(int descriptor, const sockaddr *address, socklen_t length) {
  if (std::shared_ptr<LocalSocket> local; !files().localFor(descriptor, local)) {
    return files().connectLocal(*local, address, length);
  }
  std::shared_ptr<SocketData> data;
  {
    std::shared_ptr<SocketControl> socket;
    if (auto error = files().socketFor(descriptor, socket)) {
      return error;
    }
    if (auto error = socket->connect(address, length)) {
      return error;
    }
    data = socket->data();
  }
  return data->finishConnect();
}

int listenSocket(int descriptor, int backlog) {
  if (std::shared_ptr<LocalSocket> local; !files().localFor(descriptor, local)) {
    return files().listenLocal(*local, backlog);
  }
  std::shared_ptr<SocketControl> socket;
  if (auto error = files().socketFor(descriptor, socket)) {
    return error;
  }
  return socket->listen(backlog);
}

// Asks the service for a connection, and between asks waits for one on the data side. The private
// bit is cleared before the second ask, so a connection arriving between an answer of EAGAIN and
// the wait is not missed.
int acceptSocket(int descriptor, int flags, sockaddr *address, socklen_t *length, int *accepted) {
  if (flags & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) {
    return EINVAL;
  }

  // A local socket's connections arrive as channels; the one taken is connected to the program
  // that asked for it. Its peer is unnamed, since the connecting socket was never bound.
  if (std::shared_ptr<LocalSocket> local; !files().localFor(descriptor, local)) {
    base::Channel connection;
    ChannelRights rights;
    std::string program;
    if (auto error = local->accept(connection, rights, program)) {
      return error;
    }

    auto connected = std::make_shared<LocalSocket>(local->type());
    (void)connected->attach(std::move(connection), rights, {}, std::move(program));
    if (address && length) {
      (void)connected->name(true, address, *length, length);
    }
    return files().placeLocal(std::move(connected), flags, accepted);
  }

  bool armed = false;
  for (;;) {
    std::shared_ptr<SocketData> data;
    {
      std::shared_ptr<SocketControl> socket;
      if (auto error = files().socketFor(descriptor, socket)) {
        return error;
      }

      std::shared_ptr<SocketControl> taken;
      auto error = socket->accept(taken, address, length);
      if (!error) {
        return files().placeSocket(std::move(taken), flags, accepted);
      }
      if (error != EAGAIN) {
        return error;
      }

      data = socket->data();
      if (data->nonblocking) {
        data->refresh(base::kReadinessReadable);
        return EAGAIN;
      }
    }

    if (!armed) {
      data->arm(network::kSocketReceived);
      armed = true;
      continue;
    }
    if (auto error = data->waitForConnection()) {
      return error;
    }
    armed = false;
  }
}

int sendSocketMessage(int descriptor, const msghdr *message, int flags, ssize_t *sent) {
  if (std::shared_ptr<LocalSocket> local; !files().localFor(descriptor, local)) {
    return local->send(*message, flags, sent);
  }
  std::shared_ptr<SocketData> data;
  {
    std::shared_ptr<SocketControl> socket;
    if (auto error = files().socketFor(descriptor, socket)) {
      return error;
    }
    data = socket->data();
  }
  return data->send(*message, flags, sent);
}

int receiveSocketMessage(int descriptor, msghdr *message, int flags, ssize_t *received) {
  if (std::shared_ptr<LocalSocket> local; !files().localFor(descriptor, local)) {
    return local->receive(*message, flags, received);
  }
  std::shared_ptr<SocketData> data;
  {
    std::shared_ptr<SocketControl> socket;
    if (auto error = files().socketFor(descriptor, socket)) {
      return error;
    }
    data = socket->data();
  }
  return data->receive(*message, flags, received);
}

int shutdownSocket(int descriptor, int how) {
  if (std::shared_ptr<LocalSocket> local; !files().localFor(descriptor, local)) {
    return local->shutdown(how);
  }
  std::shared_ptr<SocketControl> socket;
  if (auto error = files().socketFor(descriptor, socket)) {
    return error;
  }
  return socket->shutdown(how);
}

int socketName(int descriptor, bool peer, sockaddr *address, socklen_t capacity,
               socklen_t *length) {
  if (std::shared_ptr<LocalSocket> local; !files().localFor(descriptor, local)) {
    return local->name(peer, address, capacity, length);
  }
  std::shared_ptr<SocketControl> socket;
  if (auto error = files().socketFor(descriptor, socket)) {
    return error;
  }
  return socket->name(peer, address, capacity, length);
}

int getSocketOption(int descriptor, int level, int name, void *value, socklen_t *length) {
  if (std::shared_ptr<LocalSocket> local; !files().localFor(descriptor, local)) {
    return local->getOption(level, name, value, length);
  }
  std::shared_ptr<SocketControl> socket;
  if (auto error = files().socketFor(descriptor, socket)) {
    return error;
  }
  return socket->getOption(level, name, value, length);
}

int setSocketOption(int descriptor, int level, int name, const void *value, socklen_t length) {
  if (std::shared_ptr<LocalSocket> local; !files().localFor(descriptor, local)) {
    return local->setOption(level, name, value, length);
  }
  std::shared_ptr<SocketControl> socket;
  if (auto error = files().socketFor(descriptor, socket)) {
    return error;
  }
  return socket->setOption(level, name, value, length);
}

int setFileStatusFlags(int descriptor, int flags) {
  return files().setStatusFlags(descriptor, flags);
}

int lockFile(int descriptor, struct flock *request, bool wait) {
  return files().lock(descriptor, request, wait);
}

int testFileLock(int descriptor, struct flock *request) {
  return files().testLock(descriptor, request);
}

int lockFileDescription(int descriptor, int operation) {
  return files().lockDescription(descriptor, operation);
}

int readableBytes(int descriptor, int *bytes) {
  if (std::shared_ptr<PipeEnd> pipe; !files().pipeFor(descriptor, pipe)) {
    return pipe->pending(bytes);
  }
  if (auto terminal = files().terminalFor(descriptor)) {
    return terminal->pending(bytes);
  }
  if (std::shared_ptr<LocalSocket> local; !files().localFor(descriptor, local)) {
    return local->pending(bytes);
  }
  std::shared_ptr<SocketData> data;
  {
    std::shared_ptr<SocketControl> socket;
    if (auto error = files().socketFor(descriptor, socket)) {
      return (error == ENOTSOCK) ? ENOTTY : error;
    }
    data = socket->data();
  }
  return data->pending(bytes);
}

} // namespace

int passDescriptor(int descriptor, PassedDescriptor &into) {
  return files().passDescriptor(descriptor, into);
}

int placePassed(PassedDescriptor &&passed, int *descriptor) {
  return files().placePassed(std::move(passed), descriptor);
}

int cloneStream(int stream, base::Channel &into) { return files().cloneStream(stream, into); }

namespace {
// Designated initializers, since the table is function pointers of similar types: inserting a
// member into a positional initializer would shift every later entry, and several would still
// compile.
constexpr base::FileOperations kOperations = {.open = openFile,
                                              .openMemory = openMemoryFile,
                                              .openAt = openFileAt,
                                              .read = readFile,
                                              .write = writeFile,
                                              .seek = seekFile,
                                              .readAt = readFileAt,
                                              .writeAt = writeFileAt,
                                              .close = closeFile,
                                              .measure = measureFile,
                                              .measureAt = measureFileAt,
                                              .pages = filePages,
                                              .openDirectory = openDirectory,
                                              .readEntries = readEntries,
                                              .access = accessPath,
                                              .getCwd = getCwd,
                                              .chdir = changeDirectory,
                                              .fchdir = changeDirectoryTo,
                                              .duplicate = duplicateFile,
                                              .duplicateTo = duplicateFileTo,
                                              .duplicateHidden = duplicateFileHidden,
                                              .statusFlags = fileStatusFlags,
                                              .resize = resizeFile,
                                              .allocate = allocateFileRange,
                                              .remove = removePath,
                                              .makeDirectory = makeDirectoryAt,
                                              .rename = renamePath,
                                              .makeLink = makeLinkAt,
                                              .sync = syncFile,
                                              .setTimes = setFileTimes,
                                              .setMode = setFileMode,
                                              .terminalMode = terminalMode,
                                              .setTerminalMode = setTerminalMode,
                                              .windowSize = terminalWindowSize,
                                              .setWindowSize = setTerminalWindowSize,
                                              .readLink = readLink,
                                              .readinessEvent = fileReadinessEvent,
                                              .streamIndex = fileStreamIndex,
                                              .setTerminalSession = setTerminalSession,
                                              .space = fileSpace,
                                              .pipe = makePipe,
                                              .counter = makeCounter,
                                              .ringEnd = ringEndOf,
                                              .terminal = makeTerminal,
                                              .openTerminal = openTerminal,
                                              .terminalName = terminalName,
                                              .wrapHandle = wrapHandle,
                                              .readHandle = readHandle,
                                              .socket = openSocket,
                                              .socketPair = makeSocketPair,
                                              .bind = bindSocket,
                                              .connect = connectSocket,
                                              .listen = listenSocket,
                                              .accept = acceptSocket,
                                              .sendMessage = sendSocketMessage,
                                              .receiveMessage = receiveSocketMessage,
                                              .shutdown = shutdownSocket,
                                              .socketName = socketName,
                                              .getSocketOption = getSocketOption,
                                              .setSocketOption = setSocketOption,
                                              .setStatusFlags = setFileStatusFlags,
                                              .lock = lockFile,
                                              .testLock = testFileLock,
                                              .lockDescription = lockFileDescription,
                                              .readableBytes = readableBytes,
                                              .resolveName = resolveName,
                                              .resolveAddress = resolveAddress,
                                              .addressesConfigured = addressesConfigured,
                                              .interfaceAddresses = interfaceAddresses,
                                              .interfaces = interfaces,
                                              .systemRegion = systemRegion,
                                              .readinessSource = fileReadinessSource,
                                              .watchSetCreate = makeWatchSet,
                                              .watchSetControl = watchSetControl,
                                              .watchSetWait = watchSetWait,
                                              .descriptorLimits = descriptorLimits,
                                              .setDescriptorLimits = setDescriptorLimits,
                                              .syncAll = syncFiles,
                                              .draft = draftFile,
                                              .exchange = exchangeFiles,
                                              .clone = cloneFile,
                                              .copyRange = copyFileRange,
                                              .makeMemoryFile = makeMemoryFile,
                                              .seal = sealFile};

// Installed before the program's code runs, which is the point of linking this library. A static
// constructor gives that timing, and it only stores one pointer, so it can be noexcept.
struct Install {
  Install() noexcept { base::setFileOperations(&kOperations); }
};

const Install kInstalled;
} // namespace
} // namespace desktop::files

namespace desktop::base {
bool terminalDescribes(int descriptor) { return files::files().terminalDescribes(descriptor); }
} // namespace desktop::base

namespace desktop::vfs {
SystemCallError openRoot(base::Channel &root, uint64_t &device) {
  return files::files().openRoot(root, device);
}
} // namespace desktop::vfs
