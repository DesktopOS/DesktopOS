/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Namespace
 *   Desktop Core Program
 **********************************************************/
#include "../loader/manifest.h"
#include "naming.h"
#include "uservolume.h"

#include <algorithm>
#include <base/async.h>
#include <base/channel.h>
#include <base/commandline.h>
#include <base/executor.h>
#include <base/handle.h>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/vmar.h>
#include <block.capnp.h>
#include <cctype>
#include <desktop/boot_archive.h>
#include <desktop/partition_types.h>
#include <exception>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <filesystem/changes.h>
#include <filesystem/mode.h>
#include <filesystem/name.h>
#include <filesystem/served.h>
#include <filesystem/view.h>
#include <functional>
#include <memory>
#include <optional>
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
// /Volumes, but for system volumes that are not the running one, which have no path. The user
// volume is at /User, and /Home links to the Home directory on it. /tmp is held in memory, and
// /dev, /etc and /usr hold the names POSIX programs look for. Formats serve content below mount
// points; this service assembles roots and reports mount membership. Clients walk Directory
// capabilities, including readLink, one component at a time.
namespace desktop::vfs {
namespace {

// The two directories this serves itself, and what is mounted in each.
constexpr const char *kSystemMount = "Desktop";
constexpr const char *kVolumesMount = "Volumes";

// /User, where the user volume is mounted, which holds everything belonging to the person rather
// than the sealed system, and the /Home link to the Home directory on it. The namespace makes that
// directory and Apps, where bundles are installed. See services/storage.md.
constexpr const char *kUserMount = "User";
constexpr const char *kUserPath = "/User";
constexpr const char *kHomeMount = "Home";
constexpr const char *kHomeDirectory = "Home";
constexpr const char *kBundleDirectory = "Apps";

// /tmp, where temporary files go: a file system in memory, so they never reach a disk, under the
// name every POSIX program looks for. See services/files.md#temporary-files.
//
// Its service is opened the first time something reaches /tmp rather than at assembly. Nothing
// needs it to mount a volume, so it is not in the boot archive, and the Loader cannot start a
// program from the system volume while the namespace that volume is mounted in is still being
// assembled.
constexpr const char *kTemporaryMount = "tmp";
constexpr const char *kTemporaryService = "filesystem.tmpfs";
constexpr const char *kTemporarySource = "tmpfs";
constexpr const char *kTemporaryFormat = "tmpfs";

// /dev, where devices such as /dev/null are names that open as streams, and /etc, where the time
// zone and other state are files and links made from services, both served by one program as two
// sources. Reached on first use for the same reasons as /tmp. /usr is a link to fixed files on the
// system volume, since nothing in it is made, and /bin a link to the system's programs, which the
// Loader starts as named there (library/loader.md#interpreter-lines). See
// services/files.md#posix-names.
constexpr const char *kPosixService = "filesystem.posix";
constexpr const char *kPosixFormat = "posix";
constexpr const char *kDeviceMount = "dev";
constexpr const char *kDeviceSource = "dev";
constexpr const char *kSettingsMount = "etc";
constexpr const char *kSettingsSource = "etc";
constexpr const char *kSharedMount = "usr";
constexpr const char *kSharedTarget = "/Desktop/Data/Posix/usr";
constexpr const char *kProgramsMount = "bin";
constexpr const char *kProgramsTarget = "/Desktop/Tools";

// The process a caller's connection charges the files it makes in memory to, as the Loader gave it
// with the connection (Provider.connect), passed with each mount made for that caller so TmpFs
// charges its files in /tmp to it. Null for the Loader's own connections and Vfs's own mounts.
using Payer = std::shared_ptr<const base::Process>;

// Device zero means "inherit the current mount" in Directory replies, so real devices start at one.
// The namespace itself is one device, and each mounted volume gets the next as the fixed tree is
// assembled.
constexpr uint64_t kNamespaceDevice = 1;

// Where the package manifests are, which declare what programs may do.
constexpr std::string_view kManifestDirectory = "/Desktop/Manifests";

// The archived system.boot settings, which name the build's user volume by its identity. Labels are
// display names and enumeration order depends on hardware, so neither identifies a volume.
constexpr std::string_view kBootConfiguration = desktop::settings::archived::kBootDomain;

// The digest of the system volume the build made, in hexadecimal, which tells it apart from any
// other build's system volume. Written by tools/mkdesktopfs.py --seal-output.
constexpr std::string_view kSystemSeal = "/Desktop/System/System.seal";

class Namespace;
class ViewDirectory;
class ViewedNamespace;

// Inode numbers for the directories the namespace creates itself. They need only be unique on
// kNamespaceDevice; a mounted volume may reuse a number, since stat() identifies files by (device,
// inode).
constexpr uint64_t kNamespaceInode = 1;

// The mode of the namespace's own directories, such as / and /Volumes, which may be read and
// searched and take no names a program makes; and what a mount point is listed with, which the
// mounted root's own mode, as a walk into it finds, may differ from. See
// services/files.md#permissions.
constexpr uint16_t kNamespaceMode = 0555;
constexpr uint16_t kPointMode = filesystem::kDirectoryMode;

// A directory of mount points and nothing else.
//
// It holds no files, so open() always fails: a mount point is where another file system begins, and
// this layer has nothing of its own to put beside them. Opening one mounts its source again, which
// the file system service answers from what it already read, so reopening costs a message rather
// than a disk read.
class Mounts : public rpc::Directory::Service {
public:
  struct Point {
    std::string name;
    std::string source;

    // The file system that recognized it, so reopening the mount point asks the same one; another
    // file system would not read the source.
    size_t format = 0;

    // Zero for a directory the namespace serves itself; otherwise the mount's device.
    uint64_t device = 0;

    // Whether this is mounted read-only.
    //
    // True for the system volume: /Desktop is the running install (its programs, libraries and
    // manifests), and a system that can overwrite the binaries it is executing is one bad program
    // away from not booting. Other volumes are mounted as writable as their device and format
    // allow.
    bool readOnly = false;

    // The link target, or empty if this is not a link. A point with a target is not mounted and has
    // no device: it is a name and the text it stands for, which is all a symbolic link is.
    std::string target;

    // Synthetic identities are allocated once rather than derived from vector positions, since
    // points can disappear while old handles to them remain open.
    uint64_t inode = 0;
    bool active = true;

    // What the volume reported when recognized, kept so the mount table can be answered without
    // mounting again. Empty for a directory the namespace serves itself.
    std::string formatName;
    std::string label;
    std::string identifier;
    std::string seal;

    // An encrypted volume waiting for its key, which Vfs.unlock gives it. Its mount point opens
    // nothing until then.
    bool locked = false;

    // On an EFI system partition, which a connection without vfs:boot sees only to read. See
    // services/files.md#boot-partitions.
    bool boot = false;

    // Marked as made to hold a person's files: one the namespace may choose as the user volume at
    // boot. As its format reported it, or as Vfs.setUserVolume has marked it since.
    bool userVolume = false;

    // The disk its partition is on, by its name in the Device Manager's block class, or empty if
    // the partition layer could not say. A disk is ejected with every volume on it.
    std::string disk;

    // That disk as a person choosing a user volume is shown it: what kind of device it is and what
    // it calls itself; how large the partition is, in bytes; whether a GUID
    // partition table lists it, as it does a disk image's; and whether it came with the system, as
    // UserCandidate::booted says.
    ::Medium medium = ::Medium::UNKNOWN;
    std::string model;
    uint64_t size = 0;
    bool gpt = false;
    bool booted = false;

    // For a snapshot mounted as a volume (Vfs.mountSnapshot), its name and the source of the
    // volume it is a snapshot of, which it is withdrawn with.
    std::string snapshot;
    std::string of;
  };

  Mounts(Namespace &owner, std::vector<Point> points, uint64_t inode)
      : owner_(owner), points_(std::move(points)), inode_(inode) {}

