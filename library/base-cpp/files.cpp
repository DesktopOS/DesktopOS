/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#include "localsockets.h"
#include "sockets.h"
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
#include <base/pageset.h>
#include <base/process.h>
#include <base/readiness.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/signal.h>
#include <base/stats.h>
#include <base/system/debug.h>
#include <base/vfs.h>
#include <base/vmar.h>
#include <condition_variable>
#include <deque>
#include <dirent.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/name.h>
#include <limits.h>
#include <memory>
#include <mutex>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <string_view>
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

// Initial stdin, stdout and stderr slots. They are ordinary descriptors and may
// be closed or replaced by dup2(). See services/output.md.
constexpr int kStandardStreams = 3;

// The most bytes one Stream message carries in either direction, below the kernel's 64 KiB message
// limit with room for the envelope. A larger write is sent as several; a larger read asks for this
// much, which a read may always return less than.
constexpr size_t kStreamChunk = 32 * 1024;

// Maximum descriptors per process. Nothing underneath runs out; the limit exists to refuse things
// like dup2(fd, 1 << 30) rather than sizing a table for them.
constexpr int kDescriptorLimit = 4096;

bool isTerminalPath(std::string_view path) {
  return (path == "/dev/tty") || (path == "/dev/console");
}

// One open file: its pageset, where it is mapped, and the read position.
struct FileDescription {
  base::Pageset pages;
  base::Vmar reservation;
  const uint8_t *at = nullptr;

  // The file, as a blocking client any thread may call through. Reading needs only the pageset, but
  // the length is the file system's: setting it and writing back are requests to it, and another
  // description can change it, which only asking finds out (see refresh). Byte-range locks are
  // asked for through it too.
  std::unique_ptr<base::rpc::Client> transport;
  bool writable = false;

  // Whether anything was written through the mapping since the last flush, so closing an unwritten
  // descriptor sends no message.
  bool dirty = false;

  // Guards what reads, writes, seeks and length changes use and change: the position, the length,
  // the mapping, `dirty` and `modified`. Held for a copy through the mapping, so a fault there
  // waits only for this description, and across the call that allocates or sets the length.
  // Duplicates share it as they share the position.
  std::mutex lock;

  // The file's offset within the pageset, not always zero: the boot archive is one pageset holding
  // every file, each a window onto it.
  uint64_t window = 0;
  uint64_t size = 0;
  uint64_t position = 0;
  uint64_t device = 0;

  // Metadata map() returned with the pages, kept so fstat() on an open descriptor needs no second
  // message (which is why File.map returns it).
  uint64_t modified = 0;
  uint64_t inode = 0;
  bool readOnly = false;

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
};

// Process-local pipe buffer with its own lock and wait state, so a blocked pipe leaves other
// descriptors usable. Stream servers expose pipe ends to child processes.
//
// Each end reports its readiness on an event pair (see <base/readiness.h>): `watched` is what
// poll() waits on, and `owned` sets it. The bits change under `lock` with the state they describe,
// so they are never behind it.
struct PipeDescription {
  // The same size ports/zsh/launcher.cpp gives pipeline stages, so pipes from either source buffer
  // the same amount before a writer waits.
  static constexpr size_t kCapacity = 64 * 1024;

  std::mutex lock;
  std::condition_variable changed;
  std::deque<uint8_t> bytes;

  // Open descriptors on each end. A read sees end of file when the buffer is empty and no writer
  // remains; a write fails when no reader remains.
  size_t readers = 0;
  size_t writers = 0;

  // O_NONBLOCK, by end. Each end is one open file description, which its duplicates share, so the
  // flag lives here rather than in a descriptor. Changed under `lock`.
  bool nonblocking[2] = {false, false};

  // POSIX's PIPE_BUF: a nonblocking write no larger than this goes in whole or not at all.
  static constexpr size_t kAtomicWrite = 4096;

  // Indexed by end: zero for the read end and one for the write end, as a descriptor's `writer`.
  base::Event watched[2];
  base::Event owned[2];
  uint32_t published[2] = {0, 0};

  // Creates both ends' events and counts one descriptor on each. Returns an errno.
  int start() {
    for (int end = 0; end < 2; ++end) {
      EventHandle mine;
      EventHandle theirs;
      if (auto error = base::eventCreate(&mine, &theirs); error != SystemCallError::kSuccess) {
        return (error == SystemCallError::kNoMemory) ? ENOMEM : EMFILE;
      }
      owned[end] = base::Event(mine);
      watched[end] = base::Event(theirs);
    }

    std::lock_guard held(lock);
    readers = 1;
    writers = 1;
    publish();
    return 0;
  }

  // Sets each end's bits from the state. The lock must be held.
  void publish() {
    bool readable = false;
    bool writable = false;

    uint32_t bits[2] = {0, 0};
    readiness(false, &readable, &writable);
    bits[0] = (readable ? base::kReadinessReadable : 0) | (writers ? 0 : base::kReadinessHangup);
    readiness(true, &readable, &writable);
    bits[1] = (writable ? base::kReadinessWritable : 0) | (readers ? 0 : base::kReadinessHangup);

    for (int end = 0; end < 2; ++end) {
      if ((bits[end] != published[end]) && owned[end].valid()) {
        (void)owned[end].signalPeer(base::kReadinessBits, bits[end]);
        published[end] = bits[end];
      }
    }
  }

  int read(void *into, size_t count, long *transferred) {
    std::unique_lock held(lock);
    if (nonblocking[0] && bytes.empty() && writers) {
      return EAGAIN;
    }
    changed.wait(held, [this] { return !bytes.empty() || !writers; });

    auto moved = (count < bytes.size()) ? count : bytes.size();
    auto *out = static_cast<uint8_t *>(into);
    for (size_t index = 0; index < moved; ++index) {
      out[index] = bytes.front();
      bytes.pop_front();
    }

    if (moved) {
      // Room is available, so a blocked writer can continue.
      publish();
      changed.notify_all();
    }

    // Zero bytes with no writer left is end of file, not an error.
    *transferred = static_cast<long>(moved);
    return 0;
  }

  // Writes everything, or as much as a reader remains for.
  //
  // Not just what fits: POSIX requires a blocking write to return once it has written everything,
  // and writing more than the buffer holds is normal (512 KB through a 64 KB pipe waits for the
  // reader many times). A short return would look to callers like silent truncation.
  //
  // A nonblocking write takes what fits now, and fails with EAGAIN if that is nothing, or if it is
  // less than a write of up to kAtomicWrite bytes, which must not be split.
  int write(const void *from, size_t count, long *transferred) {
    const auto *in = static_cast<const uint8_t *>(from);
    size_t done = 0;

    std::unique_lock held(lock);
    if (nonblocking[1] && readers) {
      auto room = kCapacity - bytes.size();
      if (!room || ((count <= kAtomicWrite) && (room < count))) {
        return EAGAIN;
      }
      count = (count < room) ? count : room;
    }
    while (done < count) {
      changed.wait(held, [this] { return (bytes.size() < kCapacity) || !readers; });

      // No reader left. POSIX also raises SIGPIPE, but nothing here delivers unrequested signals,
      // so the error is all (as for a caller ignoring SIGPIPE anywhere). Bytes already written are
      // reported instead if there were any.
      if (!readers) {
        if (!done) {
          return EPIPE;
        }
        break;
      }

      auto room = kCapacity - bytes.size();
      auto moved = ((count - done) < room) ? (count - done) : room;
      bytes.insert(bytes.end(), in + done, in + done + moved);
      done += moved;

      publish();
      changed.notify_all();
    }

    *transferred = static_cast<long>(done);
    return 0;
  }

