/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#include "sockets.h"

#include <terminal.capnp.h>
#include <terminal.rpc.h>

#include <abi-bits/errno.h>
#include <abi-bits/fcntl.h>
#include <abi-bits/seek-whence.h>
#include <algorithm>
#include <base/event.h>
#include <base/executor.h>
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
#include <base/system/futex.h>
#include <base/vfs.h>
#include <base/vmar.h>
#include <condition_variable>
#include <deque>
#include <dirent.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <limits.h>
#include <limits>
#include <memory>
#include <mutex>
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

  // The channel the file was opened on, kept only for writable descriptors.
  //
  // Readers only need the pageset. Writers also need the file: setting the length and writing back
  // are requests to the file system, not operations on pages.
  base::Channel channel;
  bool writable = false;

  // Whether anything was written through the mapping since the last flush, so closing an unwritten
  // descriptor sends no message.
  bool dirty = false;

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
};

// A descriptor over a fixed run of caller-supplied bytes, read once.
//
// This is what a here-document needs. Upstream zsh writes a temporary file, opens and unlinks it,
// which needs a writable temporary directory and a removed file that stays readable;
// Directory.remove frees the blocks, so that does not work here.
struct MemoryDescription {
  std::vector<uint8_t> bytes;
  uint64_t position = 0;
};

// A device: a name in /dev that opened as a Stream rather than a File. Reads and writes are
// messages, as for a standard stream, but it is never a terminal and has no readiness event, so it
// is always ready. See services/files.md#devices.
//
// Destroyed with the table lock and executor held, as every descriptor is, which closes the channel
// and tells the device's service the caller has gone.
struct DeviceDescription {
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Stream::Client> client;

  // What stat() reports, from the walk, since a Stream cannot describe itself.
  uint64_t device = 0;
  uint64_t modified = 0;
  uint64_t inode = 0;
};

// Process-local pipe buffer with its own lock and wait state. Descriptor lookup
// releases the table lock before waiting, so a blocked pipe leaves other descriptors
// usable. Stream servers expose pipe ends to child processes.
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

// Add and remove a descriptor on one end. Called with the table lock held, taking the pipe lock
// inside it, the only order these locks are ever taken in; reads and writes take only the pipe
// lock, after releasing the table lock.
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
  size_t position = 0;
  uint64_t device = 0;
  uint64_t modified = 0;
  uint64_t inode = 0;
  bool readOnly = false;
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

struct Descriptor {
  bool open = false;
  int stream = -1;

  // The open flags, reported by fcntl(F_GETFL) and recording O_APPEND. Shared by duplicates, like
  // the position.
  int flags = 0;

  std::shared_ptr<FileDescription> file;
  std::shared_ptr<DirectoryDescription> directory;
  std::shared_ptr<MemoryDescription> memory;
  std::shared_ptr<DeviceDescription> device;

  // One end of a pipe. Both ends share the object, so which end this is is recorded here and copied
  // by duplicates.
  std::shared_ptr<PipeDescription> pipe;
  bool writer = false;

  std::shared_ptr<HandleDescription> handle;

  // A socket. Its control side is only used under the table lock; its data side is shared with
  // threads sending and receiving outside it. See sockets.h.
  std::shared_ptr<SocketControl> socket;

  // The canonical path this was opened as, which enables openat() and fstatat().
  //
  // A path rather than a handle because the namespace resolves one component per message from a
  // Directory capability, and a descriptor does not keep its channel (see FileDescription).
  // Re-walking from the root costs a message per component, the same as any walk. If this becomes
  // slow, keeping the directory channel open is the fix; it changes what a descriptor stores, not
  // what openat() means.
  std::string path;
};

// One read of a standard stream, started under the table lock and waited for without it. The
// service holds the call until input arrives, which may be never, so other threads' descriptor
// operations must not wait for it.
struct StreamRead {
  bool started = false;
  long read = 0;
  int error = EIO;
  // A terminal event that ended the read, owed to the program as a signal. See Files::read.
  int signal = 0;

  // Set last, by the read's task on whichever thread is driving the executor. The reader may return
  // as soon as it sees this, so nothing touches the read afterwards.
  int done = 0;

  bool finished() const { return __atomic_load_n(&done, __ATOMIC_ACQUIRE); }
};

// Everything the process holds for its descriptors.
//
// Uses its own executor rather than the program's. System dependencies are synchronous calls from
// inside the C library, so each message must be waited for immediately; this runs its own loop, on
// its own port, so it takes nothing from a program running its own executor.
//
// The executor is driven by one thread at a time, which is not always the one holding the table
// lock. Every entry point that takes the lock also takes the executor (see Entry), and so does a
// stream read waiting without the lock (awaitRead()). A reader driving it steps down when another
// thread asks, which a user packet on the executor's port tells it, and takes it back once nothing
// else wants it. A task finishing on another thread's turn is found by its own thread rather than
// stopping that thread's loop: see finishRead().
class Files {
public:
  Files();

  // Takes the executor for a thread holding the table lock, waiting for a reader driving it to step
  // down, and gives it back.
  void takeExecutor();
  void giveExecutor();

  // Drives the executor without the table lock until `read` ends, stepping down whenever another
  // thread asks to take it.
  void awaitRead(StreamRead &read);

  // Ends `read`, on the thread driving the executor. Stops the loop only if that thread is the
  // reader's own.
  void finishRead(StreamRead &read);

  int open(const char *path, int flags, int *descriptor);
  int openMemory(const void *bytes, size_t length, int *descriptor);
  int makePipe(int descriptors[2]);
  int wrapHandle(Handle handle, HandleRights rights, int *descriptor);
  int readHandle(int descriptor, Handle *duplicate, HandleRights *rights);

  // The pipe behind a descriptor, or null. Returned so waiting can happen after releasing the table
  // lock; see PipeDescription.
  std::shared_ptr<PipeDescription> pipeFor(int descriptor, bool *writer);
  int openAt(int directory, const char *path, int flags, int *descriptor);
  // A stream read is started rather than finished: `stream.started` is set and the caller waits
  // for it with awaitRead() after releasing the table lock. See readFile.
  int read(int descriptor, void *buffer, size_t count, long *transferred, StreamRead &stream);
  int write(int descriptor, const void *buffer, size_t count, long *transferred);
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
  int sync(int descriptor);
  int setTimes(int directory, const char *path, bool follow, bool updateModified,
               uint64_t modified);
  int readLink(int directory, const char *path, void *buffer, size_t capacity, size_t *used);
  int readinessEvent(int descriptor, EventHandle *event);
  int streamIndex(int descriptor, int *stream);
  int claimTerminalForeground(int descriptor, ChannelHandle controller);
  int releaseTerminalForeground(int descriptor);
  int space(int descriptor, const char *path, base::FileSpace *into);

  int makeSocket(int family, int type, int protocol, int *descriptor);
  // Places an accepted socket, nonblocking if `flags` has SOCK_NONBLOCK.
  int placeSocket(std::shared_ptr<SocketControl> socket, int flags, int *descriptor);

  // The socket behind a descriptor: EBADF if closed, ENOTSOCK if not a socket.
  int socketFor(int descriptor, SocketControl **socket);
  std::shared_ptr<SocketData> socketDataFor(int descriptor);
  int setStatusFlags(int descriptor, int flags);

  // A second channel to the root open() walks from. See desktop::vfs::openRoot.
  SystemCallError openRoot(base::Channel &root, uint64_t &device);

private:
  // Connects to the namespace on first need rather than at startup: opening it starts the whole
  // storage stack, which a program that never opens a file should not pay for.
  bool reach();

  // Connects to the terminal on first use. Independent of reach(): a program that only prints never
  // opens the namespace, and one that only reads files never opens the terminal.
  bool reachTerminal();

  // Where one of the standard descriptors writes: the stream this process was given, or the
  // terminal if none.
  rpc::Stream::Client *streamFor(int descriptor);

  // The stream this process was given for a standard descriptor, without opening anything.
  // isTerminal() uses it, so deciding how to buffer never opens a terminal.
  rpc::Stream::Client *givenStreamFor(int descriptor);

  // The channel this process was created with for a standard descriptor; invalid if none was given.
  static ChannelHandle givenChannelFor(int descriptor);

  // Writes to a stream, a standard one or a device. Returns an errno.
  int writeStream(rpc::Stream::Client &client, const void *buffer, size_t count, long *transferred);

  // The transport behind what streamFor() resolved: the descriptor's own stream, or the terminal's.
  // Used to tell whether a failed call means the far end has gone.
  base::rpc::Client *transportFor(int stream);

  // Whether a standard descriptor is a terminal. A stream that does not implement the mode query is
  // not (like ENOTTY): a pipe answers false, and a test capture implements no mode. A descriptor
  // with no given stream answers yes without opening anything, since it writes to the terminal or
  // debug port, both terminals.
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

  Descriptor *find(int descriptor) {
    auto index = static_cast<size_t>(descriptor);
    if ((descriptor < 0) || (index >= descriptors_.size()) || !descriptors_[index].open) {
      return nullptr;
    }

    return &descriptors_[index];
  }

  int place(Descriptor opened, int minimum, int *descriptor);

  // Walks to a path and maps what it names. Returns an errno.
  int locate(const char *path, FileDescription &into, bool &directory, bool followLast = true);
  int list(const char *path, DirectoryDescription &directory);
  int normalize(const char *path, std::string &normalized) const;

