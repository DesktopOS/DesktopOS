/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The names POSIX programs look for in /dev and /etc
 *   Desktop Core Program
 **********************************************************/
#include <algorithm>
#include <arpa/inet.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/region.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/random.h>
#include <base/system/time.h>
#include <base/username.h>
#include <base/vfs.h>
#include <base/vmar.h>
#include <coroutine>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/lockservice.h>
#include <filesystem/mode.h>
#include <filesystem/name.h>
#include <filesystem/served.h>
#include <list>
#include <memory>
#include <network.capnp.h>
#include <network.rpc.h>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <string_view>
#include <terminal.capnp.h>
#include <terminal.rpc.h>
#include <time.capnp.h>
#include <time.rpc.h>
#include <utility>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>

// The two directories every POSIX program expects, holding what this system keeps elsewhere:
// devices, which are reached by opening services, and the time zone and other state that services
// and settings hold. The namespace mounts this program's two sources, "dev" and "etc", at /dev and
// /etc. See services/files.md#posix-names.
//
// A name here is one of four things. A device opens as a Stream rather than a File, and has no
// device number: nothing outside this program needs to know which device a name is. A socket is a
// name a program connects to as an AF_UNIX socket, and reaches a service it opens itself, so the
// service knows who it is (services/local-sockets.md#service-sockets). The service is another
// program's for a name fixed here, and this one's for an application's own, which is there while
// the application listens (services/local-sockets.md#application-sockets). A generated
// file or link is made from a service's state each time it is asked for, so it is never stale and
// nothing has to watch for changes. Every other name in /etc is the system volume's, forwarded to
// /Desktop/Data/Posix/etc, so fixed files such as hosts are ordinary files sealed with the system.
namespace desktop::filesystem {
namespace {

constexpr const char *kFormat = "posix";

// The service this program meets applications' sockets with, the scope that names every socket in
// /dev, and what a facet starts with: what the caller is to do with the name after it.
constexpr std::string_view kSockets = "sockets";
constexpr std::string_view kSocketScope = "dev";
constexpr std::string_view kListen = "listen/";
constexpr std::string_view kConnect = "connect/";

constexpr uint64_t kPageSize = 0x1000;

// A source's own mode: it may be read and searched, and takes no names.
constexpr uint16_t kSourceMode = 0555;

// The most a device read returns, which the C library never asks past (kStreamChunk in
// library/base-cpp/files.cpp), so a reply fits a channel message.
constexpr uint32_t kLongestRead = 32 * 1024;

// Where /etc's fixed names are. The namespace publishes /usr as a link into the same tree.
constexpr const char *kFixedEtc = "/Desktop/Data/Posix/etc";

// Where /etc/localtime points: the zone's file by the path POSIX programs look under, rather than
// where it is installed, /Desktop/Data/Zoneinfo. ICU and Rust's iana-time-zone take the zone's name
// from the link's target only when it is under a directory they know.
constexpr const char *kZoneDirectory = "/usr/share/zoneinfo/";

// Inodes for the names made here, far above any a volume hands out, since /etc mixes them with the
// system volume's. Each source's directory takes one too.
constexpr uint64_t kFirstInode = uint64_t{1} << 62;

uint64_t roundUp(uint64_t value, uint64_t to) { return (value + to - 1) / to * to; }

// What a made file's text takes: the pages that hold it in memory.
uint64_t pagesOf(uint64_t size) { return roundUp(size, kPageSize); }

// Seconds since the epoch, or zero, which means unknown, if the clock cannot say.
uint64_t now() {
  uint64_t nanoseconds = 0;
  if (base::clockGet(Clock::kRealtime, &nanoseconds) != SystemCallError::kSuccess) {
    return 0;
  }

  return nanoseconds / 1000000000;
}

// What a name holds, and so how it is read.
enum class Content {
  // Devices. Reading null ends at once, reading zero returns zero bytes, and reading urandom
  // returns bytes from the kernel's generator, which getentropy also reads (kernel/random.md).
  // Writes to any are discarded, rather than mixed into the generator, since adding to it needs a
  // right this program lacks.
  kNull,
  kZero,
  kRandom,

  // /etc/localtime, a link to the system zone's file, and /etc/timezone, the zone's name on a line,
  // as Debian writes it. The zone is the one the Time service publishes.
  kZoneLink,
  kZoneName,

  // /etc/hostname, the host name the Time service publishes, on a line.
  kHostName,

  // /etc/passwd and /etc/group, the one user's and its group's lines, named for the user name the
  // Time service publishes, as the C library makes them for getpwuid() and getgrgid().
  kPasswd,
  kGroup,

  // /etc/resolv.conf, the DNS servers the network service asks.
  kResolvers,

  // /etc/mtab, the namespace's mounts in the format of Linux's /proc/mounts.
  kMounts,

  // A service socket, which holds nothing and names the service a connection opens.
  kService,
};

// One name this program makes.
struct Name {
  Name(const char *what, ::Kind type, Content holds) : name(what), kind(type), content(holds) {}
  Name(std::string what, std::string opens, std::string speaking)
      : name(std::move(what)), kind(::Kind::SOCKET), content(Content::kService),
        service(std::move(opens)), facet(std::move(speaking)) {}

  std::string name;
  ::Kind kind;
  Content content;
  uint64_t inode = 0;

  // For a socket, the service a connection opens and the facet it asks for.
  std::string service;
  std::string facet;

