/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   The descriptor table
 *   Desktop C++ Base Library
 **********************************************************/
#include <console.capnp.h>
#include <console.rpc.h>

#include <abi-bits/errno.h>
#include <abi-bits/fcntl.h>
#include <abi-bits/seek-whence.h>
#include <algorithm>
#include <base/executor.h>
#include <base/files.h>
#include <base/handle.h>
#include <base/pageset.h>
#include <base/process.h>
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
#include <limits.h>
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

// As many descriptors as one process may hold. There is nothing below this to run out of, so the
// only thing a limit is for is refusing dup2(fd, 1 << 30) rather than trying to size a table for
// it.
constexpr int kDescriptorLimit = 4096;

bool isTerminalPath(std::string_view path) {
  return (path == "/dev/tty") || (path == "/dev/console");
}

// One open file: the pages it lives in, where this process put them, and how far a reader has got.
//
// The channel it was opened on is not kept. What a descriptor is for is the bytes, and the bytes
// are the pageset; the file system holds the file for as long as anything holds a handle to its
// pages, so closing the channel here costs nothing and saves a channel per open file.
struct FileDescription {
  base::Pageset pages;
  base::Vmar reservation;
  const uint8_t *at = nullptr;

  // The channel the file was opened on, kept only for a descriptor that can write.
  //
  // A reader does not need it: what a descriptor is for is the bytes, and the bytes are the
  // pageset. A writer does -- setting the length and writing back are things only the file system
  // can do, and both are asked of the file rather than of its pages.
  base::Channel channel;
  bool writable = false;

  // Whether anything has been written through the mapping since it was last flushed, so that
  // closing a descriptor nothing wrote to costs no message.
  bool dirty = false;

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

  // Used only for a walk asked to stop at a symbolic link. A link is not opened as a file and has
  // no pages; its bytes are the target Directory.readLink returned.
  bool symbolic = false;
  std::string target;
};

// A descriptor that is neither a file nor a stream: a fixed run of bytes somebody supplied, read
// once and then finished with.
//
// What a here-document is. Upstream zsh writes one to a temporary file, opens it and unlinks it,
// which needs a writable temporary directory and needs a removed file to stay readable --
// Directory.remove says in so many words that it does not, because the blocks behind the name are
// given back. There is nothing to remove here and nothing for a freed block to be read out of.
struct MemoryDescription {
  std::vector<uint8_t> bytes;
  uint64_t position = 0;
};

// Process-local pipe buffer with its own lock and wait state. Descriptor lookup
// releases the table lock before waiting, so a blocked pipe leaves other descriptors
// usable. Stream servers expose pipe ends to child processes.
struct PipeDescription {
  // What ports/zsh/launcher.cpp gives a pipeline stage, so that a pipe made here and a pipe made
  // by the shell hold the same amount before a writer has to wait.
  static constexpr size_t kCapacity = 64 * 1024;

  std::mutex lock;
  std::condition_variable changed;
  std::deque<uint8_t> bytes;

  // How many descriptors are still open on each end. A read sees end-of-file when the buffer is
  // empty and no writer is left; a write fails when no reader is.
  size_t readers = 0;
  size_t writers = 0;

  int read(void *into, size_t count, long *transferred) {
    std::unique_lock held(lock);
    changed.wait(held, [this] { return !bytes.empty() || !writers; });

    auto moved = (count < bytes.size()) ? count : bytes.size();
    auto *out = static_cast<uint8_t *>(into);
    for (size_t index = 0; index < moved; ++index) {
      out[index] = bytes.front();
      bytes.pop_front();
    }

    if (moved) {
      // Room appeared, so a writer that had filled it can go on.
      changed.notify_all();
    }

    // Zero with no writer left is end of file, which is what a caller reads as the pipe being
    // finished rather than as an error.
    *transferred = static_cast<long>(moved);
    return 0;
  }

  // Everything, or as much as there was a reader for.
  //
  // **Not what fits.** A blocking write returns when it has written all of it -- POSIX says so in
  // as many words -- and more than the buffer holds is the ordinary case rather than the odd one:
  // half a megabyte through a 64 KiB pipe is four hundred waits for the reader to make room. A
  // short return here instead looks to a caller like a pipe that quietly truncates, because
  // os.write() and write(2) alike report the count and say nothing else.
  int write(const void *from, size_t count, long *transferred) {
    const auto *in = static_cast<const uint8_t *>(from);
    size_t done = 0;

    std::unique_lock held(lock);
    while (done < count) {
      changed.wait(held, [this] { return (bytes.size() < kCapacity) || !readers; });

      // Nobody left to read it. POSIX raises SIGPIPE as well as answering EPIPE; nothing here
      // delivers a signal that was not asked for by a terminal read, so the error is the whole of
      // it -- which is what a caller that ignores SIGPIPE sees on any system. What was already
      // written is reported instead when there is some, since those bytes are really in there.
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

      changed.notify_all();
    }

    *transferred = static_cast<long>(done);
    return 0;
  }

  // Both directions, without waiting for either. A pipe with no writer left is readable because
  // the read that reports end of file completes at once, and one with no reader left is writable
  // because the write that reports EPIPE does too.
  void readiness(bool writer, bool *readable, bool *writable) const {
    *readable = !writer && (!bytes.empty() || !writers);
    *writable = writer && ((bytes.size() < kCapacity) || !readers);
  }
};