  // Creates a name in its parent directory, as O_CREAT and mkdir() do. Takes an already resolved
  // path, unlike makeDirectory.
  int create(const std::string &resolved, bool directory);

  // Sets a file's length, remapping if it grew past its pages. A mapping keeps its window, so
  // reaching the new part means mapping again.
  int setLength(FileDescription &file, uint64_t length);

  // Records a file's new length, remapping it if it grew past its mapping.
  int remap(FileDescription &file, uint64_t size);

  // Writes back what was written through a file's pages.
  int flush(FileDescription &file);

  // normalize(), relative to a directory descriptor instead of the working directory. Absolute
  // paths and AT_FDCWD mean the working directory, as the *at() functions specify.
  int resolveAt(int directory, const char *path, std::string &normalized);
  int streamOf(int descriptor);

  // The stream behind a standard descriptor or a duplicate of one; null for a file, so terminal
  // queries on a file return ENOTTY.
  //
  // Programs asking for terminal modes or window size are asking about what they write to, so this
  // resolves the terminal the way writing does. isTerminal() must not open it.
  rpc::Stream::Client *terminalFor(int descriptor) {
    auto stream = streamOf(descriptor);
    return (stream >= 0) ? streamFor(stream) : nullptr;
  }

  // A user packet's key on the executor's port, asking a reader driving it to step down.
  static constexpr uintptr_t kStepDown = 1;

  // Ends the loop of a reader driving the executor when another thread asks for it. Packets reach
  // whoever is driving, so one arriving on a turn under the table lock is ignored.
  static void stepDown(const PortPacket &packet);

  base::Executor executor_;

  // Who drives the executor. Guards the fields below it, up to epoch_.
  std::mutex turnLock_;
  bool driving_ = false;
  // Threads holding the table lock and waiting to drive. Readers waiting to drive yield to them.
  uint32_t wanted_ = 0;
  // Whether a step-down packet has been sent since the executor last changed hands, so a burst of
  // requests sends one.
  bool asked_ = false;
  // Threads waiting on epoch_, so giving the executor back costs nothing when nobody waits.
  uint32_t waiting_ = 0;

  // Changed whenever the executor is given back or a read ends, which is what a waiting thread
  // waits for.
  int epoch_ = 0;

  // The read whose thread is driving, or null for a thread holding the table lock. Used only by the
  // driving thread.
  StreamRead *reading_ = nullptr;

  bool reached_ = false;

  // Opened on the first socket().
  NetworkConnection network_{executor_};

  std::unique_ptr<base::rpc::Client> namespaceTransport_;
  std::unique_ptr<base::rpc::Client> rootTransport_;
  std::unique_ptr<rpc::Directory::Client> root_;
  uint64_t rootDevice_ = 0;

  // Stored by pointer and never moved, since mappings handed out refer to the pageset held here.
  std::vector<Descriptor> descriptors_;
  std::string cwd_ = "/";

  bool terminalReached_ = false;
  std::unique_ptr<base::rpc::Client> terminalTransport_;
  std::unique_ptr<rpc::Stream::Client> terminal_;

  // The standard descriptors, resolved on first use.
  //
  // `client` is what writes use and is not always owned: a descriptor given its own stream owns the
  // two members below, while one that fell back to the terminal points at the shared terminal
  // client. Resolving once avoids querying the service registry on every write.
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
  };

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
    auto &entry = descriptors_[static_cast<size_t>(stream)];
    entry.open = true;
    entry.stream = stream;

    // Read and write for all three: a terminal is one object read and written through the same
    // channel, and duplicates must agree. See services/terminal.md for how zsh uses this.
    entry.flags = O_RDWR;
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
  // Created on first use, so a program linking this library but never opening a file creates no
  // port or executor.
  //
  // Never destroyed: mlibc's exit flushes stdio after static destructors have run, and that flush
  // writes through this. Exiting closes every handle it holds.
  [[clang::no_destroy]] static Files instance;
  return instance;
}

// Serializes the descriptor table at FileOperations entry points. Internal Files methods may call
// each other without recursively taking this lock. Pipe, socket and stream waits happen without it
// so another descriptor operation can make progress.
std::mutex &tableLock() {
  static std::mutex lock;
  return lock;
}

// The table lock and the executor, which is what an entry point takes when it may send a message,
// start or stop a transport, or drop the last reference to something holding one. Only the lookups
// that hand a pipe or a socket's data side to a wait outside the lock take the table lock alone.
class Entry {
public:
  Entry() : held_(tableLock()) { files().takeExecutor(); }
  ~Entry() { files().giveExecutor(); }
  Entry(const Entry &) = delete;
  Entry &operator=(const Entry &) = delete;

private:
  std::lock_guard<std::mutex> held_;
};

void Files::takeExecutor() {
  auto ask = false;
  {
    std::lock_guard held(turnLock_);
    if (!driving_) {
      driving_ = true;
      asked_ = false;
      return;
    }

    ++wanted_;
    ask = !std::exchange(asked_, true);
  }

  // Only a reader drives while this thread holds the table lock, and it is either in its loop,
  // where the packet ends the wait, or about to check wanted_ before entering it.
  if (ask) {
    PortPacket packet{};
    packet.key = kStepDown;
    packet.type = PortPacket::Type::kUser;
    if (auto status = base::portSend(executor_.port(), &packet);
        status != SystemCallError::kSuccess) {
      base::logError("Asking a stream reader for the file executor failed with %ld.",
                     static_cast<long>(status));
      std::terminate();
    }
  }

  for (;;) {
    // Read first, so a change after the check below ends the wait.
    auto epoch = __atomic_load_n(&epoch_, __ATOMIC_ACQUIRE);
    {
      std::lock_guard held(turnLock_);
      if (!driving_) {
        driving_ = true;
        asked_ = false;
        --wanted_;
        return;
      }
      ++waiting_;
    }

    base::futexWait(&epoch_, epoch, -1);

    std::lock_guard held(turnLock_);
    --waiting_;
  }
}

void Files::giveExecutor() {
  auto waiting = false;
  {
    std::lock_guard held(turnLock_);
    driving_ = false;
    waiting = waiting_ != 0;
  }

  if (waiting) {
    __atomic_fetch_add(&epoch_, 1, __ATOMIC_RELEASE);
    base::futexWake(&epoch_, std::numeric_limits<size_t>::max());
  }
}

void Files::stepDown(const PortPacket &packet) {
  if ((packet.type != PortPacket::Type::kUser) || (packet.key != kStepDown)) {
    return;
  }

  auto &owner = files();
  if (owner.reading_) {
    owner.executor_.stop();
  }
}

void Files::awaitRead(StreamRead &read) {
  for (;;) {
    auto epoch = __atomic_load_n(&epoch_, __ATOMIC_ACQUIRE);
    if (read.finished()) {
      return;
    }

    // Taken only when no thread holding the table lock wants it, so one that asked is not overtaken
    // by the reader it asked.
    auto leading = false;
    {
      std::lock_guard held(turnLock_);
      if (!driving_ && !wanted_) {
        driving_ = true;
        asked_ = false;
        leading = true;
      } else {
        ++waiting_;
      }
    }

    if (!leading) {
      base::futexWait(&epoch_, epoch, -1);
      std::lock_guard held(turnLock_);
      --waiting_;
      continue;
    }

    reading_ = &read;
    while (!read.finished()) {
      {
        std::lock_guard held(turnLock_);
        if (wanted_) {
          break;
        }
      }
      executor_.run(stepDown);
    }
    reading_ = nullptr;

    giveExecutor();
  }
}

void Files::finishRead(StreamRead &read) {
  auto mine = reading_ == &read;
  __atomic_store_n(&read.done, 1, __ATOMIC_RELEASE);
  if (mine) {
    executor_.stop();
    return;
  }

  // The reader is waiting for its turn or for this. Wake every waiter, since the reader cannot be
  // told apart from the others.
  __atomic_fetch_add(&epoch_, 1, __ATOMIC_RELEASE);
  base::futexWake(&epoch_, std::numeric_limits<size_t>::max());
}

// Finds the namespace's channel, the only non-file message this library sends.
base::Task reachNamespace(base::Executor &executor, base::Channel &found) {
  auto opened = co_await base::openService(executor, "vfs");
  if (opened.ok()) {
    found = opened.handles.service.take();
  }

  executor.stop();
}

base::Task rootOf(base::Executor &executor, rpc::Vfs::Client &namespaces, base::Channel &found,
                  uint64_t &device) {
  auto rooted = co_await namespaces.rootRequest().send();
  if (rooted.ok()) {
    found = rooted.handles.root.take();
    device = rooted.results().getDevice();
  }

  executor.stop();
}

bool Files::reach() {
  if (reached_) {
    return root_ != nullptr;
  }

  reached_ = true;

  if (!base::bootstrapChannel().isValid() || !executor_.valid()) {
    return false;
  }

  base::Channel service;
  executor_.spawn(reachNamespace(executor_, service));
  executor_.run();

  if (!service.valid()) {
    return false;
  }

  namespaceTransport_ =
      std::make_unique<base::rpc::Client>(executor_, std::move(service), rpc::Vfs::kInterfaceId);
  rpc::Vfs::Client namespaces(*namespaceTransport_);
  namespaceTransport_->start();

  base::Channel rooted;
  executor_.spawn(rootOf(executor_, namespaces, rooted, rootDevice_));
  executor_.run();

  if (!rooted.valid()) {
    return false;
  }

  rootTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(rooted),
                                                       rpc::Directory::kInterfaceId);
  root_ = std::make_unique<rpc::Directory::Client>(*rootTransport_);
  rootTransport_->start();
  return true;
}