  // Readiness in both directions, without waiting. A pipe with no writers is readable (the read
  // returns end of file immediately), and one with no readers is writable (the write returns EPIPE
  // immediately).
  void readiness(bool writer, bool *readable, bool *writable) const {
    *readable = !writer && (!bytes.empty() || !writers);
    *writable = writer && ((bytes.size() < kCapacity) || !readers);
  }
};

// Add and remove a descriptor on one end, taking the pipe lock. Closing and dup2() call these with
// the table lock held, the only order the two are ever taken in; reads and writes take only the
// pipe lock.
inline void attachPipe(const std::shared_ptr<PipeDescription> &pipe, bool writer) {
  if (!pipe) {
    return;
  }
  std::lock_guard held(pipe->lock);
  ++(writer ? pipe->writers : pipe->readers);
  pipe->publish();
}

inline void detachPipe(const std::shared_ptr<PipeDescription> &pipe, bool writer) {
  if (!pipe) {
    return;
  }

  {
    std::lock_guard held(pipe->lock);
    auto &count = writer ? pipe->writers : pipe->readers;
    if (count) {
      --count;
    }
    pipe->publish();
  }

  // The last writer closing turns a waiting read into end of file, and the last reader closing
  // turns a waiting write into EPIPE. Both affect other threads' waits, so wake them now.
  pipe->changed.notify_all();
}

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

  // Guarded by `lock`: readdir() and seeking move the position, and setting the time changes
  // `modified`. The entries are listed once, at open.
  size_t position = 0;
  uint64_t modified = 0;
  std::mutex lock;
};

// A kernel handle behind a descriptor: the DesktopOS form of what Linux gives as a dma-buf or other
// object descriptor. Duplicates share it, and the last to close releases the handle. The rights
// are recorded because nothing can ask the kernel for a handle's rights, and duplicating it needs
// them.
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
};

// An open file description: what open() made, which every duplicate of it shares, as POSIX has
// it. The table maps descriptor numbers to these.
//
// Its own fields are set before it is placed and never change, except `slots` and `watchers`, which
// the table lock guards, so a thread holding one needs no lock to read the rest. What it points at
// synchronizes itself: a file, directory or memory description has a lock of its own, a pipe has
// its lock, devices and sockets are blocking clients any thread may call through, a local socket
// makes only system calls, and a watch set has its lock.
struct OpenFile {
  int stream = -1;

  // The open flags, reported by fcntl(F_GETFL) and recording O_APPEND.
  int flags = 0;

  std::shared_ptr<FileDescription> file;
  std::shared_ptr<DirectoryDescription> directory;
  std::shared_ptr<MemoryDescription> memory;
  std::shared_ptr<DeviceDescription> device;

  // One end of a pipe. Both ends share the object, so which end this is is recorded here.
  std::shared_ptr<PipeDescription> pipe;
  bool writer = false;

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
// None of them is taken while holding another, except a pipe's lock inside the table lock, when a
// descriptor on it is placed or closed.
class Files {
public:
  Files();

  int open(const char *path, int flags, int *descriptor);
  int openMemory(const void *bytes, size_t length, int *descriptor);
  int makePipe(int descriptors[2]);
  int wrapHandle(Handle handle, HandleRights rights, int *descriptor);
  int readHandle(int descriptor, Handle *duplicate, HandleRights *rights);

  int openAt(int directory, const char *path, int flags, int *descriptor);
  // A read that a terminal event ended returns EINTR with `signal` set to the signal it is owed as,
  // for the caller to deliver. See readFile.
  int read(int descriptor, void *buffer, size_t count, long *transferred, int *signal);
  int write(int descriptor, const void *buffer, size_t count, long *transferred);
  int readAt(int descriptor, void *buffer, size_t count, int64_t offset, long *transferred);
  int writeAt(int descriptor, const void *buffer, size_t count, int64_t offset, long *transferred);
  int seek(int descriptor, int64_t offset, int whence, int64_t *position);
  int close(int descriptor);
  int measure(int descriptor, const char *path, bool follow, base::FileInformation *into);
  int measureAt(int directory, const char *path, bool follow, base::FileInformation *into);
  int pages(int descriptor, PagesetHandle *pages, uint64_t *offset, uint64_t *size);
  int openDirectory(const char *path, int *descriptor);
  int readEntries(int descriptor, void *buffer, size_t capacity, size_t *used);
  int access(const char *path, int mode);
  int getCwd(char *buffer, size_t size);
  int chdir(const char *path);
  int fchdir(int descriptor);
  int duplicate(int descriptor, int minimum, int *copy);
  int duplicateTo(int descriptor, int copy);
  int statusFlags(int descriptor, int *flags);
  int terminalMode(int descriptor, base::TerminalSettings *mode);
  int setTerminalMode(int descriptor, const base::TerminalSettings *mode);
  int windowSize(int descriptor, uint16_t *columns, uint16_t *rows);
  int resize(int descriptor, const char *path, uint64_t length);
  int remove(int directory, const char *path, bool isDirectory);
  int makeDirectory(int directory, const char *path);
  int rename(int fromDirectory, const char *from, int toDirectory, const char *to);
  int makeLink(const char *target, int directory, const char *path);
  int sync(int descriptor);
  int setTimes(int directory, const char *path, bool follow, bool updateModified,
               uint64_t modified);
  int readLink(int directory, const char *path, void *buffer, size_t capacity, size_t *used);
  int readinessEvent(int descriptor, EventHandle *event);
  int readinessSource(int descriptor, Handle *source);
  int streamIndex(int descriptor, int *stream);
  int claimTerminalForeground(int descriptor, ChannelHandle controller);
  int releaseTerminalForeground(int descriptor);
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
  int setStatusFlags(int descriptor, int flags);
  int lock(int descriptor, struct flock *request, bool wait);
  int testLock(int descriptor, struct flock *request);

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

  // Whether a standard descriptor is a terminal. A stream that does not implement the mode query is
  // not (like ENOTTY): a pipe answers false, and a test capture implements no mode. A descriptor
  // with no given stream answers yes, since it writes to the debug port, a serial console.
  bool isTerminal(int stream);

  // Which standard stream is this process's terminal, or -1 if none.
  //
  // /dev/tty is the terminal, not descriptor zero: `command | more` gives the pager a pipe on
  // descriptor zero, while the keyboard it reads keypresses from via /dev/tty is the one it prints
  // to. Reading the pipe would return end of file forever, which more answers by redrawing its
  // prompt.
  //
  // There are no sessions, so the terminal is whichever standard stream is one. Standard input is
  // checked first, since a program reading its terminal is normally given it there.
  int terminalStream();

  // What a descriptor names, or null. Found under the table lock and used after it, so a descriptor
  // closed meanwhile only loses its number: what it named lives as long as this reference.
  std::shared_ptr<OpenFile> find(int descriptor) {
    std::lock_guard held(tableLock_);
    auto index = static_cast<size_t>(descriptor);
    if ((descriptor < 0) || (index >= descriptors_.size())) {
      return nullptr;
    }

    return descriptors_[index];
  }

  int place(std::shared_ptr<OpenFile> opened, int minimum, int *descriptor);

  // A description whose last descriptor was closed: writes a file back. Returns an errno.
  int release(const std::shared_ptr<OpenFile> &closed);

  // Tells the watch sets `closed` was registered with that its last descriptor has closed. The
  // table lock must be held, which orders this against watchSetControl adding it to another.
  static void forgetWatched(OpenFile &closed);