// One more descriptor on an end, and one fewer. Both are called with the table lock held and take
// the pipe's lock inside it, which is the only order these two are ever taken in -- reading and
// writing take the pipe's alone, having let go of the table's.
inline void attachPipe(const std::shared_ptr<PipeDescription> &pipe, bool writer) {
  if (!pipe) {
    return;
  }
  std::lock_guard held(pipe->lock);
  ++(writer ? pipe->writers : pipe->readers);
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
  }

  // The last writer closing is what turns a waiting read into end of file, and the last reader
  // closing is what turns a waiting write into EPIPE. Both are somebody else's wait, so the wake
  // has to happen here rather than being noticed later.
  pipe->changed.notify_all();
}

struct DirectoryEntry {
  std::string name;

  // What readdir reports as d_type, kept as the schema's own value rather than as a pair of flags:
  // the three are exclusive and the translation belongs in one place.
  ::Kind kind = ::Kind::FILE;

  // What readdir reports as d_ino. Zero for a backend that numbers nothing, which readEntries
  // below stands in for rather than repeating across every entry.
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

struct Descriptor {
  bool open = false;
  int stream = -1;

  // What it was opened with, which is what fcntl(F_GETFL) reports and what O_APPEND is remembered
  // in. A duplicate shares it, as it shares the position.
  int flags = 0;

  std::shared_ptr<FileDescription> file;
  std::shared_ptr<DirectoryDescription> directory;
  std::shared_ptr<MemoryDescription> memory;

  // One end of a pipe. Which end is not a property of the object -- both descriptors share it --
  // so it is recorded here, and a duplicate carries it along with the pointer.
  std::shared_ptr<PipeDescription> pipe;
  bool writer = false;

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
  int openMemory(const void *bytes, size_t length, int *descriptor);
  int makePipe(int descriptors[2]);

  // The pipe behind a descriptor, or null. Handed out so that the waiting can happen with the
  // table lock let go -- see the note on PipeDescription.
  std::shared_ptr<PipeDescription> pipeFor(int descriptor, bool *writer);
  int openAt(int directory, const char *path, int flags, int *descriptor);
  // A terminal read that a window change or an interrupt ended reports the signal it owes rather
  // than delivering it: the handler is the program's own code, and it runs with the table lock let
  // go. See readFile below.
  int read(int descriptor, void *buffer, size_t count, long *transferred, int *raised);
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
  int readiness(int descriptor, bool *readable, bool *writable);
  int streamIndex(int descriptor, int *stream);
  int claimTerminalForeground(int descriptor, ChannelHandle controller);
  int releaseTerminalForeground(int descriptor);
  int space(int descriptor, const char *path, base::FileSpace *into);

  // A second channel to the root open() walks from. See desktop::vfs::openRoot.
  SystemCallError openRoot(ChannelHandle &root, uint64_t &device);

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

  // The stream this process was given for one of the three, and nothing opened on its behalf. What
  // isTerminal() asks, so that deciding how to buffer a stream never opens a console.
  rpc::Stream::Client *givenStreamFor(int descriptor);

  // The channel this process was built holding for one of the three, which is invalid for a
  // descriptor nobody chose one for.
  static ChannelHandle givenChannelFor(int descriptor);

  // The transport under what streamFor() resolved: the descriptor's own when it was given a
  // stream, and the console's when it fell back to that. What says whether a call that failed
  // failed because the far end has gone.
  base::rpc::Client *transportFor(int stream);

  // Whether one of the three is a terminal. A stream that will not say is not one, which is the
  // same reading as ENOTTY: a pipe answers false, and a capture in a test implements no mode at
  // all and so answers nothing. A descriptor nobody gave this process a stream for answers yes
  // without opening anything, because what it would write through is the console or the debug
  // port and both are terminals.
  bool isTerminal(int stream);

  // Which of the three streams this process's terminal is, or -1 when none of them is one.
  //
  // What /dev/tty names is the terminal, not descriptor zero. `command | more` gives the pager a
  // pipe on descriptor zero, and the keyboard it opens /dev/tty to read a keypress from is the one
  // it is printing to. Reading the pipe instead returns end of file forever, which upstream more
  // answers by redrawing its prompt rather than by stopping.
  //
  // There are no sessions here, so a process's terminal is whichever of the three streams it was
  // built with is one. Standard input first, because that is the one a program reading its terminal
  // was given whenever anything gave it one.
  int terminalStream();

  Descriptor *find(int descriptor) {
    auto index = static_cast<size_t>(descriptor);
    if ((descriptor < 0) || (index >= descriptors_.size()) || !descriptors_[index].open) {
      return nullptr;
    }

    return &descriptors_[index];
  }

  int place(Descriptor opened, int minimum, int *descriptor);

  // Walks to a path and maps what it names. The status is an errno.
  int locate(const char *path, FileDescription &into, bool &directory, bool followLast = true);
  int list(const char *path, DirectoryDescription &directory);
  int normalize(const char *path, std::string &normalized) const;

  // Makes a name in the directory that will hold it, which is what O_CREAT and mkdir() both do.
  // The path is already resolved, which is what separates this from makeDirectory below.
  int create(const std::string &resolved, bool directory);

  // Asks the file to be a different length, and re-maps when it grew past the pages it had. A
  // mapping keeps the window it was given, so reaching what a file grew into means mapping again.
  int setLength(FileDescription &file, uint64_t length);

  // Writes back what has been written through a file's pages.
  int flush(FileDescription &file);

  // normalize(), but against a descriptor's directory instead of the working directory. An
  // absolute path and AT_FDCWD both mean the working directory, which is what the *at() family
  // says they mean.
  int resolveAt(int directory, const char *path, std::string &normalized);
  int streamOf(int descriptor);