SystemCallError Files::openRoot(base::Channel &root, uint64_t &device) {
  if (!reach()) {
    return SystemCallError::kNotFound;
  }

  rpc::Vfs::Client namespaces(*namespaceTransport_);
  executor_.spawn(rootOf(executor_, namespaces, root, device));
  executor_.run();
  return root.valid() ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
}

// Finds the terminal's channel, needed before it can be written to.
base::Task reachTerminalService(base::Executor &executor, base::Channel &found) {
  auto opened = co_await base::openService(executor, "terminal");
  if (opened.ok()) {
    found = opened.handles.service.take();
  }

  executor.stop();
}

// Whether a failed call means the far end is gone rather than one call failing.
//
// kNotFound is what writing to a closed channel returns, kCanceled is how pending calls fail when
// the reader ends, and a finished transport has seen the close. The first two cover the first call
// after a hangup, before the reader has run, when finished() alone would be wrong.
bool streamGone(SystemCallError status, const base::rpc::Client &transport) {
  return (status == SystemCallError::kNotFound) || (status == SystemCallError::kCanceled) ||
         transport.finished();
}

// One write, a message rather than a memcpy: a terminal is not a file and has no pages. See
// services/files.md.
base::Task writeToTerminal(base::Executor &executor, rpc::Stream::Client &terminal,
                           const void *buffer, size_t count, long &written, int &error) {
  auto request = terminal.writeRequest();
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

// One stream read. Unlike a file read this sends a message, since a stream has no pages; the
// service holds the request until input is available. Ends the read rather than stopping the
// executor, since it may finish on another thread's turn.
//
// `keep` holds whatever owns the stream for as long as the read is outstanding: the read is waited
// for without the table lock, so another thread can close a device's descriptor meanwhile. A
// standard stream is never destroyed and passes nothing.
base::Task readFromStream(Files &owner, rpc::Stream::Client &stream,
                          const base::rpc::Client &transport, void *buffer, size_t count,
                          StreamRead &into, std::shared_ptr<void> keep = nullptr) {
  auto request = stream.readRequest();
  request.setCount(static_cast<uint32_t>(count > kStreamChunk ? kStreamChunk : count));

  auto received = co_await request.send();
  if (!received.ok()) {
    // A terminal that has gone means the end of its input, reported as zero bytes. EIO would make a
    // reader retry; end of input makes it stop, which is what closing the window meant.
    into.error = streamGone(received.status(), transport) ? 0 : EIO;
  } else {
    switch (received.results().getEvent()) {
    case ::ReadEvent::WINDOW_CHANGED:
      into.signal = SIGWINCH;
      into.error = EINTR;
      owner.finishRead(into);
      co_return;
    case ::ReadEvent::INTERRUPT:
      into.signal = SIGINT;
      into.error = EINTR;
      owner.finishRead(into);
      co_return;
    case ::ReadEvent::NONE:
      break;
    }

    auto data = received.results().getData();
    if (data.size() > count) {
      into.error = EIO;
    } else {
      memcpy(buffer, data.begin(), data.size());
      into.read = static_cast<long>(data.size());
      into.error = 0;
    }
  }

  owner.finishRead(into);
}

// The terminal's mode and size. Three messages because they are three questions: what the caller
// cannot change, what it can, and the size.
base::Task modeOfStream(base::Executor &executor, rpc::Stream::Client &stream,
                        base::TerminalSettings &mode, bool &terminal, int &error) {
  auto answered = co_await stream.modeRequest().send();
  if (!answered.ok()) {
    error = EIO;
  } else {
    terminal = answered.results().getTerminal();
    auto reported = answered.results().getMode();
    mode.canonical = reported.getCanonical();
    mode.echo = reported.getEcho();
    mode.signals = reported.getSignals();
    mode.minimum = reported.getMinimum();
    error = 0;
  }

  executor.stop();
}

base::Task setModeOfStream(base::Executor &executor, rpc::Stream::Client &stream,
                           const base::TerminalSettings &mode, int &error) {
  auto request = stream.setModeRequest();
  auto wanted = request.initMode();
  wanted.setCanonical(mode.canonical);
  wanted.setEcho(mode.echo);
  wanted.setSignals(mode.signals);
  wanted.setMinimum(mode.minimum);

  auto answered = co_await request.send();
  if (!answered.ok()) {
    error = EIO;
  } else {
    error = answered.results().getAccepted() ? 0 : ENOTTY;
  }

  executor.stop();
}

base::Task windowOfStream(base::Executor &executor, rpc::Stream::Client &stream, uint16_t &columns,
                          uint16_t &rows, int &error) {
  auto answered = co_await stream.windowSizeRequest().send();
  if (!answered.ok()) {
    error = EIO;
  } else {
    columns = answered.results().getColumns();
    rows = answered.results().getRows();
    error = 0;
  }

  executor.stop();
}

base::Task readinessEventOfStream(base::Executor &executor, rpc::Stream::Client &stream,
                                  const base::rpc::Client &transport, base::Event &event,
                                  int &error) {
  auto answered = co_await stream.readinessEventRequest().send();
  if (!answered.ok()) {
    // A stream that has gone is ready both ways, since the read reporting its end and the failing
    // write both complete immediately, so it is answered as one with no event. Returning an error
    // would fail poll(), and a caller polling around a delay would lose the delay.
    error = streamGone(answered.status(), transport) ? 0 : EIO;
  } else {
    event = answered.handles.event.take();
    error = 0;
  }

  executor.stop();
}

base::Task claimForegroundOfStream(base::Executor &executor, rpc::Stream::Client &stream,
                                   base::Channel controller, int &error) {
  auto request = stream.claimForegroundRequest();
  request.handles.controller = std::move(controller);
  auto answered = co_await request.send();
  if (!answered.ok()) {
    error = EIO;
  } else {
    error = answered.results().getAccepted() ? 0 : ENOTTY;
  }
  executor.stop();
}

base::Task releaseForegroundOfStream(base::Executor &executor, rpc::Stream::Client &stream,
                                     int &error) {
  auto answered = co_await stream.releaseForegroundRequest().send();
  if (!answered.ok()) {
    error = EIO;
  } else {
    error = answered.results().getAccepted() ? 0 : ENOTTY;
  }
  executor.stop();
}

// Describes the root, which locate() handles without walking since it has no components. It must
// still report its attributes, or stat("/") gives inode zero and every comparison against it
// matches.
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

// Walks to a path, and maps what it names if it is a file.
base::Task walk(base::Executor &executor, rpc::Directory::Client &root, std::string path,
                uint64_t device, FileDescription &into, bool &directory, bool followLast,
                int &error) {
  error = ENOENT;

  auto opened = co_await vfs::openPath(executor, root, path, device, followLast);
  if (!opened.ok()) {
    error = (opened.status == SystemCallError::kInvalid)        ? EINVAL
            : (opened.status == SystemCallError::kTooManyLinks) ? ELOOP
                                                                : ENOENT;
    executor.stop();
    co_return;
  }
  into.device = opened.device;

  if (opened.stream.valid()) {
    into.stream = std::move(opened.stream);
    into.modified = opened.modified;
    into.inode = opened.inode;
    error = 0;
    executor.stop();
    co_return;
  }

  if (opened.symbolic) {
    into.symbolic = true;
    into.target = std::move(opened.target);
    into.size = into.target.size();
    into.modified = opened.modified;
    into.readOnly = opened.readOnly;
    into.inode = opened.inode;
    error = 0;
    executor.stop();
    co_return;
  }

  if (opened.directory.valid()) {
    directory = true;
    error = 0;

    // One more message to get the directory's modification time. The walk cannot provide it: a
    // directory's own attributes are in its parent's entry, and each component was opened by name
    // rather than listed. A backend that records nothing returns zero, and one that does not answer
    // leaves zero; neither fails the open. See Directory.info in services/filesystem.capnp.
    base::rpc::Client transport(executor, std::move(opened.directory),
                                rpc::Directory::kInterfaceId);
    rpc::Directory::Client asked(transport);
    transport.start();

    auto described = co_await asked.infoRequest().send();
    if (described.ok()) {
      into.modified = described.results().getModified();
      into.readOnly = described.results().getReadOnly();
      into.inode = described.results().getInode();
    }

    transport.close();
    executor.stop();
    co_return;
  }

  base::rpc::Client transport(executor, std::move(opened.file), rpc::File::kInterfaceId);
  rpc::File::Client file(transport);
  transport.start();

  auto placed = co_await file.mapRequest().send();

  // Kept for writers, closed for readers: setting the length and writing back are requests to the
  // file, so a descriptor that can do either keeps its channel.
  if (into.writable) {
    into.channel = transport.take();
  } else {
    transport.close();
  }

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
    // A received pageset does not say its size, so it is adopted at the window's size. The whole
    // pageset is mapped, not just the file's pages, so an offset in the pageset is an offset in
    // this mapping too, which reads rely on.
    into.pages = base::Pageset(
        base::PagesetRef(placed.handles.pages.release(), static_cast<size_t>(extent)));
    into.reservation = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(extent));

    // A writable mapping for a writable descriptor. The kernel refuses one over a handle without
    // write rights, which read-only mounts give out, so opening a file on the system volume for
    // writing fails here.
    auto protection = into.writable ? MemoryPermissions::kReadWrite : MemoryPermissions::kRead;

    into.at = reinterpret_cast<const uint8_t *>(
                  into.reservation.map(into.pages, static_cast<size_t>(extent), protection,
                                       MemoryCache::kWriteBack, 0, into.reservation.start())) +
              into.window;
    error = 0;
  } catch (...) {
    error = into.writable ? EACCES : ENOMEM;
  }

  executor.stop();
}