  base::rpc::Handled open(OpenContext context) override {
    // Every name here is a directory or a link, not a file. Returning this rather than kNotFound
    // distinguishes "not a file" from "does not exist", and for a link it sends the walker to
    // readLink.
    if (find(context.params().getName().cStr())) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  // A link's target. kInvalid for a mount point, the same answer a volume gives for a name that is
  // not a link.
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
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled setMode(SetModeContext context) override {
    (void)context.params();
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // The namespace's names come from its mount table and settings, not from callers; see
  // services/files.md#namespace-and-mounting.
  base::rpc::Handled createLink(CreateLinkContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  base::rpc::Handled bind(BindContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // The namespace's own directories are synthetic, so nothing records when "/Volumes" was last
  // written. Zero is the true answer, and returning it keeps callers from reading a failure as a
  // missing directory. The inode is nonzero, as kNamespaceInode explains.
  base::rpc::Handled info(InfoContext context) override {
    context.results().setInode(inode_);
    context.results().setChanges(changes_.count());
    context.results().setMode(kNamespaceMode);
    context.results().setReadOnly(true);
    context.reply();
    co_return;
  }

  // Points change as volumes attach and detach, and /User and /Home appear when their volume does.
  base::rpc::Handled watch(WatchContext context) override;

  // Wakes watches left waiting by a caller whose channel closed.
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

      // A link's size is the length of its target, as a volume reports. A mount point has no size.
      listed[index].setSize(point.target.size());
      listed[index].setKind(point.target.empty() ? ::Kind::DIRECTORY : ::Kind::SYMLINK);
      listed[index].setMode(point.target.empty() ? kPointMode : filesystem::kLinkMode);

      // One each, stable for the life of the namespace: a mount point keeps its position in this
      // list, which is built once.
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

  // Everything here, including withdrawn points: a caller building a mount table filters them, and
  // usedNames() below answers whether a name is taken.
  const std::vector<Point> &points() const { return points_; }

  // Marks the volume mounted from `source` as given its key.
  void unlocked(const std::string &source) {
    for (auto &point : points_) {
      if (point.active && (point.source == source)) {
        point.locked = false;
      }
    }
  }

  void markedUser(const std::string &source, bool userVolume) {
    for (auto &point : points_) {
      if (point.active && (point.source == source)) {
        point.userVolume = userVolume;
      }
    }
  }

  void relabeled(const std::string &source, const std::string &label) {
    for (auto &point : points_) {
      if (point.active && (point.source == source)) {
        point.label = label;
      }
    }
  }

  void renamed(const std::string &source, const std::string &identifier) {
    for (auto &point : points_) {
      if (point.active && (point.source == source)) {
        point.identifier = identifier;
      }
    }
  }

  const Point *bySource(const std::string &source) const {
    for (const auto &point : points_) {
      if (point.active && (point.source == source)) {
        return &point;
      }
    }
    return nullptr;
  }

  // Withdraws the volume mounted from `source` and gives its point, to add elsewhere. Directories
  // already opened on it go on working, since its file system still has it.
  std::optional<Point> take(const std::string &source) {
    const auto *found = bySource(source);
    if (!found) {
      return std::nullopt;
    }
    auto taken = *found;
    withdraw(source);
    return taken;
  }

  // Withdraws a point by name, which is how a link is found: it has no source.
  bool withdrawName(const char *name) {
    for (auto &point : points_) {
      if (point.active && filesystem::sameName(point.name, name)) {
        point.active = false;
        changes_.record(point.name, ::ChangeKind::REMOVED);
        return true;
      }
    }
    return false;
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

  // The active point named `name`, if any.
  const Point *lookup(const char *name) const { return find(name); }

  // Names currently mounted, not every name ever mounted. A withdrawn point stays in the vector so
  // handles opened before it went keep working, but its name is released: nothing reaches an
  // inactive point by name, so a later volume gets the plain name rather than a numbered one.
  // Numbering is only for volumes mounted at the same time.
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
  // Defined after ViewDirectory, which must be complete for the views it serves to be destroyed.
  Namespace(base::Executor &executor, base::Channel registry);

  base::Executor &executor() { return executor_; }

  // Mounts a source again and returns a fresh root. Sending a handle transfers it, so the held one
  // cannot be handed out; the file system service's caching makes remounting cheap, and a client
  // keeps the root it is given (see services/files.md#the-namespace-table), so it is asked once.
  // `payer` is the caller the root is for, whose files a format holding them in memory charges it.
  base::Async<base::Channel> remount(const std::string &source, size_t format, bool readOnly,
                                     Payer payer = nullptr) {
    if ((format >= formats_.size()) || !co_await reach(format)) {
      co_return base::Channel();
    }

    auto request = formats_[format]->client->mountRequest();
    request.setSource(source.c_str());
    request.setReadOnly(readOnly);
    if (payer) {
      request.handles.payer = payer->duplicate(ProcessRights::kCharge | ProcessRights::kDuplicate |
                                               ProcessRights::kTransfer);
    }

    auto mounted = co_await request.send();
    if (!mounted.ok()) {
      desktop::base::logError("Mounting %s again failed with %ld.", source.c_str(),
                              static_cast<long>(mounted.status()));
      co_return base::Channel();
    }

    co_return mounted.handles.root.take();
  }

  // Builds the tree before anyone can request it.
  base::Task assemble() {
    if (!co_await reachFormats() || formats_.empty()) {
      desktop::base::logWarning(
          "The namespace has no boot configuration or file system to assemble with.");
      executor_.stop();
      co_return;
    }

    // Probe every partition before choosing one, since which copy of the system is used depends on
    // what else is attached.
    std::vector<std::pair<std::string, Recognised>> recognised;
    std::vector<size_t> systems;
    auto listed = co_await volumeNames();
    for (const auto &name : listed) {
      auto found = co_await recognise(name);
      if (found.format == kNoFormat) {
        desktop::base::logInfo("%s holds no recognized file system.", name.c_str());
        continue;
      }

      if (isSystem(found)) {
        systems.push_back(recognised.size());
      }
      recognised.emplace_back(name, std::move(found));
    }

    // What was found instead, since a sealed volume from another build is the usual reason.
    if (systems.empty()) {
      desktop::base::logError("No volume is the system volume sealed as %s.", systemSeal_.c_str());
      for (const auto &[name, found] : recognised) {
        if (!found.seal.empty()) {
          desktop::base::logError("%s is sealed as %s.", name.c_str(), found.seal.c_str());
        }
      }
      executor_.stop();
      co_return;
    }

    auto chosen = co_await chooseSystem(recognised, systems);
    const auto &[systemName, systemFound] = recognised[chosen];

    // Always read-only. See Point::readOnly.
    Mounts::Point system{kSystemMount, systemName, systemFound.format, nextDevice_++, true};
    system.formatName = systemFound.formatName;
    system.label = systemFound.label;
    system.identifier = systemFound.identifier;
    system.seal = systemFound.seal;
    system.disk = systemFound.disk;
    systemSource_ = systemName;

    // Everything else but the other system volumes is under /Volumes, and each is a candidate for
    // the user volume, in the same order.
    std::vector<Mounts::Point> volumes;
    std::vector<UserCandidate> candidates;

    // Whether another volume named here has the same label, which decides whether each says what
    // it is on. Asked only of those that share one, since answering costs a message each.
    auto shares = [&](size_t index) {
      auto base = baseName(recognised[index].second.label);
      for (size_t other = 0; other < recognised.size(); ++other) {
        if ((other != index) && recognised[other].second.seal.empty() &&
            filesystem::sameName(baseName(recognised[other].second.label), base)) {
          return true;
        }
      }
      return false;
    };

    for (size_t index = 0; index < recognised.size(); ++index) {
      if (index == chosen) {
        continue;
      }

      const auto &[name, found] = recognised[index];
      if (!found.seal.empty()) {
        keepSpare(name, found);
        continue;
      }

      std::vector<std::string> taken;
      taken.reserve(volumes.size());
      for (const auto &point : volumes) {
        taken.push_back(point.name);
      }

      auto shared = shares(index);
      auto qualifier = shared ? mediumName(found.medium) : "";
      auto point = mountPointName(found.label, qualifier, shared, taken);

      // What came with the system: its own disk, or for a system on a RAM disk the loader supplied,
      // any RAM disk, as a network boot brings its data volume.
      auto booted =
          (!found.disk.empty() && (found.disk == systemFound.disk)) ||
          ((systemFound.medium == ::Medium::MEMORY) && (found.medium == ::Medium::MEMORY));
      candidates.push_back({found.identifier, found.marked, booted});
      volumes.push_back({std::move(point), name, found.format, nextDevice_++, false});
      fill(volumes.back(), found);
      volumes.back().booted = booted;
    }

    std::vector<Mounts::Point> roots;
    desktop::base::logInfo("/%s is %s, sealed as %s, mounted read only.", kSystemMount,
                           system.source.c_str(), systemSeal_.c_str());
    roots.push_back(std::move(system));

    // Both are published only once /User/Home exists, so /User and /Home are either both writable
    // or both absent. A link to a missing directory would fail one component later and report the
    // wrong name. See uservolume.h for the rule.
    auto choice = chooseUserVolume(namedUser_, candidates);
    switch (choice.outcome) {
    case UserChoice::Outcome::kChosen: {
      auto &user = volumes[choice.index];
      if (auto renewed = co_await claimFirstBoot(user); !renewed.empty()) {
        user.identifier = std::move(renewed);
      }
      chosenUser_ = user.identifier;
      if (user.locked) {
        // Encrypted: it stays under /Volumes until Vfs.unlock, and the Loader holds the initial
        // program until then. See services/lock.md#unlocking-at-boot.
        lockedUser_ = LockedUser{user.source, user.format};
        choosingUser_ = true;
        desktop::base::logInfo("/%s waits for /%s/%s to be unlocked.", kUserMount, kVolumesMount,
                               user.name.c_str());
      } else if (co_await ensureDirectories(user.source, user.format)) {
        desktop::base::logInfo("%s is %s, %s.", kUserPath, user.source.c_str(),
                               user.identifier.c_str());
        userSource_ = user.source;
        userLabeled(user.label);
        user.name = kUserMount;
        roots.push_back(std::move(user));
        roots.push_back(homeLink());
        volumes.erase(volumes.begin() + static_cast<ptrdiff_t>(choice.index));
      }
      break;
    }
    case UserChoice::Outcome::kAsk:
      // The person chooses at the lock screen, and the Loader holds the initial program until they
      // have. See services/lock.md#unlocking-at-boot.
      suggestedUser_ = volumes[choice.index].source;
      choosingUser_ = true;
      desktop::base::logInfo("Several volumes could be the user volume; /%s waits for one to be "
                             "chosen.",
                             kUserMount);
      break;
    case UserChoice::Outcome::kMissing:
      desktop::base::logWarning("No volume is the user volume %s that user= names; /%s is "
                                "unavailable until it is attached.",
                                namedUser_->c_str(), kUserMount);
      break;
    case UserChoice::Outcome::kNone:
      if (!namedUser_) {
        desktop::base::logInfo("No volume is a user volume; /%s is unavailable.", kUserMount);
      }
      break;
    }

    // Once the user volume is known, which is not among them unless it waits to be unlocked.
    for (const auto &point : volumes) {
      desktop::base::logInfo("/%s/%s is %s, read by %s.", kVolumesMount, point.name.c_str(),
                             point.source.c_str(), formats_[point.format]->service.c_str());
    }

    roots.push_back({kVolumesMount, std::string(), 0, 0, false});

    roots.push_back(
        deviceless(kTemporaryMount, kTemporaryService, kTemporarySource, kTemporaryFormat, false));
    roots.push_back(deviceless(kDeviceMount, kPosixService, kDeviceSource, kPosixFormat, false));
    roots.push_back(deviceless(kSettingsMount, kPosixService, kSettingsSource, kPosixFormat, true));
    roots.push_back({kSharedMount, std::string(), 0, 0, false, kSharedTarget});
    roots.push_back({kProgramsMount, std::string(), 0, 0, false, kProgramsTarget});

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
  Mounts *rootDirectory() { return root_.get(); }
  bool ready() const { return ready_; }

  // Records the payer of a Vfs connection, by its server, so the root it asks for mounts for it,
  // and forgets it once the connection has gone. Connections that share this service, as every
  // caller seeing the whole namespace does, are told apart by their servers.
  void payFor(const void *connection, Payer payer) {
    if (payer) {
      payers_.emplace_back(connection, std::move(payer));
    }
  }
  void forgetPayer(const void *connection) {
    std::erase_if(payers_, [connection](const auto &held) { return held.first == connection; });
  }
  Payer connectionPayer(const void *connection) const {
    for (const auto &[known, payer] : payers_) {
      if (known == connection) {
        return payer;
      }
    }
    return nullptr;
  }

  // The payer a channel to one of the namespace's own directories mounts for, by its server.
  Payer directoryPayer(const void *server) const {
    for (const auto &caller : servers_) {
      if (caller->server.get() == server) {
        return caller->payer;
      }
    }
    return nullptr;
  }

  // Serves a directory of a file view on a new channel; defined after ViewDirectory.
  ChannelHandle serveView(std::unique_ptr<ViewDirectory> directory);

  // The directory of a file view served on the channel whose far end reports `peer`, if its
  // caller is still there; null for any other channel.
  ViewDirectory *servedView(uint64_t peer) { return views_.find(peer); }

  // A connection's view as the namespace applies it: each grant's path with the namespace's own
  // links resolved, since a walk through /Home reaches what is under /User/Home, then the
  // protected paths made read-only and the hidden ones taken out (view::protect). A `whole` view,
  // the whole namespace with the system's guarded paths taken out (view::guarded), is a person's
  // or the system's rather than a confined one, so nothing else is protected in it. Then, unless
  // the connection `boots`, holding vfs:boot, the boot partitions mounted now are made read only
  // (view::guardMounts), and unless it is whole and the connection has the `keys`, holding
  // vfs:keys, the key store is taken out of the user volume's mounted snapshots. refreshViews
  // applies both again as those mounts come and go. See services/files.md#file-views.
  filesystem::FileView prepare(filesystem::FileView view, bool whole, bool boots, bool keys) const {
    for (auto &grant : view.grants) {
      grant.path = resolve(grant.path);
    }
    if (!whole) {
      view = filesystem::view::protect(std::move(view));
    }
    if (!boots) {
      view = filesystem::view::guardMounts(std::move(view), bootMounts());
    }
    if (!whole || !keys) {
      view = filesystem::view::hide(std::move(view), snapshotStores());
    }
    return filesystem::view::canonical(std::move(view));
  }

  // Where the key store is in each snapshot of the user volume mounted now.
  std::vector<std::string> snapshotStores() const {
    std::vector<std::string> stores;
    if (!volumes_ || userSource_.empty()) {
      return stores;
    }
    for (const auto &point : volumes_->points()) {
      if (point.active && (point.of == userSource_)) {
        auto hidden =
            filesystem::view::hiddenAt(std::string("/") + kVolumesMount + "/" + point.name);
        stores.insert(stores.end(), hidden.begin(), hidden.end());
      }
    }
    return stores;
  }

  // Where the boot partitions are mounted now. See services/files.md#boot-partitions.
  std::vector<std::string> bootMounts() const {
    std::vector<std::string> mounts;
    if (volumes_) {
      for (const auto &point : volumes_->points()) {
        if (point.active && point.boot) {
          mounts.push_back(std::string("/") + kVolumesMount + "/" + point.name);
        }
      }
    }
    if (const auto *user = userPoint(); user && user->boot) {
      mounts.emplace_back(kUserPath);
    }
    return mounts;
  }

  // The connections served a view, whose views follow the boot partitions and the user volume's
  // snapshots mounted: each enrolls as it is made and leaves as it goes. refreshViews prepares each
  // again, at once, so a mount is guarded before anything can open it; defined after
  // ViewedNamespace.
  void enroll(ViewedNamespace *viewed) { viewed_.push_back(viewed); }
  void leave(ViewedNamespace *viewed) { std::erase(viewed_, viewed); }
  void refreshViews();

  // The user volume's mount point, or null while there is none.
  const Mounts::Point *userPoint() const { return root_ ? root_->lookup(kUserMount) : nullptr; }

  // The volume mounted from `source`, under /Volumes or at /User. Null for any other source, the
  // system volume's included.
  const Mounts::Point *volumeFrom(const std::string &source) const {
    if (const auto *point = volumes_->bySource(source)) {
      return point;
    }
    const auto *user = userPoint();
    return (user && (user->source == source)) ? user : nullptr;
  }

  // Where the volume mounted from `source` is, or empty if volumeFrom finds none.
  std::string pathOf(const std::string &source) const {
    const auto *point = volumeFrom(source);
    if (!point) {
      return std::string();
    }
    return (point == userPoint()) ? std::string(kUserPath)
                                  : std::string("/") + kVolumesMount + "/" + point->name;
  }

  // The name under /Volumes of a volume labeled `label`, arriving once the namespace is assembled.
  // It is qualified when a mounted volume has the same label. That volume keeps its name, qualified
  // or not, since paths through it may be in use. The user volume counts though it is at /User, so
  // the name its label gives never comes to mean another volume. See naming.h.
  std::string nameVolume(const std::string &label, std::string_view qualifier) const {
    auto taken = volumes_->usedNames();
    auto shared = false;
    for (const auto &point : volumes_->points()) {
      shared = shared || (point.active && !point.source.empty() &&
                          filesystem::sameName(baseName(point.label), baseName(label)));
    }
    if (const auto *user = userPoint()) {
      taken.push_back(baseName(user->label));
      shared = shared || filesystem::sameName(taken.back(), baseName(label));
    }
    return mountPointName(label, qualifier, shared, taken);
  }

  // `path` with a leading link this namespace makes, such as /Home or /bin, replaced by its target
  // until none is left.
  std::string resolve(std::string path) const {
    for (int step = 0; root_ && (step < 4); ++step) {
      auto parts = filesystem::view::components(path);
      const auto *point =
          parts.empty() ? nullptr : root_->lookup(std::string(parts.front()).c_str());
      if (!point || point->target.empty()) {
        break;
      }
      auto rest = path.substr(path.find(parts.front()) + parts.front().size());
      path = point->target + rest;
    }
    return path;
  }

  // A channel to one of the namespace's own directories, whose mounts are made for `payer`.
  ChannelHandle serve(Mounts &directory, Payer payer = nullptr) {
    auto pair = base::Channel::create();

    // One Mounts serves every channel to it, so waiting callers are found by their server, and so
    // is whom a mount through it is for.
    auto caller = std::make_unique<Caller>();
    caller->owner = this;
    caller->directory = &directory;
    caller->payer = std::move(payer);
    caller->server =
        std::make_unique<rpc::Directory::Server>(executor_, std::move(pair.second), directory);
    caller->server->onEnded(
        [](void *state) {
          auto *ended = static_cast<Caller *>(state);
          ended->directory->release(ended->server.get());
          ended->owner->scheduleReap();
        },
        caller.get());
    caller->server->start();

    servers_.push_back(std::move(caller));

    return pair.first.release();
  }

  // The mount table, built from what recognition already found rather than probing again, so
  // listing mounts costs no disk reads.
  base::rpc::Handled mounts(MountsContext context) override {
    return mountsSeen(std::move(context), nullptr, true);
  }

  // The mount table as `view` sees it, every mount for none: a mount outside the view is missing
  // from it, as from the tree. A boot partition is read only to a caller that does not `boot`, as
  // it is in its view.
  base::rpc::Handled mountsSeen(MountsContext context,
                                std::shared_ptr<const filesystem::FileView> view, bool boots) {
    if (!root_ || !volumes_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    std::vector<const Mounts::Point *> listed;
    for (const auto &point : root_->points()) {
      // Links and /Volumes are not mounts: a link is a second name for a place, and /Volumes is
      // served here. Neither has a source.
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

    if (view) {
      std::vector<const Mounts::Point *> seen;
      size_t seenRoots = 0;
      for (size_t index = 0; index < listed.size(); ++index) {
        auto target = (index < rootCount)
                          ? ("/" + listed[index]->name)
                          : (std::string("/") + kVolumesMount + "/" + listed[index]->name);
        if (filesystem::view::visible(*view, target)) {
          seen.push_back(listed[index]);
          seenRoots += (index < rootCount) ? 1 : 0;
        }
      }
      listed = std::move(seen);
      rootCount = seenRoots;
    }

    auto answer = context.results().initMounts(static_cast<unsigned>(listed.size()));
    for (uint32_t index = 0; index < listed.size(); ++index) {
      const auto &point = *listed[index];

      // The path is built here, where it is known: a point carries its name, and its parent is
      // whichever list it came from.
      auto target = (index < rootCount) ? ("/" + point.name)
                                        : (std::string("/") + kVolumesMount + "/" + point.name);

      answer[index].setTarget(target.c_str());
      answer[index].setSource(point.source.c_str());
      answer[index].setFormat(point.formatName.c_str());
      answer[index].setDevice(point.device);
      answer[index].setReadOnly(point.readOnly || (point.boot && !boots));
      answer[index].setBoot(point.boot);
      answer[index].setLabel(point.label.c_str());
      answer[index].setIdentifier(point.identifier.c_str());
      answer[index].setSeal(point.seal.c_str());
      answer[index].setLocked(point.locked);
      answer[index].setUserVolume(point.userVolume);
      answer[index].setEjectable((point.medium == ::Medium::USB) && (index >= rootCount) &&
                                 !keepsRunning(point));
      answer[index].setUser(point.snapshot.empty() && !point.source.empty() &&
                            ((point.source == userSource_) ||
                             (lockedUser_ && (point.source == lockedUser_->source))));
      if (!point.snapshot.empty()) {
        answer[index].setSnapshot(point.snapshot.c_str());
        answer[index].setSnapshotOf(pathOf(point.of).c_str());
      }

      if (point.format < formats_.size()) {
        answer[index].setService(formats_[point.format]->service.c_str());
      }
    }

    context.reply();
    co_return;
  }

  // Only the Loader may widen a view, on a connection of its own; see LoaderNamespace.
  base::rpc::Handled extend(ExtendContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // Only a caller given vfs:attach may mount or withdraw a source, on a connection of its own; see
  // AttachingNamespace.
  base::rpc::Handled attach(AttachContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }
  base::rpc::Handled detach(DetachContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // Vfs.attach: mounts `source`, which the file system service `service` serves of its own accord,
  // under /Volumes. The service is reached as a format that is offered no volumes, as /tmp's is,
  // and watched, so that what it attached is withdrawn if it ends.
  base::Async<SystemCallError> attachSource(std::string service, std::string source,
                                            std::string qualifier, std::string &target) {
    if (!volumes_) {
      co_return SystemCallError::kNotFound;
    }
    if (volumes_->bySource(source)) {
      co_return SystemCallError::kExists;
    }

    auto known = std::find_if(formats_.begin(), formats_.end(), [&](const auto &format) {
      return !format->probes && (format->service == service);
    });
    if (known == formats_.end()) {
      auto format = std::make_unique<Format>();
      format->service = service;
      format->probes = false;
      formats_.push_back(std::move(format));
      known = formats_.end() - 1;
    }
    auto index = static_cast<size_t>(known - formats_.begin());
    if (!co_await reach(index)) {
      co_return SystemCallError::kNotFound;
    }

    auto request = formats_[index]->client->probeRequest();
    request.setSource(source.c_str());
    auto probed = co_await request.send();
    if (!probed.ok()) {
      co_return probed.status();
    }
    if (!probed.results().getRecognised()) {
      co_return SystemCallError::kBadFormat;
    }
    std::string label = probed.results().getLabel().cStr();

    // Asked again, since another attach may have mounted it while the service answered.
    if (volumes_->bySource(source)) {
      co_return SystemCallError::kExists;
    }
    auto pointName = nameVolume(label, qualifier);
    Mounts::Point point{pointName, source, index, nextDevice_++, false};
    point.inode = nextInode_++;
    point.formatName = probed.results().getFormat().cStr();
    point.label = label;
    point.identifier = probed.results().getIdentifier().cStr();
    volumes_->add(std::move(point));
    desktop::base::logInfo("/%s/%s is %s, read by %s.", kVolumesMount, pointName.c_str(),
                           source.c_str(), service.c_str());

    if (!formats_[index]->watched) {
      formats_[index]->watched = true;
      executor_.spawn(watchAttaching(index));
    }
    target = std::string("/") + kVolumesMount + "/" + pointName;
    co_return SystemCallError::kSuccess;
  }

  // Vfs.detach: withdraws a source attachSource mounted, as a removed disk's volume is withdrawn.
  base::Async<SystemCallError> detachSource(std::string source) {
    const auto *point = volumes_ ? volumes_->bySource(source) : nullptr;
    if (!point) {
      co_return SystemCallError::kNotFound;
    }
    if (formats_[point->format]->probes) {
      co_return SystemCallError::kAccessDenied;
    }
    (void)co_await removeVolume(source);
    co_return SystemCallError::kSuccess;
  }

  base::rpc::Handled flush(FlushContext context) override {
    if (!root_ || !volumes_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // Sources are collected before any is asked, since asking suspends and a mount can be removed
    // meanwhile, so pointers into either list would not survive the first await. A source gone by
    // its turn returns kNotFound and counts as a failure, which is accurate: it was not flushed.
    //
    // A format never reached has had nothing written to it, so it is counted as flushed rather than
    // started just to be asked.
    std::vector<std::pair<std::string, size_t>> wanted;
    uint32_t flushed = 0;
    uint32_t failed = 0;
    for (const auto *list : {root_.get(), volumes_.get()}) {
      for (const auto &point : list->points()) {
        if (!point.active || point.source.empty() || (point.format >= formats_.size())) {
          continue;
        }

        if (!formats_[point.format]->client) {
          ++flushed;
          continue;
        }

        wanted.emplace_back(point.source, point.format);
      }
    }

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

  // The source and format of the volume mounted at `target`, found as space() finds them. False for
  // a target that is neither /User nor a volume's mount point under /Volumes.
  bool sourceOf(const std::string &target, std::string &source, size_t &format) {
    if (!root_ || !volumes_) {
      return false;
    }
    if (const auto *user = userPoint(); user && (target == kUserPath)) {
      source = user->source;
      format = user->format;
    }
    for (const auto &point : volumes_->points()) {
      auto at = std::string("/") + kVolumesMount + "/" + point.name;
      if (point.active && !point.source.empty() && (target == at)) {
        source = point.source;
        format = point.format;
      }
    }
    return !source.empty() && (format < formats_.size());
  }

  // Vfs.unlock: gives the volume mounted at `target` a key, which its file system service checks.
  base::Async<SystemCallError> unlockVolume(std::string target, uint16_t generation,
                                            std::vector<uint8_t> key) {
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      co_return SystemCallError::kNotFound;
    }
    if (!co_await reach(format)) {
      co_return SystemCallError::kUnexpected;
    }

    auto request = formats_[format]->client->unlockRequest();
    request.setSource(source.c_str());
    request.setGeneration(generation);
    request.setKey(capnp::Data::Reader(key.data(), key.size()));
    std::fill(key.begin(), key.end(), 0);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return answer.status();
    }

    if (!answer.results().getLocked()) {
      desktop::base::logInfo("%s is unlocked.", target.c_str());

      // The user volume goes to /User locked as it was, so nothing opens it under /Volumes first,
      // where what is guarded below /User would not be.
      if (!co_await establishUser(source)) {
        volumes_->unlocked(source);
      }
    }
    co_return SystemCallError::kSuccess;
  }

  // Puts the user volume at /User once its file system has its key.
  base::Async<bool> establishUser(std::string source) {
    auto turn = co_await linkingUser_.lock();
    if (!lockedUser_ || (lockedUser_->source != source) || !userSource_.empty()) {
      co_return false;
    }
    auto user = *lockedUser_;
    auto moved = co_await moveUser(user.source, user.format);
    if (!moved) {
      // Another may still be chosen. With no other, the session starts without a user volume, as it
      // does when one in the clear cannot be used.
      volumes_->unlocked(source);
      choosingUser_ = choosingUser_ && (offeredUsers().size() > 1);
    }
    lockedUser_.reset();
    userChanged();
    co_return moved;
  }

  // Moves a volume under /Volumes, in the clear or unlocked, to /User. False, leaving it where it
  // is, if it could not be written or has gone.
  base::Async<bool> moveUser(std::string source, size_t format) {
    auto ready = co_await ensureDirectories(source, format);
    auto point = ready ? volumes_->take(source) : std::nullopt;
    if (!point) {
      desktop::base::logError("%s could not be established from %s.", kUserPath, source.c_str());
      co_return false;
    }
    publishUser(std::move(*point));
    co_return true;
  }

  // Mounts a volume ensureDirectories has prepared at /User, with the /Home link to it.
  void publishUser(Mounts::Point point) {
    point.name = kUserMount;
    point.locked = false;
    point.inode = nextInode_++;
    userSource_ = point.source;
    choosingUser_ = false;
    userLabeled(point.label);
    desktop::base::logInfo("%s is %s, %s.", kUserPath, point.source.c_str(),
                           point.identifier.c_str());

    auto home = homeLink();
    home.inode = nextInode_++;
    root_->add(std::move(point));
    root_->add(std::move(home));
    refreshViews();
  }

  // Gives a disk image's data volume, in a GUID partition table and booted for the first time, an
  // identity of its own before it is used as the user volume, so copies of one image differ, and
  // user= can name this one. Not one user= names, which would then be missing, nor a RAM disk's,
  // which is gone when the machine stops. The identity, or empty if it keeps the one it has. See
  // services/storage.md#a-first-boot.
  base::Async<std::string> claimFirstBoot(Mounts::Point volume) {
    if (namedUser_ || volume.locked || firstBootVolume_.empty() ||
        (volume.identifier != firstBootVolume_) || !volume.gpt ||
        (volume.medium == ::Medium::MEMORY)) {
      co_return std::string();
    }
    auto renewed = co_await renewIdentity(volume.source, volume.format);
    if (!renewed.empty()) {
      desktop::base::logInfo("/%s/%s is a disk image's data volume booted for the first time, and "
                             "is now %s.",
                             kVolumesMount, volume.name.c_str(), renewed.c_str());
    }
    co_return renewed;
  }

  // The volumes a person may make the user volume now: while they choose at boot, every one marked
  // or named by user=, and otherwise a locked user volume alone, such as one user= names that
  // was attached since.
  std::vector<const Mounts::Point *> offeredUsers() const {
    std::vector<const Mounts::Point *> offered;
    for (const auto &point : volumes_->points()) {
      if (!point.active || point.source.empty() || !point.snapshot.empty()) {
        continue;
      }
      if ((choosingUser_ && offersUserVolume(namedUser_, point.identifier, point.userVolume)) ||
          (lockedUser_ && (lockedUser_->source == point.source))) {
        offered.push_back(&point);
      }
    }
    return offered;
  }

  // Vfs.userVolumes, kept until what it answers changes from what the caller has seen, or the
  // caller goes.
  void followUsers(UserVolumesContext context) {
    auto seen = context.params().getSeen();
    userWaits_.push_back({std::move(context), seen});
    answerUsers();
  }
  void forgetUserWaits(const void *connection) {
    std::erase_if(userWaits_, [connection](const UserWait &wait) {
      return wait.context.replyTarget().server == connection;
    });
    std::erase_if(labelWaits_, [connection](const LabelWait &wait) {
      return wait.context.replyTarget().server == connection;
    });
  }

  // Vfs.userLabel, kept until the label changes from what the caller has seen, or the caller goes.
  void followLabel(UserLabelContext context) {
    auto seen = context.params().getSeen();
    labelWaits_.push_back({std::move(context), seen});
    answerLabels();
  }

  // Records the label of this boot's user volume, as it goes to /User or is given another, which
  // the user name is made of. See services/storage.md#the-user-name.
  void userLabeled(const std::string &label) {
    if (userLabel_ && (*userLabel_ == label)) {
      return;
    }
    userLabel_ = label;
    ++labelGeneration_;
    answerLabels();
  }

  void answerLabels() {
    std::erase_if(labelWaits_, [this](LabelWait &wait) {
      if (wait.seen == labelGeneration_) {
        return false;
      }
      auto results = wait.context.results();
      results.setGeneration(labelGeneration_);
      results.setChosen(userLabel_.has_value());
      results.setLabel(userLabel_ ? userLabel_->c_str() : "");
      wait.context.reply();
      return true;
    });
  }

  void userChanged() {
    ++userGeneration_;
    answerUsers();
  }

  void answerUsers() {
    std::erase_if(userWaits_, [this](UserWait &wait) {
      if (wait.seen == userGeneration_) {
        return false;
      }
      auto offered = offeredUsers();
      auto results = wait.context.results();
      results.setGeneration(userGeneration_);
      results.setWaiting(choosingUser_ || lockedUser_);
      auto volumes = results.initVolumes(static_cast<unsigned>(offered.size()));
      for (unsigned index = 0; index < offered.size(); ++index) {
        const auto &point = *offered[index];
        auto volume = volumes[index];
        volume.setTarget((std::string("/") + kVolumesMount + "/" + point.name).c_str());
        volume.setLabel(point.label.c_str());
        volume.setMedium(mediumName(point.medium));
        volume.setModel(point.model.c_str());
        volume.setSize(point.size);
        volume.setLocked(point.locked);
        volume.setBooted(point.booted);
        volume.setSuggested(point.source == (lockedUser_ ? lockedUser_->source : suggestedUser_));
      }
      wait.context.reply();
      return true;
    });
  }

  // Vfs.chooseUser: makes the volume mounted at `target` the user volume, at once if it is in the
  // clear, and otherwise once it is unlocked.
  base::Async<SystemCallError> chooseUserAt(std::string target) {
    auto turn = co_await linkingUser_.lock();
    const Mounts::Point *found = nullptr;
    for (const auto *point : offeredUsers()) {
      if (target == std::string("/") + kVolumesMount + "/" + point->name) {
        found = point;
      }
    }
    if (!found) {
      co_return (choosingUser_ || lockedUser_) ? SystemCallError::kNotFound
                                               : SystemCallError::kNotReady;
    }

    // Copied, since a volume arriving meanwhile may move it.
    auto chosen = *found;
    if (chosen.locked) {
      lockedUser_ = LockedUser{chosen.source, chosen.format};
      chosenUser_ = chosen.identifier;
      userChanged();
      co_return SystemCallError::kSuccess;
    }

    if (auto renewed = co_await claimFirstBoot(chosen); !renewed.empty()) {
      volumes_->renamed(chosen.source, renewed);
      chosen.identifier = std::move(renewed);
    }
    if (!co_await moveUser(chosen.source, chosen.format)) {
      co_return SystemCallError::kUnexpected;
    }
    chosenUser_ = chosen.identifier;
    lockedUser_.reset();
    userChanged();
    co_return SystemCallError::kSuccess;
  }

  // Only a caller given vfs:unlock, or for userVolumes the Loader, asks these; see GrantedNamespace
  // and LoaderNamespace.
  base::rpc::Handled userVolumes(UserVolumesContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // Any caller asks this.
  base::rpc::Handled userLabel(UserLabelContext context) override {
    followLabel(std::move(context));
    co_return;
  }
  base::rpc::Handled chooseUser(ChooseUserContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // Vfs.keyArea and setKeyArea: the key area of the volume mounted at `target`.
  base::Async<SystemCallError> keyAreaOf(std::string target, std::vector<uint8_t> &into) {
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      co_return SystemCallError::kNotFound;
    }
    if (!co_await reach(format)) {
      co_return SystemCallError::kUnexpected;
    }
    auto request = formats_[format]->client->keyAreaRequest();
    request.setSource(source.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return answer.status();
    }
    auto area = answer.results().getArea();
    into.assign(area.begin(), area.end());
    co_return SystemCallError::kSuccess;
  }

  base::Async<SystemCallError> setKeyAreaOf(std::string target, std::vector<uint8_t> area) {
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      co_return SystemCallError::kNotFound;
    }
    if (!co_await reach(format)) {
      co_return SystemCallError::kUnexpected;
    }
    auto request = formats_[format]->client->setKeyAreaRequest();
    request.setSource(source.c_str());
    request.setArea(capnp::Data::Reader(area.data(), area.size()));
    auto answer = co_await request.send();
    co_return answer.ok() ? SystemCallError::kSuccess : answer.status();
  }

  // Vfs.convert: starts converting the volume mounted at `target` to another key generation.
  base::Async<SystemCallError> convertVolume(std::string target, uint16_t generation,
                                             std::vector<uint8_t> key) {
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      co_return SystemCallError::kNotFound;
    }
    if (!co_await reach(format)) {
      co_return SystemCallError::kUnexpected;
    }

    auto request = formats_[format]->client->convertRequest();
    request.setSource(source.c_str());
    request.setGeneration(generation);
    request.setKey(capnp::Data::Reader(key.data(), key.size()));
    std::fill(key.begin(), key.end(), 0);
    auto answer = co_await request.send();
    co_return answer.ok() ? SystemCallError::kSuccess : answer.status();
  }

  // Vfs.setUserVolume. Asked here, directly or through a GrantedNamespace, only for a connection
  // whose view is the whole namespace, which view::guarded gives only to one holding vfs:boot, as
  // mounts() takes it to; ViewedNamespace asks the same of the rest. The Loader's connections and
  // attaching ones do not pass it on.
  base::rpc::Handled setUserVolume(SetUserVolumeContext context) override {
    std::string target = context.params().getTarget().cStr();
    auto userVolume = context.params().getUserVolume();
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!co_await reach(format)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    auto request = formats_[format]->client->setUserVolumeRequest();
    request.setSource(source.c_str());
    request.setUserVolume(userVolume);
    auto answer = co_await request.send();
    if (!answer.ok()) {
      // A format without the call answers as it does for a source it does not know.
      auto status = answer.status();
      context.fail((status == SystemCallError::kNotFound) ? SystemCallError::kNoCall : status);
      co_return;
    }

    volumes_->markedUser(source, userVolume);
    root_->markedUser(source, userVolume);
    userChanged();
    desktop::base::logInfo("%s is %s a user volume, from the next boot.", target.c_str(),
                           userVolume ? "now" : "no longer");
    context.reply();
    co_return;
  }

  // Vfs.setLabel, asked here as setUserVolume is.
  base::rpc::Handled setLabel(SetLabelContext context) override {
    std::string target = context.params().getTarget().cStr();
    std::string label = context.params().getLabel().cStr();
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!co_await reach(format)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    auto request = formats_[format]->client->setLabelRequest();
    request.setSource(source.c_str());
    request.setLabel(label.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      // A format without the call answers as it does for a source it does not know.
      auto status = answer.status();
      context.fail((status == SystemCallError::kNotFound) ? SystemCallError::kNoCall : status);
      co_return;
    }

    label = answer.results().getLabel().cStr();
    volumes_->relabeled(source, label);
    root_->relabeled(source, label);
    userChanged();
    if (source == userSource_) {
      userLabeled(label);
    }
    desktop::base::logInfo("%s is now labeled \"%s\".", target.c_str(), label.c_str());
    context.results().setLabel(label.c_str());
    context.reply();
    co_return;
  }

  // Vfs.eject, asked here as setLabel is.
  base::rpc::Handled eject(EjectContext context) override {
    std::vector<std::string> writing;
    auto status = co_await ejectDisk(context.params().getTarget().cStr(),
                                     context.params().getForce(), writing);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    auto listed = context.results().initWriting(static_cast<unsigned>(writing.size()));
    for (unsigned index = 0; index < writing.size(); ++index) {
      listed.set(index, writing[index].c_str());
    }
    context.reply();
    co_return;
  }

  // Vfs.spareSystems and verifySystem, asked here as setLabel is: only for a connection that sees
  // the whole namespace.
  base::rpc::Handled spareSystems(SpareSystemsContext context) override {
    auto systems = context.results().initSystems(static_cast<unsigned>(spares_.size()));
    for (unsigned index = 0; index < spares_.size(); ++index) {
      systems[index].setSource(spares_[index].source.c_str());
      systems[index].setFormat(spares_[index].formatName.c_str());
      systems[index].setLabel(spares_[index].label.c_str());
      systems[index].setIdentifier(spares_[index].identifier.c_str());
      systems[index].setSeal(spares_[index].seal.c_str());
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled verifySystem(VerifySystemContext context) override {
    std::string source = context.params().getSource().cStr();
    auto spare = std::find_if(spares_.begin(), spares_.end(),
                              [&](const auto &point) { return point.source == source; });
    if (spare == spares_.end()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    auto format = spare->format;
    if (!co_await reach(format)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    // A volume's first mount checks its seal, and what the file system keeps of the volume is
    // dropped after, so that the next call reads it again.
    auto request = formats_[format]->client->mountRequest();
    request.setSource(source.c_str());
    request.setReadOnly(true);
    auto mounted = co_await request.send();
    auto status = mounted.ok() ? SystemCallError::kSuccess : mounted.status();
    if (mounted.ok()) {
      base::Channel root = mounted.handles.root.take();
    }
    (void)co_await letGo(source, format);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  // The source and format of the mount whose target this is, found as mounts() builds them. Paths
  // below a mount point are not accepted: the caller has a mount, and choosing the nearest ancestor
  // of an arbitrary path would guess between nested mounts. False if nothing is mounted there.
  bool mountAt(const std::string &wanted, std::string &source, size_t &format) const {
    source.clear();
    format = kNoFormat;
    if (!root_ || !volumes_) {
      return false;
    }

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

    return !source.empty() && (format < formats_.size());
  }

  base::rpc::Handled space(SpaceContext context) override {
    std::string source;
    size_t format = kNoFormat;
    if (!mountAt(context.params().getTarget().cStr(), source, format)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    if (!co_await reach(format)) {
      context.fail(SystemCallError::kUnexpected);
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
    context.results().setDiscardedBlocks(answer.results().getDiscardedBlocks());
    context.reply();
    co_return;
  }

  base::rpc::Handled scrub(ScrubContext context) override {
    std::string source;
    size_t format = kNoFormat;
    if (!mountAt(context.params().getTarget().cStr(), source, format)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!co_await reach(format)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    auto request = formats_[format]->client->scrubRequest();
    request.setSource(source.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    auto results = context.results();
    results.setChecked(answer.results().getChecked());
    results.setRepaired(answer.results().getRepaired());
    results.setDamaged(answer.results().getDamaged());
    results.setSingle(answer.results().getSingle());
    results.setDamage(answer.results().getDamage());
    context.reply();
    co_return;
  }

  base::rpc::Handled encryption(EncryptionContext context) override {
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(context.params().getTarget().cStr(), source, format)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!co_await reach(format)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    auto request = formats_[format]->client->encryptionRequest();
    request.setSource(source.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    auto from = answer.results();
    auto results = context.results();
    results.setKey(from.getKey());
    results.setConverting(from.getConverting());
    results.setFrom(from.getFrom());
    results.setDone(from.getDone());
    results.setTotal(from.getTotal());
    results.setRewritten(from.getRewritten());
    results.setStopped(from.getStopped());
    context.reply();
    co_return;
  }

  base::rpc::Handled root(RootContext context) override {
    if (!root_) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.handles.root =
        base::Channel(serve(*root_, connectionPayer(context.replyTarget().server)));
    context.results().setDevice(kNamespaceDevice);
    context.reply();
    co_return;
  }

  // Of the mounts the caller can see, as space.
  base::rpc::Handled snapshots(SnapshotsContext context) override {
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(context.params().getTarget().cStr(), source, format)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!co_await reach(format)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }

    auto request = formats_[format]->client->snapshotsRequest();
    request.setSource(source.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    auto space = formats_[format]->client->spaceRequest();
    space.setSource(source.c_str());
    auto room = co_await space.send();

    auto kept = answer.results().getSnapshots();
    auto listed = context.results().initSnapshots(kept.size());
    for (unsigned index = 0; index < kept.size(); ++index) {
      listed[index].setName(kept[index].getName());
      listed[index].setTime(kept[index].getTime());
      listed[index].setGeneration(kept[index].getGeneration());
      listed[index].setHeldBlocks(kept[index].getHeldBlocks());
      listed[index].setMounted(kept[index].getMounted());
      listed[index].setReverting(kept[index].getReverting());
      listed[index].setUuid(kept[index].getUuid());
      listed[index].setReceived(kept[index].getReceived());
    }
    context.results().setReplicaOf(answer.results().getReplicaOf());
    context.results().setReceiving(answer.results().getReceiving());
    context.results().setBlockSize(room.ok() ? room.results().getBlockSize() : 0);
    context.reply();
    co_return;
  }

  // Only a caller given vfs:snapshot may change snapshots, on a connection of its own; see
  // GrantedNamespace.
  base::rpc::Handled snapshot(SnapshotContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }
  base::rpc::Handled forget(ForgetContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }
  base::rpc::Handled mountSnapshot(MountSnapshotContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }
  base::rpc::Handled unmountSnapshot(UnmountSnapshotContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }
  base::rpc::Handled revert(RevertContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }
  base::rpc::Handled send(SendContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }
  base::rpc::Handled receive(ReceiveContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // Vfs.snapshot: takes a snapshot of the volume mounted at `target`.
  base::Async<SystemCallError> takeSnapshot(std::string target, std::string name) {
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      co_return SystemCallError::kNotFound;
    }
    if (!co_await reach(format)) {
      co_return SystemCallError::kUnexpected;
    }
    auto request = formats_[format]->client->snapshotRequest();
    request.setSource(source.c_str());
    request.setName(name.c_str());
    auto answer = co_await request.send();
    co_return answer.ok() ? SystemCallError::kSuccess : answer.status();
  }

  // Vfs.forget: forgets a snapshot of the volume mounted at `target`, unmounting it first.
  base::Async<SystemCallError> forgetSnapshot(std::string target, std::string name) {
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      co_return SystemCallError::kNotFound;
    }
    if (!co_await reach(format)) {
      co_return SystemCallError::kUnexpected;
    }
    co_await withdrawSnapshots(source, &name);

    auto request = formats_[format]->client->forgetRequest();
    request.setSource(source.c_str());
    request.setName(name.c_str());
    auto answer = co_await request.send();
    co_return answer.ok() ? SystemCallError::kSuccess : answer.status();
  }

  // Vfs.mountSnapshot: mounts a snapshot of the volume mounted at `target` under /Volumes.
  base::Async<SystemCallError> mountSnapshotOf(std::string target, std::string name,
                                               std::string &mounted) {
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      co_return SystemCallError::kNotFound;
    }
    const auto *point = volumeFrom(source);
    if (!point || !point->snapshot.empty() || point->locked) {
      co_return SystemCallError::kInvalid;
    }
    auto label = point->label;
    auto identifier = point->identifier;
    auto formatName = point->formatName;
    for (const auto &other : volumes_->points()) {
      if (other.active && (other.of == source) && (other.snapshot == name)) {
        co_return SystemCallError::kExists;
      }
    }
    if (!co_await reach(format)) {
      co_return SystemCallError::kUnexpected;
    }

    auto request = formats_[format]->client->openSnapshotRequest();
    request.setSource(source.c_str());
    request.setName(name.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return answer.status();
    }
    std::string opened = answer.results().getSnapshot().cStr();

    auto pointName =
        mountPointName(baseName(label) + " (" + name + ")", "", false, volumes_->usedNames());
    Mounts::Point added{pointName, opened, format, nextDevice_++, true};
    added.inode = nextInode_++;
    added.formatName = formatName;
    added.label = label;
    added.identifier = identifier + "@" + name;
    added.snapshot = name;
    added.of = source;
    volumes_->add(std::move(added));

    // As a boot partition is in addVolume: before anything can reach the key store in it.
    if (source == userSource_) {
      refreshViews();
    }
    desktop::base::logInfo("/%s/%s is the snapshot \"%s\" of %s.", kVolumesMount, pointName.c_str(),
                           name.c_str(), target.c_str());
    mounted = std::string("/") + kVolumesMount + "/" + pointName;
    co_return SystemCallError::kSuccess;
  }

  // Vfs.unmountSnapshot: withdraws a snapshot mountSnapshotOf mounted at `target`.
  base::Async<SystemCallError> unmountSnapshotAt(std::string target) {
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      co_return SystemCallError::kNotFound;
    }
    const auto *point = volumes_->bySource(source);
    if (!point || point->snapshot.empty()) {
      co_return SystemCallError::kNotFound;
    }
    auto of = point->of;
    auto name = point->snapshot;
    co_await withdrawSnapshots(of, &name);
    co_return SystemCallError::kSuccess;
  }

  // Vfs.revert: has the volume mounted at `target` return to a snapshot, and mounts it again at
  // once if nothing that runs depends on it.
  base::Async<SystemCallError> revertVolume(std::string target, std::string name, bool &restart) {
    restart = false;
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      co_return SystemCallError::kNotFound;
    }
    const auto *point = volumeFrom(source);
    if (!point || !point->snapshot.empty()) {
      co_return SystemCallError::kInvalid;
    }
    if (!co_await reach(format)) {
      co_return SystemCallError::kUnexpected;
    }

    auto request = formats_[format]->client->revertRequest();
    request.setSource(source.c_str());
    request.setName(name.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return answer.status();
    }
    if (name.empty()) {
      co_return SystemCallError::kSuccess;
    }

    // The session's files are on the user volume, which waits for the system to start again.
    if ((source == userSource_) || (lockedUser_ && (lockedUser_->source == source))) {
      restart = true;
      co_return SystemCallError::kSuccess;
    }

    // Withdrawn as a removed disk's volume is and found again, which mounts it reverted.
    desktop::base::logInfo("%s is withdrawn and mounted again to return it to \"%s\".",
                           target.c_str(), name.c_str());
    (void)co_await removeVolume(source);
    if (!co_await addVolume(source)) {
      co_return SystemCallError::kUnexpected;
    }
    co_return SystemCallError::kSuccess;
  }

  // Vfs.send: a stream of the snapshot `name` of the volume mounted at `target`, since `from`.
  base::Async<SystemCallError> sendSnapshot(std::string target, std::string name, std::string from,
                                            base::Channel &stream) {
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      co_return SystemCallError::kNotFound;
    }
    const auto *point = volumeFrom(source);
    if (!point || !point->snapshot.empty()) {
      co_return SystemCallError::kInvalid;
    }
    if (!co_await reach(format)) {
      co_return SystemCallError::kUnexpected;
    }

    auto request = formats_[format]->client->sendRequest();
    request.setSource(source.c_str());
    request.setName(name.c_str());
    request.setFrom(from.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return answer.status();
    }
    stream = answer.handles.stream.take();
    co_return SystemCallError::kSuccess;
  }

  // Vfs.receive: receives a stream into the volume mounted at `target`, which is withdrawn and
  // mounted again once it took the stream, as the volume of a removed disk found again is, since
  // nothing served from it before is served any more.
  base::Async<SystemCallError> receiveStream(std::string target, base::Channel stream,
                                             std::string &snapshot) {
    std::string source;
    size_t format = kNoFormat;
    if (!sourceOf(target, source, format)) {
      co_return SystemCallError::kNotFound;
    }
    const auto *point = volumeFrom(source);
    if (!point || !point->snapshot.empty()) {
      co_return SystemCallError::kInvalid;
    }

    // Everything the system and the session run from.
    if ((source == systemSource_) || (source == userSource_) ||
        (lockedUser_ && (lockedUser_->source == source))) {
      co_return SystemCallError::kAccessDenied;
    }
    if (!co_await reach(format)) {
      co_return SystemCallError::kUnexpected;
    }

    auto request = formats_[format]->client->receiveRequest();
    request.setSource(source.c_str());
    request.handles.stream = std::move(stream);
    auto answer = co_await request.send();
    auto status = answer.ok() ? SystemCallError::kSuccess : answer.status();
    if (answer.ok()) {
      snapshot = answer.results().getSnapshot().cStr();
    }

    // Refused before anything changed, it is served as it was.
    switch (status) {
    case SystemCallError::kInvalid:
    case SystemCallError::kExists:
    case SystemCallError::kNotFound:
    case SystemCallError::kBusy:
    case SystemCallError::kAccessDenied:
    case SystemCallError::kNoCall:
      co_return status;
    default:
      break;
    }

    const auto *received = volumes_->bySource(source);
    if (received) {
      auto pointName = received->name;
      volumes_->withdraw(source);
      desktop::base::logInfo("/%s/%s is withdrawn and mounted again, having received a stream.",
                             kVolumesMount, pointName.c_str());
    }
    if (!co_await addVolume(source) && (status == SystemCallError::kSuccess)) {
      status = SystemCallError::kUnexpected;
    }
    co_return status;
  }

  // Whether the running system or the user volume is on the disk `point` is, or is the volume
  // itself.
  bool keepsRunning(const Mounts::Point &point) const {
    auto shares = [&](const Mounts::Point *kept) {
      return kept && ((kept->source == point.source) ||
                      (!point.disk.empty() && (kept->disk == point.disk)));
    };
    return shares(root_->bySource(systemSource_)) || shares(userPoint()) ||
           (lockedUser_ && shares(volumes_->bySource(lockedUser_->source)));
  }

  // Everything is written back first, with every volume still mounted, so that one that cannot be
  // leaves the disk as it was; what is written while that goes on, FileSystem.eject writes as each
  // volume goes.
  base::Async<SystemCallError> ejectDisk(std::string target, bool force,
                                         std::vector<std::string> &writing) {
    auto held = co_await ejecting_.lock();
    std::string source;
    size_t format = kNoFormat;
    if (!mountAt(target, source, format)) {
      co_return SystemCallError::kNotFound;
    }
    const auto *wanted = volumes_->bySource(source);
    if (!wanted) {
      auto disk = (source == systemSource_) || (source == userSource_);
      co_return disk ? SystemCallError::kBusy : SystemCallError::kNotFound;
    }
    if (!wanted->snapshot.empty() || !formats_[format]->probes) {
      co_return SystemCallError::kNotFound;
    }
    if (keepsRunning(*wanted)) {
      co_return SystemCallError::kBusy;
    }

    // Copied, since a disk can be pulled while this waits.
    auto disk = wanted->disk;
    std::vector<Mounts::Point> leaving;
    for (const auto &point : volumes_->points()) {
      if (point.active && point.snapshot.empty() &&
          ((point.source == source) || (!disk.empty() && (point.disk == disk)))) {
        leaving.push_back(point);
      }
    }

    if (!force) {
      for (const auto &point : leaving) {
        auto request = formats_[point.format]->client->writingRequest();
        request.setSource(point.source.c_str());
        auto answer = co_await request.send();
        if (answer.ok()) {
          for (auto path : answer.results().getPaths()) {
            writing.push_back(path.size() ? std::string("/") + kVolumesMount + "/" + point.name +
                                                "/" + path.cStr()
                                          : std::string());
          }
        }
      }
      if (!writing.empty()) {
        co_return SystemCallError::kSuccess;
      }
    }

    for (const auto &point : leaving) {
      auto request = formats_[point.format]->client->flushRequest();
      request.setSource(point.source.c_str());
      auto answer = co_await request.send();
      if (!answer.ok()) {
        desktop::base::logError("/%s/%s could not be written back to be ejected: %ld.",
                                kVolumesMount, point.name.c_str(),
                                static_cast<long>(answer.status()));
        co_return SystemCallError::kUnexpected;
      }
    }

    // Each is withdrawn before its file system lets go of it, since opening its mount point after
    // that would have it mounted again.
    auto status = SystemCallError::kSuccess;
    for (const auto &point : leaving) {
      co_await withdrawSnapshots(point.source, nullptr);
      auto taken = volumes_->take(point.source);
      if (!taken) {
        continue;
      }
      if (taken->boot) {
        refreshViews();
      }
      auto request = formats_[point.format]->client->ejectRequest();
      request.setSource(point.source.c_str());
      auto answer = co_await request.send();
      if (answer.ok()) {
        desktop::base::logInfo("/%s/%s was ejected.", kVolumesMount, point.name.c_str());
        continue;
      }

      // Mounted still, unless its disk went meanwhile.
      desktop::base::logError("/%s/%s could not be ejected: %ld.", kVolumesMount,
                              point.name.c_str(), static_cast<long>(answer.status()));
      status = SystemCallError::kUnexpected;
      Recognised there;
      if (co_await describe(point.source, there)) {
        auto boot = taken->boot;
        taken->name = nameVolume(taken->label, mediumName(taken->medium));
        volumes_->add(std::move(*taken));
        if (boot) {
          refreshViews();
        }
      }
    }

    // A system volume on the disk is mounted nowhere, but its file system still reads it.
    for (;;) {
      auto spare = std::find_if(spares_.begin(), spares_.end(), [&](const auto &point) {
        return !disk.empty() && (point.disk == disk);
      });
      if (spare == spares_.end()) {
        break;
      }
      auto gone = *spare;
      spares_.erase(spare);
      (void)co_await letGo(gone.source, gone.format);
    }

    if (choosingUser_) {
      userChanged();
    }
    co_return status;
  }

private:
  // Withdraws the snapshots of `source` mounted as volumes, or only the one called `name`, as a
  // removed volume's mount is withdrawn, and has their service let go of each. All are withdrawn
  // before this first waits, since the views stop guarding the user volume's once it has gone.
  base::Async<bool> withdrawSnapshots(const std::string &source, const std::string *name) {
    std::vector<Mounts::Point> mounted;
    for (const auto &point : volumes_->points()) {
      if (point.active && (point.of == source) && (!name || (point.snapshot == *name))) {
        mounted.push_back(point);
      }
    }
    if (mounted.empty()) {
      co_return true;
    }
    for (const auto &point : mounted) {
      volumes_->withdraw(point.source);
    }
    refreshViews();
    for (const auto &point : mounted) {
      if (formats_[point.format]->client) {
        auto request = formats_[point.format]->client->unmountRequest();
        request.setSource(point.source.c_str());
        (void)co_await request.send();
      }
      desktop::base::logInfo("/%s/%s was withdrawn.", kVolumesMount, point.name.c_str());
    }
    co_return true;
  }

  // A mount with no volume behind it, such as /tmp: published now and its service reached on first
  // use; see kTemporaryMount. A namespace whose service cannot be started still has the mount
  // point, and opening it fails, as a mount point on a failing volume does. Mounts of one service's
  // sources share its connection. The format's name is given rather than asked for, since the mount
  // table lists it before the service has been reached.
  Mounts::Point deviceless(const char *mount, const char *service, const char *source,
                           const char *formatName, bool readOnly) {
    auto shared = std::find_if(formats_.begin(), formats_.end(), [service](const auto &format) {
      return !format->probes && (format->service == service);
    });
    if (shared == formats_.end()) {
      auto format = std::make_unique<Format>();
      format->service = service;
      format->probes = false;
      formats_.push_back(std::move(format));
      shared = formats_.end() - 1;
    }

    auto index = static_cast<size_t>(shared - formats_.begin());
    Mounts::Point point{mount, source, index, nextDevice_++, readOnly};
    point.formatName = formatName;
    point.label = mount;
    point.identifier = source;
    return point;
  }

  void assignInodes(std::vector<Mounts::Point> &points) {
    for (auto &point : points) {
      point.inode = nextInode_++;
    }
  }

  base::Async<bool> addVolume(const std::string &source) {
    auto found = co_await recognise(source);
    if (found.format == kNoFormat) {
      desktop::base::logInfo("%s holds no recognized file system.", source.c_str());
      co_return false;
    }

    if (!found.seal.empty()) {
      keepSpare(source, found);
      co_return true;
    }

    Mounts::Point point{std::string(), source, found.format, nextDevice_++, false};
    fill(point, found);

    // The user volume that was removed and is back, or the one user= names, goes to /User at once,
    // so nothing opens it under /Volumes first, where what is guarded below /User would not be.
    auto isUser = becomesUserVolume(namedUser_, chosenUser_, found.identifier);
    auto absent = !choosingUser_ && userSource_.empty() && !lockedUser_;
    if (isUser && absent && !found.locked) {
      if (co_await ensureDirectories(source, found.format) && userSource_.empty()) {
        publishUser(std::move(point));
        co_return true;
      }
      desktop::base::logError("%s could not be established from %s.", kUserPath, source.c_str());
    }

    auto pointName = nameVolume(found.label, mediumName(found.medium));
    point.name = pointName;
    point.inode = nextInode_++;
    volumes_->add(std::move(point));

    // Guarded before anything can reach it, since nothing else runs until this waits.
    if (found.boot) {
      refreshViews();
    }

    desktop::base::logInfo("/%s/%s is %s, read by %s.", kVolumesMount, pointName.c_str(),
                           source.c_str(), formats_[found.format]->service.c_str());

    // While the person chooses, a newcomer is one more to choose from. A second volume with the
    // user identity arriving while the first is in use is left under /Volumes: withdrawing /User
    // from under the running session would be worse than ignoring the newcomer.
    if (choosingUser_) {
      userChanged();
    } else if (isUser && (!userSource_.empty() || lockedUser_)) {
      desktop::base::logWarning("%s also claims the user volume %s; /%s stays on %s.",
                                source.c_str(), found.identifier.c_str(), kUserMount,
                                lockedUser_ ? lockedUser_->source.c_str() : userSource_.c_str());
    } else if (isUser && found.locked) {
      lockedUser_ = LockedUser{source, found.format};
      userChanged();
      desktop::base::logInfo("/%s waits for newly attached %s to be unlocked.", kUserMount,
                             source.c_str());
    }

    co_return true;
  }

  // Withdraws what a service attached once its connection closes, as when it ends, since its
  // sources ended with it. The service is opened afresh the next time something reaches it.
  base::Task watchAttaching(size_t index) {
    auto channel = formats_[index]->transport->channel();
    (void)co_await base::Awaitable(executor_, channel, kSignalPeerClosed);
    std::vector<std::string> attached;
    for (const auto &point : volumes_->points()) {
      if (point.active && (point.format == index) && !point.source.empty()) {
        attached.push_back(point.source);
      }
    }
    for (const auto &source : attached) {
      const auto *point = volumes_->bySource(source);
      if (point) {
        auto name = point->name;
        volumes_->withdraw(source);
        desktop::base::logWarning("/%s/%s was withdrawn: %s ended.", kVolumesMount, name.c_str(),
                                  formats_[index]->service.c_str());
      }
    }
    formats_[index]->client.reset();
    formats_[index]->transport.reset();
    formats_[index]->watched = false;
  }

  base::Async<bool> removeVolume(const std::string &source) {
    if (source == systemSource_) {
      desktop::base::logError("The system volume %s disappeared; terminating the namespace.",
                              source.c_str());
      executor_.stop();
      co_return false;
    }

    auto spare = std::find_if(spares_.begin(), spares_.end(),
                              [&](const auto &point) { return point.source == source; });
    if (spare != spares_.end()) {
      auto format = spare->format;
      spares_.erase(spare);
      (void)co_await letGo(source, format);
      co_return true;
    }

    if (lockedUser_ && (lockedUser_->source == source)) {
      lockedUser_.reset();
      userChanged();
    }

    // /Home goes with /User, and before it, so nothing walks one into the other as it goes. Open
    // files on the volume fail with kCanceled as on any removed volume, and watchers of paths under
    // either see the name go and wait for it to return, which addVolume has it do when a volume
    // with the user identity next appears.
    if (!userSource_.empty() && (source == userSource_)) {
      root_->withdrawName(kHomeMount);
      auto user = root_->take(source);
      userSource_.clear();
      desktop::base::logWarning("The user volume %s was removed; /%s is unavailable until it "
                                "returns.",
                                source.c_str(), kUserMount);
      co_await withdrawSnapshots(source, nullptr);
      if (user) {
        if (user->boot) {
          refreshViews();
        }
        (void)co_await letGo(source, user->format);
      }
      co_return true;
    }

    // Its snapshots mounted as volumes go with it, reading as they do from its device.
    co_await withdrawSnapshots(source, nullptr);

    const auto *point = volumes_->bySource(source);
    if (!point) {
      co_return true;
    }

    auto format = point->format;
    auto name = point->name;
    auto boot = point->boot;
    volumes_->withdraw(source);
    if (boot) {
      refreshViews();
    }
    if (choosingUser_) {
      userChanged();
    }

    (void)co_await letGo(source, format);
    desktop::base::logInfo("/%s/%s was withdrawn.", kVolumesMount, name.c_str());
    co_return true;
  }

  // Has a volume's file system let go of it, which answers kNotFound for one it no longer holds.
  base::Async<bool> letGo(std::string source, size_t format) {
    auto request = formats_[format]->client->unmountRequest();
    request.setSource(source.c_str());
    auto answer = co_await request.send();
    if (!answer.ok() && (answer.status() != SystemCallError::kNotFound)) {
      desktop::base::logError("Unmounting %s failed with %ld.", source.c_str(),
                              static_cast<long>(answer.status()));
      co_return false;
    }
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

  // The /Home link to the Home directory on the user volume.
  static Mounts::Point homeLink() {
    return {kHomeMount, std::string(), 0, 0, false, std::string(kUserPath) + "/" + kHomeDirectory};
  }

  // A new identity for a volume, from its format, or empty if it would not give it one.
  base::Async<std::string> renewIdentity(const std::string &source, size_t format) {
    auto request = formats_[format]->client->renewIdentityRequest();
    request.setSource(source.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      desktop::base::logError("Giving %s an identity of its own failed with %ld.", source.c_str(),
                              static_cast<long>(answer.status()));
      co_return std::string();
    }
    co_return std::string(answer.results().getIdentifier().cStr());
  }

  // Ensures a volume about to be the user volume has the directory /Home names and the one bundles
  // are installed in, so that unpacking one there needs nothing made first, and returns whether it
  // has the first. Without the second it is a user volume all the same, as one that is full is.
  //
  // Mounted writable, which fixes the volume's mode for everything after it, since
  // Mounter::restrict only narrows: the first mount decides. A user volume must be writable anyway.
  base::Async<bool> ensureDirectories(std::string source, size_t format) {
    auto root = co_await remount(source, format, false);
    if (!root.valid()) {
      co_return false;
    }

    base::rpc::Client transport(executor_, std::move(root), rpc::Directory::kInterfaceId);
    rpc::Directory::Client directory(transport);
    transport.start();

    auto home = false;
    for (const auto *name : {kHomeDirectory, kBundleDirectory}) {
      auto request = directory.createRequest();
      request.setName(name);
      request.setDirectory(true);
      request.setMode(filesystem::kDirectoryMode);

      // One that is there already is the normal case.
      auto made = co_await request.send();
      auto has = made.ok() || (made.status() == SystemCallError::kExists);
      if (!has) {
        desktop::base::logError("Making %s on %s failed with %ld.", name, source.c_str(),
                                static_cast<long>(made.status()));
      }
      if (name == kHomeDirectory) {
        home = has;
      }
    }
    transport.close();
    co_return home;
  }

  // A ServiceRegistry open, awaited.
  base::Async<base::Channel> open(const char *name) {
    auto request = registry_.openRequest();
    request.setName(name);

    auto opened = co_await request.send();
    if (!opened.ok()) {
      desktop::base::logError("The namespace could not reach \"%s\": %ld.", name,
                              static_cast<long>(opened.status()));
      co_return base::Channel();
    }

    co_return opened.handles.service.take();
  }

  // Every volume the partition layer found. An empty list cannot contain the configured system
  // root, and assemble() reports that as a missing match.
  base::Async<std::vector<std::string>> volumeNames() {
    std::vector<std::string> names;

    auto reached = co_await open("volumes");
    if (!reached.valid()) {
      co_return names;
    }

    volumesTransport_ = std::make_unique<base::rpc::Client>(executor_, std::move(reached),
                                                            rpc::VolumeRegistry::kInterfaceId);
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

  // One file system service, opened when assembly starts or, for one that is not asked to recognize
  // volumes, the first time one of its mounts is reached.
  struct Format {
    std::string service;
    std::unique_ptr<base::rpc::Client> transport;
    std::unique_ptr<rpc::FileSystem::Client> client;

    // Whether volumes are offered to it. False for the services of /tmp, /dev and /etc, which have
    // no volumes, only themselves, and for those that attach sources of their own.
    bool probes = true;

    // Whether watchAttaching watches its connection, as for a service that attached a source.
    bool watched = false;
  };

  // Opens a format's service if it has not been. False if it could not be, which the next caller
  // tries again.
  //
  // Serialized, so two callers reaching /tmp at once start one service between them rather than
  // each asking the Loader.
  base::Async<bool> reach(size_t format) {
    if (formats_[format]->client) {
      co_return true;
    }

    auto held = co_await connecting_.lock();
    if (formats_[format]->client) {
      co_return true;
    }

    auto reached = co_await open(formats_[format]->service.c_str());
    if (!reached.valid()) {
      co_return false;
    }

    auto &opened = *formats_[format];
    opened.transport = std::make_unique<base::rpc::Client>(executor_, std::move(reached),
                                                           rpc::FileSystem::kInterfaceId);
    opened.client = std::make_unique<rpc::FileSystem::Client>(*opened.transport);
    opened.transport->start();
    co_return true;
  }

  static constexpr size_t kNoFormat = ~size_t{0};

  struct Recognised {
    size_t format = kNoFormat;
    std::string label;
    std::string identifier;

    // The digest a sealed volume claims, in hexadecimal; empty if it is not sealed.
    std::string seal;

    // The format's name, which `mount` prints. Stored beside the formats_ index rather than derived
    // from it, since the index identifies the answering service, whose name is not what should be
    // shown.
    std::string formatName;

    // Whether it is encrypted and waits for its key.
    bool locked = false;

    // Whether its partition is an EFI system partition.
    bool boot = false;

    // Whether its partition is one a GUID partition table lists, as a disk image's is.
    bool gpt = false;

    // Whether its format says it was made to hold a person's files; see Format::userVolume.
    bool marked = false;

    // The disk it is on, by its name in the Device Manager's block class, and what kind of device
    // that is. Empty and unknown if the partition layer could not say.
    std::string disk;
    ::Medium medium = ::Medium::UNKNOWN;

    // What that device calls itself, and the partition's size in bytes.
    std::string model;
    uint64_t size = 0;
  };

  // What a mount point keeps of what was recognized.
  static void fill(Mounts::Point &point, const Recognised &found) {
    point.formatName = found.formatName;
    point.label = found.label;
    point.identifier = found.identifier;
    point.seal = found.seal;
    point.locked = found.locked;
    point.boot = found.boot;
    point.userVolume = found.marked;
    point.disk = found.disk;
    point.medium = found.medium;
    point.model = found.model;
    point.size = found.size;
    point.gpt = found.gpt;
  }

  // Every program whose manifest declares a file system, opened by its first service name.
  //
  // Read from the boot archive rather than requested from the Loader, as the Device Manager reads
  // the same manifests to match drivers: permissions are declared in one file, and each reader
  // takes the keys it needs.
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

      BootArchive::File seal;
      if (!archive.find(kSystemSeal, seal) || !seal.size) {
        desktop::base::logError("The boot archive has no %.*s.",
                                static_cast<int>(kSystemSeal.size()), kSystemSeal.data());
        co_return false;
      }

      systemSeal_.assign(static_cast<const char *>(seal.data), seal.size);
      while (!systemSeal_.empty() && isspace(static_cast<unsigned char>(systemSeal_.back()))) {
        systemSeal_.pop_back();
      }

      // Which volume holds the person's files is theirs to say, so the boot command line can name
      // one: user=<identity>, or user=none for no /User. Otherwise it is chosen from the volumes
      // made to be one. See library/commandline.md and uservolume.h.
      if (auto named = base::commandLineOption("user")) {
        namedUser_ = (*named == "none") ? std::string() : std::string(*named);
        desktop::base::logInfo("The command line names the user volume: %s.",
                               namedUser_->empty() ? "none" : namedUser_->c_str());
      }

      // The identity the build gives its disk images' data volume, which every copy of an image
      // shares until its first boot gives it one of its own. See services/storage.md#a-first-boot.
      if (const auto *found = settings.if_contains("firstBootVolume");
          found && found->is_string()) {
        firstBootVolume_ = std::string(found->as_string());
      }

      for (const auto &payload : archive.filesIn(kManifestDirectory)) {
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
      desktop::base::logError("Reading the manifests failed: %s.", thrown.what());
      co_return false;
    }

    for (const auto &name : names_) {
      auto format = std::make_unique<Format>();
      format->service = name;
      formats_.push_back(std::move(format));

      if (!co_await reach(formats_.size() - 1)) {
        formats_.pop_back();
      }
    }

    co_return true;
  }

  // The file system that reads `source`, and its name.
  //
  // Each is asked in manifest order, and the first to accept is used. There is no volume-to-format
  // table: a volume identifies itself in its first block, and asking reads it.
  base::Async<Recognised> recognise(const std::string &source) {
    Recognised found;

    for (size_t index = 0; index < formats_.size(); ++index) {
      if (!formats_[index]->probes) {
        continue;
      }

      auto request = formats_[index]->client->probeRequest();
      request.setSource(source.c_str());

      auto probed = co_await request.send();
      if (!probed.ok() || !probed.results().getRecognised()) {
        continue;
      }

      found.format = index;
      found.label = probed.results().getLabel().cStr();
      found.identifier = probed.results().getIdentifier().cStr();
      found.seal = probed.results().getSeal().cStr();
      found.formatName = probed.results().getFormat().cStr();
      found.locked = probed.results().getLocked();
      found.marked = probed.results().getUserVolume();
      break;
    }

    if (found.format != kNoFormat) {
      (void)co_await describe(source, found);
    }
    co_return found;
  }

  // Where a partition is, as its disk's partition table records it: the disk and its medium, and
  // whether it is an EFI system partition, by its type: what UEFI firmware boots from, and so what
  // holds the loader, the kernel, the boot archive and the command line. A partition that cannot be
  // described is on no disk and is not one, and this returns false.
  base::Async<bool> describe(const std::string &name, Recognised &into) {
    static constexpr uint8_t kEspMbrType = 0xef;
    auto request = volumeRegistry_->describeRequest();
    request.setName(name.c_str());
    auto described = co_await request.send();
    if (!described.ok()) {
      co_return false;
    }
    auto description = described.results().getDescription();
    into.disk = description.getDisk().cStr();
    into.medium = description.getMedium();
    into.model = description.getModel().cStr();
    into.size = description.getBlockCount() * description.getBlockSize();
    into.gpt = (description.getScheme() == ::Scheme::GPT);
    into.boot = into.gpt ? (std::string_view(description.getTypeGuid().cStr()) == kEfiPartitionType)
                         : (description.getMbrType() == kEspMbrType);
    co_return true;
  }

  // Whether a volume is this build's system volume: whether it claims the seal the build recorded
  // in the boot archive. The seal is a digest of the whole volume as built, so it identifies the
  // volume by itself; another build's system volume has another seal.
  bool isSystem(const Recognised &found) const { return found.seal == systemSeal_; }

  // Keeps a system volume that is not the running one, for spareSystems. Only a system volume is
  // sealed.
  void keepSpare(const std::string &source, const Recognised &found) {
    Mounts::Point point{std::string(), source, found.format, 0, true};
    fill(point, found);
    spares_.push_back(std::move(point));
    desktop::base::logInfo("%s is %s, sealed as %s, which is not mounted.", source.c_str(),
                           isSystem(found) ? "another copy of the system volume"
                                           : "another build's system volume",
                           found.seal.c_str());
  }

  // Which of several identical copies of the system volume to use, as an index into `recognised`.
  // Their contents are the same, so this decides only where the system is read from: a RAM disk the
  // boot loader supplied first, since it costs nothing to read and cannot be unplugged, then the
  // first found.
  base::Async<size_t>
  chooseSystem(const std::vector<std::pair<std::string, Recognised>> &recognised,
               const std::vector<size_t> &systems) {
    if (systems.size() > 1) {
      for (auto index : systems) {
        if (recognised[index].second.medium == ::Medium::MEMORY) {
          desktop::base::logInfo("%llu copies of the system volume; using %s, a RAM disk.",
                                 static_cast<unsigned long long>(systems.size()),
                                 recognised[index].first.c_str());
          co_return index;
        }
      }

      desktop::base::logInfo("%llu copies of the system volume; using %s, the first found.",
                             static_cast<unsigned long long>(systems.size()),
                             recognised[systems.front()].first.c_str());
    }

    co_return systems.front();
  }

  // What a mount point name says a volume is on, when volumes share a label. An NVMe device is
  // solid state by definition; a SATA one may not be, so it is named for its bus. Empty for a kind
  // of device the name cannot say, which falls back to numbers.
  static const char *mediumName(::Medium medium) {
    switch (medium) {
    case ::Medium::MEMORY:
      return "RAM disk";
    case ::Medium::VIRTIO:
      return "Virtual";
    case ::Medium::ATA:
      return "SATA";
    case ::Medium::USB:
      return "USB";
    case ::Medium::NVME:
      return "SSD";
    default:
      return "";
    }
  }

  base::Executor &executor_;
  base::rpc::Client registryTransport_;
  rpc::ServiceRegistry::Client registry_;
  std::vector<std::string> names_;

  // The seal of the system volume this build made, which the boot archive carries.
  std::string systemSeal_;

  // What user= says the user volume is: absent with no user=, empty for user=none, else an
  // identity. See uservolume.h.
  std::optional<std::string> namedUser_;

  // The identity of the build's disk images' data volume, from system.boot. See
  // services/storage.md#a-first-boot.
  std::string firstBootVolume_;

  // The identity of the volume chosen as the user volume at boot, by the rule or by the person,
  // which becomes the user volume again if it is removed and comes back.
  std::string chosenUser_;
  std::vector<std::unique_ptr<Format>> formats_;

  // Held while a format's service is being opened; see reach().
  base::AsyncMutex connecting_;

  // Held while a disk is ejected, so that a second call finds what the first left.
  base::AsyncMutex ejecting_;
  std::unique_ptr<base::rpc::Client> volumesTransport_;
  std::unique_ptr<rpc::VolumeRegistry::Client> volumeRegistry_;
  std::unique_ptr<Mounts> root_;
  std::unique_ptr<Mounts> volumes_;

  // The system volumes that are not the running one, which have no name, device or inode; see
  // keepSpare.
  std::vector<Mounts::Point> spares_;

  // The connections served a view; see enroll.
  std::vector<ViewedNamespace *> viewed_;

  struct Caller {
    Namespace *owner = nullptr;
    Mounts *directory = nullptr;
    Payer payer;
    std::unique_ptr<rpc::Directory::Server> server;
  };

  // Destroys the servers whose callers have gone and whose calls are all answered, which closes
  // their channels. Queued rather than run from Server::onEnded, which runs inside the server's own
  // loop. A server still answering when this runs goes with a later one.
  void scheduleReap() {
    if (!reaping_) {
      reaping_ = true;
      executor_.spawn(reap());
    }
  }

  base::Task reap() {
    reaping_ = false;
    std::erase_if(servers_, [](const std::unique_ptr<Caller> &caller) {
      return caller->server->finished() && caller->server->idle();
    });
    co_return;
  }

  std::vector<std::unique_ptr<Caller>> servers_;
  bool reaping_ = false;

  // The payer of each Vfs connection with one, by its server, for root; see payFor.
  std::vector<std::pair<const void *, Payer>> payers_;
  filesystem::ServedChannels<ViewDirectory, rpc::Directory::Server> views_{executor_};
  std::vector<std::string> currentVolumes_;
  std::string systemSource_;
  std::string userSource_;

  // The user volume while it is locked under /Volumes, which goes to /User once Vfs.unlock opens
  // it.
  struct LockedUser {
    std::string source;
    size_t format = 0;
  };
  std::optional<LockedUser> lockedUser_;

  // While the person chooses or unlocks the user volume at boot, which the Loader holds the initial
  // program for, so a volume that comes or goes changes only what there is to choose from; and the
  // source the lock screen starts at when the rule chose none. Never set again once /User is there
  // or the boot went on without it.
  bool choosingUser_ = false;
  std::string suggestedUser_;

  // Vfs.userVolumes: how many times its answer has changed, counted from 1, and the calls waiting
  // for it to change again.
  struct UserWait {
    UserVolumesContext context;
    uint32_t seen = 0;
  };
  uint32_t userGeneration_ = 1;
  std::vector<UserWait> userWaits_;

  // Vfs.userLabel: the label of the volume this boot chose as the user volume, kept when it is
  // removed, how many times it has changed, counted from 1, and the calls waiting for it to change
  // again.
  struct LabelWait {
    UserLabelContext context;
    uint32_t seen = 0;
  };
  std::optional<std::string> userLabel_;
  uint32_t labelGeneration_ = 1;
  std::vector<LabelWait> labelWaits_;

  // Held while chooseUser, or unlocking the one chosen, moves a volume to /User.
  base::AsyncMutex linkingUser_;
  uint64_t volumeGeneration_ = 0;
  uint64_t nextDevice_ = kNamespaceDevice + 1;
  uint64_t nextInode_ = kNamespaceInode + 2;
  bool ready_ = false;
};

// A directory of a file view that the view does not hold whole: the root and /Volumes, which hold
// mount points, or a directory on a volume that leads to a grant below it or has one of other
// rights below it. It lists only the names the view sees, opens nothing else, and changes nothing,
// so the names leading to a grant cannot be moved or replaced. Where the view holds a directory
// whole, opening it returns the file system's own channel, restricted if the view gives it only to
// read, and nothing passes through here. See services/files.md#file-views.
class ViewDirectory : public rpc::Directory::Service {
public:
  enum class Place { kRoot, kVolumes, kInside };

  ViewDirectory(Namespace &owner, std::shared_ptr<const filesystem::FileView> view, Payer payer,
                std::string path, Place place, base::Channel real = base::Channel(),
                uint64_t device = 0)
      : owner_(owner), view_(std::move(view)), payer_(std::move(payer)), path_(std::move(path)),
        place_(place), device_(device) {
    if (real.valid()) {
      realTransport_ = std::make_unique<base::rpc::Client>(owner_.executor(), std::move(real),
                                                           rpc::Directory::kInterfaceId);
      real_ = std::make_unique<rpc::Directory::Client>(*realTransport_);
      realTransport_->start();
    }
  }

  base::rpc::Handled open(OpenContext context) override {
    std::string name = context.params().getName().cStr();
    auto child = childPath(name);
    if (place_ != Place::kInside) {
      const auto *point = pointNamed(name);
      context.fail((point && seen(*point, child)) ? SystemCallError::kInvalid
                                                  : SystemCallError::kNotFound);
      co_return;
    }

    if (!filesystem::view::visible(*view_, child)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    // A name on the way to a grant is a directory.
    if (!filesystem::view::covered(*view_, child)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    auto *through = co_await reader(filesystem::view::writable(*view_, child));
    if (!through) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    auto request = through->openRequest();
    request.setName(name.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    if (answer.handles.file.valid()) {
      context.handles.file = answer.handles.file.take();
    }
    context.results().setDevice(answer.results().getDevice());
    context.results().setStream(answer.results().getStream());
    context.results().setModified(answer.results().getModified());
    context.results().setInode(answer.results().getInode());
    context.results().setSocket(answer.results().getSocket());
    context.results().setMode(answer.results().getMode());
    context.reply();
    co_return;
  }

  base::rpc::Handled openDirectory(OpenDirectoryContext context) override;
  base::rpc::Handled walk(WalkContext context) override;

  base::rpc::Handled readLink(ReadLinkContext context) override {
    std::string name = context.params().getName().cStr();
    auto child = childPath(name);
    if (place_ != Place::kInside) {
      const auto *point = pointNamed(name);
      if (!point || !seen(*point, child)) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      if (point->target.empty()) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
      context.results().setTarget(point->target.c_str());
      context.results().setReadOnly(true);
      context.results().setInode(point->inode);
      context.reply();
      co_return;
    }

    if (!filesystem::view::visible(*view_, child)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!filesystem::view::covered(*view_, child)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    auto request = real_->readLinkRequest();
    request.setName(name.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    context.results().setTarget(answer.results().getTarget());
    context.results().setModified(answer.results().getModified());
    context.results().setReadOnly(answer.results().getReadOnly() ||
                                  !filesystem::view::writable(*view_, child));
    context.results().setInode(answer.results().getInode());
    context.reply();
    co_return;
  }

  base::rpc::Handled list(ListContext context) override {
    if (place_ != Place::kInside) {
      listPoints(context);
      co_return;
    }

    auto request = real_->listRequest();
    request.setCursor(context.params().getCursor());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }

    std::vector<uint32_t> kept;
    auto entries = answer.results().getEntries();
    for (uint32_t index = 0; index < entries.size(); ++index) {
      if (filesystem::view::visible(*view_, childPath(entries[index].getName().cStr()))) {
        kept.push_back(index);
      }
    }

    auto listed = context.results().initEntries(static_cast<unsigned>(kept.size()));
    for (uint32_t index = 0; index < kept.size(); ++index) {
      auto from = entries[kept[index]];
      auto child = childPath(from.getName().cStr());
      listed[index].setName(from.getName());
      listed[index].setSize(from.getSize());
      listed[index].setKind(from.getKind());
      listed[index].setMode(from.getMode());
      listed[index].setModified(from.getModified());
      listed[index].setReadOnly(from.getReadOnly() || !filesystem::view::writable(*view_, child) ||
                                !filesystem::view::covered(*view_, child));
      listed[index].setInode(from.getInode());
      listed[index].setAllocated(from.getAllocated());
    }
    context.results().setNext(answer.results().getNext());
    context.results().setMore(answer.results().getMore());
    context.reply();
    co_return;
  }

  // With the count of changes of the directory it shows part of, so a caller can list this and
  // watch from there without a gap, as with any directory.
  base::rpc::Handled info(InfoContext context) override {
    auto *through = underlying();
    if (!through) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    auto answer = co_await through->infoRequest().send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    if (place_ != Place::kInside) {
      context.results().setInode((place_ == Place::kRoot) ? kNamespaceInode : kNamespaceInode + 1);
      context.results().setMode(kNamespaceMode);
    } else {
      context.results().setModified(answer.results().getModified());
      context.results().setInode(answer.results().getInode());
      context.results().setMode(answer.results().getMode());
    }
    // As the file system reports it and the view lets it be written; the namespace's own
    // directories are read only.
    context.results().setReadOnly((place_ != Place::kInside) || answer.results().getReadOnly() ||
                                  !filesystem::view::writable(*view_, path_));
    context.results().setChanges(answer.results().getChanges());
    context.reply();
    co_return;
  }

  // A socket is reached as a file is read: where the view holds it.
  base::rpc::Handled connect(ConnectContext context) override {
    std::string name = context.params().getName().cStr();
    auto child = childPath(name);
    if ((place_ != Place::kInside) || !filesystem::view::covered(*view_, child)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto request = real_->connectRequest();
    request.setName(name.c_str());
    request.setType(context.params().getType());
    request.handles.connection = context.paramHandles.connection.take();
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    context.results().setService(answer.results().getService());
    context.results().setFacet(answer.results().getFacet());
    context.reply();
    co_return;
  }

  // A name the view holds whole and lets be written may be made or removed, as a file chosen to be
  // saved is made; nothing else here changes. See the class comment.
  base::rpc::Handled create(CreateContext context) override {
    std::string name = context.params().getName().cStr();
    // A directory on the way to grants, as /User/State is to the guarded paths below it, may be
    // made where the view lets it be written, since making it moves or replaces nothing.
    auto child = childPath(name);
    auto paving = context.params().getDirectory() && (place_ == Place::kInside) &&
                  filesystem::view::covered(*view_, child) &&
                  filesystem::view::writable(*view_, child);
    if (!changeable(name) && !paving) {
      // A name it shows that is there already is answered as the file system would answer it, so
      // making a directory that may exist, as `mkdir -p` does, works on the way to a grant.
      auto exists = false;
      if ((place_ == Place::kInside) && filesystem::view::visible(*view_, childPath(name))) {
        // readLink tells a name that is absent from one that is there, of any kind.
        auto request = real_->readLinkRequest();
        request.setName(name.c_str());
        exists = (co_await request.send()).status() != SystemCallError::kNotFound;
      }
      context.fail(exists ? SystemCallError::kExists : SystemCallError::kAccessDenied);
      co_return;
    }
    auto request = real_->createRequest();
    request.setName(name.c_str());
    request.setDirectory(context.params().getDirectory());
    request.setMode(context.params().getMode());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    if (answer.handles.file.valid()) {
      context.handles.file = answer.handles.file.take();
    }
    context.reply();
    co_return;
  }
  base::rpc::Handled remove(RemoveContext context) override {
    std::string name = context.params().getName().cStr();
    if (!changeable(name)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto request = real_->removeRequest();
    request.setName(name.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    context.reply();
    co_return;
  }
  // A link, a name's time and its mode change under the same rule as making and removing it.
  base::rpc::Handled createLink(CreateLinkContext context) override {
    std::string name = context.params().getName().cStr();
    if (!changeable(name)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto request = real_->createLinkRequest();
    request.setName(name.c_str());
    request.setTarget(context.params().getTarget());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    context.reply();
    co_return;
  }
  base::rpc::Handled setModified(SetModifiedContext context) override {
    std::string name = context.params().getName().cStr();
    if (!changeable(name)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto request = real_->setModifiedRequest();
    request.setName(name.c_str());
    request.setModified(context.params().getModified());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    context.reply();
    co_return;
  }
  base::rpc::Handled setMode(SetModeContext context) override {
    std::string name = context.params().getName().cStr();
    if (!changeable(name)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto request = real_->setModeRequest();
    request.setName(name.c_str());
    request.setMode(context.params().getMode());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    context.results().setMode(answer.results().getMode());
    context.reply();
    co_return;
  }
  // A name the view holds whole and lets be written gets another such name. The destination's
  // directory, which the C library sends whether or not it is this one, is this one when the view
  // serves it at the same path, and otherwise goes to the file system, which accepts only one of
  // its own channels on the same mount; any other, such as another directory this serves, is
  // answered kBadFile, which the C library reports as EXDEV, so a move there copies.
  base::rpc::Handled rename(RenameContext context) override {
    std::string name = context.params().getName().cStr();
    std::string to = context.params().getTo().cStr();
    base::Channel into;
    if (context.paramHandles.into.valid()) {
      into = context.paramHandles.into.take();
      uint64_t peer = 0;
      try {
        peer = into.peerId();
      } catch (const std::exception &) {
      }
      if (const auto *target = owner_.servedView(peer)) {
        if (target->path_ != path_) {
          context.fail(SystemCallError::kBadFile);
          co_return;
        }
        into = base::Channel();
      }
    }
    if (!changeable(name) || (!into.valid() && !changeable(to))) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto request = real_->renameRequest();
    request.setName(name.c_str());
    request.setTo(to.c_str());
    request.setReplace(context.params().getReplace());
    if (into.valid()) {
      request.handles.into = std::move(into);
    }
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    context.reply();
    co_return;
  }
  base::rpc::Handled bind(BindContext context) override { return refuse(std::move(context)); }
  base::rpc::Handled listen(ListenContext context) override { return refuse(std::move(context)); }

  // The changes to the directory it shows part of, as the file system or the namespace reports
  // them, with those to names the view does not show left out. A wait ends only with a change it
  // shows, or with the caller told to rescan, so what the view hides never wakes it.
  base::rpc::Handled watch(WatchContext context) override {
    auto *through = underlying();
    if (!through) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    auto after = context.params().getSeen();
    for (;;) {
      auto request = through->watchRequest();
      request.setSeen(after);
      auto answer = co_await request.send();
      if (!answer.ok()) {
        context.fail(answer.status());
        co_return;
      }
      auto results = answer.results();
      auto changes = results.getChanges();
      std::vector<uint32_t> shown;
      for (uint32_t index = 0; index < changes.size(); ++index) {
        if (shows(changes[index].getName().cStr())) {
          shown.push_back(index);
        }
      }
      if (shown.empty() && results.getComplete()) {
        after = results.getCount();
        continue;
      }
      auto listed = context.results().initChanges(static_cast<unsigned>(shown.size()));
      for (uint32_t index = 0; index < shown.size(); ++index) {
        listed[index].setName(changes[shown[index]].getName());
        listed[index].setKind(changes[shown[index]].getKind());
      }
      context.results().setCount(results.getCount());
      context.results().setComplete(results.getComplete());
      context.reply();
      co_return;
    }
  }

  // The caller has gone: what was asked of the directory it shows part of on its behalf, a watch
  // waiting for a change above all, ends now, so this is let go of. See ServedChannels.
  void end() {
    for (auto *transport :
         {realTransport_.get(), restrictedTransport_.get(), mountsTransport_.get()}) {
      if (transport) {
        transport->stop();
      }
    }
  }

private:
  // Takes the context, since the handler calling this has returned before it runs.
  template <typename Context> base::rpc::Handled refuse(Context context) {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // Whether the name may be made or removed: on a volume, held whole by the view, with nothing of
  // other rights below it, and writable.
  bool changeable(std::string_view name) const {
    auto child = childPath(name);
    return (place_ == Place::kInside) && filesystem::view::covered(*view_, child) &&
           !filesystem::view::divided(*view_, child) && filesystem::view::writable(*view_, child);
  }

  std::string childPath(std::string_view name) const {
    return (path_ == "/") ? ("/" + std::string(name)) : (path_ + "/" + std::string(name));
  }

  // Whether a name in it is one the view shows, as list() lists it.
  bool shows(const std::string &name) const {
    if (place_ != Place::kInside) {
      const auto *point = pointNamed(name);
      return point && point->active && seen(*point, childPath(name));
    }
    return filesystem::view::visible(*view_, childPath(name));
  }

  // The directory it shows part of, to ask what changes in it: the file system's on a volume, or
  // the namespace's own root or /Volumes, served the first time it is needed. Null if there is
  // none.
  rpc::Directory::Client *underlying() {
    if (place_ == Place::kInside) {
      return real_.get();
    }
    if (!mounts_) {
      auto *directory = (place_ == Place::kRoot) ? owner_.rootDirectory() : owner_.volumes();
      if (!directory) {
        return nullptr;
      }
      mountsTransport_ = std::make_unique<base::rpc::Client>(
          owner_.executor(), base::Channel(owner_.serve(*directory)), rpc::Directory::kInterfaceId);
      mounts_ = std::make_unique<rpc::Directory::Client>(*mountsTransport_);
      mountsTransport_->start();
    }
    return mounts_.get();
  }

  const Mounts *points() const {
    return (place_ == Place::kRoot) ? owner_.rootDirectory() : owner_.volumes();
  }

  const Mounts::Point *pointNamed(const std::string &name) const {
    const auto *mounts = points();
    return mounts ? mounts->lookup(name.c_str()) : nullptr;
  }

  // Whether a point at `path` is in the view: for a link, whether what it leads to is, through any
  // link it leads to in turn.
  bool seen(const Mounts::Point &point, const std::string &path) const {
    return filesystem::view::visible(*view_,
                                     point.target.empty() ? path : owner_.resolve(point.target));
  }

  void listPoints(ListContext &context) {
    const auto *mounts = points();
    std::vector<const Mounts::Point *> shown;
    if (mounts) {
      for (const auto &point : mounts->points()) {
        if (point.active && seen(point, childPath(point.name))) {
          shown.push_back(&point);
        }
      }
    }

    auto listed = context.results().initEntries(static_cast<unsigned>(shown.size()));
    for (uint32_t index = 0; index < shown.size(); ++index) {
      listed[index].setName(shown[index]->name.c_str());
      listed[index].setSize(shown[index]->target.size());
      listed[index].setKind(shown[index]->target.empty() ? ::Kind::DIRECTORY : ::Kind::SYMLINK);
      listed[index].setMode(shown[index]->target.empty() ? kPointMode : filesystem::kLinkMode);
      listed[index].setReadOnly(true);
      listed[index].setInode(shown[index]->inode);
    }
    context.results().setNext(static_cast<uint32_t>(shown.size()));
    context.results().setMore(false);
    context.reply();
  }

  // The channel to read through: the file system's own, or, for what the view gives only to read, a
  // restricted one made from it the first time it is needed. Null if that cannot be made.
  base::Async<rpc::Directory::Client *> reader(bool write) {
    if (write) {
      co_return real_.get();
    }
    if (!restricted_) {
      auto made = co_await real_->restrictRequest().send();

      // Another call may have made one meanwhile, and calls may be waiting on it.
      if (!made.ok() || restricted_) {
        co_return restricted_.get();
      }
      restrictedTransport_ = std::make_unique<base::rpc::Client>(
          owner_.executor(), made.handles.directory.take(), rpc::Directory::kInterfaceId);
      restricted_ = std::make_unique<rpc::Directory::Client>(*restrictedTransport_);
      restrictedTransport_->start();
    }
    co_return restricted_.get();
  }

  Namespace &owner_;
  std::shared_ptr<const filesystem::FileView> view_;

  // Whom the mounts it makes are for, which the directories served from it share.
  Payer payer_;

  // Where this is, with the namespace's links resolved.
  std::string path_;
  Place place_;

  // The device of the mount it is on, for what it opens; zero for the root and /Volumes.
  uint64_t device_ = 0;

  // On a volume: the file system's channel to this directory, unrestricted, since this decides
  // what passes; and a restricted one for reading.
  std::unique_ptr<base::rpc::Client> realTransport_;
  std::unique_ptr<rpc::Directory::Client> real_;
  std::unique_ptr<base::rpc::Client> restrictedTransport_;
  std::unique_ptr<rpc::Directory::Client> restricted_;

  // At the root or /Volumes: a channel to the namespace's own, which changes are asked of.
  std::unique_ptr<base::rpc::Client> mountsTransport_;
  std::unique_ptr<rpc::Directory::Client> mounts_;
};

base::rpc::Handled ViewDirectory::openDirectory(OpenDirectoryContext context) {
  std::string name = context.params().getName().cStr();
  auto child = childPath(name);

  base::Channel opened;
  uint64_t device = device_;
  if (place_ != Place::kInside) {
    const auto *point = pointNamed(name);
    if (!point || !seen(*point, child)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    if (!point->target.empty()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    // /Volumes, which holds only mount points.
    if (point->source.empty()) {
      context.handles.directory = base::Channel(owner_.serveView(std::make_unique<ViewDirectory>(
          owner_, view_, payer_, child, ViewDirectory::Place::kVolumes)));
      context.reply();
      co_return;
    }

    // Copied, as Mounts::openDirectory does, since the points can grow while this waits. A view
    // with a private /tmp reaches that one, a source of TmpFs's own; see
    // services/files.md#private-tmp.
    auto selected = *point;
    if (filesystem::sameName(selected.name, kTemporaryMount) && !view_->temporary.empty()) {
      selected.source = std::string(kTemporarySource) + "/" + view_->temporary;
    }
    if (selected.locked) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    opened = co_await owner_.remount(selected.source, selected.format, selected.readOnly, payer_);
    device = selected.device;
    if (!opened.valid()) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
  } else {
    if (!filesystem::view::visible(*view_, child)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    auto request = real_->openDirectoryRequest();
    request.setName(name.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    opened = answer.handles.directory.take();
  }

  // Held whole: the file system's own channel, restricted if it is only to be read.
  if (filesystem::view::covered(*view_, child) && !filesystem::view::divided(*view_, child)) {
    if (!filesystem::view::writable(*view_, child)) {
      base::rpc::Client transport(owner_.executor(), std::move(opened),
                                  rpc::Directory::kInterfaceId);
      rpc::Directory::Client whole(transport);
      transport.start();
      auto made = co_await whole.restrictRequest().send();
      transport.stop();
      if (!made.ok()) {
        context.fail(SystemCallError::kUnexpected);
        co_return;
      }
      opened = made.handles.directory.take();
    }
    context.handles.directory = std::move(opened);
  } else {
    context.handles.directory = base::Channel(owner_.serveView(std::make_unique<ViewDirectory>(
        owner_, view_, payer_, child, ViewDirectory::Place::kInside, std::move(opened), device)));
  }

  if (place_ != Place::kInside) {
    context.results().setDevice(device);
  }
  context.reply();
  co_return;
}

// openDirectory a name at a time, as one walk of the file system below: as far as the view sees,
// and no further than the first directory it holds whole, whose channel is the file system's own.
// The root and /Volumes hold mount points, which the caller crosses with openDirectory.
base::rpc::Handled ViewDirectory::walk(WalkContext context) {
  if (place_ != Place::kInside) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  std::vector<std::string> names;
  std::vector<std::string> paths;
  auto path = path_;
  for (auto name : context.params().getNames()) {
    auto child =
        (path == "/") ? ("/" + std::string(name.cStr())) : (path + "/" + std::string(name.cStr()));
    if (!filesystem::view::visible(*view_, child)) {
      break;
    }

    names.emplace_back(name.cStr());
    paths.push_back(child);
    path = child;
    if (filesystem::view::covered(*view_, child) && !filesystem::view::divided(*view_, child)) {
      break;
    }
  }

  // A file system that does not walk leaves the caller to go a name at a time, through
  // openDirectory here.
  uint32_t consumed = 0;
  base::Channel opened;
  if (!names.empty()) {
    auto request = real_->walkRequest();
    auto list = request.initNames(static_cast<unsigned>(names.size()));
    for (size_t index = 0; index < names.size(); ++index) {
      list.set(static_cast<unsigned>(index), names[index].c_str());
    }

    auto answer = co_await request.send();
    if (answer.ok() && answer.results().getConsumed()) {
      consumed =
          std::min<uint32_t>(answer.results().getConsumed(), static_cast<uint32_t>(names.size()));
      opened = answer.handles.directory.take();
    }
  }

  if (!consumed || !opened.valid()) {
    context.results().setConsumed(0);
    context.reply();
    co_return;
  }

  // What openDirectory gives for the directory reached.
  const auto &child = paths[consumed - 1];
  if (filesystem::view::covered(*view_, child) && !filesystem::view::divided(*view_, child)) {
    if (!filesystem::view::writable(*view_, child)) {
      base::rpc::Client transport(owner_.executor(), std::move(opened),
                                  rpc::Directory::kInterfaceId);
      rpc::Directory::Client whole(transport);
      transport.start();
      auto made = co_await whole.restrictRequest().send();
      transport.stop();
      if (!made.ok()) {
        context.fail(SystemCallError::kUnexpected);
        co_return;
      }
      opened = made.handles.directory.take();
    }
    context.handles.directory = std::move(opened);
  } else {
    context.handles.directory = base::Channel(owner_.serveView(std::make_unique<ViewDirectory>(
        owner_, view_, payer_, child, ViewDirectory::Place::kInside, std::move(opened), device_)));
  }

  context.results().setConsumed(consumed);
  context.reply();
  co_return;
}

Namespace::Namespace(base::Executor &executor, base::Channel registry)
    : executor_(executor),
      registryTransport_(executor, std::move(registry), rpc::ServiceRegistry::kInterfaceId),
      registry_(registryTransport_), connecting_(executor), ejecting_(executor),
      linkingUser_(executor) {
  registryTransport_.start();
}

ChannelHandle Namespace::serveView(std::unique_ptr<ViewDirectory> directory) {
  return views_.serve(std::move(directory));
}

// The namespace as one connection's file view has it: a root holding only what the view does, and
// the mount table cut to match. See services/files.md#file-views.
class ViewedNamespace : public rpc::Vfs::Service {
public:
  ViewedNamespace(Namespace &tree, uint64_t session, Payer payer, filesystem::FileView view,
                  bool whole, bool boots, bool keys)
      : tree_(tree), session_(session), payer_(std::move(payer)), whole_(whole), boots_(boots),
        keys_(keys), requested_(std::move(view)),
        view_(std::make_shared<filesystem::FileView>(
            tree.prepare(requested_, whole_, boots_, keys_))) {
    tree_.enroll(this);
  }
  ~ViewedNamespace() override { tree_.leave(this); }
  ViewedNamespace(const ViewedNamespace &) = delete;
  ViewedNamespace &operator=(const ViewedNamespace &) = delete;

  uint64_t session() const { return session_; }

  // Prepares the view again, as the boot partitions or snapshots mounted have changed. A directory
  // already handed out whole keeps the rights it was given with, which for one on a volume that has
  // gone reaches nothing.
  void refresh() { *view_ = tree_.prepare(requested_, whole_, boots_, keys_); }

  // For a caller given vfs:unlock, which may unlock volumes and replace key areas whatever it sees,
  // or vfs:snapshot, which may change any volume's snapshots; see GrantedNamespace.
  void allowUnlocking(rpc::Vfs::Service &unlocking) { unlocking_ = &unlocking; }
  void allowSnapshots(rpc::Vfs::Service &snapshotting) { snapshotting_ = &snapshotting; }

  base::rpc::Handled snapshots(SnapshotsContext context) override {
    if (!filesystem::view::visible(*view_, tree_.resolve(context.params().getTarget().cStr()))) {
      return refuse(std::move(context));
    }
    return tree_.snapshots(std::move(context));
  }
  base::rpc::Handled snapshot(SnapshotContext context) override {
    return snapshotting_ ? snapshotting_->snapshot(std::move(context)) : deny(std::move(context));
  }
  base::rpc::Handled forget(ForgetContext context) override {
    return snapshotting_ ? snapshotting_->forget(std::move(context)) : deny(std::move(context));
  }
  base::rpc::Handled mountSnapshot(MountSnapshotContext context) override {
    return snapshotting_ ? snapshotting_->mountSnapshot(std::move(context))
                         : deny(std::move(context));
  }
  base::rpc::Handled unmountSnapshot(UnmountSnapshotContext context) override {
    return snapshotting_ ? snapshotting_->unmountSnapshot(std::move(context))
                         : deny(std::move(context));
  }
  base::rpc::Handled revert(RevertContext context) override {
    return snapshotting_ ? snapshotting_->revert(std::move(context)) : deny(std::move(context));
  }
  base::rpc::Handled send(SendContext context) override {
    return snapshotting_ ? snapshotting_->send(std::move(context)) : deny(std::move(context));
  }
  base::rpc::Handled receive(ReceiveContext context) override {
    return snapshotting_ ? snapshotting_->receive(std::move(context)) : deny(std::move(context));
  }

  base::rpc::Handled unlock(UnlockContext context) override {
    if (!unlocking_) {
      return deny(std::move(context));
    }
    return unlocking_->unlock(std::move(context));
  }
  base::rpc::Handled keyArea(KeyAreaContext context) override {
    if (!unlocking_) {
      return deny(std::move(context));
    }
    return unlocking_->keyArea(std::move(context));
  }
  base::rpc::Handled setKeyArea(SetKeyAreaContext context) override {
    if (!unlocking_) {
      return deny(std::move(context));
    }
    return unlocking_->setKeyArea(std::move(context));
  }
  base::rpc::Handled convert(ConvertContext context) override {
    if (!unlocking_) {
      return deny(std::move(context));
    }
    return unlocking_->convert(std::move(context));
  }

  // Only with vfs:boot, and of a mount the view can see.
  base::rpc::Handled setUserVolume(SetUserVolumeContext context) override {
    if (!boots_) {
      return deny(std::move(context));
    }
    if (!filesystem::view::visible(*view_, tree_.resolve(context.params().getTarget().cStr()))) {
      return refuse(std::move(context));
    }
    return tree_.setUserVolume(std::move(context));
  }

  // Only of a volume that is the caller's to write whole: a view of the whole namespace holds every
  // one but, without vfs:boot, the boot partitions.
  base::rpc::Handled setLabel(SetLabelContext context) override {
    auto target = tree_.resolve(context.params().getTarget().cStr());
    if (!whole_ || !filesystem::view::writable(*view_, target)) {
      return deny(std::move(context));
    }
    return tree_.setLabel(std::move(context));
  }

  // Of any disk, a boot partition on it included, which ejecting changes nothing of.
  base::rpc::Handled eject(EjectContext context) override {
    return whole_ ? tree_.eject(std::move(context)) : deny(std::move(context));
  }

  base::rpc::Handled spareSystems(SpareSystemsContext context) override {
    return whole_ ? tree_.spareSystems(std::move(context)) : deny(std::move(context));
  }
  base::rpc::Handled verifySystem(VerifySystemContext context) override {
    return whole_ ? tree_.verifySystem(std::move(context)) : deny(std::move(context));
  }

  // Adds grants to the view, which every directory served from it reads, so a walk from the root
  // sees them at once. A directory already handed out whole keeps the rights it was given with.
  void widen(const std::vector<filesystem::FileGrant> &grants) {
    requested_ = filesystem::view::widen(std::move(requested_), grants);
    refresh();
  }

  base::rpc::Handled root(RootContext context) override {
    if (!tree_.rootDirectory()) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    context.handles.root = base::Channel(tree_.serveView(
        std::make_unique<ViewDirectory>(tree_, view_, payer_, "/", ViewDirectory::Place::kRoot)));
    context.results().setDevice(kNamespaceDevice);
    context.reply();
    co_return;
  }

  base::rpc::Handled mounts(MountsContext context) override {
    return tree_.mountsSeen(std::move(context), view_, boots_);
  }

  base::rpc::Handled space(SpaceContext context) override {
    if (!filesystem::view::visible(*view_, tree_.resolve(context.params().getTarget().cStr()))) {
      return refuse(std::move(context));
    }
    return tree_.space(std::move(context));
  }

  // Of a mount the view can see, as space.
  base::rpc::Handled scrub(ScrubContext context) override {
    if (!filesystem::view::visible(*view_, tree_.resolve(context.params().getTarget().cStr()))) {
      return refuse(std::move(context));
    }
    return tree_.scrub(std::move(context));
  }
  base::rpc::Handled encryption(EncryptionContext context) override {
    if (!filesystem::view::visible(*view_, tree_.resolve(context.params().getTarget().cStr()))) {
      return refuse(std::move(context));
    }
    return tree_.encryption(std::move(context));
  }

  base::rpc::Handled flush(FlushContext context) override {
    return tree_.flush(std::move(context));
  }

  base::rpc::Handled extend(ExtendContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // Only with vfs:unlock, whatever the view.
  base::rpc::Handled userVolumes(UserVolumesContext context) override {
    return unlocking_ ? unlocking_->userVolumes(std::move(context)) : deny(std::move(context));
  }

  // Whatever the view, since every program reads the user name.
  base::rpc::Handled userLabel(UserLabelContext context) override {
    return tree_.userLabel(std::move(context));
  }
  base::rpc::Handled chooseUser(ChooseUserContext context) override {
    return unlocking_ ? unlocking_->chooseUser(std::move(context)) : deny(std::move(context));
  }

  // A file view is given to programs, never to the services that attach sources.
  base::rpc::Handled attach(AttachContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }
  base::rpc::Handled detach(DetachContext context) override {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

private:
  template <typename Context> static base::rpc::Handled refuse(Context context) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  template <typename Context> static base::rpc::Handled deny(Context context) {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }

  // GrantedNamespaces, for a caller given vfs:unlock or vfs:snapshot.
  rpc::Vfs::Service *unlocking_ = nullptr;
  rpc::Vfs::Service *snapshotting_ = nullptr;

  Namespace &tree_;
  uint64_t session_;

  // The connection's payer, whom the mounts its directories make are for.
  Payer payer_;

  // Whether it is the whole namespace with only the system's guarded paths taken out, rather than
  // a confined program's view, and whether the connection holds vfs:boot and vfs:keys. See
  // Namespace::prepare.
  bool whole_;
  bool boots_;
  bool keys_;

  // The view as the Loader gave it, and as it is applied, which the directories served from it
  // share.
  filesystem::FileView requested_;
  std::shared_ptr<filesystem::FileView> view_;
};

void Namespace::refreshViews() {
  for (auto *viewed : viewed_) {
    viewed->refresh();
  }
}

base::rpc::Handled Mounts::openDirectory(OpenDirectoryContext context) {
  const auto *point = find(context.params().getName().cStr());
  if (!point) {
    context.fail(SystemCallError::kNotFound);
    co_return;
  }

  // Whom this channel mounts for, which what it opens passes on.
  auto payer = owner_.directoryPayer(context.replyTarget().server);

  // A link is not a directory even if its target is. kInvalid tells the walker to call readLink and
  // continue, the same answer library/filesystem gives for a link on a volume.
  if (!point->target.empty()) {
    context.fail(SystemCallError::kInvalid);
    co_return;
  }

  // The one mount point this layer serves itself: /Volumes holds only mount points, so there is no
  // file system to ask.
  if (point->source.empty()) {
    context.handles.directory = base::Channel(owner_.serve(*owner_.volumes(), std::move(payer)));
    context.reply();
    co_return;
  }

  // A hot-add may grow the backing vector while remount waits. Copy the point so the coroutine
  // never retains a vector address across that await.
  auto selected = *point;

  // A locked volume opens nothing until Vfs.unlock gives it its key.
  if (selected.locked) {
    context.fail(SystemCallError::kAccessDenied);
    co_return;
  }
  auto root = co_await owner_.remount(selected.source, selected.format, selected.readOnly,
                                      std::move(payer));
  if (!root.valid()) {
    context.fail(SystemCallError::kUnexpected);
    co_return;
  }

  context.handles.directory = std::move(root);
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

    // Woken with nothing new, meaning the caller has gone.
    if (changes_.count() == seen) {
      co_return;
    }
  }

  changes_.answer(context.results(), seen);
  context.reply();
  co_return;
}

// The namespace as the Loader's own connections have it: the whole of it, and the one caller that
// may widen another's view, since only the Loader computes views. See Vfs.extend.
class LoaderNamespace : public rpc::Vfs::Service {
public:
  LoaderNamespace(Namespace &tree,
                  std::function<void(uint64_t, std::vector<filesystem::FileGrant>)> extended)
      : tree_(tree), extended_(std::move(extended)) {}

  base::rpc::Handled root(RootContext context) override { return tree_.root(std::move(context)); }
  base::rpc::Handled mounts(MountsContext context) override {
    return tree_.mounts(std::move(context));
  }
  base::rpc::Handled space(SpaceContext context) override {
    return tree_.space(std::move(context));
  }
  base::rpc::Handled scrub(ScrubContext context) override {
    return tree_.scrub(std::move(context));
  }
  base::rpc::Handled encryption(EncryptionContext context) override {
    return tree_.encryption(std::move(context));
  }
  base::rpc::Handled snapshots(SnapshotsContext context) override {
    return tree_.snapshots(std::move(context));
  }
  base::rpc::Handled flush(FlushContext context) override {
    return tree_.flush(std::move(context));
  }

  // For holding the initial program until there is a user volume to start it with.
  base::rpc::Handled userVolumes(UserVolumesContext context) override {
    tree_.followUsers(std::move(context));
    co_return;
  }
  base::rpc::Handled userLabel(UserLabelContext context) override {
    return tree_.userLabel(std::move(context));
  }

  // Each grant is a scope as a connection's are, read, write or chosen. Malformed grants are
  // dropped, as a connection's are, which only gives less.
  base::rpc::Handled extend(ExtendContext context) override {
    std::vector<filesystem::FileGrant> grants;
    for (auto scope : context.params().getGrants()) {
      if (filesystem::FileGrant grant;
          filesystem::view::grantOf(scope.cStr(), grant) && !grant.hidden) {
        grants.push_back(std::move(grant));
      }
    }
    extended_(context.params().getSession(), std::move(grants));
    context.reply();
    co_return;
  }

private:
  Namespace &tree_;
  std::function<void(uint64_t, std::vector<filesystem::FileGrant>)> extended_;
};

// What a caller given vfs:attach reaches: the whole namespace, and attach and detach. SmbFs and the
// VmManager are; see services/files.md#attached-sources.
class AttachingNamespace : public rpc::Vfs::Service {
public:
  explicit AttachingNamespace(Namespace &tree) : tree_(tree) {}

  base::rpc::Handled root(RootContext context) override { return tree_.root(std::move(context)); }
  base::rpc::Handled mounts(MountsContext context) override {
    return tree_.mounts(std::move(context));
  }
  base::rpc::Handled space(SpaceContext context) override {
    return tree_.space(std::move(context));
  }
  base::rpc::Handled scrub(ScrubContext context) override {
    return tree_.scrub(std::move(context));
  }
  base::rpc::Handled encryption(EncryptionContext context) override {
    return tree_.encryption(std::move(context));
  }
  base::rpc::Handled snapshots(SnapshotsContext context) override {
    return tree_.snapshots(std::move(context));
  }
  base::rpc::Handled flush(FlushContext context) override {
    return tree_.flush(std::move(context));
  }
  base::rpc::Handled extend(ExtendContext context) override {
    return tree_.extend(std::move(context));
  }
  base::rpc::Handled userLabel(UserLabelContext context) override {
    return tree_.userLabel(std::move(context));
  }

  base::rpc::Handled attach(AttachContext context) override {
    std::string target;
    auto status = co_await tree_.attachSource(context.params().getService().cStr(),
                                              context.params().getSource().cStr(),
                                              context.params().getQualifier().cStr(), target);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setTarget(target.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled detach(DetachContext context) override {
    auto status = co_await tree_.detachSource(context.params().getSource().cStr());
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

private:
  Namespace &tree_;
};

// What a caller given vfs:unlock or vfs:snapshot reaches: the whole namespace, and with vfs:unlock
// giving a locked volume its key and reading and replacing key areas, which the Lock service and
// the `lock` command are given (services/encryption-proposal.md#unlocking-at-boot); with
// vfs:snapshot taking, forgetting, mounting and reverting to snapshots, and sending and receiving
// them, which the `snapshot` command is given (services/storage.md#snapshots). What it is not given
// it is refused.
class GrantedNamespace : public rpc::Vfs::Service {
public:
  GrantedNamespace(Namespace &tree, bool unlocks, bool snapshots)
      : tree_(tree), unlocks_(unlocks), snapshots_(snapshots) {}

  base::rpc::Handled root(RootContext context) override { return tree_.root(std::move(context)); }
  base::rpc::Handled mounts(MountsContext context) override {
    return tree_.mounts(std::move(context));
  }
  base::rpc::Handled space(SpaceContext context) override {
    return tree_.space(std::move(context));
  }
  base::rpc::Handled scrub(ScrubContext context) override {
    return tree_.scrub(std::move(context));
  }
  base::rpc::Handled encryption(EncryptionContext context) override {
    return tree_.encryption(std::move(context));
  }
  base::rpc::Handled snapshots(SnapshotsContext context) override {
    return tree_.snapshots(std::move(context));
  }
  base::rpc::Handled flush(FlushContext context) override {
    return tree_.flush(std::move(context));
  }

  // Answered only for a connection whose view is the whole namespace, as Namespace::setUserVolume
  // says.
  base::rpc::Handled setUserVolume(SetUserVolumeContext context) override {
    return tree_.setUserVolume(std::move(context));
  }
  base::rpc::Handled setLabel(SetLabelContext context) override {
    return tree_.setLabel(std::move(context));
  }
  base::rpc::Handled eject(EjectContext context) override {
    return tree_.eject(std::move(context));
  }
  base::rpc::Handled spareSystems(SpareSystemsContext context) override {
    return tree_.spareSystems(std::move(context));
  }
  base::rpc::Handled verifySystem(VerifySystemContext context) override {
    return tree_.verifySystem(std::move(context));
  }
  base::rpc::Handled userLabel(UserLabelContext context) override {
    return tree_.userLabel(std::move(context));
  }

  base::rpc::Handled unlock(UnlockContext context) override {
    if (!unlocks_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto given = context.params().getKey();
    auto status = co_await tree_.unlockVolume(context.params().getTarget().cStr(),
                                              context.params().getGeneration(),
                                              std::vector<uint8_t>(given.begin(), given.end()));
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled userVolumes(UserVolumesContext context) override {
    if (!unlocks_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    tree_.followUsers(std::move(context));
    co_return;
  }

  base::rpc::Handled chooseUser(ChooseUserContext context) override {
    if (!unlocks_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto status = co_await tree_.chooseUserAt(context.params().getTarget().cStr());
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled keyArea(KeyAreaContext context) override {
    if (!unlocks_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    std::vector<uint8_t> area;
    auto status = co_await tree_.keyAreaOf(context.params().getTarget().cStr(), area);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setArea(capnp::Data::Reader(area.data(), area.size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled setKeyArea(SetKeyAreaContext context) override {
    if (!unlocks_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto given = context.params().getArea();
    auto status = co_await tree_.setKeyAreaOf(context.params().getTarget().cStr(),
                                              std::vector<uint8_t>(given.begin(), given.end()));
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled convert(ConvertContext context) override {
    if (!unlocks_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto given = context.params().getKey();
    auto status = co_await tree_.convertVolume(context.params().getTarget().cStr(),
                                               context.params().getGeneration(),
                                               std::vector<uint8_t>(given.begin(), given.end()));
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled snapshot(SnapshotContext context) override {
    if (!snapshots_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto status = co_await tree_.takeSnapshot(context.params().getTarget().cStr(),
                                              context.params().getName().cStr());
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled forget(ForgetContext context) override {
    if (!snapshots_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto status = co_await tree_.forgetSnapshot(context.params().getTarget().cStr(),
                                                context.params().getName().cStr());
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled mountSnapshot(MountSnapshotContext context) override {
    if (!snapshots_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    std::string mounted;
    auto status = co_await tree_.mountSnapshotOf(context.params().getTarget().cStr(),
                                                 context.params().getName().cStr(), mounted);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setMounted(mounted.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled unmountSnapshot(UnmountSnapshotContext context) override {
    if (!snapshots_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto status = co_await tree_.unmountSnapshotAt(context.params().getTarget().cStr());
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled revert(RevertContext context) override {
    if (!snapshots_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto restart = false;
    auto status = co_await tree_.revertVolume(context.params().getTarget().cStr(),
                                              context.params().getName().cStr(), restart);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setRestart(restart);
    context.reply();
    co_return;
  }

  base::rpc::Handled send(SendContext context) override {
    if (!snapshots_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    base::Channel stream;
    auto status = co_await tree_.sendSnapshot(context.params().getTarget().cStr(),
                                              context.params().getName().cStr(),
                                              context.params().getFrom().cStr(), stream);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.handles.stream = std::move(stream);
    context.reply();
    co_return;
  }

  base::rpc::Handled receive(ReceiveContext context) override {
    if (!snapshots_) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    std::string snapshot;
    auto status = co_await tree_.receiveStream(context.params().getTarget().cStr(),
                                               context.paramHandles.stream.take(), snapshot);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setSnapshot(snapshot.c_str());
    context.reply();
    co_return;
  }

private:
  Namespace &tree_;
  bool unlocks_ = false;
  bool snapshots_ = false;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Namespace &tree)
      : executor_(executor), tree_(tree), attaching_(tree), unlocking_(tree, true, false),
        snapshotting_(tree, false, true), both_(tree, true, true),
        loader_(tree, [this](uint64_t session, std::vector<filesystem::FileGrant> grants) {
          for (auto &caller : callers_) {
            if (caller.viewed && (caller.viewed->session() == session)) {
              caller.viewed->widen(grants);
            }
          }
        }) {}

  // A caller with a file view, which the Loader says in the scopes, gets the namespace as it sees
  // it; any other the whole of it, but for the system's guarded paths its scopes do not reach
  // (view::guarded): the key agent's store and the Policy service's answers. Either way, a boot
  // partition is read only to a caller without vfs:boot (Namespace::prepare). The Loader's own
  // connections, session zero, see all of it, and may also widen another's view, and so do the
  // services that attach sources, which a view would refuse.
  base::rpc::Handled connect(ConnectContext context) override {
    auto view = filesystem::view::fromScopes(context.params().getScopes());
    auto session = context.params().getSession();
    auto attaches = false;
    auto unlocks = false;
    auto snapshots = false;
    auto boots = false;
    auto keys = false;
    std::vector<std::string> scopes;
    for (auto scope : context.params().getScopes()) {
      std::string_view text(scope.cStr());
      attaches = attaches || (text == "attach");
      unlocks = unlocks || (text == "unlock");
      snapshots = snapshots || (text == "snapshot");
      boots = boots || (text == filesystem::view::kBootScope);
      keys = keys || (text == filesystem::view::kKeysScope);
      scopes.emplace_back(text);
    }
    auto *granted = (unlocks && snapshots) ? &both_
                    : unlocks              ? &unlocking_
                    : snapshots            ? &snapshotting_
                                           : nullptr;
    auto whole = false;
    if (view.full && (session != 0) && !attaches) {
      view = filesystem::view::guarded(scopes);
      whole = !view.full;
    }
    base::Process taken = context.paramHandles.payer.take();
    auto payer = taken.valid() ? std::make_shared<const base::Process>(std::move(taken)) : nullptr;
    Caller caller;
    rpc::Vfs::Service *answering = (session == 0) ? static_cast<rpc::Vfs::Service *>(&loader_)
                                   : attaches     ? static_cast<rpc::Vfs::Service *>(&attaching_)
                                   : granted      ? static_cast<rpc::Vfs::Service *>(granted)
                                                  : static_cast<rpc::Vfs::Service *>(&tree_);
    if (!view.full) {
      caller.viewed = std::make_unique<ViewedNamespace>(tree_, session, payer, std::move(view),
                                                        whole, boots, keys);
      if (unlocks) {
        caller.viewed->allowUnlocking(*granted);
      }
      if (snapshots) {
        caller.viewed->allowSnapshots(*granted);
      }
      answering = caller.viewed.get();
    }
    caller.server = std::make_unique<rpc::Vfs::Server>(
        executor_, context.paramHandles.client.take(), *answering);
    tree_.payFor(caller.server.get(), std::move(payer));
    caller.server->onEnded(
        [](void *state) { static_cast<ProviderImplementation *>(state)->scheduleReap(); }, this);
    caller.server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

private:
  // The server is declared after what it answers through, so it is destroyed first.
  struct Caller {
    std::unique_ptr<ViewedNamespace> viewed;
    std::unique_ptr<rpc::Vfs::Server> server;
  };

  // Destroys the connections whose callers have gone, as Namespace::scheduleReap does. Only
  // userVolumes and userLabel are kept to answer later, and forgotten first, so a finished server
  // is idle once its last call returns.
  void scheduleReap() {
    if (!reaping_) {
      reaping_ = true;
      executor_.spawn(reap());
    }
  }

  base::Task reap() {
    reaping_ = false;
    for (const auto &caller : callers_) {
      if (caller.server->finished()) {
        tree_.forgetUserWaits(caller.server.get());
      }
    }
    std::erase_if(callers_, [this](const Caller &caller) {
      if (!caller.server->finished() || !caller.server->idle()) {
        return false;
      }
      tree_.forgetPayer(caller.server.get());
      return true;
    });
    co_return;
  }

  base::Executor &executor_;
  Namespace &tree_;
  AttachingNamespace attaching_;
  GrantedNamespace unlocking_;
  GrantedNamespace snapshotting_;
  GrantedNamespace both_;
  LoaderNamespace loader_;
  std::vector<Caller> callers_;
  bool reaping_ = false;
};
} // namespace
} // namespace desktop::vfs

int main(int, char *argv[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();

  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  auto registryChannel = desktop::base::connectRegistry();
  desktop::vfs::Namespace tree(executor, std::move(registryChannel));

  try {
    // Assemble first, then serve, on the one executor, as every service below this one does. The
    // Loader is inside the open() that started this process, waiting for the connect below, so no
    // root can be requested until the tree exists.
    desktop::vfs::ProviderImplementation answering(executor, tree);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), answering);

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

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