  // For an application's socket, the channel its connections are sent down, whose far end the
  // application listens on. Null for every other name.
  std::shared_ptr<base::Channel> listener;

  // A generated name's text as last made, and when it last came out different. A program that
  // rereads a file when its modification time moves, as resolvers do with resolv.conf, sees each
  // change. A device's time is when this program started until Directory.setModified, as `touch`
  // sends, replaces it.
  std::string text;
  uint64_t modified = 0;

  // A generated file's byte-range locks, shared by every opening of it.
  std::shared_ptr<LockState> locks;

  bool device() const { return kind == ::Kind::STREAM; }
  bool link() const { return kind == ::Kind::SYMLINK; }
  bool socket() const { return kind == ::Kind::SOCKET; }

  // What a made name allows, since nothing stores a mode for it and none can be set: a device and a
  // socket may be read and written, and made text only read. See services/files.md#permissions.
  uint16_t mode() const { return link() ? kLinkMode : (device() || socket()) ? 0666 : 0444; }
};

// A connection to a service or directory. Shared by the calls using it, so a connection replaced
// after it ends lives until the last call on it resumes: destroying a Client frees the records its
// waiting calls resume into.
template <typename Client> struct Connected {
  Connected(base::Executor &executor, base::Channel channel, uint64_t interface)
      : transport(executor, std::move(channel), interface), client(transport) {
    transport.start();
  }

  base::rpc::Client transport;
  Client client;
};

template <typename Client> using Connection = std::shared_ptr<Connected<Client>>;

// One source: a directory of names, and the system volume's directory whose names also appear in
// it, if any. A name made here hides a fixed one of the same name.
struct Source {
  Source(const char *what, const char *fixedPath) : name(what), fixed(fixedPath) {}

  const char *name;
  const char *fixed;

  // A list, since an application's socket comes and goes while an opened device refers to its name.
  std::list<Name> names;
  uint64_t inode = 0;
  uint64_t modified = 0;

  // Whether devices refuse writes. Set by the first mount asking for it and never cleared, as for a
  // volume on a device.
  bool readOnly = false;

  // The fixed directory, opened the first time it is needed and again after its connection ends.
  Connection<rpc::Directory::Client> fixedDirectory;

  // A made name, matched ignoring case, as on every other mount.
  Name *find(const char *wanted) {
    auto found = std::find_if(names.begin(), names.end(),
                              [wanted](const Name &name) { return sameName(name.name, wanted); });
    return (found == names.end()) ? nullptr : &*found;
  }
};

// A program that opened kSockets, as the Loader names it: `kept` says whether it is the application
// itself (Provider in services/loader/service_registry.capnp).
struct SocketCaller {
  std::string application;
  std::vector<std::string> scopes;
  bool kept = false;
};

class DirectoryService;
class DeviceStream;
class FileService;

// Everything this program holds: the sources, the services generated names are made from, and the
// channels it serves. Nothing in it is destroyed before the program ends.
class Volume {
public:
  // Both defined after the services, which must be complete types to destroy the channels.
  explicit Volume(base::Executor &executor);
  ~Volume();

  Source *source(std::string_view name) {
    for (auto &source : sources_) {
      if (name == source->name) {
        return source.get();
      }
    }
    return nullptr;
  }

  // Keeps `listener` as where connections to the application socket `name` go, until its far end
  // closes: kAccessDenied unless the caller is the application that declares the name, and kExists
  // for a name that is taken.
  SystemCallError listen(std::string_view name, const SocketCaller &caller, base::Channel listener);

  // Sends `connection` to the application listening on `name`: kAccessDenied for a caller not given
  // the name, kPeerClosed if nothing listens there, and kNotReady while it has too many waiting.
  SystemCallError connect(std::string_view name, const SocketCaller &caller,
                          base::Channel connection);

  // Makes a generated name's text again, noting when it changed, and returns it.
  base::Async<std::string> text(Name &name);

  // A source's fixed directory, or null if it has none or it cannot be reached. The caller keeps
  // it while a call on it is outstanding.
  base::Async<Connection<rpc::Directory::Client>> fixed(Source &source);

  ChannelHandle serveDirectory(Source &source, bool restricted = false);
  ChannelHandle serveDevice(const Name &device, bool readOnly);

  // A file holding `text`, which is what the name held when it was opened: rereading it means
  // opening it again.
  ChannelHandle serveFile(Name &file, const std::string &text);

  ChannelHandle serveLocks(Name &file, uint64_t process) {
    if (!file.locks) {
      file.locks = std::make_shared<LockState>();
    }
    return lockChannels_.serve(executor_, file.locks, process);
  }

private:
  // Takes an application's socket from /dev once it stops listening.
  base::Task endListening(Source &source, std::shared_ptr<base::Channel> listener);

  // The Time service's page, mapped the first time it is wanted, or null while the service cannot
  // be had.
  base::Async<const base::PublishedRegion *> published();

  // The system's zone as the Time service publishes it, or UTC while the service cannot be had.
  base::Async<std::string> zone();

  // The system's host name as the Time service publishes it, or desktop, the network settings'
  // default, while the service cannot be had.
  base::Async<std::string> hostName();

  // The user name as the Time service publishes it, or the default while the service cannot be had.
  base::Async<std::string> userName();

  // resolv.conf's text: a line for each DNS server the network service asks about names in no
  // tunnel's domain, in its order, and one for the search domains.
  base::Async<std::string> resolvers();

  // mtab's text: a line for each mount the namespace has made, in its order.
  base::Async<std::string> mounts();