// Creating, removing and renaming a name, which are calls on the containing directory rather than
// on a path. openParent finds that directory.
base::Task changeName(base::Executor &executor, rpc::Directory::Client &root, uint64_t rootDevice,
                      std::string path, int operation, bool directory, std::string second,
                      int &error) {
  enum { kCreate, kRemove, kRename };
  error = ENOENT;

  auto parent = co_await vfs::openParent(executor, root, path, rootDevice);
  if (!parent.ok()) {
    error = (parent.status == SystemCallError::kInvalid) ? EINVAL : ENOENT;
    executor.stop();
    co_return;
  }

  // A one-component path names something in the directory the walk started from, and openParent
  // returns no directory for it.
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Directory::Client> owned;
  auto *held = &root;

  if (parent.directory.valid()) {
    transport = std::make_unique<base::rpc::Client>(executor, std::move(parent.directory),
                                                    rpc::Directory::kInterfaceId);
    transport->start();
    owned = std::make_unique<rpc::Directory::Client>(*transport);
    held = owned.get();
  }

  auto answer = SystemCallError::kSuccess;

  if (operation == kCreate) {
    auto request = held->createRequest();
    request.setName(parent.name.c_str());
    request.setDirectory(directory);

    auto made = co_await request.send();
    answer = made.status();

    // A file created this way is reopened later, so the handle returned here closes with `made`.
  } else if (operation == kRemove) {
    auto request = held->removeRequest();
    request.setName(parent.name.c_str());
    answer = (co_await request.send()).status();
  } else {
    auto request = held->renameRequest();
    request.setName(parent.name.c_str());
    request.setTo(second.c_str());
    request.setReplace(true);
    answer = (co_await request.send()).status();
  }

  switch (answer) {
  case SystemCallError::kSuccess:
    error = 0;
    break;
  case SystemCallError::kExists:
    error = EEXIST;
    break;
  case SystemCallError::kAccess:
    error = EROFS;
    break;
  case SystemCallError::kNotFound:
    error = ENOENT;
    break;
  case SystemCallError::kNotReady:
    error = ENOTEMPTY;
    break;
  case SystemCallError::kInvalid:
    error = EXDEV;
    break;
  case SystemCallError::kNoCall:
    error = ENOSYS;
    break;
  default:
    error = EIO;
    break;
  }

  if (transport) {
    transport->close();
  }

  executor.stop();
  co_return;
}

base::Task changeModified(base::Executor &executor, rpc::Directory::Client &root,
                          uint64_t rootDevice, std::string path, bool follow, uint64_t modified,
                          int &error) {
  error = ENOENT;

  auto parent = co_await vfs::openParent(executor, root, path, rootDevice, follow);
  if (!parent.ok()) {
    error = (parent.status == SystemCallError::kInvalid)        ? EINVAL
            : (parent.status == SystemCallError::kTooManyLinks) ? ELOOP
                                                                : ENOENT;
    executor.stop();
    co_return;
  }

  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Directory::Client> owned;
  auto *held = &root;
  if (parent.directory.valid()) {
    transport = std::make_unique<base::rpc::Client>(executor, std::move(parent.directory),
                                                    rpc::Directory::kInterfaceId);
    transport->start();
    owned = std::make_unique<rpc::Directory::Client>(*transport);
    held = owned.get();
  }

  auto request = held->setModifiedRequest();
  request.setName(parent.name.c_str());
  request.setModified(modified);
  auto answer = (co_await request.send()).status();

  error = (answer == SystemCallError::kSuccess)    ? 0
          : (answer == SystemCallError::kAccess)   ? EROFS
          : (answer == SystemCallError::kNotFound) ? ENOENT
          : (answer == SystemCallError::kNoCall)   ? ENOSYS
                                                   : EIO;

  if (transport) {
    transport->close();
  }
  executor.stop();
  co_return;
}

// Sets a file's length or writes back what was written. Both are requests to the file, not its
// pages, which is why writable descriptors keep their channel. Lent to the call's client and given
// back when it is done.
base::Task changeFile(base::Executor &executor, base::Channel &channel, bool flushing,
                      uint64_t length, uint64_t &size, int &error) {
  error = EBADF;
  if (!channel.valid()) {
    executor.stop();
    co_return;
  }

  base::rpc::Client transport(executor, std::move(channel), rpc::File::kInterfaceId);
  rpc::File::Client file(transport);
  transport.start();

  if (flushing) {
    auto flushed = co_await file.flushRequest().send();
    error = flushed.ok() ? 0 : EIO;
  } else {
    auto request = file.setSizeRequest();
    request.setSize(length);

    auto sized = co_await request.send();
    if (sized.ok()) {
      size = sized.results().getSize();
      error = 0;
    } else {
      error = (sized.status() == SystemCallError::kAccess) ? EROFS : ENOSPC;
    }
  }

  channel = transport.take();
  executor.stop();
  co_return;
}

// Prepares a range of a file for a store through its mapping: grows the file to reach it and has
// the volume allocate it, so a full volume fails here rather than as a fault in the store.
base::Task allocateFile(base::Executor &executor, base::Channel &channel, uint64_t offset,
                        uint64_t length, uint64_t &size, int &error) {
  error = EBADF;
  if (!channel.valid()) {
    executor.stop();
    co_return;
  }

  base::rpc::Client transport(executor, std::move(channel), rpc::File::kInterfaceId);
  rpc::File::Client file(transport);
  transport.start();

  auto request = file.allocateRequest();
  request.setOffset(offset);
  request.setLength(length);

  auto allocated = co_await request.send();
  if (allocated.ok()) {
    size = allocated.results().getSize();
    error = 0;
  } else {
    error = (allocated.status() == SystemCallError::kAccess) ? EROFS : ENOSPC;
  }

  channel = transport.take();
  executor.stop();
  co_return;
}

// The parent of a normalized path (what ".." names), or the root itself. Textual, since normalize()
// resolves ".." textually and this must match what a program reaches by walking the name.
std::string parentOf(const std::string &path) {
  auto slash = path.rfind('/');
  return slash ? path.substr(0, slash) : "/";
}

// A directory's inode, for one the caller is not otherwise opening. Zero if it cannot be reached or
// the backend has no inode numbers; the caller substitutes a value.
base::Async<uint64_t> inodeOf(base::Executor &executor, rpc::Directory::Client &root,
                              const std::string &path, uint64_t device) {
  if (path == "/") {
    auto described = co_await root.infoRequest().send();
    co_return described.ok() ? described.results().getInode() : uint64_t{0};
  }

  auto opened = co_await vfs::openPath(executor, root, path, device);
  if (!opened.ok()) {
    co_return uint64_t{0};
  }
  if (!opened.directory.valid()) {
    co_return uint64_t{0};
  }

  base::rpc::Client transport(executor, std::move(opened.directory), rpc::Directory::kInterfaceId);
  rpc::Directory::Client asked(transport);
  transport.start();

  auto described = co_await asked.infoRequest().send();
  auto inode = described.ok() ? described.results().getInode() : uint64_t{0};

  transport.close();
  co_return inode;
}

base::Task listDirectory(base::Executor &executor, rpc::Directory::Client &root,
                         uint64_t rootDevice, std::string path, DirectoryDescription &into,
                         int &error) {
  error = ENOENT;

  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Directory::Client> openedClient;
  auto *directory = &root;
  into.device = rootDevice;

  if (path != "/") {
    auto opened = co_await vfs::openPath(executor, root, path, rootDevice);
    if (!opened.ok() || !opened.directory.valid()) {
      error = opened.ok() ? ENOTDIR : ENOENT;
      executor.stop();
      co_return;
    }

    into.device = opened.device;
    transport = std::make_unique<base::rpc::Client>(executor, std::move(opened.directory),
                                                    rpc::Directory::kInterfaceId);
    openedClient = std::make_unique<rpc::Directory::Client>(*transport);
    transport->start();
    directory = openedClient.get();
  }

  // A directory descriptor must report the same identity and attributes as stat(path). The listing
  // describes the children, so ask the directory about itself once before closing its channel.
  auto described = co_await directory->infoRequest().send();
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
    aboveInode = co_await inodeOf(executor, root, above, rootDevice);
  }

  into.entries.push_back({".", ::Kind::DIRECTORY, into.inode});
  into.entries.push_back({"..", ::Kind::DIRECTORY, aboveInode});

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
      into.entries.push_back({entry.getName().cStr(), entry.getKind(), entry.getInode()});
    }
    cursor = result.results().getNext();
    more = result.results().getMore();
  }

  if (transport) {
    transport->close();
  }
  executor.stop();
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