  // Walks to a path and maps what it names. Returns an errno.
  int locate(const char *path, FileDescription &into, bool &directory, bool followLast = true);
  int list(const char *path, DirectoryDescription &directory);
  int normalize(const char *path, std::string &normalized) const;

  // Creates a name in its parent directory, as O_CREAT and mkdir() do. Takes an already resolved
  // path, unlike makeDirectory. With `followLast`, a link at the path is followed and what it names
  // is created, as O_CREAT does for a link to a missing file.
  int create(const std::string &resolved, bool directory, bool followLast = false);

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
  // description, in this process or another, may have changed. The file's lock must be held. Asks
  // nothing for a read-only file, whose length cannot change, and keeps what it had if the file
  // system does not answer.
  void refresh(FileDescription &file);

  // Copies `count` bytes into a file at `offset`, through its mapping once the volume has allocated
  // them. The file's lock must be held. Returns an errno.
  int store(FileDescription &file, const void *buffer, size_t count, uint64_t offset);

  // Writes back what was written through a file's pages. Takes the file's lock.
  int flush(FileDescription &file);

  // normalize(), relative to a directory descriptor instead of the working directory. Absolute
  // paths and AT_FDCWD mean the working directory, as the *at() functions specify.
  int resolveAt(int directory, const char *path, std::string &normalized);
  int streamOf(int descriptor);

  // The stream behind a standard descriptor or a duplicate of one; null for a file, so terminal
  // queries on a file return ENOTTY.
  //
  // Programs asking for terminal modes or window size are asking about what they write to, so this
  // resolves the stream the way writing does. Null for a descriptor given no stream: the debug port
  // has no modes or size.
  rpc::Stream::Client *terminalFor(int descriptor) {
    auto stream = streamOf(descriptor);
    return (stream >= 0) ? streamFor(stream) : nullptr;
  }

  // The numbers and what they name. Guards descriptors_ and every OpenFile's `slots`.
  std::mutex tableLock_;

  // Guards reaching each connection below and the standard streams' answers, from reached_ to
  // streams_. Recursive, since isTerminal() resolves a standard stream while holding it.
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

  // Null for a closed number.
  std::vector<std::shared_ptr<OpenFile>> descriptors_;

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

    // Whether it is a terminal, asked once. Separate from `reached` so writing does not need the
    // answer: only isatty() and fstat() ask.
    //
    // The answer is cached, including the one given without asking for descriptors with no stream.
    // stdio chooses buffering from its first answer, so a later different answer would change
    // nothing.
    bool asked = false;
    bool terminal = false;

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
    entry->stream = stream;
    entry->slots = 1;

