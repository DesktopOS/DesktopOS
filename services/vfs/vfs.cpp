/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Namespace
 *   Desktop Core Program
 **********************************************************/
#include "../loader/manifest.h"
#include "naming.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <desktop/boot_archive.h>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/changes.h>
#include <filesystem/name.h>
#include <memory>
#include <service_registry.capnp.h>
#include <service_registry.rpc.h>
#include <settings/archived.h>
#include <string>
#include <utility>
#include <vector>
#include <vfs.capnp.h>
#include <vfs.rpc.h>
#include <volume.capnp.h>
#include <volume.rpc.h>

// Mount namespace: /Desktop is the system volume; other recognized volumes appear under
// /Volumes. /Home links to the configured home volume's directory. Formats serve content
// below mount points; this service assembles roots and reports mount membership.
// Clients walk Directory capabilities, including readLink, one component at a time.
namespace desktop::vfs {
namespace {

// The two directories this serves itself, and what is mounted in each.
constexpr const char *kSystemMount = "Desktop";
constexpr const char *kVolumesMount = "Volumes";

// And the link beside them, and what it points at on the home volume. Where user state lives: the
// system install cannot be written to, so a shell that had nowhere else to put a history file put
// it nowhere.
constexpr const char *kHomeMount = "Home";
constexpr const char *kHomeDirectory = "Home";

// Device zero means "inherit the current mount" in Directory replies, so real devices begin at
// one. The namespace itself is one device and every mounted volume receives the next one while the
// fixed tree is assembled.
constexpr uint64_t kNamespaceDevice = 1;

// Where the package manifests are, which is where what a program may do is declared.
constexpr std::string_view kPackageManifestDirectory = "/Desktop/Manifests/Packages";

// The private archive says which stable file system identity is the system install. Labels are
// display names and enumeration order belongs to hardware, so neither is an identity.
constexpr std::string_view kBootConfiguration = desktop::settings::archived::kBootDomain;

class Namespace;

// A directory of mount points, and nothing else.
//
// It holds no files -- open() can only ever fail -- because a mount point is where another file
// system begins and this layer has nothing of its own to put beside them. Opening one mounts its
// source again, which the file system service answers out of what it read the first time, so a
// second opening costs a message rather than a disk.
// The inode numbers the namespace hands out for the directories it makes up itself. They only have
// to be unique on kNamespaceDevice: a mounted volume is allowed to use the same number, because
// the (device, inode) pair is the identity stat() reports.
constexpr uint64_t kNamespaceInode = 1;

class Mounts : public rpc::Directory::Service {
public:
  struct Point {
    std::string name;
    std::string source;

    // Which file system recognised it, so that opening the mount point again asks the same one. A
    // second file system asked for a source it does not read would answer nothing.
    size_t format = 0;

    // Zero for a directory the namespace serves itself; otherwise the device of this mount.
    uint64_t device = 0;

    // Whether this is mounted so that nothing can change it.
    //
    // True for the system volume, and for the boot partition when the configuration names one.
    // /Desktop is the install this machine is running out of -- its own programs, libraries and
    // manifests -- and a system that can overwrite the binary it is executing while it executes it
    // is one bad program away from not booting. The boot partition is the same argument one step
    // earlier: it holds the kernel and the archive firmware started this machine from. Every other
    // volume is ordinary storage and is mounted as writable as its device allows.
    bool readOnly = false;

    // What this is a link to, and empty for everything that is not one. A point with a target is
    // not mounted and has no device: it is a name and the text it stands for, which is the whole of
    // what a symbolic link is.
    std::string target;

    // Synthetic identities are allocated once and never derived from a vector position, because
    // points can now disappear while their old handles remain alive.
    uint64_t inode = 0;
    bool active = true;

    // What the volume said about itself when it was recognised, kept so that the mount table can be
    // answered without mounting anything again. Empty for a directory the namespace serves itself.
    std::string formatName;
    std::string label;
    std::string identifier;
  };

  Mounts(Namespace &owner, std::vector<Point> points, uint64_t inode)
      : owner_(owner), points_(std::move(points)), inode_(inode) {}