  // A connection to a service, made the first time it is needed and again after it ends. The
  // caller keeps it while a call on it is outstanding.
  template <typename Client>
  base::Async<Connection<Client>> reach(Connection<Client> &connection, const char *service,
                                        uint64_t interface);

  base::Executor &executor_;
  std::vector<std::unique_ptr<Source>> sources_;
  uint64_t inode_ = kFirstInode;

  // Serialize opening a fixed directory and connecting to a service, which two callers can ask for
  // at once.
  base::AsyncMutex opening_;
  base::AsyncMutex connecting_;

  // The page the Time service publishes the zone and host name in, mapped once and kept.
  base::Pageset publishedPages_;
  base::Vmar publishedMapping_;
  const base::PublishedRegion *published_ = nullptr;

  Connection<rpc::Vfs::Client> vfs_;
  Connection<rpc::Network::Client> network_;

  ServedChannels<DirectoryService, rpc::Directory::Server> directoryChannels_;
  ServedChannels<DeviceStream, rpc::Stream::Server> deviceChannels_;
  ServedChannels<FileService, rpc::File::Server> fileChannels_;
  LockChannels lockChannels_;
};

// One opened device. Not a terminal, never waits, and has no readiness event, which tells the
// caller it is always ready. A device keeps nothing between calls, so a clone is the same device
// opened again.
class DeviceStream : public rpc::Stream::Service {
public:
  DeviceStream(Volume &volume, const Name &device, bool readOnly)
      : volume_(volume), device_(device), readOnly_(readOnly) {}