    // Read and write for all three: a terminal is one object read and written through the same
    // channel, and duplicates must agree. See services/terminal.md for how zsh uses this.
    entry->flags = O_RDWR;
    descriptors_[static_cast<size_t>(stream)] = std::move(entry);
  }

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
// while it waits. Returns an errno; a terminal event that ended the read is EINTR with `signal` set
// to what it is owed as.
int readFromStream(rpc::Stream::Client &stream, const base::rpc::Client &transport, void *buffer,
                   size_t count, long &read, int &signal) {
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

  switch (received.results().getEvent()) {
  case ::ReadEvent::WINDOW_CHANGED:
    signal = SIGWINCH;
    return EINTR;
  case ::ReadEvent::INTERRUPT:
    signal = SIGINT;
    return EINTR;
  case ::ReadEvent::NONE:
    break;
  }

  auto data = received.results().getData();
  if (data.size() > count) {
    return EIO;
  }

  memcpy(buffer, data.begin(), data.size());
  read = static_cast<long>(data.size());
  return 0;
}

// The terminal's mode and size. Three messages because they are three questions: what the caller
// cannot change, what it can, and the size. Each returns an errno.
int modeOfStream(rpc::Stream::Client &stream, base::TerminalSettings &mode, bool &terminal) {
  auto answered = stream.modeRequest().send().wait();
  if (!answered.ok()) {
    return EIO;
  }

  terminal = answered.results().getTerminal();
  auto reported = answered.results().getMode();
  mode.canonical = reported.getCanonical();
  mode.echo = reported.getEcho();
  mode.signals = reported.getSignals();
  mode.minimum = reported.getMinimum();
  return 0;
}

int setModeOfStream(rpc::Stream::Client &stream, const base::TerminalSettings &mode) {
  auto request = stream.setModeRequest();
  auto wanted = request.initMode();
  wanted.setCanonical(mode.canonical);
  wanted.setEcho(mode.echo);
  wanted.setSignals(mode.signals);
  wanted.setMinimum(mode.minimum);

  auto answered = request.send().wait();
  if (!answered.ok()) {
    return EIO;
  }
  return answered.results().getAccepted() ? 0 : ENOTTY;
}

int windowOfStream(rpc::Stream::Client &stream, uint16_t &columns, uint16_t &rows) {
  auto answered = stream.windowSizeRequest().send().wait();
  if (!answered.ok()) {
    return EIO;
  }

  columns = answered.results().getColumns();
  rows = answered.results().getRows();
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

int claimForegroundOfStream(rpc::Stream::Client &stream, base::Channel controller) {
  auto request = stream.claimForegroundRequest();
  request.handles.controller = std::move(controller);
  auto answered = request.send().wait();
  if (!answered.ok()) {
    return EIO;
  }
  return answered.results().getAccepted() ? 0 : ENOTTY;
}

int releaseForegroundOfStream(rpc::Stream::Client &stream) {
  auto answered = stream.releaseForegroundRequest().send().wait();
  if (!answered.ok()) {
    return EIO;
  }
  return answered.results().getAccepted() ? 0 : ENOTTY;
}

// Describes the root, which locate() handles without walking since it has no components. It must
// still report its attributes, or stat("/") gives inode zero and every comparison against it
// matches.
void describeRoot(rpc::Directory::Client &root, uint64_t device, FileDescription &into) {
  into.device = device;
  auto described = root.infoRequest().send().wait();
  if (described.ok()) {
    into.modified = described.results().getModified();
    into.readOnly = described.results().getReadOnly();
    into.inode = described.results().getInode();
  }
}

// Walks to a path, and maps what it names if it is a file. Returns an errno.
int walk(rpc::Directory::Client &root, const std::string &path, uint64_t device,
         FileDescription &into, bool &directory, bool followLast) {
  auto opened = vfs::openPath(root, path, device, followLast);
  if (!opened.ok()) {
    return (opened.status == SystemCallError::kInvalid)        ? EINVAL
           : (opened.status == SystemCallError::kTooManyLinks) ? ELOOP
                                                               : ENOENT;
  }
  into.device = opened.device;

  if (opened.stream.valid()) {
    into.stream = std::move(opened.stream);
    into.modified = opened.modified;
    into.inode = opened.inode;
    return 0;
  }

  if (opened.socket) {
    into.socket = true;
    into.modified = opened.modified;
    into.inode = opened.inode;
    return 0;
  }

  if (opened.symbolic) {
    into.symbolic = true;
    into.target = std::move(opened.target);
    into.size = into.target.size();
    into.modified = opened.modified;
    into.readOnly = opened.readOnly;
    into.inode = opened.inode;
    return 0;
  }

  if (opened.directory.valid()) {
    directory = true;

    // One more message to get the directory's modification time. The walk cannot provide it: a
    // directory's own attributes are in its parent's entry, and each component was opened by name
    // rather than listed. A backend that records nothing returns zero, and one that does not answer
    // leaves zero; neither fails the open. See Directory.info in services/filesystem.capnp.
    base::rpc::Client transport(std::move(opened.directory), rpc::Directory::kInterfaceId);
    rpc::Directory::Client asked(transport);

    auto described = asked.infoRequest().send().wait();
    if (described.ok()) {
      into.modified = described.results().getModified();
      into.readOnly = described.results().getReadOnly();
      into.inode = described.results().getInode();
    }
    return 0;
  }

  auto transport =
      std::make_unique<base::rpc::Client>(std::move(opened.file), rpc::File::kInterfaceId);
  rpc::File::Client file(*transport);
  auto placed = file.mapRequest().send().wait();

  into.transport = std::move(transport);

  if (!placed.ok()) {
    return EIO;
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
    // Mapped from the start of the pageset, not from the file's first page, so an offset in the
    // pageset is an offset in this mapping too, which reads rely on.
    into.pages = base::Pageset(placed.handles.pages.release());
    into.reservation = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(extent));

    // A writable mapping for a writable descriptor. The kernel refuses one over a handle without
    // write rights, which read-only mounts give out, so opening a file on the system volume for
    // writing fails here.
    auto protection = into.writable ? MemoryPermissions::kReadWrite : MemoryPermissions::kRead;

    into.at = reinterpret_cast<const uint8_t *>(
                  into.reservation.map(into.pages, static_cast<size_t>(extent), protection,
                                       MemoryCache::kWriteBack, 0, into.reservation.start())) +
              into.window;
  } catch (...) {
    return into.writable ? EACCES : ENOMEM;
  }

  return 0;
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

// Creating, removing and renaming a name, which are calls on the containing directory rather than
// on a path. openParent finds that directory. Returns an errno.
enum class NameChange { kCreate, kRemove, kRename };

int changeName(rpc::Directory::Client &root, uint64_t rootDevice, const std::string &path,
               NameChange operation, bool directory, const std::string &second,
               bool followLast = false) {
  auto parent = vfs::openParent(root, path, rootDevice, followLast);
  if (!parent.ok()) {
    return (parent.status == SystemCallError::kInvalid)        ? EINVAL
           : (parent.status == SystemCallError::kTooManyLinks) ? ELOOP
                                                               : ENOENT;
  }

  ParentClient in(root, std::move(parent.directory));
  auto answer = SystemCallError::kSuccess;

  if (operation == NameChange::kCreate) {
    auto request = in.held->createRequest();
    request.setName(parent.name.c_str());
    request.setDirectory(directory);

    // A file created this way is reopened later, so the handle returned here closes with the
    // response.
    answer = request.send().wait().status();
  } else if (operation == NameChange::kRemove) {
    auto request = in.held->removeRequest();
    request.setName(parent.name.c_str());
    answer = request.send().wait().status();
  } else {
    auto request = in.held->renameRequest();
    request.setName(parent.name.c_str());
    request.setTo(second.c_str());
    request.setReplace(true);
    answer = request.send().wait().status();
  }

  switch (answer) {
  case SystemCallError::kSuccess:
    return 0;
  case SystemCallError::kExists:
    return EEXIST;
  case SystemCallError::kAccessDenied:
    return EROFS;
  case SystemCallError::kNotFound:
    return ENOENT;
  case SystemCallError::kNotReady:
    return ENOTEMPTY;
  case SystemCallError::kInvalid:
    return EXDEV;
  case SystemCallError::kIllegalSequence:
    return EILSEQ;
  case SystemCallError::kNoCall:
    return ENOSYS;
  default:
    return EIO;
  }
}

int changeModified(rpc::Directory::Client &root, uint64_t rootDevice, const std::string &path,
                   bool follow, uint64_t modified) {
  auto parent = vfs::openParent(root, path, rootDevice, follow);
  if (!parent.ok()) {
    return (parent.status == SystemCallError::kInvalid)        ? EINVAL
           : (parent.status == SystemCallError::kTooManyLinks) ? ELOOP
                                                               : ENOENT;
  }

  ParentClient in(root, std::move(parent.directory));
  auto request = in.held->setModifiedRequest();
  request.setName(parent.name.c_str());
  request.setModified(modified);
  auto answer = request.send().wait().status();

  return (answer == SystemCallError::kSuccess)        ? 0
         : (answer == SystemCallError::kAccessDenied) ? EROFS
         : (answer == SystemCallError::kNotFound)     ? ENOENT
         : (answer == SystemCallError::kNoCall)       ? ENOSYS
                                                      : EIO;
}

// Sets a file's length or writes back what was written. Both are requests to the file, not its
// pages, which is why writable descriptors keep their client. Returns an errno.
int changeFile(base::rpc::Client *transport, bool flushing, uint64_t length, uint64_t &size) {
  if (!transport) {
    return EBADF;
  }

  rpc::File::Client file(*transport);
  if (flushing) {
    return file.flushRequest().send().wait().ok() ? 0 : EIO;
  }

  auto request = file.setSizeRequest();
  request.setSize(length);

  auto sized = request.send().wait();
  if (!sized.ok()) {
    return (sized.status() == SystemCallError::kAccessDenied) ? EROFS : ENOSPC;
  }

  size = sized.results().getSize();
  return 0;
}

// Prepares a range of a file for a store through its mapping: grows the file to reach it and has
// the volume allocate it, so a full volume fails here rather than as a fault in the store. Returns
// an errno.
int allocateFile(base::rpc::Client *transport, uint64_t offset, uint64_t length, uint64_t &size) {
  if (!transport) {
    return EBADF;
  }

  rpc::File::Client file(*transport);
  auto request = file.allocateRequest();
  request.setOffset(offset);
  request.setLength(length);

  auto allocated = request.send().wait();
  if (!allocated.ok()) {
    return (allocated.status() == SystemCallError::kAccessDenied) ? EROFS : ENOSPC;
  }

  size = allocated.results().getSize();
  return 0;
}

// The parent of a normalized path (what ".." names), or the root itself. Textual, since normalize()
// resolves ".." textually and this must match what a program reaches by walking the name.
std::string parentOf(const std::string &path) {
  auto slash = path.rfind('/');
  return slash ? path.substr(0, slash) : "/";
}

// A directory's inode, for one the caller is not otherwise opening. Zero if it cannot be reached or
// the backend has no inode numbers; the caller substitutes a value.
uint64_t inodeOf(rpc::Directory::Client &root, const std::string &path, uint64_t device) {
  if (path == "/") {
    auto described = root.infoRequest().send().wait();
    return described.ok() ? described.results().getInode() : uint64_t{0};
  }

  auto opened = vfs::openPath(root, path, device);
  if (!opened.ok() || !opened.directory.valid()) {
    return 0;
  }

  base::rpc::Client transport(std::move(opened.directory), rpc::Directory::kInterfaceId);
  rpc::Directory::Client asked(transport);
  auto described = asked.infoRequest().send().wait();
  return described.ok() ? described.results().getInode() : uint64_t{0};
}

// Returns an errno.
int listDirectory(rpc::Directory::Client &root, uint64_t rootDevice, const std::string &path,
                  DirectoryDescription &into) {
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Directory::Client> openedClient;
  auto *directory = &root;
  into.device = rootDevice;

  if (path != "/") {
    auto opened = vfs::openPath(root, path, rootDevice);
    if (!opened.ok() || !opened.directory.valid()) {
      return opened.ok() ? ENOTDIR : ENOENT;
    }

    into.device = opened.device;
    transport = std::make_unique<base::rpc::Client>(std::move(opened.directory),
                                                    rpc::Directory::kInterfaceId);
    openedClient = std::make_unique<rpc::Directory::Client>(*transport);
    directory = openedClient.get();
  }

  // A directory descriptor must report the same identity and attributes as stat(path). The listing
  // describes the children, so ask the directory about itself once before closing its channel.
  auto described = directory->infoRequest().send().wait();
  if (described.ok()) {
    into.modified = described.results().getModified();
    into.readOnly = described.results().getReadOnly();
    into.inode = described.results().getInode();
  }

  // The two entries every directory has and no backend records. Added here so the namespace's own
  // directories and mount points have them too, and so backends checking whether a directory is
  // empty still see it as empty.
  auto above = parentOf(path);
  auto aboveInode = into.inode;
  if (above != path) {
    aboveInode = inodeOf(root, above, rootDevice);
  }

  into.entries.push_back({".", ::Kind::DIRECTORY, into.inode});
  into.entries.push_back({"..", ::Kind::DIRECTORY, aboveInode});

  uint32_t cursor = 0;
  for (;;) {
    auto request = directory->listRequest();
    request.setCursor(cursor);
    auto result = request.send().wait();
    if (!result.ok()) {
      return EIO;
    }

    for (auto entry : result.results().getEntries()) {
      into.entries.push_back({entry.getName().cStr(), entry.getKind(), entry.getInode()});
    }
    cursor = result.results().getNext();
    if (!result.results().getMore()) {
      return 0;
    }
  }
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

int Files::locate(const char *path, FileDescription &into, bool &directory, bool followLast) {
  std::string normalized;
  if (auto error = normalize(path, normalized)) {
    return error;
  }

  if (!reach()) {
    return ENOSYS;
  }

  if (normalized == "/") {
    directory = true;
    describeRoot(*root_, rootDevice_, into);
    return 0;
  }

  return walk(*root_, normalized, rootDevice_, into, directory, followLast);
}

int Files::list(const char *path, DirectoryDescription &directory) {
  std::string normalized;
  if (auto error = normalize(path, normalized)) {
    return error;
  }
  if (!reach()) {
    return ENOSYS;
  }

  return listDirectory(*root_, rootDevice_, normalized, directory);
}

// Places a descriptor in the lowest free slot at or above `minimum`, as open() requires, which
// makes a shell's close-then-open redirection land where intended.
int Files::place(std::shared_ptr<OpenFile> opened, int minimum, int *descriptor) {
  if (minimum < 0) {
    minimum = 0;
  }
  if (minimum >= kDescriptorLimit) {
    return EMFILE;
  }

  std::lock_guard held(tableLock_);
  auto first = static_cast<size_t>(minimum);
  if (descriptors_.size() < first) {
    descriptors_.resize(first);
  }

  auto index = first;
  while ((index < descriptors_.size()) && descriptors_[index]) {
    ++index;
  }
  if (index >= static_cast<size_t>(kDescriptorLimit)) {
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
int Files::open(const char *path, int flags, int *descriptor) {
  return openAt(AT_FDCWD, path, flags, descriptor);
}

// Opens a file or directory. Walks open each directory they descend into, and fdopendir() reads
// entries from the result.
int Files::openAt(int directory, const char *path, int flags, int *descriptor) {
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

    auto stream = terminalStream();
    if (stream < 0) {
      return ENXIO;
    }

    auto opened = std::make_shared<OpenFile>();
    opened->flags = flags;
    opened->stream = stream;
    opened->path = std::move(resolved);
    return place(std::move(opened), 0, descriptor);
  }

  auto writable = (flags & O_ACCMODE) != O_RDONLY;

  auto file = std::make_shared<FileDescription>();
  file->writable = writable;

  // O_NOFOLLOW refuses a final link, and O_CREAT with O_EXCL counts one as the name existing, even
  // when what it leads to does not. Both ask about the name rather than what it leads to, so the
  // walk stops at it, unless the path is written as a directory.
  auto exclusive = (flags & O_CREAT) && (flags & O_EXCL);
  auto follow = !(flags & O_NOFOLLOW) && !exclusive;

  auto isDirectory = false;
  auto error = locate(resolved.c_str(), *file, isDirectory, follow || namesDirectory(path));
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
    auto made = create(resolved, false);
    if ((made == EEXIST) && follow) {
      made = create(resolved, false, true);
      made = (made == EEXIST) ? 0 : made;
    }
    if (made) {
      return made;
    }

    isDirectory = false;
    error = locate(resolved.c_str(), *file, isDirectory);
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

    if (auto opened = openDirectory(resolved.c_str(), descriptor)) {
      return opened;
    }

    return 0;
  }

  if (flags & O_DIRECTORY) {
    return ENOTDIR;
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
    file->position = file->size;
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

// pipe(): two descriptors over one buffer.
//
// Read end first, as pipe() reports them: descriptors[0] reads and descriptors[1] writes.
int Files::makePipe(int descriptors[2]) {
  auto shared = std::make_shared<PipeDescription>();

  auto reader = std::make_shared<OpenFile>();
  reader->flags = O_RDONLY;
  reader->pipe = shared;
  reader->writer = false;

  int read = -1;
  if (auto error = place(std::move(reader), 0, &read)) {
    return error;
  }

  auto writer = std::make_shared<OpenFile>();
  writer->flags = O_WRONLY;
  writer->pipe = shared;
  writer->writer = true;

  int written = -1;
  if (auto error = place(std::move(writer), 0, &written)) {
    // The read end is already placed, and a one-ended pipe is useless.
    close(read);
    return error;
  }

  // Counted only once both ends are placed, so the failure above leaves nothing thinking there is a
  // reader.
  if (auto error = shared->start()) {
    close(written);
    close(read);
    return error;
  }

  descriptors[0] = read;
  descriptors[1] = written;
  return 0;
}

// A descriptor holding a kernel handle, which it now owns. Neither readable nor writable: what the
// handle refers to is used through its own interface, reached by readHandle().
int Files::wrapHandle(Handle handle, HandleRights rights, int *descriptor) {
  static std::atomic<uint64_t> lastInode{0};
  auto opened = std::make_shared<OpenFile>();
  opened->flags = O_RDWR;
  opened->handle = std::make_shared<HandleDescription>(handle, rights, ++lastInode);
  return place(std::move(opened), 0, descriptor);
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

// Reading a file is just this: the pages are mapped, and touching one not yet present faults to the
// file system, holding up only this description. The file's lock must be held. Returns how many
// bytes were copied: fewer than `count` at the end of the file, and none past it.
size_t load(const FileDescription &file, void *buffer, size_t count, uint64_t offset) {
  auto left = (offset < file.size) ? file.size - offset : 0;
  auto moved = (count < left) ? count : static_cast<size_t>(left);
  if (moved) {
    memcpy(buffer, file.at + offset, moved);
  }
  return moved;
}

int Files::read(int descriptor, void *buffer, size_t count, long *transferred, int *signal) {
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

  if (entry->pipe) {
    // Reading the write end, as happens when the wrong descriptor is passed.
    if (entry->writer) {
      return EBADF;
    }
    if (!count) {
      *transferred = 0;
      return 0;
    }
    return entry->pipe->read(buffer, count, transferred);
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

    // Any of the three, in either direction: a terminal is one object read and written through the
    // same channel (zsh takes its tty from a duplicate of descriptor 0 and draws on it), so
    // direction is the caller's choice. A failed read reports the failure; a stream that has gone
    // reads as end of input.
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
    auto error = readFromStream(*client, *transport, buffer, count, read, *signal);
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
  if (file.position + count > file.size) {
    refresh(file);
  }
  auto moved = load(file, buffer, count, file.position);
  file.position += moved;
  *transferred = static_cast<long>(moved);
  return 0;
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
    if (!entry->writer) {
      return EBADF;
    }
    return entry->pipe->write(buffer, count, transferred);
  }

  auto stream = entry->stream;

  // A file: a memcpy into its pages, like reading in reverse, once the file system has allocated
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

    // O_APPEND writes at the current end of the file rather than at this descriptor's position,
    // which another description may have moved.
    if (entry->flags & O_APPEND) {
      refresh(file);
      file.position = file.size;
    }

    if (auto error = store(file, buffer, count, file.position)) {
      return error;
    }
    file.position += count;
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

int Files::store(FileDescription &file, const void *buffer, size_t count, uint64_t offset) {
  auto end = offset + count;
  if ((end < offset) || (end > 0xffffffffull)) {
    return EFBIG;
  }

  // Allocate first: the volume grows the file to reach the range, since its pages do not exist
  // until it does, and allocates space for it. A full volume is reported here as ENOSPC. Storing
  // without this would ask at the first touch of each page, and a refusal there is a fault that
  // kills the process.
  uint64_t size = 0;
  if (auto error = allocateFile(file.transport.get(), offset, count, size)) {
    return error;
  }

  if (auto failed = remap(file, size)) {
    return failed;
  }

  memcpy(const_cast<uint8_t *>(file.at) + offset, buffer, count);
  file.dirty = true;
  return 0;
}

int Files::readAt(int descriptor, void *buffer, size_t count, int64_t offset, long *transferred) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (entry->directory) {
    return EISDIR;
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
  if (from + count > file.size) {
    refresh(file);
  }
  *transferred = static_cast<long>(load(file, buffer, count, from));
  return 0;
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
  if (auto error = store(file, buffer, count, static_cast<uint64_t>(offset))) {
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
// Used when writing, when a program asks for modes or width, and by isTerminal().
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
  if (entry && (entry->pipe || entry->handle || entry->device || entry->socket || entry->local)) {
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

  int64_t from = 0;
  switch (whence) {
  case SEEK_SET:
    from = 0;
    break;
  case SEEK_CUR:
    from = static_cast<int64_t>(file.position);
    break;
  case SEEK_END:
    refresh(file);
    from = static_cast<int64_t>(file.size);
    break;
  default:
    return EINVAL;
  }

  auto reached = from + offset;
  if (reached < 0) {
    return EINVAL;
  }

  // Seeking past the end is allowed, as everywhere: reads there return nothing, and nothing is
  // written that would create a hole.
  file.position = static_cast<uint64_t>(reached);
  *position = reached;
  return 0;
}

int Files::close(int descriptor) {
  std::shared_ptr<OpenFile> closed;
  {
    std::lock_guard held(tableLock_);
    auto index = static_cast<size_t>(descriptor);
    if ((descriptor < 0) || (index >= descriptors_.size()) || !descriptors_[index]) {
      return EBADF;
    }

    closed = std::move(descriptors_[index]);
    detachPipe(closed->pipe, closed->writer);
    if (--closed->slots) {
      return 0;
    }
    forgetWatched(*closed);
  }

  // The last descriptor on the description, so a written file is written back. Duplicates share it,
  // so a close that leaves one leaves the write back to that one.
  return release(closed);
}

int Files::measure(int descriptor, const char *path, bool follow, base::FileInformation *into) {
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
    // The stream reports whether it is a terminal, so a program reading from a pipe is not told it
    // has a screen.
    if (entry->stream >= 0) {
      into->kind = isTerminal(entry->stream) ? base::FileKind::kCharacter : base::FileKind::kFifo;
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
      return 0;
    }

    if (entry->device) {
      into->kind = base::FileKind::kDevice;
      into->device = entry->device->device;
      into->modified = entry->device->modified;
      into->inode = entry->device->inode;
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

    // A handle has no bytes to measure, only an identity.
    if (entry->handle) {
      into->kind = base::FileKind::kRegular;
      into->inode = entry->handle->inode;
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
    } else if (entry->file) {
      auto &file = *entry->file;
      std::lock_guard held(file.lock);
      refresh(file);
      into->size = file.size;
      into->kind = base::FileKind::kRegular;
      into->device = file.device;
      into->modified = file.modified;
      into->readOnly = file.readOnly;
      into->inode = file.inode;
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

  FileDescription measured;
  auto directory = false;
  if (auto error = locate(resolved.c_str(), measured, directory, follow)) {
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

  auto entry = find(descriptor);
  if (entry && entry->device) {
    return ENODEV;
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

int Files::create(const std::string &resolved, bool directory, bool followLast) {
  if (!reach()) {
    return ENOSYS;
  }

  return changeName(*root_, rootDevice_, resolved, NameChange::kCreate, directory, "", followLast);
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

  return changeName(*root_, rootDevice_, resolved, NameChange::kRemove, isDirectory, "");
}

int Files::makeDirectory(int directory, const char *path) {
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

  return create(resolved, true);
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

  // Within one directory only. Moves across directories return EXDEV, which callers already handle
  // (it is what moves between file systems return) by copying and removing. The two names may reach
  // the directory by different paths, as /Home/x and the volume's own path to it do, so parents
  // named differently are compared with their links resolved.
  auto sourceSlash = source.rfind('/');
  auto destinationSlash = destination.rfind('/');
  if ((sourceSlash == std::string::npos) || (destinationSlash == std::string::npos)) {
    return EXDEV;
  }
  auto sourceParent = sourceSlash ? source.substr(0, sourceSlash) : std::string("/");
  auto destinationParent =
      destinationSlash ? destination.substr(0, destinationSlash) : std::string("/");
  if (sourceParent != destinationParent) {
    char sourceResolved[PATH_MAX];
    char destinationResolved[PATH_MAX];
    if (!::realpath(sourceParent.c_str(), sourceResolved) ||
        !::realpath(destinationParent.c_str(), destinationResolved) ||
        strcmp(sourceResolved, destinationResolved)) {
      return EXDEV;
    }
  }

  if (source == destination) {
    return 0;
  }

  auto name = destination.substr(destinationSlash + 1);
  if (name.empty()) {
    return EINVAL;
  }

  auto error = changeName(*root_, rootDevice_, source, NameChange::kRename, false, name);

  // The directory service replaces a destination of the same kind atomically, as POSIX rename()
  // does, so nothing sees it missing in between. Editors and the settings library rely on this:
  // write FILE.tmp completely, then rename it over FILE. kInvalid (reported by changeName as EXDEV)
  // means the destination is the other kind.
  if (error == EXDEV) {
    FileDescription sourceDescription;
    auto sourceDirectory = false;
    if (auto found = locate(source.c_str(), sourceDescription, sourceDirectory, false)) {
      return found;
    }
    return sourceDirectory ? ENOTDIR : EISDIR;
  }
  return error;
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
                                                               : ENOENT;
  }

  ParentClient in(*root_, std::move(parent.directory));
  auto request = in.held->createLinkRequest();
  request.setName(parent.name.c_str());
  request.setTarget(target);

  switch (request.send().wait().status()) {
  case SystemCallError::kSuccess:
    return 0;
  case SystemCallError::kExists:
    return EEXIST;
  case SystemCallError::kAccessDenied:
    return EROFS;
  case SystemCallError::kNotFound:
    return ENOENT;
  case SystemCallError::kIllegalSequence:
    return EILSEQ;
  case SystemCallError::kOutOfBounds:
    return ENAMETOOLONG;

  // A file system with no links, which POSIX reports this way.
  case SystemCallError::kNoCall:
    return EPERM;
  default:
    return EIO;
  }
}

int Files::setLength(FileDescription &file, uint64_t length) {
  if (!file.writable) {
    return EBADF;
  }

  std::lock_guard held(file.lock);
  uint64_t size = 0;
  if (auto error = changeFile(file.transport.get(), false, length, size)) {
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

void Files::refresh(FileDescription &file) {
  if (file.readOnly || !file.transport) {
    return;
  }

  rpc::File::Client client(*file.transport);
  auto described = client.infoRequest().send().wait();
  if (!described.ok()) {
    return;
  }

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
    from = static_cast<int64_t>((request.l_whence == SEEK_END) ? file.size : file.position);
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

  rpc::File::Client client(*file.transport);
  auto request = client.openLocksRequest();
  request.setProcess(static_cast<uint64_t>(getpid()));
  auto opened = request.send().wait();
  if (!opened.ok()) {
    return ENOLCK;
  }

  auto made = std::make_shared<LockOwner>();
  made->device = file.device;
  made->inode = file.inode;
  made->transport = std::make_unique<base::rpc::Client>(opened.handles.locks.take(),
                                                        rpc::FileLocks::kInterfaceId);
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
    for (const auto &entry : descriptors_) {
      if (entry && entry->file && same(*entry->file)) {
        return;
      }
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

  // With `wait`, the reply comes once nothing is in the way, which holds up only this thread.
  rpc::FileLocks::Client client(*owner->transport);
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

int Files::flush(FileDescription &file) {
  if (!file.writable) {
    return 0;
  }

  std::lock_guard held(file.lock);
  if (!file.dirty) {
    return 0;
  }

  uint64_t size = 0;
  auto error = changeFile(file.transport.get(), true, 0, size);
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
    if (!entry || !entry->file) {
      return EBADF;
    }

    return setLength(*entry->file, length);
  }

  // By path (truncate() rather than ftruncate()): open, resize, close, since only the file system
  // can shorten a file and reaching it requires opening it.
  int opened = -1;
  if (auto error = open(path, O_WRONLY, &opened)) {
    return error;
  }

  auto error = resize(opened, nullptr, length);
  close(opened);
  return error;
}

int Files::sync(int descriptor) {
  if (streamOf(descriptor) >= 0) {
    return 0;
  }

  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }

  if (!entry->file) {
    return 0;
  }

  return flush(*entry->file);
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
        for (const auto &entry : descriptors_) {
          if (entry && (entry->path == resolved)) {
            named.push_back(entry);
          }
        }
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

int Files::openDirectory(const char *path, int *descriptor) {
  auto directory = std::make_shared<DirectoryDescription>();
  if (auto error = list(path, *directory)) {
    return error;
  }

  auto opened = std::make_shared<OpenFile>();
  opened->directory = std::move(directory);
  normalize(path, opened->path);
  return place(std::move(opened), 0, descriptor);
}

int Files::measureAt(int directory, const char *path, bool follow, base::FileInformation *into) {
  std::string resolved;
  if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }

  return measure(-1, resolved.c_str(), follow || namesDirectory(path), into);
}

int Files::readLink(int directory, const char *path, void *buffer, size_t capacity, size_t *used) {
  std::string resolved;
  if (auto error = resolveAt(directory, path, resolved)) {
    return error;
  }

  FileDescription found;
  auto isDirectory = false;
  if (auto error = locate(resolved.c_str(), found, isDirectory, namesDirectory(path))) {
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

    auto *record = reinterpret_cast<struct dirent *>(bytes + written);
    memset(record, 0, recordSize);
    record->d_ino = static_cast<ino_t>(source.inode ? source.inode : directory.position + 1);
    record->d_off = static_cast<off_t>(directory.position + 1);
    record->d_reclen = static_cast<reclen_t>(recordSize);
    record->d_type = (source.kind == ::Kind::DIRECTORY) ? DT_DIR
                     : (source.kind == ::Kind::SYMLINK) ? DT_LNK
                     : (source.kind == ::Kind::STREAM)  ? DT_CHR
                     : (source.kind == ::Kind::SOCKET)  ? DT_SOCK
                                                        : DT_REG;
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

  std::string resolved;
  if (auto error = normalize(path, resolved)) {
    return error;
  }
  if (isTerminalPath(resolved)) {
    return 0;
  }

  FileDescription found;
  bool directory = false;
  if (auto error = locate(resolved.c_str(), found, directory)) {
    return error;
  }

  // Everything reachable is readable and executable, so X_OK only checks existence until file
  // permissions exist. W_OK follows the entry's read-only flag, which also reflects a read-only
  // mount.
  return ((mode & W_OK) && found.readOnly) ? EROFS : 0;
}

// The working directory with its symbolic links resolved, as POSIX's getcwd() reports the
// directory itself rather than a name for it: /Home/repo is /Volumes/Data/Home/repo. Programs such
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

  // Counted before the number exists, so a close of it racing this detaches only what was attached.
  auto pipe = source->pipe;
  auto writer = source->writer;
  attachPipe(pipe, writer);
  if (auto error = place(std::move(source), minimum, copy)) {
    detachPipe(pipe, writer);
    return error;
  }
  return 0;
}

// Like duplicate, onto a chosen number rather than the lowest free one: dup2(). This is how shells
// redirect: open the file, place it where the command will look, then restore what was saved.
int Files::duplicateTo(int descriptor, int copy) {
  if ((copy < 0) || (copy >= kDescriptorLimit)) {
    return EBADF;
  }

  std::shared_ptr<OpenFile> replaced;
  {
    std::lock_guard held(tableLock_);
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
      detachPipe(replaced->pipe, replaced->writer);
      if (--replaced->slots) {
        replaced.reset();
      } else {
        forgetWatched(*replaced);
      }
    }

    auto &source = descriptors_[from];
    attachPipe(source->pipe, source->writer);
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
      (entry->local && entry->local->nonblocking)) {
    *flags |= O_NONBLOCK;
  }
  if (entry->pipe) {
    std::lock_guard held(entry->pipe->lock);
    if (entry->pipe->nonblocking[entry->writer ? 1 : 0]) {
      *flags |= O_NONBLOCK;
    }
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
    std::lock_guard held(entry->pipe->lock);
    entry->pipe->nonblocking[entry->writer ? 1 : 0] = (flags & O_NONBLOCK) != 0;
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

// Gives the file system holding the name one end of a new channel, which connections come down.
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

  switch (request.send().wait().status()) {
  case SystemCallError::kSuccess:
    return socket.listenOn(std::move(pair.first), ChannelRights::kAll);
  case SystemCallError::kExists:
    return EADDRINUSE;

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
// later.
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

  switch (request.send().wait().status()) {
  case SystemCallError::kSuccess:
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

// Local sockets and handle descriptors can be passed; each travels as one handle at most. Anything
// else is refused rather than sent as something it is not. See services/local-sockets.md#passing.
int Files::passDescriptor(int descriptor, PassedDescriptor &into) {
  auto entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (entry->local) {
    return entry->local->pass(into);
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
    return 0;
  }
  return EOPNOTSUPP;
}

int Files::placePassed(PassedDescriptor &&passed, int *descriptor) {
  if (passed.kind == PassedDescriptor::Kind::kHandle) {
    if (!passed.handle.isValid()) {
      return EINVAL;
    }
    auto rights = passed.rights;
    return wrapHandle(passed.release(), rights, descriptor);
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
  return placeLocal(std::move(socket), 0, descriptor);
}

bool Files::isTerminal(int stream) {
  if ((stream < 0) || (stream >= kStandardStreams)) {
    return false;
  }

  // Held across the question, asked once per stream.
  std::lock_guard held(connectLock_);
  auto &cached = streams_[stream];
  if (cached.asked) {
    return cached.terminal;
  }

  cached.asked = true;
  if (auto *client = streamFor(stream)) {
    base::TerminalSettings settings;
    auto terminal = false;
    auto error = modeOfStream(*client, settings, terminal);
    cached.terminal = !error && terminal;
    return cached.terminal;
  }

  // No stream was given, so this descriptor writes to the debug port, a serial console. Answering
  // yes keeps stdio's output line buffered there, so a program that fails still leaves its last
  // lines.
  cached.terminal = !givenChannelFor(stream).isValid();
  return cached.terminal;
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
  auto *client = terminalFor(descriptor);
  if (!client) {
    return ENOTTY;
  }

  bool terminal = false;
  if (auto error = modeOfStream(*client, *mode, terminal)) {
    return error;
  }
  return terminal ? 0 : ENOTTY;
}

int Files::setTerminalMode(int descriptor, const base::TerminalSettings *mode) {
  auto *client = terminalFor(descriptor);
  if (!client) {
    return ENOTTY;
  }

  return setModeOfStream(*client, *mode);
}

int Files::windowSize(int descriptor, uint16_t *columns, uint16_t *rows) {
  auto *client = terminalFor(descriptor);
  if (!client) {
    return ENOTTY;
  }

  return windowOfStream(*client, *columns, *rows);
}

int Files::claimTerminalForeground(int descriptor, ChannelHandle controller) {
  auto stream = streamOf(descriptor);
  if ((stream < 0) || !isTerminal(stream)) {
    (void)base::handleClose(controller);
    return ENOTTY;
  }

  auto *client = streamFor(stream);
  if (!client) {
    (void)base::handleClose(controller);
    return EIO;
  }

  return claimForegroundOfStream(*client, base::Channel(controller));
}

int Files::releaseTerminalForeground(int descriptor) {
  auto stream = streamOf(descriptor);
  if ((stream < 0) || !isTerminal(stream)) {
    return ENOTTY;
  }

  auto *client = streamFor(stream);
  if (!client) {
    return EIO;
  }

  return releaseForegroundOfStream(*client);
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
      source = entry->pipe->watched[entry->writer ? 1 : 0];
    } else if (entry->socket) {
      source = entry->socket->data()->event();
    } else if (!entry->file && !entry->memory && !entry->device) {
      return ENOSYS;
    }
  }

  // Regular files never wait, nor do devices or a stream with no event. End of file counts as
  // readable, since the read reporting it completes immediately.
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
    auto index = static_cast<size_t>(descriptor);
    if ((index >= descriptors_.size()) || (descriptors_[index] != target)) {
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

int removePath(int directory, const char *path, bool isDirectory) {
  return files().remove(directory, path, isDirectory);
}

int makeDirectoryAt(int directory, const char *path) {
  return files().makeDirectory(directory, path);
}

int renamePath(int fromDirectory, const char *from, int toDirectory, const char *to) {
  return files().rename(fromDirectory, from, toDirectory, to);
}

int makeLinkAt(const char *target, int directory, const char *path) {
  return files().makeLink(target, directory, path);
}
int syncFile(int descriptor) { return files().sync(descriptor); }

int setFileTimes(int directory, const char *path, bool follow, bool updateModified,
                 uint64_t modified) {
  return files().setTimes(directory, path, follow, updateModified, modified);
}

int openFile(const char *path, int flags, int *descriptor) {
  return files().open(path, flags, descriptor);
}

int openMemoryFile(const void *bytes, size_t length, int *descriptor) {
  return files().openMemory(bytes, length, descriptor);
}
int openFileAt(int directory, const char *path, int flags, int *descriptor) {
  return files().openAt(directory, path, flags, descriptor);
}

int readFile(int descriptor, void *buffer, size_t count, long *transferred) {
  int signal = 0;
  auto error = files().read(descriptor, buffer, count, transferred, &signal);

  // A terminal event is delivered here rather than where the read ended, since the handler is the
  // program's own code and may call back into this table: zsh's SIGWINCH handler asks for the
  // window size at once. This is synchronous read handling, not asynchronous signal delivery.
  if ((error == EINTR) && signal) {
    base::deliverSignal(signal);
  }
  return error;
}

int writeFile(int descriptor, const void *buffer, size_t count, long *transferred) {
  return files().write(descriptor, buffer, count, transferred);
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

int makePipe(int descriptors[2]) { return files().makePipe(descriptors); }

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

int accessPath(const char *path, int mode) { return files().access(path, mode); }
int getCwd(char *buffer, size_t size) { return files().getCwd(buffer, size); }
int changeDirectory(const char *path) { return files().chdir(path); }
int changeDirectoryTo(int descriptor) { return files().fchdir(descriptor); }
int duplicateFile(int descriptor, int minimum, int *copy) {
  return files().duplicate(descriptor, minimum, copy);
}
int duplicateFileTo(int descriptor, int copy) { return files().duplicateTo(descriptor, copy); }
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
int claimTerminalForeground(int descriptor, ChannelHandle controller) {
  return files().claimTerminalForeground(descriptor, controller);
}
int releaseTerminalForeground(int descriptor) {
  return files().releaseTerminalForeground(descriptor);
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
    if (auto error = local->accept(connection, rights)) {
      return error;
    }

    auto connected = std::make_shared<LocalSocket>(local->type());
    (void)connected->attach(std::move(connection), rights, {});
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

int readableBytes(int descriptor, int *bytes) {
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
                                              .statusFlags = fileStatusFlags,
                                              .resize = resizeFile,
                                              .remove = removePath,
                                              .makeDirectory = makeDirectoryAt,
                                              .rename = renamePath,
                                              .makeLink = makeLinkAt,
                                              .sync = syncFile,
                                              .setTimes = setFileTimes,
                                              .terminalMode = terminalMode,
                                              .setTerminalMode = setTerminalMode,
                                              .windowSize = terminalWindowSize,
                                              .readLink = readLink,
                                              .readinessEvent = fileReadinessEvent,
                                              .streamIndex = fileStreamIndex,
                                              .claimTerminalForeground = claimTerminalForeground,
                                              .releaseTerminalForeground =
                                                  releaseTerminalForeground,
                                              .space = fileSpace,
                                              .pipe = makePipe,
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
                                              .readableBytes = readableBytes,
                                              .resolveName = resolveName,
                                              .resolveAddress = resolveAddress,
                                              .addressesConfigured = addressesConfigured,
                                              .interfaceAddresses = interfaceAddresses,
                                              .systemZone = systemZone,
                                              .readinessSource = fileReadinessSource,
                                              .watchSetCreate = makeWatchSet,
                                              .watchSetControl = watchSetControl,
                                              .watchSetWait = watchSetWait};

// Installed before the program's code runs, which is the point of linking this library. A static
// constructor gives that timing, and it only stores one pointer, so it can be noexcept.
struct Install {
  Install() noexcept { base::setFileOperations(&kOperations); }
};

const Install kInstalled;
} // namespace
} // namespace desktop::files

namespace desktop::vfs {
SystemCallError openRoot(base::Channel &root, uint64_t &device) {
  return files::files().openRoot(root, device);
}
} // namespace desktop::vfs