  // The stream behind a descriptor that is one of the three, or a duplicate of one. Null for a
  // file, which is what makes ENOTTY the answer to asking a file about its terminal.
  //
  // A program asking for terminal modes or a window size is asking about the thing it writes
  // through, so this resolves the console the way writing does. isTerminal() is the one that must
  // not: nothing asks it on purpose.
  rpc::Stream::Client *terminalFor(int descriptor) {
    auto stream = streamOf(descriptor);
    return (stream >= 0) ? streamFor(stream) : nullptr;
  }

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

    // Whether it is a terminal, asked of it once. Separate from `reached` because writing to a
    // stream should not cost the question: a program that only prints never needs the answer, and
    // one that calls isatty() or fstat() asks for it there.
    //
    // Answered once and kept, including the answer a descriptor nothing was given for is given
    // without asking anything. stdio decides how to buffer a stream from the first answer it gets,
    // so a later one that disagreed would change nothing except what this says.
    bool asked = false;
    bool terminal = false;
  };

  Stream streams_[kStandardStreams];
};

// Initial working directory comes from PWD, defaulting to root. Do not resolve it
// until file access is needed, so constructing the descriptor table stays independent
// of storage startup. An invalid PWD causes relative-path lookup to fail.
Files::Files() {
  // The three a process was built holding. Ordinary entries, so that closing one closes it and
  // dup2() may put a file where one of them was -- which is what a shell does to redirect. What
  // each of them writes to is resolved on first use; see streamFor().
  descriptors_.resize(kStandardStreams);
  for (int stream = 0; stream < kStandardStreams; ++stream) {
    auto &entry = descriptors_[static_cast<size_t>(stream)];
    entry.open = true;
    entry.stream = stream;

    // Both directions, whichever of the three it is: a terminal is one object read and written
    // through the same channel, and a duplicate of one has to report the same -- see
    // services/terminal.md for what zsh does with the answer.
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
  // Built on first use rather than at startup, so that a program linking this library but never
  // opening a file makes no port and no executor.
  static Files instance;
  return instance;
}

// Serializes the descriptor table and its executor at FileOperations entry points.
// Internal Files methods may call each other without recursively taking this lock.
// Local pipe waits release it so another descriptor operation can make progress.
std::mutex &tableLock() {
  static std::mutex lock;
  return lock;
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

SystemCallError Files::openRoot(ChannelHandle &root, uint64_t &device) {
  if (!reach()) {
    return SystemCallError::kNotFound;
  }

  rpc::Vfs::Client namespaces(*namespaceTransport_);
  executor_.spawn(rootOf(executor_, namespaces, root, device));
  executor_.run();
  return root.isValid() ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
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

// Whether a failed call means the far end has gone rather than one call going wrong.
//
// kNotFound is what writing to a closed channel answers, kCanceled is what a pending call is
// failed with when the reader ends under it, and a transport that has finished has seen the close
// itself. The first two are what the very first call after a hangup gets: the reader may not have
// had its turn yet, so finished() alone would answer that one wrongly.
bool streamGone(SystemCallError status, const base::rpc::Client &transport) {
  return (status == SystemCallError::kNotFound) || (status == SystemCallError::kCanceled) ||
         transport.finished();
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
base::Task readFromStream(base::Executor &executor, rpc::Stream::Client &stream,
                          const base::rpc::Client &transport, void *buffer, size_t count,
                          long &read, int &error, int &signal) {
  auto request = stream.readRequest();
  request.setCount(static_cast<uint32_t>(count > UINT32_MAX ? UINT32_MAX : count));

  auto received = co_await request.send();
  if (!received.ok()) {
    // A terminal that has gone is the end of its input, and no bytes read is how that is said. A
    // reader told EIO instead goes round its loop and asks again; one told the input ended stops,
    // which is what closing the window meant.
    error = streamGone(received.status(), transport) ? 0 : EIO;
  } else {
    switch (received.results().getEvent()) {
    case ::ReadEvent::WINDOW_CHANGED:
      signal = SIGWINCH;
      error = EINTR;
      executor.stop();
      co_return;
    case ::ReadEvent::INTERRUPT:
      signal = SIGINT;
      error = EINTR;
      executor.stop();
      co_return;
    case ::ReadEvent::NONE:
      break;
    }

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

// What the terminal behind a stream is doing, and how big it is. Three messages rather than one
// because they are three questions: what a caller may not change, what it may, and what neither of
// them is.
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

base::Task readinessOfStream(base::Executor &executor, rpc::Stream::Client &stream,
                             const base::rpc::Client &transport, bool &readable, bool &writable,
                             int &error) {
  auto answered = co_await stream.readinessRequest().send();
  if (!answered.ok()) {
    // A stream that has gone is ready both ways: the read that reports the end of it and the write
    // that fails both answer at once rather than waiting. An error here fails poll() instead, and
    // a caller that polls around a delay then has no delay left.
    readable = writable = streamGone(answered.status(), transport);
    error = readable ? 0 : EIO;
  } else {
    readable = answered.results().getReadable();
    writable = answered.results().getWritable();
    error = 0;
  }

  executor.stop();
}

base::Task claimForegroundOfStream(base::Executor &executor, rpc::Stream::Client &stream,
                                   ChannelHandle controller, int &error) {
  auto request = stream.claimForegroundRequest();
  request.handles.controller = base::ChannelRef(controller);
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

  if (opened.directory.isValid()) {
    directory = true;
    error = 0;

    // One more message, to ask the directory when it was written. It cannot come from the walk
    // that reached it: what a directory knows about itself is in the entry its parent holds, and
    // each component here was opened by name rather than listed. A backend that records nothing
    // answers zero, and one that does not answer at all leaves it zero -- neither is a reason to
    // fail an open. See Directory.info in services/filesystem.capnp.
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

  // Kept for a writer and closed for a reader. Setting the length and writing back are asked of the
  // file, so a descriptor that can do either has to keep the channel it was opened on.
  if (into.writable) {
    into.channel = base::Channel(opened.file);
  } else {
    base::handleClose(opened.file);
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
    // A pageset arriving over a channel says nothing about how large it is, so what it is adopted
    // as is what the window says it has to be. The whole of it is mapped rather than the file's own
    // pages, so that an offset into the pageset is an offset into this mapping too -- which is what
    // a read has to be arithmetic on.
    into.pages = base::Pageset(base::PagesetRef(placed.handles.pages, static_cast<size_t>(extent)));
    into.reservation = base::Vmar::reserve(kCurrentAddressSpace, static_cast<size_t>(extent));

    // A writable window, for a descriptor that can write. The kernel refuses one over a handle
    // without the right, which is what a read-only mount hands out -- so this is where opening a
    // file on the system volume for writing fails, whatever this library thought.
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

// Making a name, taking one out, and renaming one, which are three calls on the directory that
// holds it rather than on a path. openParent is the walk that finds that directory.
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

  // A one-component path is a name in the directory the walk started from, and openParent hands
  // back nothing for that: there is nothing above the root to give.
  std::unique_ptr<base::rpc::Client> transport;
  std::unique_ptr<rpc::Directory::Client> owned;
  auto *held = &root;

  if (parent.directory.isValid()) {
    transport = std::make_unique<base::rpc::Client>(executor, parent.directory,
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

    // A file created this way is reached again by opening it, so the handle it answers with is one
    // nothing here wants.
    if (made.ok() && made.handles.file.isValid()) {
      base::handleClose(made.handles.file);
    }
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
    transport->stop();
    base::handleClose(parent.directory);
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
  if (parent.directory.isValid()) {
    transport = std::make_unique<base::rpc::Client>(executor, parent.directory,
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
    transport->stop();
    base::handleClose(parent.directory);
  }
  executor.stop();
  co_return;
}

// Setting a file's length, and writing back what was written to it. Both are asked of the file
// rather than of its pages, which is why a writable descriptor keeps the channel it was opened on.
base::Task changeFile(base::Executor &executor, ChannelHandle channel, bool flushing,
                      uint64_t length, uint64_t &size, int &error) {
  error = EBADF;
  if (!channel.isValid()) {
    executor.stop();
    co_return;
  }

  base::rpc::Client transport(executor, channel, rpc::File::kInterfaceId);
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

  transport.stop();
  executor.stop();
  co_return;
}

// The directory above a normalized path, which is what ".." names, and the path itself for the
// root. Textual, because normalize() resolves ".." textually too -- what this describes has to be
// what a program reaches when it reads the name and walks to it.
std::string parentOf(const std::string &path) {
  auto slash = path.rfind('/');
  return slash ? path.substr(0, slash) : "/";
}

// What a directory says its inode is, for one the caller is not otherwise opening. Zero for a
// directory that cannot be reached or a backend that numbers nothing; the caller stands in for it.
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
  if (!opened.directory.isValid()) {
    if (opened.file.isValid()) {
      base::handleClose(opened.file);
    }
    co_return uint64_t{0};
  }

  base::rpc::Client transport(executor, opened.directory, rpc::Directory::kInterfaceId);
  rpc::Directory::Client asked(transport);
  transport.start();

  auto described = co_await asked.infoRequest().send();
  auto inode = described.ok() ? described.results().getInode() : uint64_t{0};

  transport.stop();
  base::handleClose(opened.directory);
  co_return inode;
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

  // The two names every directory holds and no backend records. They are made here rather than in
  // each filesystem so that the namespace's own directories and every mount point have them too,
  // and so that a backend asking whether a directory is empty still sees an empty one as empty.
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
    transport->stop();
    base::handleClose(openedHandle);
  }
  executor.stop();
}

// Whether a path names a directory by the way it is written rather than by what is at the end of
// it: one ending in a slash, in "." or in "..". POSIX resolves such a path as if a "." were
// appended to it, so its last component is never a symbolic link -- which is what makes lstat(".")
// answer for the directory a walk ends in and not for a link that was followed to reach it.
//
// normalize() below strips these components, so the question has to be asked of the path as the
// caller wrote it.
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

// The lowest free descriptor at or above a minimum, which is what open() promises and what makes
// the close-then-open half of a shell's redirection land where it means to.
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

  // There is no mounted /dev. These two names are process-local views of the terminal this process
  // was built with, which is what applications opening their controlling tty need. Keeping it as a
  // stream descriptor also makes fstat, termios and readiness take exactly the same path as
  // descriptor zero.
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

  // Making one, which is a different call on the directory that will hold it. O_EXCL is the
  // difference between "make sure this exists" and "make this, and say so if it already did".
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
  opened.file = std::move(file);
  opened.path = std::move(resolved);

  // Emptied before anything is written, which is the whole of what O_TRUNC means. It happens after
  // the mapping rather than before, because setting the length is what the file was opened to be
  // able to do.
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

// A descriptor over bytes the caller supplies. Read-only, unnamed, and not a file: nothing on any
// volume corresponds to it, so it costs no message and needs no cleaning up.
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

// pipe(), which is two descriptors over one buffer.
//
// Read end first, as pipe() reports them: descriptors[0] is read and descriptors[1] is written,
// and a caller that has them the wrong way round is a caller whose pipe silently never delivers.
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
    // The first one is already in the table, and a pipe with one end is not a pipe.
    close(read);
    return error;
  }

  // Counted only once both are placed, so that the failure above leaves nothing believing it has
  // a reader.
  shared->readers = 1;
  shared->writers = 1;

  descriptors[0] = read;
  descriptors[1] = written;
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

// Which of the streams this process was built holding is behind a descriptor, or -1 for a file.
// A duplicate carries the answer with it, so this is a question about the entry rather than about
// the number: after `> file` descriptor 1 is a file, and after `exec 3>&1` descriptor 3 is not.
int Files::streamOf(int descriptor) {
  auto *entry = find(descriptor);
  return entry ? entry->stream : -1;
}

int Files::read(int descriptor, void *buffer, size_t count, long *transferred, int *raised) {
  *raised = 0;

  auto stream = streamOf(descriptor);
  if (stream >= 0) {
    // Any of the three, in either direction. A terminal is one object read and written through the
    // same channel -- zsh takes its tty from a duplicate of descriptor 0 and then draws on it --
    // and which way a stream is used is the caller's business rather than the number's. A stream
    // that fails a read says so; one that has gone reads as the end of its input.
    if (!count) {
      *transferred = 0;
      return 0;
    }

    auto *client = streamFor(stream);
    auto *transport = transportFor(stream);
    if (!client || !transport) {
      return EIO;
    }

    long read = 0;
    int error = EIO;
    int signal = 0;
    executor_.spawn(
        readFromStream(executor_, *client, *transport, buffer, count, read, error, signal));
    executor_.run();

    // These two terminal events are reported rather than delivered inside the coroutine: a handler
    // is the program's own code and may ask the C library questions of its own, each of which is a
    // spawn and a run on this executor, and the first thing a SIGWINCH handler asks for is the new
    // window size -- which takes the table lock this call is holding. So the caller delivers it,
    // with the lock let go. This is synchronous read handling, not asynchronous signal delivery
    // into a thread.
    if ((error == EINTR) && signal) {
      *raised = signal;
      return EINTR;
    }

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
  auto stream = streamOf(descriptor);

  // A file, which is the pages and a memcpy into them -- the same as reading one, in the other
  // direction. The first touch of each page faults, and the file system is asked where the bytes
  // will go before the store is allowed to happen.
  if (stream < 0) {
    auto *entry = find(descriptor);
    if (!entry) {
      return EBADF;
    }

    if (entry->directory) {
      return EBADF;
    }

    if (!entry->file || !entry->file->writable) {
      return EBADF;
    }

    auto &file = *entry->file;
    if (!count) {
      *transferred = 0;
      return 0;
    }

    // Appending is writing at the end as it is now rather than where this descriptor last was,
    // which is the whole of what O_APPEND promises.
    if (entry->flags & O_APPEND) {
      file.position = file.size;
    }

    auto end = file.position + count;
    if ((end < file.position) || (end > 0xffffffffull)) {
      return EFBIG;
    }

    // Longer first, because a write past the end of a file is what makes it longer and the pages
    // it will go in do not exist until it is.
    if (end > file.size) {
      if (auto error = setLength(file, end)) {
        return error;
      }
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
  // terminal that has gone rather than a reason to write somewhere else. The caller is told so:
  // diverting to the log instead leaves a program whose console window was closed printing to the
  // debug port for as long as it runs, which is what a redraw loop does forever.
  if (auto *client = streamFor(stream)) {
    long written = 0;
    int error = EIO;
    executor_.spawn(writeToConsole(executor_, *client, buffer, count, written, error));
    executor_.run();

    if (error) {
      return error;
    }

    *transferred = written;
    return 0;
  }

  // The debug port, for a program whose console cannot be reached at all: before the Device Manager
  // has bound a display, or on a machine that has none. Output landing in the log is not where it
  // belongs, and it is better than a program that cannot say anything at all.
  size_t written = 0;
  auto error = base::debugWrite(buffer, count, &written);
  if (error != SystemCallError::kSuccess) {
    return static_cast<int>(error);
  }

  *transferred = static_cast<long>(written);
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

// The Stream this process was given for one of the three descriptors, or null when it was given
// none. That a stream given wins over the console is the whole of what redirecting is: whoever
// built the process chose a channel, and the descriptor is that channel.
//
// A descriptor nobody chose a channel for is left unresolved rather than answered with the
// console, so that asking whether it is a terminal costs nothing. See streamFor().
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
  stream.transport =
      std::make_unique<base::rpc::Client>(executor_, given, rpc::Stream::kInterfaceId);
  stream.owned = std::make_unique<rpc::Stream::Client>(*stream.transport);
  stream.transport->start();
  stream.client = stream.owned.get();
  return stream.client;
}

// Where bytes go: the stream this process was given, or the console when it was given none. Opened
// once however many descriptors want it -- two descriptors on one channel are two descriptors on
// one screen, which is what they were.
//
// Reached by moving bytes, and by a program asking for the modes or the width of what it writes
// through. Not by isTerminal(), which is answered from what this process holds: opening the console
// starts the Console service and puts a window on the screen, and stdio asks whether a stream is a
// terminal before flushing it -- of every stream, as every program exits, written to or not.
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
  if (!reachConsole()) {
    return nullptr;
  }

  stream.client = console_.get();
  return stream.client;
}

base::rpc::Client *Files::transportFor(int stream) {
  if ((stream < 0) || (stream >= kStandardStreams)) {
    return nullptr;
  }

  auto &entry = streams_[stream];
  return entry.transport ? entry.transport.get() : consoleTransport_.get();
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
  if (entry && entry->pipe) {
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

  // Past the end is allowed, as it is everywhere: a read from there answers nothing, and there is
  // nothing to write that would make a hole.
  file.position = static_cast<uint64_t>(reached);
  *position = reached;
  return 0;
}

int Files::close(int descriptor) {
  auto *file = find(descriptor);
  if (!file) {
    return EBADF;
  }

  // Written back before the descriptor goes, when this was the last one holding the file. A
  // duplicate shares the description, so a close that leaves one behind leaves the writing to it.
  if (file->file && (file->file.use_count() == 1)) {
    (void)flush(*file->file);
  }

  detachPipe(file->pipe, file->writer);

  *file = Descriptor{};
  return 0;
}

int Files::measure(int descriptor, const char *path, bool follow, base::FileInformation *into) {
  *into = {};

  if (descriptor >= 0) {
    auto *entry = find(descriptor);
    if (!entry) {
      return EBADF;
    }

    // A stream rather than a file. The C library asks: stdio calls fstat on every stream it opens
    // to decide how to buffer it, and a console told it was a regular file of no length is a
    // console stdio would try to seek. It is the entry that is asked and not the number, so a
    // descriptor a shell redirected to a file answers as the file -- which is what isatty() reads.
    //
    // Which of the two kinds of stream it is comes from the stream itself. Every one of them used
    // to answer as a terminal, so a program on the reading end of a pipe was told somebody was
    // watching and laid its output out for a screen nobody had.
    if (entry->stream >= 0) {
      into->kind = isTerminal(entry->stream) ? base::FileKind::kCharacter : base::FileKind::kFifo;
      return 0;
    }

    // A pipe is the other thing isatty() has to say no to, and stdio has to be told it cannot be
    // seeked. What it holds is bytes in flight rather than a length, so it reports none.
    if (entry->pipe) {
      into->kind = base::FileKind::kFifo;
      return 0;
    }

    if (entry->memory) {
      into->kind = base::FileKind::kRegular;
      into->size = entry->memory->bytes.size();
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

  // By path, which means walking to it and mapping it to find out about it. The mapping is dropped
  // again: what was asked for is the description, and a program that wants the bytes opens it.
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

  // A directory reports no size -- its length is not something the formats agree on, and
  // DirectoryEntry says zero for one too -- but it does report when it was written, which walk()
  // asked it for.
  into->kind = measured.symbolic ? base::FileKind::kSymbolic
               : directory       ? base::FileKind::kDirectory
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
  if (!entry || !entry->file) {
    return EBADF;
  }
  auto &file = *entry->file;

  try {
    // A duplicate, because a mapping made from this outlives the descriptor and closing one must
    // not take the other's pages with it.
    //
    // Write where the descriptor has it, which is what makes MAP_SHARED with PROT_WRITE a write to
    // the file: the pages are the cache, so there is nothing else for a shared mapping to be.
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

  // What a name turns out to be has to agree with what was asked, because rmdir() of a file and
  // unlink() of a directory are both errors and the service is asked to take out a name rather than
  // a kind.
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

  // Namespace directories such as /Volumes are not names a mounted file system owns, but mkdir()
  // still has to recognise that they already exist. changeName() cannot answer that question for
  // the synthetic root, so perform the POSIX existence check before asking a format to create it.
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

  // Within one directory only. A move across directories is EXDEV, which every caller already
  // handles because it is what a move between file systems answers with -- and copying and removing
  // is what they do about it.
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

  // The directory service replaces a destination of the same kind in the same request, as POSIX
  // rename() does, so nothing sees the destination missing in between. This is the save pattern
  // editors and the settings library use: write FILE.tmp completely, then rename it over FILE.
  // kInvalid, which changeName reports as EXDEV, is a destination of the other kind.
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
  executor_.spawn(changeFile(executor_, file.channel.handle(), false, length, size, error));
  executor_.run();
  if (error) {
    return error;
  }

  file.size = size;

  // A mapping keeps the window it was given, so a file that grew past what it had is one whose
  // pages have to be placed again. The old mapping goes with the reservation it was in.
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

    // The handle is the same one, adopted twice, so the old wrapper must not close it.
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
  executor_.spawn(changeFile(executor_, file.channel.handle(), true, 0, size, error));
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
    if (!entry || !entry->file) {
      return EBADF;
    }

    return setLength(*entry->file, length);
  }

  // By path, which is truncate() rather than ftruncate(). It is an open, a resize and a close: what
  // makes a file shorter is the file system, and reaching it means holding it.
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

  // Access time is not recorded. It is still a metadata update, so validate the target and the
  // mount's writability rather than allowing a nonexistent or read-only name to succeed.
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

  // Everything reachable is readable, and files in it may be launched -- so execute checks are
  // existence checks until file system permissions exist. Writing is what the format says about the
  // file, which is also what a read-only mount reports for everything on it.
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

// A copy of the whole entry, which is what makes a duplicate share the position and the flags as
// well as the file: they are one description under two numbers, as POSIX has always had it.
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

// The same, onto a number the caller chooses rather than the lowest free one. This is dup2(), and
// it is the whole of what a shell does to redirect: open the file, put it where the command will
// look, and put back afterwards what was saved.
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

  // What was there is closed first, and closing means the same here as it does in close(): the
  // last descriptor holding a file it wrote to is what writes it back, and dropping the entry
  // without that would lose the bytes silently.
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

// streamOf(), as the C library asks it: an error for a descriptor that is not open, so that a
// caller can tell "closed" from "a file" -- which a shell must, since >&- and > file are different
// things to hand a child.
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
    // Both directions, whichever of the three it is. A terminal is one object read and written
    // through the same channel, and zsh takes its tty from descriptor 0 only when this says so --
    // see services/terminal.md.
    *flags = O_RDWR;
    return 0;
  }
  auto *entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }
  // What it was opened with, which for a directory is whatever openDirectory left behind plus the
  // bit that says it is one.
  *flags = entry->flags | (entry->directory ? O_DIRECTORY : 0);
  return 0;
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

  // Nobody gave this process a stream for it, so what it would write through is the console -- or
  // the debug port, when there is no console to be had. Both are terminals, and both say so, which
  // is why this is answered here rather than by opening one.
  //
  // Opening one costs a program that has nothing to say a Console service and a window on the
  // screen, and stdio asks this of every stream as a program exits: it decides how to buffer a
  // stream before flushing it, whether or not anything was ever written. That question is nobody's
  // reason to have a console.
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
  executor_.spawn(claimForegroundOfStream(executor_, *client, controller, error));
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

int Files::readiness(int descriptor, bool *readable, bool *writable) {
  *readable = false;
  *writable = false;

  auto stream = streamOf(descriptor);
  if (stream >= 0) {
    auto *client = streamFor(stream);
    auto *transport = transportFor(stream);
    if (!client || !transport) {
      return EIO;
    }

    int error = EIO;
    executor_.spawn(readinessOfStream(executor_, *client, *transport, *readable, *writable, error));
    executor_.run();
    return error;
  }

  auto *entry = find(descriptor);
  if (!entry) {
    return EBADF;
  }

  // The one descriptor here that can genuinely not be ready. Asked without waiting, which is the
  // whole of what poll() and select() want, and answered under the pipe's own lock.
  if (entry->pipe) {
    std::lock_guard held(entry->pipe->lock);
    entry->pipe->readiness(entry->writer, readable, writable);
    return 0;
  }

  if (!entry->file && !entry->memory) {
    return ENOSYS;
  }

  // A regular file never waits for bytes to arrive or room to become available. EOF is readable:
  // the read that reports it completes immediately.
  *readable = true;
  *writable = true;
  return 0;
}

int resizeFile(int descriptor, const char *path, uint64_t length) {
  std::lock_guard held(tableLock());
  return files().resize(descriptor, path, length);
}

int removePath(int directory, const char *path, bool isDirectory) {
  std::lock_guard held(tableLock());
  return files().remove(directory, path, isDirectory);
}

int makeDirectoryAt(int directory, const char *path) {
  std::lock_guard held(tableLock());
  return files().makeDirectory(directory, path);
}

int renamePath(int fromDirectory, const char *from, int toDirectory, const char *to) {
  std::lock_guard held(tableLock());
  return files().rename(fromDirectory, from, toDirectory, to);
}

int syncFile(int descriptor) {
  std::lock_guard held(tableLock());
  return files().sync(descriptor);
}

int setFileTimes(int directory, const char *path, bool follow, bool updateModified,
                 uint64_t modified) {
  std::lock_guard held(tableLock());
  return files().setTimes(directory, path, follow, updateModified, modified);
}

int openFile(const char *path, int flags, int *descriptor) {
  std::lock_guard held(tableLock());
  return files().open(path, flags, descriptor);
}

int openMemoryFile(const void *bytes, size_t length, int *descriptor) {
  std::lock_guard held(tableLock());
  return files().openMemory(bytes, length, descriptor);
}
int openFileAt(int directory, const char *path, int flags, int *descriptor) {
  std::lock_guard held(tableLock());
  return files().openAt(directory, path, flags, descriptor);
}

// The pipe behind a descriptor, taken with the table lock and returned without it.
//
// This is the whole of what services/files.md means by keeping a wait for bytes outside the lock:
// the two functions below find out what they are reading or writing, let go, and only then wait.
// A reader blocked inside the lock would stop every other descriptor in the process -- including
// the writer that would have woken it, which is a deadlock rather than a delay.
std::shared_ptr<PipeDescription> pipeOf(int descriptor, bool *writer) {
  std::lock_guard held(tableLock());
  return files().pipeFor(descriptor, writer);
}

int readFile(int descriptor, void *buffer, size_t count, long *transferred) {
  bool writer = false;
  if (auto pipe = pipeOf(descriptor, &writer)) {
    // Reading the end that is written is what a caller gets for handing on the wrong descriptor.
    if (writer) {
      return EBADF;
    }
    if (!count) {
      *transferred = 0;
      return 0;
    }
    return pipe->read(buffer, count, transferred);
  }

  int raised = 0;
  int error = 0;
  {
    std::lock_guard held(tableLock());
    error = files().read(descriptor, buffer, count, transferred, &raised);
  }

  // Outside the lock, because a handler is the program's own code: zsh's SIGWINCH handler asks for
  // the window size, which is another call into this table.
  if (raised) {
    base::deliverSignal(raised);
  }

  return error;
}

int writeFile(int descriptor, const void *buffer, size_t count, long *transferred) {
  bool writer = false;
  if (auto pipe = pipeOf(descriptor, &writer)) {
    if (!writer) {
      return EBADF;
    }
    return pipe->write(buffer, count, transferred);
  }

  std::lock_guard held(tableLock());
  return files().write(descriptor, buffer, count, transferred);
}

int makePipe(int descriptors[2]) {
  std::lock_guard held(tableLock());
  return files().makePipe(descriptors);
}

int seekFile(int descriptor, int64_t offset, int whence, int64_t *position) {
  std::lock_guard held(tableLock());
  return files().seek(descriptor, offset, whence, position);
}

int closeFile(int descriptor) {
  std::lock_guard held(tableLock());
  return files().close(descriptor);
}

int measureFile(int descriptor, const char *path, bool follow, base::FileInformation *into) {
  std::lock_guard held(tableLock());
  return files().measure(descriptor, path, follow, into);
}

int measureFileAt(int directory, const char *path, bool follow, base::FileInformation *into) {
  std::lock_guard held(tableLock());
  return files().measureAt(directory, path, follow, into);
}

int readLink(int directory, const char *path, void *buffer, size_t capacity, size_t *used) {
  std::lock_guard held(tableLock());
  return files().readLink(directory, path, buffer, capacity, used);
}

int filePages(int descriptor, PagesetHandle *pages, uint64_t *offset, uint64_t *size) {
  std::lock_guard held(tableLock());
  return files().pages(descriptor, pages, offset, size);
}

int openDirectory(const char *path, int *descriptor) {
  std::lock_guard held(tableLock());
  return files().openDirectory(path, descriptor);
}

int readEntries(int descriptor, void *buffer, size_t capacity, size_t *used) {
  std::lock_guard held(tableLock());
  return files().readEntries(descriptor, buffer, capacity, used);
}

int accessPath(const char *path, int mode) {
  std::lock_guard held(tableLock());
  return files().access(path, mode);
}
int getCwd(char *buffer, size_t size) {
  std::lock_guard held(tableLock());
  return files().getCwd(buffer, size);
}
int changeDirectory(const char *path) {
  std::lock_guard held(tableLock());
  return files().chdir(path);
}
int duplicateFile(int descriptor, int minimum, int *copy) {
  std::lock_guard held(tableLock());
  return files().duplicate(descriptor, minimum, copy);
}
int duplicateFileTo(int descriptor, int copy) {
  std::lock_guard held(tableLock());
  return files().duplicateTo(descriptor, copy);
}
int fileStatusFlags(int descriptor, int *flags) {
  std::lock_guard held(tableLock());
  return files().statusFlags(descriptor, flags);
}
// The mount a path is on, which is the longest mount point that covers it.
//
// Whole components, so "/Volumes/DataOther" is not taken to be under "/Volumes/Data". The root is
// not a special case and needs none: no mount point is "/", the namespace's own directories being
// served rather than mounted, so a path under none of them finds nothing.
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
    // A descriptor remembers the path it was opened as, which is what makes fstatvfs answerable
    // without the file having to know which volume it came from.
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

  // A descriptor with no path is one of the three a process was given, which is a stream and not on
  // any volume.
  if (resolved.empty()) {
    return ENOSYS;
  }

  // Which volume a path is on is a question only the mount table answers, so this walks it rather
  // than asking the file.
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
  std::lock_guard held(tableLock());
  return files().space(descriptor, path, into);
}

int fileStreamIndex(int descriptor, int *stream) {
  std::lock_guard held(tableLock());
  return files().streamIndex(descriptor, stream);
}
int terminalMode(int descriptor, base::TerminalSettings *mode) {
  std::lock_guard held(tableLock());
  return files().terminalMode(descriptor, mode);
}
int setTerminalMode(int descriptor, const base::TerminalSettings *mode) {
  std::lock_guard held(tableLock());
  return files().setTerminalMode(descriptor, mode);
}
int terminalWindowSize(int descriptor, uint16_t *columns, uint16_t *rows) {
  std::lock_guard held(tableLock());
  return files().windowSize(descriptor, columns, rows);
}
int fileReadiness(int descriptor, bool *readable, bool *writable) {
  std::lock_guard held(tableLock());
  return files().readiness(descriptor, readable, writable);
}
int claimTerminalForeground(int descriptor, ChannelHandle controller) {
  std::lock_guard held(tableLock());
  return files().claimTerminalForeground(descriptor, controller);
}
int releaseTerminalForeground(int descriptor) {
  std::lock_guard held(tableLock());
  return files().releaseTerminalForeground(descriptor);
}

// Designated rather than positional. The table is a list of function pointers of similar shape, so
// a member inserted in the middle of a positional initialiser moves every entry after it onto the
// wrong slot -- and several of them would still compile.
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
                                              .readiness = fileReadiness,
                                              .streamIndex = fileStreamIndex,
                                              .claimTerminalForeground = claimTerminalForeground,
                                              .releaseTerminalForeground =
                                                  releaseTerminalForeground,
                                              .space = fileSpace,
                                              .pipe = makePipe};

// Installed before the program's own code runs, which is what linking this library means. A static
// constructor is the only place with that timing, and all it does is write one pointer -- which is
// what lets it be noexcept, there being nothing here that could fail on the way to main.
struct Install {
  Install() noexcept { base::setFileOperations(&kOperations); }
};

const Install kInstalled;
} // namespace
} // namespace desktop::files

namespace desktop::vfs {
SystemCallError openRoot(ChannelHandle &root, uint64_t &device) {
  std::lock_guard held(files::tableLock());
  return files::files().openRoot(root, device);
}
} // namespace desktop::vfs