  base::rpc::Handled write(WriteContext context) override {
    if (readOnly_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    context.results().setWritten(static_cast<uint32_t>(context.params().getData().size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled read(ReadContext context) override {
    auto count = std::min(context.params().getCount(), kLongestRead);
    if (device_.content == Content::kNull) {
      count = 0;
    }

    // Cap'n Proto zeroes what it initializes, which is all /dev/zero returns.
    auto data = context.results().initData(count);
    if (count && (device_.content == Content::kRandom) &&
        (base::randomRead(data.begin(), count, kDeadlineNever) != SystemCallError::kSuccess)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled readinessEvent(ReadinessEventContext context) override {
    context.reply();
    co_return;
  }

  base::rpc::Handled clone(CloneContext context) override;

private:
  Volume &volume_;
  const Name &device_;
  bool readOnly_;
};

// A generated file, as it was when opened: its own pages, which nothing writes after they are
// filled.
class FileService : public rpc::File::Service {
public:
  FileService(Volume &volume, Name &file, const std::string &text)
      : volume_(volume), file_(file), text_(text), size_(text.size()), modified_(file.modified) {
    auto length = roundUp(std::max<uint64_t>(size_, 1), kPageSize);
    pages_ = base::PagesetRef::create(length);
    pages_.alloc(0, length);

    if (size_) {
      auto mapping = base::Vmar::reserve(kCurrentAddressSpace, length);
      auto *bytes =
          reinterpret_cast<char *>(mapping.map(pages_, length, MemoryPermissions::kReadWrite,
                                               MemoryCache::kWriteBack, 0, mapping.start()));
      memcpy(bytes, text.data(), size_);
    }
  }

  base::rpc::Handled info(InfoContext context) override {
    context.results().setSize(size_);
    context.results().setAllocated(pagesOf(size_));
    context.results().setModified(modified_);
    context.results().setReadOnly(true);
    context.results().setInode(file_.inode);
    context.results().setMode(file_.mode());
    context.reply();
    co_return;
  }

  base::rpc::Handled map(MapContext context) override {
    context.handles.pages = pages_.duplicate(PagesetRights::kDuplicate | PagesetRights::kTransfer |
                                             PagesetRights::kRead);
    context.results().setOffset(0);
    context.results().setSize(size_);
    context.results().setAllocated(pagesOf(size_));
    context.results().setModified(modified_);
    context.results().setReadOnly(true);
    context.results().setInode(file_.inode);
    context.results().setMode(file_.mode());
    context.reply();
    co_return;
  }

  // Nothing is ever written.
  base::rpc::Handled flush(FlushContext context) override {
    context.reply();
    co_return;
  }

  // A generated file keeps no version (File.version), so zero.
  base::rpc::Handled version(VersionContext context) override {
    context.results().setVersion(0);
    context.reply();
    co_return;
  }

  base::rpc::Handled setSize(SetSizeContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled allocate(AllocateContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled openLocks(OpenLocksContext context) override {
    context.handles.locks = base::Channel(volume_.serveLocks(file_, context.params().getProcess()));
    context.reply();
    co_return;
  }

  // The same text as this channel, not the name's text now, as a duplicate would read.
  base::rpc::Handled clone(CloneContext context) override {
    context.handles.file = base::Channel(volume_.serveFile(file_, text_));
    context.reply();
    co_return;
  }

private:
  Volume &volume_;
  Name &file_;
  std::string text_;
  uint64_t size_;
  uint64_t modified_;
  base::Pageset pages_;
};

// A source's directory: the names made here, then the fixed directory's.
class DirectoryService : public rpc::Directory::Service {
public:
  // A restricted one writes no device; see Directory.restrict. Everything else here is read-only.
  DirectoryService(Volume &volume, Source &source, bool restricted)
      : volume_(volume), source_(source), restricted_(restricted) {}

  base::rpc::Handled restrict(RestrictContext context) override {
    context.handles.directory = base::Channel(volume_.serveDirectory(source_, true));
    context.reply();
    co_return;
  }

  base::rpc::Handled open(OpenContext context) override {
    auto *name = source_.find(context.params().getName().cStr());
    if (name && name->device()) {
      context.handles.file =
          base::Channel(volume_.serveDevice(*name, source_.readOnly || restricted_));
      context.results().setStream(true);
      context.results().setModified(name->modified);
      context.results().setInode(name->inode);
      context.results().setMode(name->mode());
      context.reply();
      co_return;
    }

    // A socket opens as nothing, and says so, as Directory.open describes.
    if (name && name->socket()) {
      context.results().setSocket(true);
      context.results().setModified(name->modified);
      context.results().setInode(name->inode);
      context.results().setMode(name->mode());
      context.reply();
      co_return;
    }

    // kInvalid, as every format answers for a link, which the walk then reads.
    if (name && name->link()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    if (name) {
      auto text = co_await volume_.text(*name);
      context.handles.file = base::Channel(volume_.serveFile(*name, text));
      context.reply();
      co_return;
    }

    auto fixed = co_await volume_.fixed(source_);
    if (!fixed) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto request = fixed->client.openRequest();
    request.setName(context.params().getName());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    auto results = context.results();
    if (answer.handles.file.valid()) {
      context.handles.file = answer.handles.file.take();
    }
    results.setStream(answer.results().getStream());
    results.setModified(answer.results().getModified());
    results.setInode(answer.results().getInode());
    results.setSocket(answer.results().getSocket());
    results.setMode(answer.results().getMode());
    context.reply();
    co_return;
  }

  // kInvalid for a made name, the answer every format gives for a name that is there but is not a
  // directory. A fixed directory is the system volume's, so everything below it is too.
  base::rpc::Handled openDirectory(OpenDirectoryContext context) override {
    if (source_.find(context.params().getName().cStr())) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    auto fixed = co_await volume_.fixed(source_);
    if (!fixed) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto request = fixed->client.openDirectoryRequest();
    request.setName(context.params().getName());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    context.handles.directory = answer.handles.directory.take();
    context.reply();
    co_return;
  }

  base::rpc::Handled readLink(ReadLinkContext context) override {
    if (auto *name = source_.find(context.params().getName().cStr())) {
      if (!name->link()) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }

      auto target = co_await volume_.text(*name);
      context.results().setTarget(target.c_str());
      context.results().setModified(name->modified);
      context.results().setReadOnly(true);
      context.results().setInode(name->inode);
      context.reply();
      co_return;
    }

    auto fixed = co_await volume_.fixed(source_);
    if (!fixed) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto request = fixed->client.readLinkRequest();
    request.setName(context.params().getName());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    context.results().setTarget(answer.results().getTarget());
    context.results().setModified(answer.results().getModified());
    context.results().setReadOnly(true);
    context.results().setInode(answer.results().getInode());
    context.reply();
    co_return;
  }

  // Everything in one batch, since there are few names: the made ones, then the fixed ones they do
  // not hide.
  base::rpc::Handled list(ListContext context) override {
    struct Listed {
      std::string name;
      uint64_t size = 0;
      ::Kind kind = ::Kind::FILE;
      uint16_t mode = 0;
      uint64_t modified = 0;
      bool readOnly = true;
      uint64_t inode = 0;
      uint64_t allocated = 0;
    };

    std::vector<Listed> entries;
    for (auto &name : source_.names) {
      // Nothing waits while /dev's names are walked, since an application's socket may go.
      uint64_t size = 0;
      if (!name.device() && !name.socket()) {
        size = (co_await volume_.text(name)).size();
      }
      entries.push_back({name.name, size, name.kind, name.mode(), name.modified,
                         !name.device() || source_.readOnly || restricted_, name.inode,
                         pagesOf(size)});
    }

    if (auto fixed = co_await volume_.fixed(source_)) {
      uint32_t cursor = 0;
      for (;;) {
        auto request = fixed->client.listRequest();
        request.setCursor(cursor);
        auto answer = co_await request.send();
        if (!answer.ok()) {
          break;
        }

        for (auto entry : answer.results().getEntries()) {
          if (source_.find(entry.getName().cStr())) {
            continue;
          }
          entries.push_back({entry.getName().cStr(), entry.getSize(), entry.getKind(),
                             entry.getMode(), entry.getModified(), true, entry.getInode(),
                             entry.getAllocated()});
        }

        if (!answer.results().getMore()) {
          break;
        }
        cursor = answer.results().getNext();
      }
    }

    auto total = static_cast<uint32_t>(entries.size());
    auto cursor = context.params().getCursor();
    if (cursor > total) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    auto listed = context.results().initEntries(total - cursor);
    for (uint32_t index = cursor; index < total; ++index) {
      const auto &entry = entries[index];
      auto out = listed[index - cursor];
      out.setName(entry.name.c_str());
      out.setSize(entry.size);
      out.setKind(entry.kind);
      out.setMode(entry.mode);
      out.setModified(entry.modified);
      out.setReadOnly(entry.readOnly);
      out.setInode(entry.inode);
      out.setAllocated(entry.allocated);
    }

    context.results().setNext(total);
    context.results().setMore(false);
    context.reply();
    co_return;
  }

  // Read-only, since it takes no names, although devices may be written.
  base::rpc::Handled info(InfoContext context) override {
    context.results().setModified(source_.modified);
    context.results().setReadOnly(true);
    context.results().setInode(source_.inode);
    context.results().setMode(kSourceMode);
    context.reply();
    co_return;
  }

  base::rpc::Handled create(CreateContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled createLink(CreateLinkContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // An application's socket is its name from when it listens, and only the service it listens
  // through knows who it is, so there is nothing to make yet.
  base::rpc::Handled bind(BindContext context) override {
    if (!takesSockets()) {
      context.fail(SystemCallError::kAccessDenied);
    } else if (source_.find(context.params().getName().cStr())) {
      context.fail(SystemCallError::kExists);
    } else {
      context.reply();
    }
    co_return;
  }

  // Names the service the caller opens itself, as connect does, which judges whether it may.
  base::rpc::Handled listen(ListenContext context) override {
    if (!takesSockets()) {
      context.fail(SystemCallError::kAccessDenied);
    } else if (context.params().getType() != ::SocketType::STREAM) {
      context.fail(SystemCallError::kNoCall);
    } else {
      context.results().setService(std::string(kSockets));
      context.results().setFacet(std::string(kListen) + context.params().getName().cStr());
      context.reply();
    }
    co_return;
  }

  // A socket names the service the caller opens itself, which then knows who connected; the
  // connection it sent is dropped. Only streams connect, as the services speak bytes.
  base::rpc::Handled connect(ConnectContext context) override {
    auto *name = source_.find(context.params().getName().cStr());
    if (!name) {
      auto there = co_await present(context.params().getName().cStr());
      context.fail(there ? SystemCallError::kInvalid : SystemCallError::kNotFound);
      co_return;
    }
    if (!name->socket()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (context.params().getType() != ::SocketType::STREAM) {
      context.fail(SystemCallError::kBadFormat);
      co_return;
    }
    context.results().setService(name->service);
    context.results().setFacet(name->facet);
    context.reply();
    co_return;
  }

  base::rpc::Handled remove(RemoveContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled rename(RenameContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // Accepted for a device, so `touch /dev/null` succeeds as it does elsewhere, and kept until the
  // program ends. Everything else is read-only.
  base::rpc::Handled setModified(SetModifiedContext context) override {
    auto *name = source_.find(context.params().getName().cStr());
    if (!name) {
      auto there = co_await present(context.params().getName().cStr());
      context.fail(there ? SystemCallError::kAccessDenied : SystemCallError::kNotFound);
      co_return;
    }

    if (!name->device()) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    if (source_.readOnly || restricted_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    name->modified = context.params().getModified();
    context.reply();
    co_return;
  }

  // A made name's mode is fixed (Name::mode), and a fixed one is on the sealed system volume.
  base::rpc::Handled setMode(SetModeContext context) override {
    if (source_.find(context.params().getName().cStr())) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }

    auto there = co_await present(context.params().getName().cStr());
    context.fail(there ? SystemCallError::kAccessDenied : SystemCallError::kNotFound);
    co_return;
  }

  // Generated names change without anything being written, so there is nothing to report them
  // from; a caller rereads them instead.
  base::rpc::Handled watch(WatchContext context) override {
    context.fail(SystemCallError::kNoCall);
    co_return;
  }

private:
  // /dev takes applications' sockets, except through a channel that changes nothing.
  bool takesSockets() const { return !source_.fixed && !source_.readOnly && !restricted_; }

  // Whether the fixed directory has a name, as readLink would find it or not.
  base::Async<bool> present(const char *wanted) {
    auto fixed = co_await volume_.fixed(source_);
    if (!fixed) {
      co_return false;
    }

    auto request = fixed->client.readLinkRequest();
    request.setName(wanted);
    auto answer = co_await request.send();
    co_return answer.ok() || (answer.status() != SystemCallError::kNotFound);
  }

  Volume &volume_;
  Source &source_;
  bool restricted_ = false;
};

Volume::Volume(base::Executor &executor)
    : executor_(executor), opening_(executor), connecting_(executor), directoryChannels_(executor),
      deviceChannels_(executor), fileChannels_(executor) {
  auto devices = std::make_unique<Source>("dev", nullptr);
  devices->names.emplace_back("null", ::Kind::STREAM, Content::kNull);
  devices->names.emplace_back("zero", ::Kind::STREAM, Content::kZero);
  devices->names.emplace_back("urandom", ::Kind::STREAM, Content::kRandom);
  devices->names.emplace_back("ssh-agent", "keys", "ssh-agent");
  devices->names.emplace_back("docker", "vms.docker", "docker");
  sources_.push_back(std::move(devices));

  auto settings = std::make_unique<Source>("etc", kFixedEtc);
  settings->names.emplace_back("localtime", ::Kind::SYMLINK, Content::kZoneLink);
  settings->names.emplace_back("timezone", ::Kind::FILE, Content::kZoneName);
  settings->names.emplace_back("hostname", ::Kind::FILE, Content::kHostName);
  settings->names.emplace_back("passwd", ::Kind::FILE, Content::kPasswd);
  settings->names.emplace_back("group", ::Kind::FILE, Content::kGroup);
  settings->names.emplace_back("resolv.conf", ::Kind::FILE, Content::kResolvers);
  settings->names.emplace_back("mtab", ::Kind::FILE, Content::kMounts);
  sources_.push_back(std::move(settings));

  auto started = now();
  for (auto &source : sources_) {
    source->inode = inode_++;
    source->modified = started;
    for (auto &name : source->names) {
      name.inode = inode_++;
      name.modified = started;
    }
  }
}

Volume::~Volume() = default;

// The scope names exactly this socket, which a bundle's manifest can do only for its own: one that
// holds it, as full access has, is for connecting.
SystemCallError Volume::listen(std::string_view name, const SocketCaller &caller,
                               base::Channel listener) {
  auto own = std::ranges::any_of(caller.scopes, [name](std::string_view scope) {
    return scope.starts_with(kSocketScope) && scope.substr(kSocketScope.size()).starts_with('/') &&
           sameName(scope.substr(kSocketScope.size() + 1), name);
  });
  if (!caller.kept || !own) {
    return SystemCallError::kAccessDenied;
  }

  // One whose listener has gone is free, though endListening has not run yet, so an application
  // started again as it ends finds its name.
  auto *devices = source("dev");
  auto gone = [](const Name &each) {
    uint32_t signals = 0;
    return each.listener &&
           (base::objectSignals(each.listener->handle(), &signals) == SystemCallError::kSuccess) &&
           (signals & kSignalPeerClosed);
  };
  devices->names.remove_if(gone);
  if (devices->find(std::string(name).c_str())) {
    return SystemCallError::kExists;
  }

  auto &made = devices->names.emplace_back(std::string(name), std::string(kSockets),
                                           std::string(kConnect) + std::string(name));
  made.inode = inode_++;
  made.modified = devices->modified = now();
  made.listener = std::make_shared<base::Channel>(std::move(listener));
  executor_.spawn(endListening(*devices, made.listener));
  return SystemCallError::kSuccess;
}

SystemCallError Volume::connect(std::string_view name, const SocketCaller &caller,
                                base::Channel connection) {
  auto wanted = std::string(kSocketScope) + "/" + std::string(name);
  auto given = std::ranges::any_of(caller.scopes, [&](std::string_view scope) {
    return sameName(scope, wanted) || (scope == kSocketScope);
  });
  if (!given) {
    return SystemCallError::kAccessDenied;
  }

  auto *found = source("dev")->find(std::string(name).c_str());
  if (!found || !found->listener) {
    return SystemCallError::kPeerClosed;
  }

  Handle sent = connection.handle();
  auto status = base::channelWrite(found->listener->handle(), caller.application.data(),
                                   caller.application.size(), &sent, 1);
  if (status == SystemCallError::kSuccess) {
    (void)connection.release();
  }
  return status;
}

base::Task Volume::endListening(Source &source, std::shared_ptr<base::Channel> listener) {
  co_await base::Awaitable(executor_, listener->handle(), kSignalPeerClosed);
  source.names.remove_if([&listener](const Name &each) { return each.listener == listener; });
  source.modified = now();
}

ChannelHandle Volume::serveDirectory(Source &source, bool restricted) {
  return directoryChannels_.serve(std::make_unique<DirectoryService>(*this, source, restricted));
}

ChannelHandle Volume::serveDevice(const Name &device, bool readOnly) {
  return deviceChannels_.serve(std::make_unique<DeviceStream>(*this, device, readOnly));
}

base::rpc::Handled DeviceStream::clone(CloneContext context) {
  context.handles.stream = base::Channel(volume_.serveDevice(device_, readOnly_));
  context.reply();
  co_return;
}

ChannelHandle Volume::serveFile(Name &file, const std::string &text) {
  return fileChannels_.serve(std::make_unique<FileService>(*this, file, text));
}

// The line `format`, one of <base/username.h>'s, makes of the user name `name`, as the C library
// makes it for its user database (library/base/mlibc/users.cpp).
std::string userLine(const char *format, const std::string &name) {
  char text[sizeof(base::kPasswdLine) + 2 * sizeof(base::PublishedRegion::user)];
  auto length = snprintf(text, sizeof(text), format, name.c_str(), name.c_str());
  return ((length > 0) && (static_cast<size_t>(length) < sizeof(text))) ? text : std::string();
}

base::Async<std::string> Volume::text(Name &name) {
  std::string made;
  switch (name.content) {
  case Content::kZoneLink:
    made = kZoneDirectory + co_await zone();
    break;
  case Content::kZoneName:
    made = co_await zone() + "\n";
    break;
  case Content::kHostName:
    made = co_await hostName() + "\n";
    break;
  case Content::kPasswd:
  case Content::kGroup:
    made = userLine((name.content == Content::kPasswd) ? base::kPasswdLine : base::kGroupLine,
                    co_await userName());
    break;
  case Content::kResolvers:
    made = co_await resolvers();
    break;
  case Content::kMounts:
    made = co_await mounts();
    break;
  case Content::kNull:
  case Content::kZero:
  case Content::kRandom:
  case Content::kService:
    break;
  }

  if (made != name.text) {
    name.text = made;
    name.modified = now();
  }

  co_return made;
}

template <typename Client>
base::Async<Connection<Client>> Volume::reach(Connection<Client> &connection, const char *service,
                                              uint64_t interface) {
  auto held = co_await connecting_.lock();
  if (connection && !connection->transport.finished()) {
    co_return connection;
  }

  connection.reset();
  auto opened = co_await base::openService(executor_, service);
  if (!opened.ok()) {
    base::logWarning("Opening %s failed with %ld.", service, static_cast<long>(opened.status()));
    co_return nullptr;
  }

  connection =
      std::make_shared<Connected<Client>>(executor_, opened.handles.service.take(), interface);
  co_return connection;
}

base::Async<Connection<rpc::Directory::Client>> Volume::fixed(Source &source) {
  if (!source.fixed) {
    co_return nullptr;
  }

  auto held = co_await opening_.lock();
  if (source.fixedDirectory && !source.fixedDirectory->transport.finished()) {
    co_return source.fixedDirectory;
  }

  source.fixedDirectory.reset();
  auto namespaces = co_await reach(vfs_, "vfs", rpc::Vfs::kInterfaceId);
  if (!namespaces) {
    co_return nullptr;
  }

  auto rooted = co_await namespaces->client.rootRequest().send();
  if (!rooted.ok()) {
    base::logWarning("The namespace's root could not be opened: %ld.",
                     static_cast<long>(rooted.status()));
    co_return nullptr;
  }

  base::rpc::Client rootTransport(executor_, rooted.handles.root.take(),
                                  rpc::Directory::kInterfaceId);
  rpc::Directory::Client root(rootTransport);
  rootTransport.start();
  auto opened = co_await vfs::openPath(executor_, root, source.fixed, rooted.results().getDevice());
  rootTransport.close();

  if (!opened.ok() || !opened.directory.valid()) {
    base::logWarning("%s could not be opened: %ld.", source.fixed,
                     static_cast<long>(opened.status));
    co_return nullptr;
  }

  source.fixedDirectory = std::make_shared<Connected<rpc::Directory::Client>>(
      executor_, std::move(opened.directory), rpc::Directory::kInterfaceId);
  co_return source.fixedDirectory;
}

// Mapped on first use rather than at startup, so a program reaching only /dev never starts the Time
// service. Asked again each time while it cannot be had, which is rare and costs one call.
base::Async<const base::PublishedRegion *> Volume::published() {
  if (published_) {
    co_return published_;
  }

  auto opened = co_await base::openService(executor_, "time");
  if (!opened.ok()) {
    co_return nullptr;
  }
  base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Time::kInterfaceId);
  rpc::Time::Client time(transport);
  transport.start();
  auto answered = co_await time.regionRequest().send();
  transport.close();

  if (answered.ok() && answered.handles.pages.valid()) {
    try {
      base::Pageset pages(answered.handles.pages.release());
      if (pages.size() >= sizeof(base::PublishedRegion)) {
        auto mapping = base::Vmar::reserve(kCurrentAddressSpace, sizeof(base::PublishedRegion));
        published_ = reinterpret_cast<const base::PublishedRegion *>(
            mapping.map(pages, sizeof(base::PublishedRegion), MemoryPermissions::kRead,
                        MemoryCache::kWriteBack, 0, mapping.start()));
        publishedPages_ = std::move(pages);
        publishedMapping_ = std::move(mapping);
      }
    } catch (const std::exception &thrown) {
      base::logWarning("The Time service's page could not be mapped: %s.", thrown.what());
      published_ = nullptr;
    }
  }
  co_return published_;
}

// A terminated field of the Time service's page, copied under the page's sequence count, which is
// odd while the service rewrites it. Empty if the service was rewriting it at every try.
template <size_t Size>
std::string copyPublished(const base::PublishedRegion &page, const char (&field)[Size]) {
  for (int attempt = 0; attempt < 1000; ++attempt) {
    auto sequence = __atomic_load_n(&page.sequence, __ATOMIC_ACQUIRE);
    char text[Size];
    memcpy(text, field, Size);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (!(sequence & 1) && (__atomic_load_n(&page.sequence, __ATOMIC_RELAXED) == sequence)) {
      text[Size - 1] = '\0';
      return text;
    }
  }
  return {};
}

base::Async<std::string> Volume::zone() {
  const auto *page = co_await published();
  auto name = page ? copyPublished(*page, page->name) : std::string();
  co_return name.empty() ? std::string("UTC") : name;
}

base::Async<std::string> Volume::hostName() {
  const auto *page = co_await published();
  auto name = page ? copyPublished(*page, page->host) : std::string();
  co_return name.empty() ? std::string("desktop") : name;
}

base::Async<std::string> Volume::userName() {
  const auto *page = co_await published();
  auto name = page ? copyPublished(*page, page->user) : std::string();
  co_return name.empty() ? std::string(base::kDefaultUserName) : name;
}

// Servers on another port than 53 are left out, since resolv.conf has no way to say one that the
// resolvers reading it understand. With no network service, there are none.
base::Async<std::string> Volume::resolvers() {
  std::string made = "# The DNS servers the network service asks, in its order of preference.\n"
                     "# The C library asks the service itself. See services/files.md.\n";

  auto network = co_await reach(network_, "network", rpc::Network::kInterfaceId);
  if (!network) {
    co_return made;
  }

  auto request = network->client.configurationRequest();
  request.setSince(0);
  auto answer = co_await request.send();
  if (!answer.ok()) {
    base::logWarning("Asking the network service for its DNS servers failed with %ld.",
                     static_cast<long>(answer.status()));
    co_return made;
  }

  for (auto server : answer.results().getDnsServers()) {
    auto address = server.getAddress();
    char text[INET6_ADDRSTRLEN] = "";
    const char *written = nullptr;
    if (address.isIpv4() && (address.getIpv4().size() == 4)) {
      written = inet_ntop(AF_INET, address.getIpv4().begin(), text, sizeof(text));
    } else if (address.isIpv6() && (address.getIpv6().size() == 16)) {
      written = inet_ntop(AF_INET6, address.getIpv6().begin(), text, sizeof(text));
    }

    if (written && (server.getPort() == 53)) {
      made += std::string("nameserver ") + text + "\n";
    }
  }

  std::string search;
  for (auto domain : answer.results().getSearchDomains()) {
    search += std::string(" ") + domain.cStr();
  }
  if (!search.empty()) {
    made += "search" + search + "\n";
  }

  co_return made;
}

// A field of an mtab line, with the characters that would end it written as octal escapes, as Linux
// writes them and getmntent reads them.
std::string field(std::string_view text) {
  std::string escaped;
  for (auto character : text) {
    if ((character == ' ') || (character == '\t') || (character == '\n') || (character == '\\')) {
      char octal[5];
      snprintf(octal, sizeof(octal), "\\%03o", static_cast<unsigned char>(character));
      escaped += octal;
    } else {
      escaped += character;
    }
  }
  return escaped.empty() ? "none" : escaped;
}

// The source, the mount point, the format and whether it is read-only, then two zeroes for the
// dump and fsck fields, which mean nothing here.
base::Async<std::string> Volume::mounts() {
  std::string made;

  auto namespaces = co_await reach(vfs_, "vfs", rpc::Vfs::kInterfaceId);
  if (!namespaces) {
    co_return made;
  }

  auto answer = co_await namespaces->client.mountsRequest().send();
  if (!answer.ok()) {
    base::logWarning("Asking the namespace for its mounts failed with %ld.",
                     static_cast<long>(answer.status()));
    co_return made;
  }

  for (auto mount : answer.results().getMounts()) {
    made += field(mount.getSource().cStr()) + " " + field(mount.getTarget().cStr()) + " " +
            field(mount.getFormat().cStr()) + (mount.getReadOnly() ? " ro" : " rw") + " 0 0\n";
  }

  co_return made;
}

class Mounter : public rpc::FileSystem::Service {
public:
  explicit Mounter(Volume &volume) : volume_(volume) {}

  // The label is the source's name, which is also the mount point the namespace gives it.
  base::rpc::Handled probe(ProbeContext context) override {
    auto *source = volume_.source(context.params().getSource().cStr());

    context.results().setRecognised(source != nullptr);
    context.results().setLabel(source ? source->name : "");
    context.results().setIdentifier(source ? source->name : "");
    context.results().setFormat(source ? kFormat : "");
    context.reply();
    co_return;
  }

  base::rpc::Handled mount(MountContext context) override {
    auto *source = volume_.source(context.params().getSource().cStr());
    if (!source) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (context.params().getReadOnly()) {
      source->readOnly = true;
    }

    context.handles.root = base::Channel(volume_.serveDirectory(*source));
    context.results().setLabel(source->name);
    context.results().setIdentifier(source->name);
    context.results().setFormat(kFormat);
    context.results().setReadOnly(source->readOnly);
    context.reply();
    co_return;
  }

  // Nothing is stored, so there is nothing to write.
  base::rpc::Handled flush(FlushContext context) override {
    if (!volume_.source(context.params().getSource().cStr())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.reply();
    co_return;
  }

  // No space at all, and a file for each name made here, so `df` shows the mounts as empty rather
  // than failing.
  base::rpc::Handled space(SpaceContext context) override {
    auto *source = volume_.source(context.params().getSource().cStr());
    if (!source) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.results().setBlockSize(kPageSize);
    context.results().setTotalBlocks(0);
    context.results().setFreeBlocks(0);
    context.results().setFiles(source->names.size());
    context.reply();
    co_return;
  }

private:
  Volume &volume_;
};

// Answers the Loader for this program's two services: the file system, and the one that
// applications' sockets meet through, whose facet says what its caller is to do with which name.
// The channel of a caller that listens is where connections are sent, and that of one that connects
// is the connection, so nothing is served on either.
class Meeting : public rpc::Provider::Service {
public:
  Meeting(base::Executor &executor, Volume &volume, rpc::FileSystem::Service &mounter)
      : volume_(volume), files_(executor, mounter) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto params = context.params();
    if (std::string_view(params.getService().cStr()) != kSockets) {
      return files_.connect(std::move(context));
    }
    return meet(std::move(context));
  }

private:
  base::rpc::Handled meet(ConnectContext context) {
    auto params = context.params();
    SocketCaller caller{params.getApplication().cStr(), {}, params.getKept()};
    for (auto scope : params.getScopes()) {
      caller.scopes.emplace_back(scope.cStr());
    }

    std::string_view facet = params.getFacet().cStr();
    auto status = SystemCallError::kInvalid;
    if (facet.starts_with(kListen) && named(facet.substr(kListen.size()))) {
      status =
          volume_.listen(facet.substr(kListen.size()), caller, context.paramHandles.client.take());
    } else if (facet.starts_with(kConnect) && named(facet.substr(kConnect.size()))) {
      status = volume_.connect(facet.substr(kConnect.size()), caller,
                               context.paramHandles.client.take());
    }
    if (status == SystemCallError::kSuccess) {
      context.reply();
    } else {
      context.fail(status);
    }
    co_return;
  }

  static bool named(std::string_view name) {
    return !name.empty() && (name != ".") && (name != "..") &&
           (name.find('/') == std::string_view::npos);
  }

  Volume &volume_;
  FileSystemProvider files_;
};
} // namespace
} // namespace desktop::filesystem

int main(int, char *[], char *[]) {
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

  try {
    desktop::filesystem::Volume volume(executor);
    desktop::filesystem::Mounter mounter(volume);
    desktop::filesystem::Meeting answering(executor, volume, mounter);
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