  base::rpc::Handled open(OpenContext context) override {
    // Every name here is a directory or a link, and neither is a file. Saying so, rather than
    // kNotFound, is the difference between "there is no such thing" and "there is, and it is not a
    // file" -- and for a link it is what sends the walker on to readLink.
    if (find(context.params().getName().cStr())) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  // What a link here stands for. kInvalid is a name that is a mount point rather than a link, which
  // is the same answer a volume gives for a name that is not one.
  base::rpc::Handled readLink(ReadLinkContext context) override {
    const auto *point = find(context.params().getName().cStr());
    if (!point) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (point->target.empty()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    context.results().setTarget(point->target.c_str());
    context.results().setInode(point->inode);
    context.reply();
    co_return;
  }

  base::rpc::Handled openDirectory(OpenDirectoryContext context) override;

  // Mount points and namespace links are synthetic and immutable. Following a link reaches the
  // mounted format; stopping on one or naming a mount point itself is a metadata write here and is
  // refused as read-only.
  base::rpc::Handled setModified(SetModifiedContext context) override {
    (void)context.params();
    context.fail(SystemCallError::kAccess);
    co_return;
  }

  // The namespace's own directories are made up rather than read off a volume -- there is nothing
  // that records when "/Volumes" was last written, because nothing ever wrote it. Zero is what
  // that is, and answering it is what stops a caller reading a failure as a missing directory. The
  // inode is not zero, for the reason kNamespaceInode gives.
  base::rpc::Handled info(InfoContext context) override {
    context.results().setInode(inode_);
    context.results().setChanges(changes_.count());
    context.reply();
    co_return;
  }

  // Points come and go as volumes are attached and removed, and /Home appears when its volume does.
  base::rpc::Handled watch(WatchContext context) override;

  // Wakes the watches a caller whose channel closed left parked.
  void release(const void *caller) { changes_.release(caller); }

  base::rpc::Handled list(ListContext context) override {
    auto cursor = context.params().getCursor();
    if (cursor > points_.size()) {
      context.fail(SystemCallError::kOutOfBounds);
      co_return;
    }

    std::vector<const Point *> active;
    for (size_t index = cursor; index < points_.size(); ++index) {
      if (points_[index].active) {
        active.push_back(&points_[index]);
      }
    }

    auto listed = context.results().initEntries(static_cast<unsigned>(active.size()));
    for (uint32_t index = 0; index < active.size(); ++index) {
      const auto &point = *active[index];
      listed[index].setName(point.name.c_str());

      // A link's size is the length of what it names, which is what a volume reports for one. A
      // mount point has no size at all.
      listed[index].setSize(point.target.size());
      listed[index].setKind(point.target.empty() ? ::Kind::DIRECTORY : ::Kind::SYMLINK);

      // One apiece, and stable for as long as the namespace is: a mount point is at a fixed
      // position in this list, and the list is built once.
      listed[index].setInode(point.inode);
    }

    context.results().setNext(points_.size());
    context.results().setMore(false);
    context.reply();
    co_return;
  }

  void add(Point point) {
    changes_.record(point.name, ::ChangeKind::ADDED);
    points_.push_back(std::move(point));
  }

  // What is here, including the withdrawn: a caller building a mount table filters, and a caller
  // asking whether a name is taken has usedNames() below.
  const std::vector<Point> &points() const { return points_; }

  const Point *bySource(const std::string &source) const {
    for (const auto &point : points_) {
      if (point.active && (point.source == source)) {
        return &point;
      }
    }
    return nullptr;
  }

  bool withdraw(const std::string &source) {
    for (auto &point : points_) {
      if (point.active && (point.source == source)) {
        point.active = false;
        changes_.record(point.name, ::ChangeKind::REMOVED);
        return true;
      }
    }
    return false;
  }

  // What is mounted now, and not what has ever been mounted. A withdrawn point stays in the vector
  // so that handles opened before it went keep answering, but its name is not spoken for: nothing
  // reaches an inactive point by name, so a volume arriving afterwards takes the plain name rather
  // than a numbered one. Numbering is for volumes that are mounted at the same time.
  std::vector<std::string> usedNames() const {
    std::vector<std::string> names;
    names.reserve(points_.size());
    for (const auto &point : points_) {
      if (point.active) {
        names.push_back(point.name);
      }
    }
    return names;
  }

private:
  const Point *find(const char *name) const {
    for (const auto &point : points_) {
      if (point.active && filesystem::sameName(point.name, name)) {
        return &point;
      }
    }

    return nullptr;
  }

  Namespace &owner_;
  std::vector<Point> points_;
  uint64_t inode_ = 0;
  filesystem::Changes changes_;
};

class Namespace : public rpc::Vfs::Service {
public:
  Namespace(base::Executor &executor, ChannelHandle bootstrap)
      : executor_(executor),
        registryTransport_(executor, bootstrap, rpc::ServiceRegistry::kInterfaceId),
        registry_(registryTransport_) {
    registryTransport_.start();
  }

  base::Executor &executor() { return executor_; }

  // Mounts a source again and answers with the fresh root. Sending a handle gives it away, so the
  // one this holds cannot be handed out; asking for another is what the file system service's own
  // caching is there for.
  base::Async<ChannelHandle> remount(const std::string &source, size_t format, bool readOnly) {
    if (format >= formats_.size()) {
      co_return ChannelHandle();
    }

    auto request = formats_[format]->client->mountRequest();
    request.setSource(source.c_str());
    request.setReadOnly(readOnly);

    auto mounted = co_await request.send();
    if (!mounted.ok()) {
      desktop::base::logError("Mounting %s again failed with %ld.", source.c_str(),
                              static_cast<long>(mounted.status()));
      co_return ChannelHandle();
    }

    co_return mounted.handles.root;
  }

  // Builds the tree, before anyone can ask for it.
  base::Task assemble() {
    if (!co_await reachFormats() || formats_.empty()) {
      desktop::base::logWarning(
          "The namespace has no boot configuration or file system to assemble with.");
      executor_.stop();
      co_return;
    }

    // Probe every partition before choosing one. A system identity that appears twice is no more
    // useful than one that appears nowhere: neither says which bytes this boot was configured to
    // use.
    std::vector<Mounts::Point> volumes;
    Mounts::Point system;
    size_t systemMatches = 0;
    // Where /Home ends up pointing, remembered as the volume it names goes by. The mount point name
    // is what mountPointName settled on rather than the label, so a second volume calling itself
    // the same thing leaves the link naming the right one of the two.
    std::string homeName;
    std::string homeSource;
    size_t homeFormat = 0;
    auto listed = co_await volumeNames();
    for (const auto &name : listed) {
      auto found = co_await recognise(name);
      if (found.format == kNoFormat) {
        desktop::base::logWarning("%s holds no file system anything here can read.", name.c_str());
        continue;
      }

      if (found.identifier == systemVolume_) {
        // Read-only, always. See the note on Point::readOnly.
        system = {kSystemMount, name, found.format, nextDevice_++, true};
        system.formatName = found.formatName;
        system.label = found.label;
        system.identifier = found.identifier;
        systemSource_ = name;
        ++systemMatches;
        continue;
      }

      std::vector<std::string> taken;
      taken.reserve(volumes.size());
      for (const auto &point : volumes) {
        taken.push_back(point.name);
      }

      auto point = mountPointName(found.label, taken);
      auto readOnly = !bootVolume_.empty() && (found.identifier == bootVolume_);
      desktop::base::logInfo("/%s/%s is %s, read by %s%s.", kVolumesMount, point.c_str(),
                             name.c_str(), formats_[found.format]->service.c_str(),
                             readOnly ? ", mounted read only" : "");

      if (!homeVolume_.empty() && (found.identifier == homeVolume_)) {
        homeName = point;
        homeSource = name;
        homeFormat = found.format;
      }

      volumes.push_back({std::move(point), name, found.format, nextDevice_++, readOnly});
      volumes.back().formatName = found.formatName;
      volumes.back().label = found.label;
      volumes.back().identifier = found.identifier;
    }

    if (systemMatches != 1) {
      desktop::base::logError(
          "The configured system volume %s matched %llu volumes; exactly one is required.",
          systemVolume_.c_str(), static_cast<unsigned long long>(systemMatches));
      executor_.stop();
      co_return;
    }

    std::vector<Mounts::Point> roots;
    desktop::base::logInfo("/%s is %s, identified as %s, mounted read only.", kSystemMount,
                           system.source.c_str(), systemVolume_.c_str());
    roots.push_back(std::move(system));

    // The link is published only once the place it names is there, so that /Home is either
    // somewhere to write or nothing at all. A link to a directory that does not exist would fail
    // one component further along and say so about the wrong name.
    if (!homeSource.empty() && co_await ensureHome(homeSource, homeFormat)) {
      auto target = std::string("/") + kVolumesMount + "/" + homeName + "/" + kHomeDirectory;
      desktop::base::logInfo("/%s is %s.", kHomeMount, target.c_str());
      roots.push_back({kHomeMount, std::string(), 0, 0, false, std::move(target)});
      homeSource_ = homeSource;
    } else if (!homeVolume_.empty()) {
      desktop::base::logWarning("No volume answered to the configured home %s, so there is no /%s.",
                                homeVolume_.c_str(), kHomeMount);
    }

    roots.push_back({kVolumesMount, std::string(), 0, 0, false});
    assignInodes(volumes);
    assignInodes(roots);
    volumes_ = std::make_unique<Mounts>(*this, std::move(volumes), kNamespaceInode + 1);
    root_ = std::make_unique<Mounts>(*this, std::move(roots), kNamespaceInode);
    ready_ = true;

    executor_.stop();
  }

  void startWatching() { executor_.spawn(watchVolumes()); }

  // The one directory that is not a mount point: /Volumes, which this serves rather than mounts.
  Mounts *volumes() { return volumes_.get(); }
  bool ready() const { return ready_; }

  ChannelHandle serve(Mounts &directory) {
    auto pair = base::Channel::create();

    // One Mounts answers every channel to it, so what a caller parked is found by its server.
    auto caller = std::make_unique<Caller>();
    caller->directory = &directory;
    caller->server =
        std::make_unique<rpc::Directory::Server>(executor_, pair.second.handle(), directory);
    caller->server->onEnded(
        [](void *state) {
          auto *ended = static_cast<Caller *>(state);
          ended->directory->release(ended->server.get());
        },
        caller.get());
    caller->server->start();

    servers_.push_back(std::move(caller));
    held_.push_back(std::move(pair.second));

    return pair.first.release();
  }

  // The mount table. Built from what recognition already found rather than by asking anything
  // again: a mount table should cost nothing, and a volume that had to be re-probed to be listed
  // would be a volume read twice to answer a question about names.
  base::rpc::Handled mounts(MountsContext context) override {
    if (!root_ || !volumes_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    std::vector<const Mounts::Point *> listed;
    for (const auto &point : root_->points()) {
      // A link is not a mount, and neither is /Volumes: the first is a second name for a place and
      // the second is a directory this service serves itself. Both have no source, which is what
      // says so.
      if (point.active && !point.source.empty()) {
        listed.push_back(&point);
      }
    }

    auto rootCount = listed.size();
    for (const auto &point : volumes_->points()) {
      if (point.active && !point.source.empty()) {
        listed.push_back(&point);
      }
    }

    auto answer = context.results().initMounts(static_cast<unsigned>(listed.size()));
    for (uint32_t index = 0; index < listed.size(); ++index) {
      const auto &point = *listed[index];

      // The path is built here because this is where it is known: a point carries the name it was
      // given and the directory that holds it is whichever of the two lists it came from.
      auto target = (index < rootCount) ? ("/" + point.name)
                                        : (std::string("/") + kVolumesMount + "/" + point.name);

      answer[index].setTarget(target.c_str());
      answer[index].setSource(point.source.c_str());
      answer[index].setFormat(point.formatName.c_str());
      answer[index].setDevice(point.device);
      answer[index].setReadOnly(point.readOnly);
      answer[index].setLabel(point.label.c_str());
      answer[index].setIdentifier(point.identifier.c_str());

      if (point.format < formats_.size()) {
        answer[index].setService(formats_[point.format]->service.c_str());
      }
    }

    context.reply();
    co_return;
  }

  base::rpc::Handled flush(FlushContext context) override {
    if (!root_ || !volumes_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // The sources are collected before any of them is asked, because asking suspends and a mount
    // can be removed while this waits: a pointer into either list would not survive the first
    // await. A source that has gone by the time its turn comes answers kNotFound and is counted as
    // a failure, which is the truth -- it was not flushed.
    std::vector<std::pair<std::string, size_t>> wanted;
    for (const auto *list : {root_.get(), volumes_.get()}) {
      for (const auto &point : list->points()) {
        if (point.active && !point.source.empty() && (point.format < formats_.size())) {
          wanted.emplace_back(point.source, point.format);
        }
      }
    }

    uint32_t flushed = 0;
    uint32_t failed = 0;
    for (const auto &[source, format] : wanted) {
      auto request = formats_[format]->client->flushRequest();
      request.setSource(source.c_str());

      auto answer = co_await request.send();
      if (answer.ok()) {
        ++flushed;
        continue;
      }

      ++failed;
      desktop::base::logError("%s was not flushed (%ld).", source.c_str(),
                              static_cast<long>(answer.status()));
    }

    context.results().setFlushed(flushed);
    context.results().setFailed(failed);
    context.reply();
    co_return;
  }

  base::rpc::Handled space(SpaceContext context) override {
    std::string wanted = context.params().getTarget().cStr();
    if (!root_ || !volumes_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // The mount whose target this is, found the way mounts() builds them. A path deeper than a
    // mount point is not accepted: what a caller has is a mount, and answering for the nearest one
    // above an arbitrary path would be guessing at which of two nested mounts was meant.
    std::string source;
    size_t format = kNoFormat;

    for (const auto &point : root_->points()) {
      if (point.active && !point.source.empty() && (wanted == ("/" + point.name))) {
        source = point.source;
        format = point.format;
      }
    }

    for (const auto &point : volumes_->points()) {
      auto target = std::string("/") + kVolumesMount + "/" + point.name;
      if (point.active && !point.source.empty() && (wanted == target)) {
        source = point.source;
        format = point.format;
      }
    }

    if (source.empty() || (format >= formats_.size())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto request = formats_[format]->client->spaceRequest();
    request.setSource(source.c_str());

    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    context.results().setBlockSize(answer.results().getBlockSize());
    context.results().setTotalBlocks(answer.results().getTotalBlocks());
    context.results().setFreeBlocks(answer.results().getFreeBlocks());
    context.results().setFiles(answer.results().getFiles());
    context.reply();
    co_return;
  }

  base::rpc::Handled root(RootContext context) override {
    if (!root_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.handles.root = serve(*root_);
    context.results().setDevice(kNamespaceDevice);
    context.reply();
    co_return;
  }

private:
  void assignInodes(std::vector<Mounts::Point> &points) {
    for (auto &point : points) {
      point.inode = nextInode_++;
    }
  }

  base::Async<bool> addVolume(const std::string &source) {
    auto found = co_await recognise(source);
    if (found.format == kNoFormat) {
      desktop::base::logWarning("%s holds no file system anything here can read.", source.c_str());
      co_return false;
    }

    if (found.identifier == systemVolume_) {
      desktop::base::logError("A second volume appeared with the configured system identity %s; "
                              "terminating the namespace.",
                              systemVolume_.c_str());
      executor_.stop();
      co_return false;
    }

    auto pointName = mountPointName(found.label, volumes_->usedNames());
    auto readOnly = !bootVolume_.empty() && (found.identifier == bootVolume_);
    Mounts::Point point{pointName, source, found.format, nextDevice_++, readOnly};
    point.inode = nextInode_++;
    point.formatName = found.formatName;
    point.label = found.label;
    point.identifier = found.identifier;
    volumes_->add(std::move(point));

    desktop::base::logInfo("/%s/%s is %s, read by %s%s.", kVolumesMount, pointName.c_str(),
                           source.c_str(), formats_[found.format]->service.c_str(),
                           readOnly ? ", mounted read only" : "");

    if (!homeVolume_.empty() && homeSource_.empty() && (found.identifier == homeVolume_) &&
        co_await ensureHome(source, found.format)) {
      auto target = std::string("/") + kVolumesMount + "/" + pointName + "/" + kHomeDirectory;
      Mounts::Point home{kHomeMount, std::string(), 0, 0, false, std::move(target)};
      home.inode = nextInode_++;
      root_->add(std::move(home));
      homeSource_ = source;
      desktop::base::logInfo("/%s was established from newly attached %s.", kHomeMount,
                             source.c_str());
    }

    co_return true;
  }

  base::Async<bool> removeVolume(const std::string &source) {
    if ((source == systemSource_) || (!homeSource_.empty() && (source == homeSource_))) {
      desktop::base::logError("Essential volume %s disappeared; terminating the namespace.",
                              source.c_str());
      executor_.stop();
      co_return false;
    }

    const auto *point = volumes_->bySource(source);
    if (!point) {
      co_return true;
    }

    auto format = point->format;
    auto name = point->name;
    volumes_->withdraw(source);

    auto request = formats_[format]->client->unmountRequest();
    request.setSource(source.c_str());
    auto answer = co_await request.send();
    if (!answer.ok() && (answer.status() != SystemCallError::kNotFound)) {
      desktop::base::logError("Unmounting removed volume %s failed with %ld.", source.c_str(),
                              static_cast<long>(answer.status()));
    }

    desktop::base::logInfo("/%s/%s was withdrawn.", kVolumesMount, name.c_str());
    co_return true;
  }

  base::Task watchVolumes() {
    for (;;) {
      auto request = volumeRegistry_->watchRequest();
      request.setGeneration(volumeGeneration_);
      auto watched = co_await request.send();
      if (!watched.ok()) {
        desktop::base::logError("Watching volumes failed with %ld.",
                                static_cast<long>(watched.status()));
        co_return;
      }

      std::vector<std::string> current;
      for (auto name : watched.results().getVolumes()) {
        current.emplace_back(name.cStr());
      }

      for (const auto &known : currentVolumes_) {
        if (std::find(current.begin(), current.end(), known) == current.end()) {
          if (!co_await removeVolume(known)) {
            co_return;
          }
        }
      }

      for (const auto &source : current) {
        if (std::find(currentVolumes_.begin(), currentVolumes_.end(), source) ==
            currentVolumes_.end()) {
          (void)co_await addVolume(source);
        }
      }

      currentVolumes_ = std::move(current);
      volumeGeneration_ = watched.results().getGeneration();
    }
  }

  // Makes sure the home volume holds the directory /Home names, and answers whether it does.
  //
  // Mounted writable, which settles the volume that way for everything after it: Mounter::restrict
  // narrows and never widens, so the first mount is the one that decides. That is what the home
  // volume wants in any case -- a home nothing can write to is not one.
  //
  // A name that is already there is the ordinary case and not a failure. Anything else is, and
  // answering false is what leaves the link unpublished rather than dangling.
  base::Async<bool> ensureHome(const std::string &source, size_t format) {
    auto root = co_await remount(source, format, false);
    if (!root.isValid()) {
      co_return false;
    }

    base::rpc::Client transport(executor_, root, rpc::Directory::kInterfaceId);
    rpc::Directory::Client directory(transport);
    transport.start();

    auto request = directory.createRequest();
    request.setName(kHomeDirectory);
    request.setDirectory(true);

    auto made = co_await request.send();
    transport.stop();
    base::handleClose(root);

    if (!made.ok() && (made.status() != SystemCallError::kExists)) {
      desktop::base::logError("Making %s on %s failed with %ld.", kHomeDirectory, source.c_str(),
                              static_cast<long>(made.status()));
      co_return false;
    }

    co_return true;
  }

  // A ServiceRegistry open, awaited.
  base::Async<ChannelHandle> open(const char *name) {
    auto request = registry_.openRequest();
    request.setName(name);

    auto opened = co_await request.send();
    if (!opened.ok()) {
      desktop::base::logError("The namespace could not reach \"%s\": %ld.", name,
                              static_cast<long>(opened.status()));
      co_return ChannelHandle();
    }

    co_return opened.handles.service;
  }

  // Every volume the partition layer found. An empty list cannot produce the configured system
  // root, and assemble() reports that as a missing match.
  base::Async<std::vector<std::string>> volumeNames() {
    std::vector<std::string> names;

    auto reached = co_await open("volumes");
    if (!reached.isValid()) {
      co_return names;
    }

    volumesTransport_ =
        std::make_unique<base::rpc::Client>(executor_, reached, rpc::VolumeRegistry::kInterfaceId);
    volumeRegistry_ = std::make_unique<rpc::VolumeRegistry::Client>(*volumesTransport_);
    volumesTransport_->start();

    auto request = volumeRegistry_->watchRequest();
    request.setGeneration(0);
    auto listed = co_await request.send();
    if (!listed.ok()) {
      desktop::base::logError("Listing volumes failed with %ld.",
                              static_cast<long>(listed.status()));
      co_return names;
    }

    volumeGeneration_ = listed.results().getGeneration();
    for (auto name : listed.results().getVolumes()) {
      names.push_back(name.cStr());
    }
    currentVolumes_ = names;

    co_return names;
  }

  // One file system service, opened.
  struct Format {
    std::string service;
    std::unique_ptr<base::rpc::Client> transport;
    std::unique_ptr<rpc::FileSystem::Client> client;
  };

  static constexpr size_t kNoFormat = ~size_t{0};

  struct Recognised {
    size_t format = kNoFormat;
    std::string label;
    std::string identifier;

    // What the format calls itself, which is what `mount` prints. Kept beside the index into
    // formats_ rather than derived from it: that index names the service that answered, and the
    // service name is a second name for the same thing and the wrong one to show a person.
    std::string formatName;
  };

  // Every program whose manifest declares a file system, opened by the first service name it
  // provides.
  //
  // Read out of the boot archive here rather than asked of the Loader, the way the Device Manager
  // reads the same manifests to match drivers: what a program may do is declared in one file, and
  // each reader takes the keys it cares about.
  base::Async<bool> reachFormats() {
    try {
      auto pages = base::PagesetRef::bootArchive();
      auto extent = pages.size();
      auto reservation = base::Vmar::reserve(kCurrentAddressSpace, extent);
      auto at = reinterpret_cast<const void *>(
          reservation.map(pages, extent, MemoryPermissions::kRead, MemoryCache::kWriteBack, 0,
                          reservation.start()));

      BootArchive archive(at, extent);
      BootArchive::File configuration;
      if (!archive.find(kBootConfiguration, configuration)) {
        desktop::base::logWarning("The boot archive has no %.*s.",
                                  static_cast<int>(kBootConfiguration.size()),
                                  kBootConfiguration.data());
        co_return false;
      }

      boost::json::object settings;
      std::string error;
      if (!desktop::settings::archived::defaults(
              {static_cast<const char *>(configuration.data), configuration.size}, settings,
              error)) {
        desktop::base::logError("%.*s is not a settings schema: %s.",
                                static_cast<int>(kBootConfiguration.size()),
                                kBootConfiguration.data(), error.c_str());
        co_return false;
      }

      auto configured = settings.if_contains("systemVolume");
      if (!configured || !configured->is_string() || configured->get_string().empty()) {
        desktop::base::logError("%.*s does not name a systemVolume.",
                                static_cast<int>(kBootConfiguration.size()),
                                kBootConfiguration.data());
        co_return false;
      }
      systemVolume_ = configured->get_string().c_str();

      // Optional, and named the same way the system volume is: what a mount may do is a decision
      // the machine's configuration makes rather than one a disk makes about itself.
      auto boot = settings.if_contains("bootVolume");
      if (boot && boot->is_string()) {
        bootVolume_ = boot->get_string().c_str();
      }

      // And where user state goes, which is the same kind of decision: which of several writable
      // volumes is *this machine's* home is not something a disk can say about itself. A
      // configuration that names none simply has no /Home.
      auto home = settings.if_contains("homeVolume");
      if (home && home->is_string()) {
        homeVolume_ = home->get_string().c_str();
      }

      for (const auto &payload : archive.filesIn(kPackageManifestDirectory)) {
        if ((payload.name.size() <= 5) ||
            (payload.name.substr(payload.name.size() - 5) != ".json")) {
          continue;
        }

        loader::Declaration declaration;
        std::string error;
        if (!loader::parseManifest({static_cast<const char *>(payload.data), payload.size},
                                   declaration, error)) {
          continue;
        }

        if (declaration.filesystems.empty() || declaration.services.empty()) {
          continue;
        }

        names_.push_back(declaration.services.front());
      }
    } catch (const std::exception &thrown) {
      desktop::base::logError("The namespace could not read the manifests: %s.", thrown.what());
      co_return false;
    }

    for (const auto &name : names_) {
      auto reached = co_await open(name.c_str());
      if (!reached.isValid()) {
        continue;
      }

      auto format = std::make_unique<Format>();
      format->service = name;
      format->transport =
          std::make_unique<base::rpc::Client>(executor_, reached, rpc::FileSystem::kInterfaceId);
      format->client = std::make_unique<rpc::FileSystem::Client>(*format->transport);
      format->transport->start();
      formats_.push_back(std::move(format));
    }

    co_return true;
  }

  // Which file system reads `source`, and what it calls itself.
  //
  // Every one of them is asked, in the order the manifests were read, and the first that says yes
  // is the answer. There is no table mapping a volume to a format: a volume says what it is in its
  // first block, and asking is what reads it.
  base::Async<Recognised> recognise(const std::string &source) {
    Recognised found;

    for (size_t index = 0; index < formats_.size(); ++index) {
      auto request = formats_[index]->client->probeRequest();
      request.setSource(source.c_str());

      auto probed = co_await request.send();
      if (!probed.ok() || !probed.results().getRecognised()) {
        continue;
      }

      found.format = index;
      found.label = probed.results().getLabel().cStr();
      found.identifier = probed.results().getIdentifier().cStr();
      found.formatName = probed.results().getFormat().cStr();
      break;
    }

    co_return found;
  }

  base::Executor &executor_;
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;
  std::vector<std::string> names_;
  std::string systemVolume_;

  // The volume firmware read to start this machine, if the configuration names one. It holds the
  // kernel that is running and the archive it started from, so it is mounted the way /Desktop is
  // and for the same reason -- see the note on Point::readOnly.
  std::string bootVolume_;

  // The volume /Home is a link into, if the configuration names one. It is an ordinary entry under
  // /Volumes as well -- the link is a second name for a place, not a second mount of it.
  std::string homeVolume_;
  std::vector<std::unique_ptr<Format>> formats_;
  std::unique_ptr<base::rpc::Client> volumesTransport_;
  std::unique_ptr<rpc::VolumeRegistry::Client> volumeRegistry_;
  std::unique_ptr<Mounts> root_;
  std::unique_ptr<Mounts> volumes_;
  struct Caller {
    Mounts *directory = nullptr;
    std::unique_ptr<rpc::Directory::Server> server;
  };

  std::vector<std::unique_ptr<Caller>> servers_;
  std::vector<base::Channel> held_;
  std::vector<std::string> currentVolumes_;
  std::string systemSource_;
  std::string homeSource_;
  uint64_t volumeGeneration_ = 0;
  uint64_t nextDevice_ = kNamespaceDevice + 1;
  uint64_t nextInode_ = kNamespaceInode + 2;
  bool ready_ = false;
};

base::rpc::Handled Mounts::openDirectory(OpenDirectoryContext context) {
  const auto *point = find(context.params().getName().cStr());
  if (!point) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  // A link is not a directory, however much what it names is one. kInvalid is what tells the walker
  // to ask readLink and go on from there, and it is the answer library/filesystem gives for a link
  // on a volume.
  if (!point->target.empty()) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }

  // The one mount point this layer serves itself rather than mounting: /Volumes holds mount points
  // and nothing else, so there is nothing to ask a file system for.
  if (point->source.empty()) {
    context.handles.directory = owner_.serve(*owner_.volumes());
    context.reply();
    co_return;
  }

  // A hot-add may grow the backing vector while remount waits. Copy the point so the coroutine
  // never retains a vector address across that await.
  auto selected = *point;
  auto root = co_await owner_.remount(selected.source, selected.format, selected.readOnly);
  if (!root.isValid()) {
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }

  context.handles.directory = root;
  context.results().setDevice(selected.device);
  context.reply();
  co_return;
}

base::rpc::Handled Mounts::watch(WatchContext context) {
  auto seen = context.params().getSeen();
  const void *caller = context.replyTarget().server;
  while (changes_.count() == seen) {
    auto parked = changes_.park(caller);
    (void)co_await base::Awaitable(owner_.executor(), parked.handle());

    // Woken with nothing new, which is the caller having gone.
    if (changes_.count() == seen) {
      co_return;
    }
  }

  changes_.answer(context.results(), seen);
  context.reply();
  co_return;
}

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Namespace &tree)
      : executor_(executor), tree_(tree) {}

  base::rpc::Handled connect(ConnectContext context) override {
    auto server = std::make_unique<rpc::Vfs::Server>(executor_, context.paramHandles.client, tree_);
    server->start();
    callers_.push_back(std::move(server));

    context.reply();
    co_return;
  }

private:
  base::Executor &executor_;
  Namespace &tree_;
  std::vector<std::unique_ptr<rpc::Vfs::Server>> callers_;
};
} // namespace
} // namespace desktop::vfs

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();

  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service, so there is nothing to answer.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("No port to run on.");
    return 1;
  }

  desktop::vfs::Namespace tree(executor, bootstrap);

  try {
    // Assembling first and answering afterwards, on the one executor, as every service below this
    // one does. The Loader is inside the open() that started this process and is waiting for the
    // connect below, so nothing can ask for a root until there is a tree to hand out.
    desktop::vfs::ProviderImplementation answering(executor, tree);
    desktop::rpc::Provider::Server server(executor, provider, answering);

    executor.spawn(tree.assemble());
    executor.run();

    if (!tree.ready()) {
      desktop::base::logError("No system namespace was assembled.");
      return 1;
    }

    server.start();
    tree.startWatching();
    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("Could not assemble a namespace: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("The namespace's loop ended, which it should not have.");
  return 1;
}