int Files::locate(const char *path, FileDescription &into, bool &directory, bool followLast) {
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

  executor_.spawn(
      walk(executor_, *root_, normalized, rootDevice_, into, directory, followLast, error));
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

// Places a descriptor in the lowest free slot at or above `minimum`, as open() requires, which
// makes a shell's close-then-open redirection land where intended.
int Files::place(Descriptor opened, int minimum, int *descriptor) {
  if (minimum < 0) {
    minimum = 0;
  }
  if (minimum >= kDescriptorLimit) {
    return EMFILE;
  }

  auto first = static_cast<size_t>(minimum);
  if (descriptors_.size() < first) {
    descriptors_.resize(first);
  }
  for (size_t index = first; index < descriptors_.size(); ++index) {
    if (!descriptors_[index].open) {
      descriptors_[index] = std::move(opened);
      *descriptor = static_cast<int>(index);
      return 0;
    }
  }

  if (descriptors_.size() >= static_cast<size_t>(kDescriptorLimit)) {
    return EMFILE;
  }

  descriptors_.push_back(std::move(opened));
  *descriptor = static_cast<int>(descriptors_.size()) - 1;
  return 0;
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

    Descriptor opened;
    opened.open = true;
    opened.flags = flags;
    opened.stream = stream;
    opened.path = std::move(resolved);
    return place(std::move(opened), 0, descriptor);
  }

  auto writable = (flags & O_ACCMODE) != O_RDONLY;

  auto file = std::make_shared<FileDescription>();
  file->writable = writable;

  auto isDirectory = false;
  auto error = locate(resolved.c_str(), *file, isDirectory);

  // Creating the file, a call on the containing directory. O_EXCL distinguishes "ensure this
  // exists" from "create this, failing if it exists".
  if (error && (flags & O_CREAT)) {
    if (error != ENOENT) {
      return error;
    }

    if (auto made = create(resolved, false)) {
      return made;
    }

    isDirectory = false;
    error = locate(resolved.c_str(), *file, isDirectory);
  } else if (!error && (flags & O_CREAT) && (flags & O_EXCL)) {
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

  Descriptor opened;
  opened.open = true;
  opened.flags = flags;
  opened.path = std::move(resolved);

  // A device. O_TRUNC and O_APPEND mean nothing to it, as POSIX has it for a character device.
  if (file->stream.valid()) {
    auto device = std::make_shared<DeviceDescription>();
    device->transport = std::make_unique<base::rpc::Client>(executor_, std::move(file->stream),
                                                            rpc::Stream::kInterfaceId);
    device->client = std::make_unique<rpc::Stream::Client>(*device->transport);
    device->transport->start();
    device->device = file->device;
    device->modified = file->modified;
    device->inode = file->inode;
    opened.device = std::move(device);
    return place(std::move(opened), 0, descriptor);
  }

  opened.file = std::move(file);

  // Truncate before anything is written, as O_TRUNC specifies. Done after mapping, since the file
  // was opened for writing, which permits setting the length.
  if (writable && (flags & O_TRUNC) && opened.file->size) {
    if (auto error = setLength(*opened.file, 0)) {
      return error;
    }
  }

  if (flags & O_APPEND) {
    opened.file->position = opened.file->size;
  }

  return place(std::move(opened), 0, descriptor);
}

// A descriptor over caller-supplied bytes. Read-only, unnamed, and not a file: nothing on a volume
// corresponds to it, so it needs no messages or cleanup.
int Files::openMemory(const void *bytes, size_t length, int *descriptor) {
  Descriptor opened;
  opened.open = true;
  opened.flags = O_RDONLY;
  opened.memory = std::make_shared<MemoryDescription>();
  if (length) {
    const auto *from = static_cast<const uint8_t *>(bytes);
    opened.memory->bytes.assign(from, from + length);
  }

  return place(std::move(opened), 0, descriptor);
}

// pipe(): two descriptors over one buffer.
//
// Read end first, as pipe() reports them: descriptors[0] reads and descriptors[1] writes.
int Files::makePipe(int descriptors[2]) {
  auto shared = std::make_shared<PipeDescription>();

  Descriptor reader;
  reader.open = true;
  reader.flags = O_RDONLY;
  reader.pipe = shared;
  reader.writer = false;

  int read = -1;
  if (auto error = place(std::move(reader), 0, &read)) {
    return error;
  }

  Descriptor writer;
  writer.open = true;
  writer.flags = O_WRONLY;
  writer.pipe = shared;
  writer.writer = true;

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
  static uint64_t lastInode = 0;
  Descriptor opened;
  opened.open = true;
  opened.flags = O_RDWR;
  opened.handle = std::make_shared<HandleDescription>(handle, rights, ++lastInode);
  if (auto error = place(std::move(opened), 0, descriptor)) {
    return error;
  }
  return 0;
}

// A new handle to what a descriptor holds, with the rights it was given. EBADF for a descriptor
// that holds none, and the kernel's refusal if the handle cannot be duplicated.
int Files::readHandle(int descriptor, Handle *duplicate, HandleRights *rights) {
  auto *entry = find(descriptor);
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

std::shared_ptr<PipeDescription> Files::pipeFor(int descriptor, bool *writer) {
  auto *entry = find(descriptor);
  if (!entry || !entry->pipe) {
    return nullptr;
  }

  *writer = entry->writer;
  return entry->pipe;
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

// Which standard stream is behind a descriptor, or -1 for a file. Duplicates carry the answer, so
// this concerns the entry rather than the number: after `> file` descriptor 1 is a file, and after
// `exec 3>&1` descriptor 3 is not.
int Files::streamOf(int descriptor) {
  auto *entry = find(descriptor);
  return entry ? entry->stream : -1;
}

int Files::read(int descriptor, void *buffer, size_t count, long *transferred,
                StreamRead &pending) {
  auto stream = streamOf(descriptor);
  if (stream >= 0) {
    // Any of the three, in either direction: a terminal is one object read and written through the
    // same channel (zsh takes its tty from a duplicate of descriptor 0 and draws on it), so
    // direction is the caller's choice. A failed read reports the failure; a stream that has gone
    // reads as end of input.
    if (!count) {
      *transferred = 0;
      return 0;
    }

    auto *client = streamFor(stream);
    auto *transport = transportFor(stream);
    if (!client || !transport) {
      return EIO;
    }

    // Only started: the caller waits for it after releasing the table lock.
    executor_.spawn(readFromStream(*this, *client, *transport, buffer, count, pending));
    pending.started = true;
    return 0;
  }

  auto *entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }

  // Directories are read through readEntries(), not read(); POSIX says reading one gives EISDIR.
  if (entry->directory) {
    return EISDIR;
  }

  // Waited for without the table lock like a standard stream's read, although no device here makes
  // a reader wait.
  if (entry->device) {
    if ((entry->flags & O_ACCMODE) == O_WRONLY) {
      return EBADF;
    }
    if (!count) {
      *transferred = 0;
      return 0;
    }

    auto &device = *entry->device;
    executor_.spawn(readFromStream(*this, *device.client, *device.transport, buffer, count, pending,
                                   entry->device));
    pending.started = true;
    return 0;
  }

  if (entry->memory) {
    auto &memory = *entry->memory;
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

  // Reading a file is just this: the pages are mapped, and touching one not yet present faults to
  // the file system.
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
  auto stream = streamOf(descriptor);

  // A file: a memcpy into its pages, like reading in reverse, once the file system has allocated
  // space for them.
  if (stream < 0) {
    auto *entry = find(descriptor);
    if (!entry) {
      return EBADF;
    }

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

    // O_APPEND writes at the current end of the file rather than at this descriptor's position.
    if (entry->flags & O_APPEND) {
      file.position = file.size;
    }

    auto end = file.position + count;
    if ((end < file.position) || (end > 0xffffffffull)) {
      return EFBIG;
    }

    // Allocate first: the volume grows the file to reach the range, since its pages do not exist
    // until it does, and allocates space for it. A full volume is reported here as ENOSPC. Storing
    // without this would ask at the first touch of each page, and a refusal there is a fault that
    // kills the process.
    uint64_t size = 0;
    auto error = EIO;
    executor_.spawn(allocateFile(executor_, file.channel, file.position, count, size, error));
    executor_.run();
    if (error) {
      return error;
    }

    if (auto failed = remap(file, size)) {
      return failed;
    }

    memcpy(const_cast<uint8_t *>(file.at) + file.position, buffer, count);
    file.position = end;
    file.dirty = true;
    *transferred = static_cast<long>(count);
    return 0;
  }

  if (!count) {
    *transferred = 0;
    return 0;
  }

  // A stream this process resolved is where its bytes go, and one that stops answering is a
  // terminal that has gone, not a reason to write elsewhere. Report it: falling back to the log
  // would leave a program whose terminal was closed writing to the debug port indefinitely, as a
  // redraw loop would.
  //
  if (auto *client = streamFor(stream)) {
    return writeStream(*client, buffer, count, transferred);
  }

  // The debug port, for programs that cannot reach a terminal at all: before the Device Manager has
  // bound a display, or on a machine without one. The log is the wrong place for output, but better
  // than nothing.
  size_t written = 0;
  auto error = base::debugWrite(buffer, count, &written);
  if (error != SystemCallError::kSuccess) {
    return static_cast<int>(error);
  }

  *transferred = static_cast<long>(written);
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
    int error = EIO;
    executor_.spawn(writeToTerminal(executor_, client, from + done, chunk, written, error));
    executor_.run();

    if (error) {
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

// The stream this process was given for a standard descriptor, or null. A given stream taking
// precedence over the terminal is what redirection is: the process's creator chose the channel.
//
// A descriptor with no given stream is left unresolved rather than opening the terminal, so asking
// whether it is a terminal costs nothing. See streamFor().
rpc::Stream::Client *Files::givenStreamFor(int descriptor) {
  if ((descriptor < 0) || (descriptor >= kStandardStreams)) {
    return nullptr;
  }

  auto &stream = streams_[descriptor];
  if (stream.reached) {
    return stream.client;
  }

  if (!executor_.valid()) {
    return nullptr;
  }

  auto given = givenChannelFor(descriptor);
  if (!given.isValid()) {
    return nullptr;
  }

  stream.reached = true;
  // The client owns the process's standard channel from here. It is never replaced, and this
  // library's state is never destroyed, so the channel stays open until the process exits.
  stream.transport = std::make_unique<base::rpc::Client>(executor_, base::Channel(given),
                                                         rpc::Stream::kInterfaceId);
  stream.owned = std::make_unique<rpc::Stream::Client>(*stream.transport);
  stream.transport->start();
  stream.client = stream.owned.get();
  return stream.client;
}

// Where bytes go: the stream this process was given, or the terminal if none. The terminal is
// opened once however many descriptors use it.
//
// Used when writing, and when a program asks for modes or width. Not used by isTerminal(), which
// answers from what the process already holds: opening the terminal starts the Terminal service and
// puts a window on screen, and stdio asks every stream whether it is a terminal before flushing it
// at exit.
rpc::Stream::Client *Files::streamFor(int descriptor) {
  if (auto *given = givenStreamFor(descriptor)) {
    return given;
  }

  if ((descriptor < 0) || (descriptor >= kStandardStreams)) {
    return nullptr;
  }

  auto &stream = streams_[descriptor];
  if (stream.reached || !executor_.valid()) {
    return stream.client;
  }

  stream.reached = true;
  if (!reachTerminal()) {
    return nullptr;
  }

  stream.client = terminal_.get();
  return stream.client;
}

base::rpc::Client *Files::transportFor(int stream) {
  if ((stream < 0) || (stream >= kStandardStreams)) {
    return nullptr;
  }

  auto &entry = streams_[stream];
  return entry.transport ? entry.transport.get() : terminalTransport_.get();
}

bool Files::reachTerminal() {
  if (terminalReached_) {
    return terminal_ != nullptr;
  }

  terminalReached_ = true;

  if (!base::bootstrapChannel().isValid()) {
    return false;
  }

  base::Channel service;
  executor_.spawn(reachTerminalService(executor_, service));
  executor_.run();

  if (!service.valid()) {
    return false;
  }

  terminalTransport_ =
      std::make_unique<base::rpc::Client>(executor_, std::move(service), rpc::Stream::kInterfaceId);
  terminal_ = std::make_unique<rpc::Stream::Client>(*terminalTransport_);
  terminalTransport_->start();
  return true;
}

int Files::seek(int descriptor, int64_t offset, int whence, int64_t *position) {
  // ESPIPE, which stdio checks: a stream it cannot seek is line buffered. EBADF would make it stop
  // writing.
  if (streamOf(descriptor) >= 0) {
    return ESPIPE;
  }

  auto *entry = find(descriptor);
  if (entry && (entry->pipe || entry->handle || entry->device)) {
    return ESPIPE;
  }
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

  if (entry->memory) {
    auto &memory = *entry->memory;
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

  // Seeking past the end is allowed, as everywhere: reads there return nothing, and nothing is
  // written that would create a hole.
  file.position = static_cast<uint64_t>(reached);
  *position = reached;
  return 0;
}

int Files::close(int descriptor) {
  auto *file = find(descriptor);
  if (!file) {
    return EBADF;
  }

  int error = 0;
  // Write back before closing the last descriptor on the file. Duplicates share the description, so
  // a close that leaves one leaves the write back to it.
  if (file->file && (file->file.use_count() == 1)) {
    error = flush(*file->file);
  }

  detachPipe(file->pipe, file->writer);

  *file = Descriptor{};
  return error;
}

int Files::measure(int descriptor, const char *path, bool follow, base::FileInformation *into) {
  *into = {};

  if (descriptor >= 0) {
    auto *entry = find(descriptor);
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

    if (entry->socket) {
      into->kind = base::FileKind::kSocket;
      return 0;
    }

    // A handle has no bytes to measure, only an identity.
    if (entry->handle) {
      into->kind = base::FileKind::kRegular;
      into->inode = entry->handle->inode;
      return 0;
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

  auto *entry = find(descriptor);
  if (entry && entry->device) {
    return ENODEV;
  }
  if (!entry || !entry->file) {
    return EBADF;
  }
  auto &file = *entry->file;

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

int Files::create(const std::string &resolved, bool directory) {
  if (!reach()) {
    return ENOSYS;
  }

  auto error = EIO;
  executor_.spawn(changeName(executor_, *root_, rootDevice_, resolved, 0, directory, "", error));
  executor_.run();
  return error;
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
  // errors, and the service removes a name regardless of kind.
  FileDescription found;
  auto found_directory = false;
  if (auto error = locate(resolved.c_str(), found, found_directory)) {
    return error;
  }

  if (found_directory != isDirectory) {
    return isDirectory ? ENOTDIR : EISDIR;
  }

  auto error = EIO;
  executor_.spawn(changeName(executor_, *root_, rootDevice_, resolved, 1, isDirectory, "", error));
  executor_.run();
  return error;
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
  // (it is what moves between file systems return) by copying and removing.
  auto sourceSlash = source.rfind('/');
  auto destinationSlash = destination.rfind('/');
  if ((sourceSlash == std::string::npos) || (destinationSlash == std::string::npos) ||
      (source.compare(0, sourceSlash, destination, 0, destinationSlash) != 0) ||
      (sourceSlash != destinationSlash)) {
    return EXDEV;
  }

  if (source == destination) {
    return 0;
  }

  auto name = destination.substr(destinationSlash + 1);
  if (name.empty()) {
    return EINVAL;
  }

  auto error = EIO;
  executor_.spawn(changeName(executor_, *root_, rootDevice_, source, 2, false, name, error));
  executor_.run();

  // The directory service replaces a destination of the same kind atomically, as POSIX rename()
  // does, so nothing sees it missing in between. Editors and the settings library rely on this:
  // write FILE.tmp completely, then rename it over FILE. kInvalid (reported by changeName as EXDEV)
  // means the destination is the other kind.
  if (error == EXDEV) {
    FileDescription sourceDescription;
    auto sourceDirectory = false;
    if (auto found = locate(source.c_str(), sourceDescription, sourceDirectory)) {
      return found;
    }
    return sourceDirectory ? ENOTDIR : EISDIR;
  }
  return error;
}

int Files::setLength(FileDescription &file, uint64_t length) {
  if (!file.writable) {
    return EBADF;
  }

  uint64_t size = 0;
  auto error = EIO;
  executor_.spawn(changeFile(executor_, file.channel, false, length, size, error));
  executor_.run();
  if (error) {
    return error;
  }

  return remap(file, size);
}

int Files::remap(FileDescription &file, uint64_t size) {
  file.size = size;

  // A mapping keeps its window, so a file that grew past it must be remapped. The old mapping goes
  // with its reservation.
  auto extent = (file.window + file.size + kPageSize - 1) & ~uint64_t{kPageSize - 1};
  if (!extent) {
    extent = kPageSize;
  }

  if (extent <= file.pages.size()) {
    return 0;
  }

  try {
    auto pages = base::Pageset(base::PagesetRef(file.pages.handle(), static_cast<size_t>(extent)));
    auto reservation = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(extent));
    auto at = reinterpret_cast<const uint8_t *>(
                  reservation.map(pages, static_cast<size_t>(extent), MemoryPermissions::kReadWrite,
                                  MemoryCache::kWriteBack, 0, reservation.start())) +
              file.window;

    // The same handle adopted twice, so the old wrapper must not close it.
    file.pages.release();
    file.pages = std::move(pages);
    file.reservation = std::move(reservation);
    file.at = at;
  } catch (...) {
    return ENOMEM;
  }

  return 0;
}

int Files::flush(FileDescription &file) {
  if (!file.writable || !file.dirty) {
    return 0;
  }

  uint64_t size = 0;
  auto error = EIO;
  executor_.spawn(changeFile(executor_, file.channel, true, 0, size, error));
  executor_.run();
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

    auto *entry = find(descriptor);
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

  auto *entry = find(descriptor);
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
    auto *entry = find(directory);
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

  auto error = EIO;
  executor_.spawn(
      changeModified(executor_, *root_, rootDevice_, resolved, follow, modified, error));
  executor_.run();
  if (!error) {
    FileDescription refreshed;
    auto isDirectory = false;
    if (!locate(resolved.c_str(), refreshed, isDirectory, follow)) {
      for (auto &entry : descriptors_) {
        if (!entry.open || (entry.path != resolved)) {
          continue;
        }
        if (entry.file) {
          entry.file->modified = refreshed.modified;
        } else if (entry.directory) {
          entry.directory->modified = refreshed.modified;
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

  Descriptor opened;
  opened.open = true;
  opened.directory = std::move(directory);
  normalize(path, opened.path);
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
    record->d_ino = static_cast<ino_t>(source.inode ? source.inode : directory.position + 1);
    record->d_off = static_cast<off_t>(directory.position + 1);
    record->d_reclen = static_cast<reclen_t>(recordSize);
    record->d_type = (source.kind == ::Kind::DIRECTORY) ? DT_DIR
                     : (source.kind == ::Kind::SYMLINK) ? DT_LNK
                     : (source.kind == ::Kind::STREAM)  ? DT_CHR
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

// Copies the whole entry, so a duplicate shares the position and flags as well as the file: one
// description under two numbers, as in POSIX.
int Files::duplicate(int descriptor, int minimum, int *copy) {
  auto *source = find(descriptor);
  if (!source) {
    return EBADF;
  }

  auto pipe = source->pipe;
  auto writer = source->writer;
  if (auto error = place(Descriptor(*source), minimum, copy)) {
    return error;
  }

  attachPipe(pipe, writer);
  return 0;
}

// Like duplicate, onto a chosen number rather than the lowest free one: dup2(). This is how shells
// redirect: open the file, place it where the command will look, then restore what was saved.
int Files::duplicateTo(int descriptor, int copy) {
  if ((copy < 0) || (copy >= kDescriptorLimit)) {
    return EBADF;
  }
  auto *source = find(descriptor);
  if (!source) {
    return EBADF;
  }
  if (descriptor == copy) {
    return 0;
  }

  Descriptor duplicated(*source);

  auto index = static_cast<size_t>(copy);
  if (descriptors_.size() <= index) {
    descriptors_.resize(index + 1);
  }

  // Close the existing entry first, exactly as close() does: the last descriptor on a written file
  // writes it back, and dropping the entry without that would silently lose data.
  auto &replaced = descriptors_[index];
  if (replaced.open && replaced.file && (replaced.file.use_count() == 1)) {
    (void)flush(*replaced.file);
  }
  if (replaced.open) {
    detachPipe(replaced.pipe, replaced.writer);
  }

  attachPipe(duplicated.pipe, duplicated.writer);
  replaced = std::move(duplicated);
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
    *flags = O_RDWR;
    return 0;
  }
  auto *entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  // The open flags, plus O_DIRECTORY for a directory and O_NONBLOCK for a nonblocking socket or
  // pipe end, which its duplicates share.
  *flags = entry->flags | (entry->directory ? O_DIRECTORY : 0);
  if (entry->socket && entry->socket->data()->nonblocking) {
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
  if (streamOf(descriptor) >= 0) {
    return 0;
  }
  auto *entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (entry->socket) {
    entry->socket->data()->nonblocking = (flags & O_NONBLOCK) != 0;
  }
  if (entry->pipe) {
    std::lock_guard held(entry->pipe->lock);
    entry->pipe->nonblocking[entry->writer ? 1 : 0] = (flags & O_NONBLOCK) != 0;
  }
  return 0;
}

int Files::makeSocket(int family, int type, int protocol, int *descriptor) {
  if (!executor_.valid() || !base::bootstrapChannel().isValid()) {
    return ENETDOWN;
  }

  std::shared_ptr<SocketControl> opened;
  if (auto error = network_.open(family, type, protocol, opened)) {
    return error;
  }

  Descriptor entry;
  entry.open = true;
  entry.flags = O_RDWR;
  entry.socket = std::move(opened);
  return place(std::move(entry), 0, descriptor);
}

int Files::placeSocket(std::shared_ptr<SocketControl> socket, int flags, int *descriptor) {
  socket->data()->nonblocking = (flags & SOCK_NONBLOCK) != 0;

  Descriptor entry;
  entry.open = true;
  entry.flags = O_RDWR;
  entry.socket = std::move(socket);
  return place(std::move(entry), 0, descriptor);
}

int Files::socketFor(int descriptor, SocketControl **socket) {
  *socket = nullptr;
  if (streamOf(descriptor) >= 0) {
    return ENOTSOCK;
  }
  auto *entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  if (!entry->socket) {
    return ENOTSOCK;
  }
  *socket = entry->socket.get();
  return 0;
}

std::shared_ptr<SocketData> Files::socketDataFor(int descriptor) {
  if (streamOf(descriptor) >= 0) {
    return nullptr;
  }
  auto *entry = find(descriptor);
  return (entry && entry->socket) ? entry->socket->data() : nullptr;
}

bool Files::isTerminal(int stream) {
  if ((stream < 0) || (stream >= kStandardStreams)) {
    return false;
  }

  auto &cached = streams_[stream];
  if (cached.asked) {
    return cached.terminal;
  }

  cached.asked = true;
  if (auto *client = givenStreamFor(stream)) {
    base::TerminalSettings settings;
    auto terminal = false;
    int error = EIO;
    executor_.spawn(modeOfStream(executor_, *client, settings, terminal, error));
    executor_.run();
    cached.terminal = !error && terminal;
    return cached.terminal;
  }

  // No stream was given, so this descriptor would write to the terminal, or the debug port if there
  // is none; both are terminals, so answer without opening anything.
  //
  // Opening the terminal would start a Terminal service and put a window on screen, and stdio asks
  // this of every stream at exit to choose buffering before flushing, whether or not anything was
  // written.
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
  int error = EIO;
  executor_.spawn(modeOfStream(executor_, *client, *mode, terminal, error));
  executor_.run();
  if (error) {
    return error;
  }
  return terminal ? 0 : ENOTTY;
}

int Files::setTerminalMode(int descriptor, const base::TerminalSettings *mode) {
  auto *client = terminalFor(descriptor);
  if (!client) {
    return ENOTTY;
  }

  int error = EIO;
  executor_.spawn(setModeOfStream(executor_, *client, *mode, error));
  executor_.run();
  return error;
}

int Files::windowSize(int descriptor, uint16_t *columns, uint16_t *rows) {
  auto *client = terminalFor(descriptor);
  if (!client) {
    return ENOTTY;
  }

  int error = EIO;
  executor_.spawn(windowOfStream(executor_, *client, *columns, *rows, error));
  executor_.run();
  return error;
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

  int error = EIO;
  executor_.spawn(claimForegroundOfStream(executor_, *client, base::Channel(controller), error));
  executor_.run();
  return error;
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

  int error = EIO;
  executor_.spawn(releaseForegroundOfStream(executor_, *client, error));
  executor_.run();
  return error;
}

int Files::readinessEvent(int descriptor, EventHandle *event) {
  *event = EventHandle();
  base::EventRef source;

  auto stream = streamOf(descriptor);
  if (stream >= 0) {
    auto &record = streams_[stream];
    if (!record.readinessAsked) {
      auto *client = streamFor(stream);
      auto *transport = transportFor(stream);
      if (!client || !transport) {
        return EIO;
      }

      int error = EIO;
      executor_.spawn(
          readinessEventOfStream(executor_, *client, *transport, record.readiness, error));
      executor_.run();
      if (error) {
        return error;
      }
      record.readinessAsked = true;
    }

    source = record.readiness;
  } else {
    auto *entry = find(descriptor);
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

int resizeFile(int descriptor, const char *path, uint64_t length) {
  Entry held;
  return files().resize(descriptor, path, length);
}

int removePath(int directory, const char *path, bool isDirectory) {
  Entry held;
  return files().remove(directory, path, isDirectory);
}

int makeDirectoryAt(int directory, const char *path) {
  Entry held;
  return files().makeDirectory(directory, path);
}

int renamePath(int fromDirectory, const char *from, int toDirectory, const char *to) {
  Entry held;
  return files().rename(fromDirectory, from, toDirectory, to);
}

int syncFile(int descriptor) {
  Entry held;
  return files().sync(descriptor);
}

int setFileTimes(int directory, const char *path, bool follow, bool updateModified,
                 uint64_t modified) {
  Entry held;
  return files().setTimes(directory, path, follow, updateModified, modified);
}

int openFile(const char *path, int flags, int *descriptor) {
  Entry held;
  return files().open(path, flags, descriptor);
}

int openMemoryFile(const void *bytes, size_t length, int *descriptor) {
  Entry held;
  return files().openMemory(bytes, length, descriptor);
}
int openFileAt(int directory, const char *path, int flags, int *descriptor) {
  Entry held;
  return files().openAt(directory, path, flags, descriptor);
}

// The pipe behind a descriptor, looked up under the table lock and returned after releasing it.
//
// This is what services/files.md means by waiting outside the lock: the functions below look up
// what they read or write, release the lock, and only then wait. Blocking inside the lock would
// stop every other descriptor in the process, including the writer that would wake the reader: a
// deadlock.
std::shared_ptr<PipeDescription> pipeOf(int descriptor, bool *writer) {
  std::lock_guard held(tableLock());
  return files().pipeFor(descriptor, writer);
}

// The data side of the socket behind a descriptor, looked up under the table lock and used after
// releasing it, as for a pipe.
std::shared_ptr<SocketData> socketDataOf(int descriptor) {
  std::lock_guard held(tableLock());
  return files().socketDataFor(descriptor);
}

int readFile(int descriptor, void *buffer, size_t count, long *transferred) {
  if (auto socket = socketDataOf(descriptor)) {
    iovec vector{buffer, count};
    msghdr message{};
    message.msg_iov = &vector;
    message.msg_iovlen = 1;
    ssize_t received = 0;
    auto error = socket->receive(message, 0, &received);
    *transferred = received;
    return error;
  }

  bool writer = false;
  if (auto pipe = pipeOf(descriptor, &writer)) {
    // Reading the write end, as happens when the wrong descriptor is passed.
    if (writer) {
      return EBADF;
    }
    if (!count) {
      *transferred = 0;
      return 0;
    }
    return pipe->read(buffer, count, transferred);
  }

  StreamRead stream;
  {
    Entry held;
    if (auto error = files().read(descriptor, buffer, count, transferred, stream);
        error || !stream.started) {
      return error;
    }
  }

  // A stream read waits without the table lock, since the service may hold it indefinitely.
  files().awaitRead(stream);

  // A terminal event is delivered here rather than in the read's task, since the handler is the
  // program's own code and may call back into this table: zsh's SIGWINCH handler asks for the
  // window size at once. This is synchronous read handling, not asynchronous signal delivery.
  if ((stream.error == EINTR) && stream.signal) {
    base::deliverSignal(stream.signal);
    return EINTR;
  }

  if (!stream.error) {
    *transferred = stream.read;
  }
  return stream.error;
}

int writeFile(int descriptor, const void *buffer, size_t count, long *transferred) {
  if (auto socket = socketDataOf(descriptor)) {
    iovec vector{const_cast<void *>(buffer), count};
    msghdr message{};
    message.msg_iov = &vector;
    message.msg_iovlen = 1;
    ssize_t sent = 0;
    auto error = socket->send(message, 0, &sent);
    *transferred = sent;
    return error;
  }

  bool writer = false;
  if (auto pipe = pipeOf(descriptor, &writer)) {
    if (!writer) {
      return EBADF;
    }
    return pipe->write(buffer, count, transferred);
  }

  Entry held;
  return files().write(descriptor, buffer, count, transferred);
}

int wrapHandle(Handle handle, HandleRights rights, int *descriptor) {
  Entry held;
  return files().wrapHandle(handle, rights, descriptor);
}
int readHandle(int descriptor, Handle *duplicate, HandleRights *rights) {
  Entry held;
  return files().readHandle(descriptor, duplicate, rights);
}

int makePipe(int descriptors[2]) {
  Entry held;
  return files().makePipe(descriptors);
}

int seekFile(int descriptor, int64_t offset, int whence, int64_t *position) {
  Entry held;
  return files().seek(descriptor, offset, whence, position);
}

int closeFile(int descriptor) {
  Entry held;
  return files().close(descriptor);
}

int measureFile(int descriptor, const char *path, bool follow, base::FileInformation *into) {
  Entry held;
  return files().measure(descriptor, path, follow, into);
}

int measureFileAt(int directory, const char *path, bool follow, base::FileInformation *into) {
  Entry held;
  return files().measureAt(directory, path, follow, into);
}

int readLink(int directory, const char *path, void *buffer, size_t capacity, size_t *used) {
  Entry held;
  return files().readLink(directory, path, buffer, capacity, used);
}

int filePages(int descriptor, PagesetHandle *pages, uint64_t *offset, uint64_t *size) {
  Entry held;
  return files().pages(descriptor, pages, offset, size);
}

int openDirectory(const char *path, int *descriptor) {
  Entry held;
  return files().openDirectory(path, descriptor);
}

int readEntries(int descriptor, void *buffer, size_t capacity, size_t *used) {
  Entry held;
  return files().readEntries(descriptor, buffer, capacity, used);
}

int accessPath(const char *path, int mode) {
  Entry held;
  return files().access(path, mode);
}
int getCwd(char *buffer, size_t size) {
  Entry held;
  return files().getCwd(buffer, size);
}
int changeDirectory(const char *path) {
  Entry held;
  return files().chdir(path);
}
int duplicateFile(int descriptor, int minimum, int *copy) {
  Entry held;
  return files().duplicate(descriptor, minimum, copy);
}
int duplicateFileTo(int descriptor, int copy) {
  Entry held;
  return files().duplicateTo(descriptor, copy);
}
int fileStatusFlags(int descriptor, int *flags) {
  Entry held;
  return files().statusFlags(descriptor, flags);
}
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
    const auto *entry = find(descriptor);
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
  Entry held;
  return files().space(descriptor, path, into);
}

int fileStreamIndex(int descriptor, int *stream) {
  Entry held;
  return files().streamIndex(descriptor, stream);
}
int terminalMode(int descriptor, base::TerminalSettings *mode) {
  Entry held;
  return files().terminalMode(descriptor, mode);
}
int setTerminalMode(int descriptor, const base::TerminalSettings *mode) {
  Entry held;
  return files().setTerminalMode(descriptor, mode);
}
int terminalWindowSize(int descriptor, uint16_t *columns, uint16_t *rows) {
  Entry held;
  return files().windowSize(descriptor, columns, rows);
}
int fileReadinessEvent(int descriptor, EventHandle *event) {
  Entry held;
  return files().readinessEvent(descriptor, event);
}
int claimTerminalForeground(int descriptor, ChannelHandle controller) {
  Entry held;
  return files().claimTerminalForeground(descriptor, controller);
}
int releaseTerminalForeground(int descriptor) {
  Entry held;
  return files().releaseTerminalForeground(descriptor);
}

int openSocket(int family, int type, int protocol, int *descriptor) {
  Entry held;
  return files().makeSocket(family, type, protocol, descriptor);
}

int bindSocket(int descriptor, const sockaddr *address, socklen_t length) {
  Entry held;
  SocketControl *socket = nullptr;
  if (auto error = files().socketFor(descriptor, &socket)) {
    return error;
  }
  return socket->bind(address, length);
}

// The call under the lock, then the wait for the connection without it.
int connectSocket(int descriptor, const sockaddr *address, socklen_t length) {
  std::shared_ptr<SocketData> data;
  {
    Entry held;
    SocketControl *socket = nullptr;
    if (auto error = files().socketFor(descriptor, &socket)) {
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
  Entry held;
  SocketControl *socket = nullptr;
  if (auto error = files().socketFor(descriptor, &socket)) {
    return error;
  }
  return socket->listen(backlog);
}

// Asks for a connection under the lock and waits for one without it. The private bit is cleared
// before the second ask, so a connection arriving between an answer of EAGAIN and the wait is not
// missed.
int acceptSocket(int descriptor, int flags, sockaddr *address, socklen_t *length, int *accepted) {
  if (flags & ~(SOCK_NONBLOCK | SOCK_CLOEXEC)) {
    return EINVAL;
  }

  bool armed = false;
  for (;;) {
    std::shared_ptr<SocketData> data;
    {
      Entry held;
      SocketControl *socket = nullptr;
      if (auto error = files().socketFor(descriptor, &socket)) {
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
  std::shared_ptr<SocketData> data;
  {
    std::lock_guard held(tableLock());
    SocketControl *socket = nullptr;
    if (auto error = files().socketFor(descriptor, &socket)) {
      return error;
    }
    data = socket->data();
  }
  return data->send(*message, flags, sent);
}

int receiveSocketMessage(int descriptor, msghdr *message, int flags, ssize_t *received) {
  std::shared_ptr<SocketData> data;
  {
    std::lock_guard held(tableLock());
    SocketControl *socket = nullptr;
    if (auto error = files().socketFor(descriptor, &socket)) {
      return error;
    }
    data = socket->data();
  }
  return data->receive(*message, flags, received);
}

int shutdownSocket(int descriptor, int how) {
  Entry held;
  SocketControl *socket = nullptr;
  if (auto error = files().socketFor(descriptor, &socket)) {
    return error;
  }
  return socket->shutdown(how);
}

int socketName(int descriptor, bool peer, sockaddr *address, socklen_t capacity,
               socklen_t *length) {
  Entry held;
  SocketControl *socket = nullptr;
  if (auto error = files().socketFor(descriptor, &socket)) {
    return error;
  }
  return socket->name(peer, address, capacity, length);
}

int getSocketOption(int descriptor, int level, int name, void *value, socklen_t *length) {
  Entry held;
  SocketControl *socket = nullptr;
  if (auto error = files().socketFor(descriptor, &socket)) {
    return error;
  }
  return socket->getOption(level, name, value, length);
}

int setSocketOption(int descriptor, int level, int name, const void *value, socklen_t length) {
  Entry held;
  SocketControl *socket = nullptr;
  if (auto error = files().socketFor(descriptor, &socket)) {
    return error;
  }
  return socket->setOption(level, name, value, length);
}

int setFileStatusFlags(int descriptor, int flags) {
  Entry held;
  return files().setStatusFlags(descriptor, flags);
}

int readableBytes(int descriptor, int *bytes) {
  std::shared_ptr<SocketData> data;
  {
    std::lock_guard held(tableLock());
    SocketControl *socket = nullptr;
    if (auto error = files().socketFor(descriptor, &socket)) {
      return (error == ENOTSOCK) ? ENOTTY : error;
    }
    data = socket->data();
  }
  return data->pending(bytes);
}

// Designated initializers, since the table is function pointers of similar types: inserting a
// member into a positional initializer would shift every later entry, and several would still
// compile.
constexpr base::FileOperations kOperations = {.open = openFile,
                                              .openMemory = openMemoryFile,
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
                                              .statusFlags = fileStatusFlags,
                                              .resize = resizeFile,
                                              .remove = removePath,
                                              .makeDirectory = makeDirectoryAt,
                                              .rename = renamePath,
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
                                              .readableBytes = readableBytes,
                                              .resolveName = resolveName,
                                              .resolveAddress = resolveAddress,
                                              .addressesConfigured = addressesConfigured};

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
  files::Entry held;
  return files::files().openRoot(root, device);
}
} // namespace desktop::vfs
