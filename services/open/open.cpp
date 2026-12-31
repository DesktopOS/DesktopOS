/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Opening programs as themselves
 *   Desktop Open Service
 **********************************************************/
#include "../../library/window/restore.h"
#include "../loader/manifest.h"
#include "chooser.h"
#include "sniffer.h"
#include <algorithm>

#include <applications/catalog.h>
#include <applications/identity.h>
#include <applications/ranking.h>
#include <applications/types.h>
#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <capnp/message.h>
#include <capnp/serialize.h>
#include <cctype>
#include <chrono>
#include <climits>
#include <crashreporter.rpc.h>
#include <cstdlib>
#include <dirent.h>
#include <drawing/icons.h>
#include <fcntl.h>
#include <filesystem/name.h>
#include <filesystem/view.h>
#include <iterator>
#include <loader.rpc.h>
#include <map>
#include <memory>
#include <open.rpc.h>
#include <open/instance.h>
#include <open/intent.h>
#include <optional>
#include <policy.rpc.h>
#include <service_registry.rpc.h>
#include <settings/opening.h>
#include <ssh.rpc.h>
#include <string>
#include <ui/files/browser.h>
#include <unistd.h>
#include <vector>
#include <vfs.rpc.h>
#include <vms.rpc.h>
#include <window.rpc.h>
#include <window/drag.h>

// The broker of security.md: opens programs as themselves, with what their declarations give them
// rather than their caller's authority, and hands them typed intents rather than arguments. It
// holds loader:open, which only it does. See services/open.md.
namespace desktop::open {
namespace {

// The scope of `open` that lets a caller run command lines, which only the desktop's launcher
// holds.
constexpr const char *kCommandScope = "command";

// The scope of `open` that lets a caller give one program files another sees, as the compositor
// gives what was dropped on a window. See services/open.md#dropped-files.
constexpr const char *kGiveScope = "give";

// The scope of `open` that lets an application keep launch entries for itself, as a browser keeps
// one for each web application installed in it. See services/open.md#kept-entries.
constexpr const char *kEntriesScope = "entries";

// The scope of `open` that lets a caller have a person choose a folder for another application, as
// the Privacy page's Add Folder does. See services/open.md#chosen-folders.
constexpr const char *kFoldersScope = "folders";

// The scope of `open` that lets a caller start tunnel providers, which only the network service
// holds. See services/network.md#providers.
constexpr const char *kTunnelScope = "tunnel";

// The scope of `open` that lets a caller open applications to come back to their windows, which
// only the Shell holds. See services/restore.md.
constexpr const char *kRestoreScope = "restore";

// The scope of `open` that lets a caller start what runs the host's commands for Linux's
// applications, which only VmManager holds. See services/vms.md#desktop-commands-of-applications.
constexpr const char *kLinuxScope = "linux";

// The scope of `open` that lets the SSH server run a remote client's command as itself, on a
// terminal of the session (Open.remoteCommand).
constexpr const char *kRemoteScope = "remote";

// Where the system's applications are, each named by its catalog name.
constexpr std::string_view kSystemApplications = "/Desktop/Apps/";

// Where bundles are installed, each an application of its own. See
// library/loader.md#installed-bundles.
constexpr std::string_view kInstalledBundles = "/User/Apps";

// What runs a command in a Linux guest. See services/vms.md#running-a-command.
constexpr const char *kLinuxCommand = "linux";

// How long the helper has to answer before it is ended, which is far longer than reading a few
// kilobytes of each of Intent::kMaximumFiles files takes.
constexpr auto kSnifferTimeout = std::chrono::seconds(5);

using applications::Ranked;

// What a person approved of an installed application's declaration, which its opening carries. See
// Loader.launch's `approval`.
struct Approval {
  std::vector<std::string> uses;
  std::vector<IntentFile> files;
};

// `path` with the links the namespace makes at its root, such as /Home and /bin, followed, as the
// namespace resolves a grant's path before it protects it.
std::string followingRootLinks(std::string path) {
  for (int step = 0; step < 4; ++step) {
    auto parts = filesystem::view::components(path);
    if (parts.empty()) {
      break;
    }
    char target[1024];
    auto length = ::readlink(("/" + std::string(parts.front())).c_str(), target, sizeof(target));
    if ((length <= 0) || (static_cast<size_t>(length) >= sizeof(target))) {
      break;
    }
    auto rest = path.substr(path.find(parts.front()) + parts.front().size());
    path = std::string(target, static_cast<size_t>(length)) + rest;
  }
  return path;
}

// The system's own policy, which a file chosen at `path` is at or below; null if none. See
// services/files.md#file-views.
const filesystem::view::ProtectedPath *protectedFile(const std::string &path) {
  return filesystem::view::protectedAt(followingRootLinks(path));
}

// Whether a file chosen at `path` is in one of the home directory's dot entries, which a confined
// program writes only as a person chose it in a save dialog, and which program reads it as it
// starts where the system knows one. See services/files.md#file-views.
bool homeDotFile(const std::string &path, std::string_view &reader) {
  std::string entry;
  return filesystem::view::homeDotEntry(followingRootLinks(path), entry, reader);
}

// What a person must agree to before a program saves at `path`: what reads it, for the home
// directory's configuration, and a refusal for the system's own policy.
ui::files::FileDialog::Check checkSaving(const std::string &path) {
  ui::files::FileDialog::Check check;
  std::string_view reader;
  if (protectedFile(path)) {
    check.refused = ui::files::leaf(path) + " is protected and cannot be saved over.";
  } else if (homeDotFile(path, reader)) {
    check.caution = reader.empty()
                        ? ui::files::leaf(path) + " is a configuration file. The program saving it "
                                                  "can change what other programs do."
                        : std::string(reader) + " reads " + ui::files::leaf(path) +
                              " when it starts. The program saving it can change what " +
                              std::string(reader) + " does.";
  }
  return check;
}

// Why a folder at `path` may not be chosen for a program to see whole, if it may not: by its path
// (view::withheld), or by what it holds of one of `snapshots`, where the user volume's are mounted
// (view::withheldIn). The reason leaves the path out, which the dialog shows, so that it fits the
// status line.
ui::files::FileDialog::Check checkChoosingFolder(const std::vector<std::string> &snapshots,
                                                 const std::string &path) {
  constexpr auto kData = "That folder holds applications' data and cannot be shared.";
  ui::files::FileDialog::Check check;
  auto resolved = followingRootLinks(path);
  if (filesystem::view::withheld(resolved)) {
    check.refused = filesystem::view::same(resolved, "/Volumes")
                        ? "That folder holds every disk. Choose one of them."
                        : kData;
    return check;
  }
  for (const auto &snapshot : snapshots) {
    if (filesystem::view::withheldIn(snapshot, resolved)) {
      check.refused =
          filesystem::view::same(resolved, snapshot + "/Home")
              ? "That folder holds hidden configuration files. Choose a folder inside it."
              : kData;
      return check;
    }
  }
  return check;
}

// A boot partition's mount: where it is and its volume's label. See services/open.md#the-powerbox.
struct BootMount {
  std::string target;
  std::string label;
};

// The mounts a file dialog refuses or asks about: the boot partitions, and where the user volume's
// snapshots are.
struct GuardedMounts {
  std::vector<BootMount> boots;
  std::vector<std::string> snapshots;
};

// The boot partition among `mounts` that `path` is on; null if none.
const BootMount *bootMountOf(const std::vector<BootMount> &mounts, const std::string &path) {
  auto resolved = followingRootLinks(path);
  for (const auto &mount : mounts) {
    if (filesystem::view::holds(mount.target, resolved)) {
      return &mount;
    }
  }
  return nullptr;
}

// Why a folder at `path` may not be chosen, if it may not: as checkChoosingFolder says, or, with
// `write`, as one on a boot partition.
ui::files::FileDialog::Check checkFolder(const GuardedMounts &mounts, const std::string &path,
                                         bool write) {
  if (const auto *boot = write ? bootMountOf(mounts.boots, path) : nullptr) {
    ui::files::FileDialog::Check check;
    check.refused = path + " is on " + boot->label + ", a boot partition no program may change.";
    return check;
  }
  return checkChoosingFolder(mounts.snapshots, path);
}

// Where the folder at `path` is with every link followed, or `path` itself if it cannot be told.
std::string resolvedFolder(const std::string &path) {
  char resolved[PATH_MAX];
  return ::realpath(path.c_str(), resolved) ? std::string(resolved) : path;
}

// An application's name as a person knows it: a system program's own, or the last part of an
// installed bundle's program's path.
std::string nameOf(const std::string &application) {
  auto slash = application.rfind('/');
  return slash == std::string::npos ? application : application.substr(slash + 1);
}

// The most files related to one given file, and to all given at once, that are given beside them.
constexpr size_t kMostRelatedEach = 16;
constexpr size_t kMostRelated = 64;

// The files beside `path` that an application naming `related` extensions reads with it: those in
// its folder named its stem, a dot, anything, and one of the extensions, ignoring case, such as
// movie.srt and movie.en.srt beside movie.mkv, at most kMostRelatedEach. Names only: nothing is
// read. See services/open.md#related-files.
std::vector<std::string> relatedTo(const std::string &path,
                                   const std::vector<std::string> &related) {
  std::vector<std::string> found;
  auto slash = path.rfind('/');
  if (related.empty() || (slash == std::string::npos) || (slash + 1 >= path.size())) {
    return found;
  }
  auto folder = (slash == 0) ? std::string("/") : path.substr(0, slash);
  auto name = path.substr(slash + 1);
  auto dot = name.rfind('.');
  auto stem = (dot == std::string::npos || dot == 0) ? name : name.substr(0, dot);
  auto lower = [](std::string text) {
    for (auto &character : text) {
      character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
    return text;
  };
  auto prefix = lower(stem + ".");

  auto *directory = ::opendir(folder.c_str());
  if (!directory) {
    return found;
  }
  while (const auto *entry = ::readdir(directory)) {
    std::string candidate = entry->d_name;
    auto folded = lower(candidate);
    auto last = folded.rfind('.');
    if ((folded == lower(name)) || !folded.starts_with(prefix) || (last == std::string::npos) ||
        (last + 1 < prefix.size()) || !std::ranges::contains(related, folded.substr(last + 1))) {
      continue;
    }
    found.push_back(filesystem::view::normal(folder + "/" + candidate));
    if (found.size() >= kMostRelatedEach) {
      break;
    }
  }
  ::closedir(directory);
  std::ranges::sort(found);
  return found;
}

// What a Choose Folder dialog tells the person choosing for `application`.
std::string folderNote(const std::string &application, bool kept, bool write) {
  auto note = nameOf(application) + (write ? " can read and change" : " can read") +
              " everything in the folder you choose, including files added later";
  return note + ((kept && applications::keptFor(application))
                     ? ", every time it starts. You can revoke this in Settings > Privacy."
                     : ", until it quits.");
}

// The end programs have of a terminal in a remote session, with the number Ssh knows it by and its
// TERM and COLORTERM. See services/ssh.md#a-second-terminal.
struct SessionTerminal {
  uint32_t number = 0;
  base::Pageset pages;
  base::Event event;
  std::string type;
  std::string color;
};

// What a launch through the Loader asks for, beyond the program and its arguments.
struct Asked {
  std::string name;
  std::vector<std::string> arguments;
  Intent intent;

  // The session whose files the intent's are, which must see them, and the program that asked,
  // which must be it or have launched it; zero when the grantor asked itself.
  uint64_t grantor = 0;
  uint64_t asker = 0;

  // The program that asked the Open service, then those that launched it, nearest first, as a
  // Terminal launched the command run in it: a person must be using one of them for what opens to
  // come forward (Compositor.allowActivation). Empty for none. With `behind` it is not to, and goes
  // to the workspace lent to one of them, if any is. With `tab` its window goes in the stack of
  // that program's.
  std::vector<uint64_t> requesters;
  bool behind = false;
  bool tab = false;

  // The remote session the program that asked belongs to, as Provider.connect names it, which what
  // opens then belongs to as well, or zero. See library/loader.md#remote-sessions.
  uint64_t remote = 0;

  // Whether a program that opens no windows runs in a Terminal of its own, or in a remote session
  // on a second terminal there.
  bool terminal = true;

  // The terminal it runs on instead, for a remote client's `run`.
  std::shared_ptr<SessionTerminal> given;

  // For an installed application, what the person approved of what it declares.
  std::optional<Approval> approval;

  // Whether a refusal of the files is tried again, given only to read, and so is not logged.
  bool retried = false;

  // Whether an application declaring a single instance that is running is given this rather than
  // started again, as every opening but a command line's or a tunnel provider's is
  // (services/open.md#single-instances).
  bool instance = true;

  // Whether it runs with no window and no Terminal (Loader.launch's `background`).
  bool background = false;

  // For an application coming back to a window of its own (Open.restore), the window's id. The
  // intent is then what the application said was open in it, and `held` the files of it that it was
  // given before, which alone it is given again. See services/restore.md.
  std::string restore;
  std::vector<std::pair<std::string, bool>> held;
};

// Opens programs through the Loader, for every caller.
class Broker {
public:
  explicit Broker(base::Executor &executor) : executor_(executor), instancesLock_(executor) {}

  base::Executor &executor() { return executor_; }
  Look &look() { return look_; }

  // Adds a file to what the running program `session` sees, through the Loader: `chosen` when a
  // person has just chosen it in a file dialog.
  base::Async<SystemCallError> widen(uint64_t session, std::string path, bool write, bool chosen) {
    co_return co_await widen(session, {{std::move(path), write}}, chosen, 0);
  }

  // Adds files, each a path and whether it may be written, to what the running program `session`
  // sees, through the Loader, as `grantor` sees them when it is not zero, setting `application`,
  // when given, to the program as the Loader names it, and `given` to what was added.
  // `asker`, when not zero, is the program that asked for them, which `grantor` must be or must
  // have launched.
  base::Async<SystemCallError> widen(uint64_t session,
                                     std::vector<std::pair<std::string, bool>> files, bool chosen,
                                     uint64_t grantor, std::string *application = nullptr,
                                     std::vector<std::pair<std::string, bool>> *given = nullptr,
                                     bool optional = false, uint64_t asker = 0) {
    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok()) {
      co_return opened.status();
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(transport);
    transport.start();
    auto request = loader.widenRequest();
    request.setSession(session);
    auto grants = request.initGrants(static_cast<unsigned>(files.size()));
    for (unsigned index = 0; index < grants.size(); ++index) {
      grants[index].setPath(files[index].first.c_str());
      grants[index].setWrite(files[index].second);
    }
    request.setChosen(chosen);
    request.setGrantor(grantor);
    request.setOptional(optional);
    request.setAsker(asker);
    auto widened = co_await request.send();
    transport.stop();
    if (widened.ok() && application) {
      *application = widened.results().getApplication().cStr();
    }
    if (widened.ok() && given) {
      given->clear();
      for (auto grant : widened.results().getGiven()) {
        given->emplace_back(grant.getPath().cStr(), grant.getWrite());
      }
    }
    co_return widened.status();
  }

  // Whether the running program `session` sees each file whole, and may change those marked to be
  // written, through the Loader (Loader.sees).
  base::Async<SystemCallError> sees(uint64_t session,
                                    const std::vector<std::pair<std::string, bool>> &files) {
    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok()) {
      co_return opened.status();
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(transport);
    transport.start();
    auto request = loader.seesRequest();
    request.setSession(session);
    auto grants = request.initGrants(static_cast<unsigned>(files.size()));
    for (unsigned index = 0; index < grants.size(); ++index) {
      grants[index].setPath(files[index].first.c_str());
      grants[index].setWrite(files[index].second);
    }
    auto answer = co_await request.send();
    transport.stop();
    co_return answer.status();
  }

  // Whether the running program `session` sees the whole namespace, which a file given widens
  // nothing of (Loader.widen).
  base::Async<bool> seesWhole(uint64_t session) {
    co_return co_await sees(session, {{"/", true}}) == SystemCallError::kSuccess;
  }

  // The boot partitions and the user volume's snapshots mounted now, from the namespace's mount
  // table; nothing if it could not be read. See services/open.md#the-powerbox.
  base::Async<std::optional<GuardedMounts>> guardedMounts() {
    auto opened = co_await base::openService(executor_, "vfs");
    if (!opened.ok()) {
      co_return std::nullopt;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Vfs::kInterfaceId);
    rpc::Vfs::Client vfs(transport);
    transport.start();
    auto listed = co_await vfs.mountsRequest().send();
    transport.stop();
    if (!listed.ok()) {
      co_return std::nullopt;
    }
    GuardedMounts mounts;
    for (auto mount : listed.results().getMounts()) {
      if (mount.getBoot()) {
        mounts.boots.push_back({mount.getTarget().cStr(), mount.getLabel().cStr()});
      }
      if (filesystem::view::same(mount.getSnapshotOf().cStr(), filesystem::view::kUserVolume)) {
        mounts.snapshots.emplace_back(mount.getTarget().cStr());
      }
    }
    co_return mounts;
  }

  // Whether the person allows `application` to change `path`, on the boot partition labeled
  // `volume`, which the Policy service asks on the trusted path; false if it could not ask.
  base::Async<bool> allowBootFile(const std::string &application, const std::string &path,
                                  const std::string &volume) {
    auto status = SystemCallError::kSuccess;
    auto connection = co_await policy(status);
    if (!connection) {
      co_return false;
    }
    auto request = connection->policy.bootFileRequest();
    request.setApplication(application.c_str());
    request.setPath(path.c_str());
    request.setVolume(volume.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      base::logWarning("Whether %s may change %s could not be asked: %ld.", application.c_str(),
                       path.c_str(), static_cast<long>(answer.status()));
    }
    co_return answer.ok() && answer.results().getAllowed();
  }

  // Puts files given to `application`, each a path and whether it may be written, on its recent
  // documents, which the Policy service keeps for an application. See
  // services/open.md#recent-documents.
  base::Async<SystemCallError> remember(const std::string &application,
                                        const std::vector<std::pair<std::string, bool>> &files) {
    if (!applications::keptFor(application) || files.empty()) {
      co_return SystemCallError::kSuccess;
    }
    auto status = SystemCallError::kSuccess;
    auto connection = co_await policy(status);
    if (!connection) {
      co_return status;
    }
    auto request = connection->policy.keepRecentRequest();
    request.setApplication(application.c_str());
    auto kept = request.initFiles(static_cast<unsigned>(files.size()));
    for (unsigned index = 0; index < kept.size(); ++index) {
      kept[index].setPath(files[index].first.c_str());
      kept[index].setWrite(files[index].second);
    }
    auto answer = co_await request.send();
    if (!answer.ok()) {
      base::logWarning("What %s was given was not kept among its recent documents: %ld.",
                       application.c_str(), static_cast<long>(answer.status()));
    }
    co_return answer.status();
  }

  // A connection to the Policy service, which keeps what a person approved applications to do and
  // the files given to them; null, with `status` set, if it could not be reached.
  struct PolicyConnection {
    PolicyConnection(base::Executor &executor, base::Channel channel)
        : transport(executor, std::move(channel), rpc::Policy::kInterfaceId), policy(transport) {
      transport.start();
    }
    ~PolicyConnection() { transport.stop(); }

    base::rpc::Client transport;
    rpc::Policy::Client policy;
  };
  base::Async<std::unique_ptr<PolicyConnection>> policy(SystemCallError &status) {
    auto opened = co_await base::openService(executor_, "policy");
    status = opened.status();
    if (!opened.ok()) {
      co_return nullptr;
    }
    co_return std::make_unique<PolicyConnection>(executor_, opened.handles.service.take());
  }

  // What the installed application whose program is at `program` may have of what it declares,
  // which the Policy service answers, asking the person on the trusted path if it has not yet.
  // For a `remote` session, kRemote takes the sheet's place.
  base::Async<SystemCallError> review(const std::string &program, bool remote, Approval &approval) {
    auto status = SystemCallError::kSuccess;
    auto connection = co_await policy(status);
    if (!connection) {
      co_return status;
    }
    auto request = connection->policy.reviewRequest();
    request.setProgram(program.c_str());
    request.setRemote(remote);
    auto reviewed = co_await request.send();
    if (reviewed.ok()) {
      auto approved = reviewed.results().getApproval();
      for (auto use : approved.getUses()) {
        approval.uses.emplace_back(use.cStr());
      }
      for (auto folder : approved.getFiles()) {
        approval.files.push_back({folder.getPath().cStr(), folder.getWrite()});
      }
    }
    co_return reviewed.status();
  }

  // Whether the system has a program named `name`, which no bundle may then be installed as. See
  // library/loader.md#installed-bundles.
  static bool systemProgram(std::string_view name) {
    return std::ranges::any_of(applications::kSystemPrograms, [&](std::string_view directory) {
      return access((std::string(directory) + '/' + std::string(name)).c_str(), F_OK) == 0;
    });
  }

  // The installed bundle's program that the command name `name` starts, or empty for one that is
  // not: a bare name starts the system's program of that name, or failing one
  // /User/Apps/<name>/<name>, as the Loader resolves it, and an absolute path is one where it names
  // a bundle's program directly in /User/Apps. Either way the bundle is installed only with a
  // Manifest.json and a name no system program has. The catalog's spelling is used where it lists
  // the bundle, so the application is named the same however it is typed: the catalog as this
  // request read it (refresh).
  std::string installedProgram(const std::string &name) {
    namespace view = filesystem::view;
    std::string path;
    std::string_view bundle;
    if (!name.starts_with('/')) {
      if (name.empty() || (name.find('/') != std::string::npos) || (name == ".") ||
          (name == "..")) {
        return {};
      }
      path = std::string(kInstalledBundles) + "/" + name + "/" + name;
      bundle = name;
    } else {
      auto parts = view::components(name);
      if (!view::checkPath(name) || !view::holds(kInstalledBundles, name) ||
          (parts.size() != view::components(kInstalledBundles).size() + 2) ||
          !filesystem::sameName(parts[parts.size() - 1], parts[parts.size() - 2])) {
        return {};
      }
      path = name;
      bundle = parts[parts.size() - 1];
    }
    auto manifest =
        path.substr(0, path.rfind('/') + 1) + std::string(applications::kBundleManifest);
    if (systemProgram(bundle) || (access(path.c_str(), F_OK) != 0) ||
        (access(manifest.c_str(), F_OK) != 0)) {
      return {};
    }
    for (const auto &entry : catalog_.entries()) {
      if (filesystem::sameName(entry.path, path)) {
        return entry.path;
      }
    }
    return path;
  }

  // The registry of file types, read the first time, since the system volume is sealed, with its
  // text, which the helper is given. Null if it could not be read.
  const applications::Types *types() {
    if (!typesRead_) {
      typesRead_ = true;
      std::string error;
      if (!readRegistry() || !types_.parse(registry_, error)) {
        base::logError("The registry of file types could not be read%s%s.",
                       error.empty() ? "" : ": ", error.c_str());
        registry_.clear();
      }
    }
    return registry_.empty() ? nullptr : &types_;
  }

  // What the helper found: a type for each file, and the first pattern the text matched, with its
  // groups.
  struct Examined {
    std::vector<std::string> types;
    int rule = -1;
    std::vector<std::string> captures;
  };

  // The types of `paths`, as Sniffer reads them for the program `session`, seeing only those
  // files: each a type of the registry. `asker`, when not zero, is the program that asked, which
  // `session` must be or must have launched. kNotFound for a file that is not there and
  // kAccessDenied for one the program does not see; kTimedOut, kPeerClosed or kBadFormat when the
  // helper did not answer in time, ended without answering or answered with something else. See
  // services/open.md#the-sniffer.
  base::Async<SystemCallError> identify(uint64_t session, uint64_t asker,
                                        const std::vector<std::string> &paths,
                                        std::vector<std::string> &found) {
    Examined examined;
    auto status = co_await examine(session, asker, paths, nullptr, {}, examined);
    found = std::move(examined.types);
    if ((status == SystemCallError::kSuccess) &&
        std::ranges::any_of(found, [](const std::string &type) { return type.empty(); })) {
      co_return SystemCallError::kNotFound;
    }
    co_return status;
  }

  // The first of `patterns` that matches all of `text`, and what its groups matched, as Sniffer
  // finds it seeing no file at all; -1 for none. Fails as identify does when the helper does.
  base::Async<SystemCallError> match(const std::string &text,
                                     const std::vector<std::string> &patterns, int &rule,
                                     std::vector<std::string> &captures) {
    Examined examined;
    auto status = co_await examine(0, 0, {}, &text, patterns, examined);
    rule = examined.rule;
    captures = std::move(examined.captures);
    co_return status;
  }

  // Starts Sniffer to read `paths` for `session` and to match `text` against `patterns`, and checks
  // what it answers.
  base::Async<SystemCallError> examine(uint64_t session, uint64_t asker,
                                       const std::vector<std::string> &paths,
                                       const std::string *text,
                                       const std::vector<std::string> &patterns, Examined &found) {
    found = Examined();
    const auto *registry = types();
    if (!registry) {
      co_return SystemCallError::kNotFound;
    }

    capnp::MallocMessageBuilder builder;
    auto examination = builder.initRoot<::Examination>();
    examination.setRegistry(registry_.c_str());
    auto files = examination.initFiles(static_cast<unsigned>(paths.size()));
    for (unsigned index = 0; index < files.size(); ++index) {
      files.set(index, paths[index].c_str());
    }
    if (text) {
      examination.setText(text->c_str());
      auto list = examination.initPatterns(static_cast<unsigned>(patterns.size()));
      for (unsigned index = 0; index < list.size(); ++index) {
        list.set(index, patterns[index].c_str());
      }
    }
    base::ChannelPair pair;
    try {
      pair = base::Channel::create();
      auto flat = capnp::messageToFlatArray(builder);
      pair.first.write(flat.begin(), flat.size() * sizeof(capnp::word));
    } catch (const std::exception &) {
      // Paths or patterns too long to fit in one message, with the registry, between them.
      co_return SystemCallError::kInvalid;
    }

    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok()) {
      co_return opened.status();
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(transport);
    transport.start();
    auto request = loader.launchRequest();
    request.setName(kSnifferProgram);
    request.initArguments(1).set(0, "Sniffer");
    // Nothing but the files, to read, and for text no file at all; not even the log.
    auto restriction = request.initRestriction();
    restriction.initUses(1).set(0, "vfs");
    restriction.setView(true);
    restriction.setMemory(desktop::open::kSnifferMemory);
    auto view = restriction.initFiles(static_cast<unsigned>(paths.size()));
    for (unsigned index = 0; index < view.size(); ++index) {
      view[index].setPath(paths[index].c_str());
      view[index].setWrite(false);
    }
    if (!paths.empty()) {
      request.setGrantor(session);
      request.setAsker(asker);
    }
    request.initHandleIds(1).set(0, kExaminationStartupHandle);
    request.handles.handles.emplace_back(
        base::OwnedHandle(Handle(static_cast<uint64_t>(pair.second.release()))));
    auto launched = co_await request.send();
    transport.stop();
    if (!launched.ok()) {
      co_return launched.status();
    }

    // It is ended if it has not answered in time, which closes its end of the channel and so ends
    // the wait below.
    struct Watchdog {
      base::Process process;
      base::Timer timer = base::Timer::create();
      bool answered = false;
      bool ended = false;
    };
    auto watchdog = std::make_shared<Watchdog>();
    watchdog->process = launched.handles.process.take();
    watchdog->timer.set(base::deadlineAfter(kSnifferTimeout));
    executor_.spawn([](base::Executor &executor, std::shared_ptr<Watchdog> watchdog) -> base::Task {
      (void)co_await base::Awaitable(executor, watchdog->timer.handle());
      if (!watchdog->answered) {
        base::logWarning("The sniffer did not answer in time, and was ended.");
        watchdog->ended = true;
        try {
          watchdog->process.terminate(1);
        } catch (const std::exception &) {
        }
      }
    }(executor_, watchdog));

    auto status = co_await base::Awaitable(executor_, pair.first.handle());
    std::vector<capnp::word> words(65536 / sizeof(capnp::word));
    auto size = words.size() * sizeof(capnp::word);
    size_t handles = 0;
    auto read = (status == SystemCallError::kSuccess) &&
                pair.first.tryRead(words.data(), &size, nullptr, &handles);
    watchdog->answered = true;
    watchdog->timer.set(base::deadlineAfter(std::chrono::nanoseconds(0)));
    if (!read) {
      co_return watchdog->ended ? SystemCallError::kTimedOut : SystemCallError::kPeerClosed;
    }

    // What the helper says is checked as anything from outside the service is: one type of the
    // registry, or nothing, for each file, and a pattern that was asked about, with no more groups
    // than a text could have.
    try {
      capnp::FlatArrayMessageReader reader(kj::arrayPtr(words.data(), size / sizeof(capnp::word)));
      auto findings = reader.getRoot<::Findings>();
      auto answered = findings.getTypes();
      if (answered.size() != paths.size()) {
        co_return SystemCallError::kBadFormat;
      }
      for (auto type : answered) {
        std::string_view named(type.cStr());
        if (!named.empty() && !registry->find(named)) {
          co_return SystemCallError::kBadFormat;
        }
        found.types.emplace_back(named);
      }
      if (text) {
        found.rule = findings.getRule();
        if ((found.rule < -1) || (found.rule >= static_cast<int>(patterns.size()))) {
          co_return SystemCallError::kBadFormat;
        }
        for (auto capture : findings.getCaptures()) {
          if (capture.size() > text->size()) {
            co_return SystemCallError::kBadFormat;
          }
          found.captures.emplace_back(capture.cStr());
        }
      }
    } catch (const std::exception &) {
      co_return SystemCallError::kBadFormat;
    }
    co_return SystemCallError::kSuccess;
  }

  // The installed applications that open URLs of `scheme`, in the order applications/ranking.h
  // gives them. See services/open.md#plumbing.
  std::vector<Ranked> rankScheme(const std::string &scheme) {
    refresh();
    return applications::rankScheme(catalog_.handlers(), choices().schemes, scheme);
  }

  // The installed applications that open files of every one of `types`, in the order
  // applications/ranking.h gives them. See services/open.md#choosing-an-application.
  std::vector<Ranked> rank(const std::vector<std::string> &types) {
    const auto *registry = this->types();
    if (!registry) {
      return {};
    }
    refresh();
    return applications::rank(catalog_.handlers(), *registry, choices().types, types);
  }

  // The person's choices, or none where they cannot be read, so the system chooses.
  static settings::opening::Choices choices() {
    settings::opening::Choices choices;
    std::string error;
    if (!settings::opening::read(choices, error)) {
      base::logWarning("Opening as the system would choose, since %s.", error.c_str());
    }
    return choices;
  }

  // The files beside `paths` that `application` declares it reads with them
  // (services/open.md#related-files), leaving out those among `paths`, each once, at most
  // kMostRelated.
  std::vector<std::string> related(const std::string &application,
                                   const std::vector<std::string> &paths) {
    std::vector<std::string> extensions;
    for (const auto &handler : catalog_.handlers()) {
      if (handler.application() == application) {
        extensions = handler.related;
        break;
      }
    }
    std::vector<std::string> found;
    for (const auto &path : paths) {
      for (auto &sibling : relatedTo(path, extensions)) {
        auto known = [&](const std::string &other) {
          return filesystem::view::same(other, sibling);
        };
        if ((found.size() < kMostRelated) && std::ranges::none_of(paths, known) &&
            std::ranges::none_of(found, known)) {
          found.push_back(std::move(sibling));
        }
      }
    }
    return found;
  }

  // Gives the running program `session`, the application `application`, to read, the files beside
  // `paths` it declares it reads with them, as `grantor` sees them when it is not zero, leaving out
  // what that program does not see. False if they could not be given.
  base::Async<bool> giveRelated(uint64_t session, const std::string &application,
                                const std::vector<std::string> &paths, uint64_t grantor,
                                uint64_t asker = 0) {
    refresh();
    auto siblings = related(application, paths);
    if (siblings.empty()) {
      co_return true;
    }
    std::vector<std::pair<std::string, bool>> files;
    for (auto &sibling : siblings) {
      files.emplace_back(std::move(sibling), false);
    }
    auto status =
        co_await widen(session, std::move(files), false, grantor, nullptr, nullptr, true, asker);
    if (status != SystemCallError::kSuccess) {
      base::logWarning("The files related to what %s was given were not given: %ld.",
                       application.c_str(), static_cast<long>(status));
    }
    co_return status == SystemCallError::kSuccess;
  }

  // The installed application `path` names, with the entry of its manifest `entry` names, or
  // with the entry it keeps for itself as `kept` when that is not empty, or null. Reads the catalog
  // for the request (refresh).
  const applications::Entry *installed(const std::string &path, const std::string &entry,
                                       const std::string &kept = {}) {
    refresh();
    for (const auto &found : catalog_.entries()) {
      if (found.path != path) {
        continue;
      }
      if (kept.empty() ? (found.kept.empty() && (entry.empty() || (found.name == entry)))
                       : (found.kept == kept)) {
        return &found;
      }
    }
    return nullptr;
  }

  // Whether a program of the system's, or one of its entries, is called `name`, which no entry an
  // application keeps may then be: a name means one thing in the launcher.
  bool systemName(const std::string &name) {
    refresh();
    // A program's name is one component of a path; anything else names no program.
    auto program =
        !name.empty() && (name.find('/') == std::string::npos) && (name != ".") && (name != "..");
    return (program && catalog_.reserved(name)) ||
           std::ranges::any_of(catalog_.entries(), [&](const applications::Entry &entry) {
             return entry.bundle.empty() && entry.kept.empty() &&
                    filesystem::sameName(entry.name, name);
           });
  }

  // Starts a program as itself and returns its process, or an invalid process with `status` saying
  // why not. An application declaring a single instance that is running is given the opening
  // instead, which sets `delivered` and returns no process (services/open.md#single-instances). One
  // given a second terminal in the remote session it was asked for from sets `attached`.
  base::Async<base::Process> open(Asked opening, SystemCallError &status, bool *delivered = nullptr,
                                  bool *attached = nullptr) {
    if (delivered) {
      *delivered = false;
    }
    // Linux runs its own programs: what it is asked to open is given to it, as a running instance's
    // opening is.
    if (opening.name == applications::kLinux) {
      status = co_await openLinux(opening);
      if (delivered) {
        *delivered = status == SystemCallError::kSuccess;
      }
      co_return base::Process();
    }
    // A Linux tool's command is run by `linux`, for which VmManager starts a guest with what was
    // approved of the tool. See services/vms.md#linux-tools.
    if (auto tool = catalog_.readLinuxTool(identityOf(opening.name))) {
      if (!opening.intent.empty()) {
        status = SystemCallError::kInvalid;
        co_return base::Process();
      }
      std::vector<std::string> arguments = {kLinuxCommand, "--tool", tool->path};
      if (!opening.arguments.empty()) {
        arguments.insert(arguments.end(), opening.arguments.begin() + 1, opening.arguments.end());
      }
      opening.name = kLinuxCommand;
      opening.arguments = std::move(arguments);
      opening.approval.reset();
    }
    auto application = identityOf(opening.name);
    auto single = opening.instance && !application.empty() && this->single(application);

    // Held until a new instance is registered, so an opening made meanwhile finds it rather than
    // starting another.
    std::optional<base::AsyncMutex::Guard> held;
    if (single) {
      held.emplace(co_await instancesLock_.lock());
      if (auto *running = instance(application)) {
        Opening given{.intent = opening.intent, .restore = opening.restore};
        if (!opening.arguments.empty()) {
          given.arguments.assign(opening.arguments.begin() + 1, opening.arguments.end());
        }
        status = co_await deliver(
            *running, given, opening.restore.empty() ? filesOf(opening.intent) : opening.held,
            opening.grantor, opening.asker, opening.requesters, opening.behind, opening.tab);
        if (status != SystemCallError::kPeerClosed) {
          if ((status != SystemCallError::kSuccess) &&
              (!opening.retried || (status != SystemCallError::kAccessDenied))) {
            base::logWarning("%s's running instance was not given what it was opened with: %ld.",
                             application.c_str(), static_cast<long>(status));
          }
          if (delivered) {
            *delivered = (status == SystemCallError::kSuccess);
          }
          co_return base::Process();
        }
        // It has ended, or stopped taking openings as it ends: another is started.
        forget(application);
      }
    }

    auto opened = co_await base::openService(executor_, "loader");
    if (!opened.ok()) {
      status = opened.status();
      co_return base::Process();
    }

    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(transport);
    transport.start();

    // What it sees whenever it is opened, as the person chose it.
    auto asked = SystemCallError::kSuccess;
    auto kept = co_await chosenFolders(application, asked);

    // And what it had open in a window it comes back to, with the files beside them it reads with
    // them.
    if (!opening.held.empty()) {
      std::vector<std::string> paths;
      for (const auto &file : opening.held) {
        kept.push_back(file);
        paths.push_back(file.first);
      }
      for (auto &sibling : related(application, paths)) {
        kept.emplace_back(std::move(sibling), false);
      }
    }

    auto request = loader.launchRequest();
    describe(request, opening, kept);

    // A program that opens no windows runs in a Terminal, as a person starting it expects, unless
    // it has openings to take, which a Terminal could not pass on.
    request.setTerminal(opening.terminal && !opening.given && opening.intent.empty() && !single);
    if (opening.given) {
      giveTerminal(request, *opening.given);
    }
    if (!opening.intent.empty() && opening.restore.empty()) {
      auto grants = request.initGrants(static_cast<unsigned>(opening.intent.files.size()));
      for (unsigned index = 0; index < grants.size(); ++index) {
        grants[index].setPath(opening.intent.files[index].path.c_str());
        grants[index].setWrite(opening.intent.files[index].write);
      }
      request.setGrantor(opening.grantor);
      request.setAsker(opening.asker);

      // And the files beside them it reads with them, where the grantor sees them.
      std::vector<std::string> paths;
      for (const auto &file : opening.intent.files) {
        paths.push_back(file.path);
      }
      auto siblings = related(application, paths);
      auto relatedGrants = request.initRelated(static_cast<unsigned>(siblings.size()));
      for (unsigned index = 0; index < relatedGrants.size(); ++index) {
        relatedGrants[index].setPath(siblings[index].c_str());
      }
    }

    // The intent, as the program's first opening. A single instance is always given the channel,
    // and its other end is kept for the openings after.
    base::Channel openings;
    if (single || !opening.intent.empty() || !opening.restore.empty()) {
      base::ChannelPair pair;
      try {
        pair = base::Channel::create();
      } catch (const std::exception &thrown) {
        transport.stop();
        status = base::errorOf(thrown);
        co_return base::Process();
      }
      Opening first{.intent = opening.intent, .restore = opening.restore};
      if (single) {
        first.asleep = co_await asleep(application);
      }
      if (auto written = writeOpening(pair.first, first); written != SystemCallError::kSuccess) {
        transport.stop();
        status = written;
        co_return base::Process();
      }
      if (single) {
        openings = std::move(pair.first);
      }
      request.initHandleIds(1).set(0, base::kIntentStartupHandle);
      request.handles.handles.emplace_back(
          base::OwnedHandle(Handle(static_cast<uint64_t>(pair.second.release()))));
    }

    auto launched = co_await request.send();
    // One in a remote session has a second terminal there in place of a Terminal's window, which
    // whoever is at the other end could not see.
    std::optional<SessionTerminal> second;
    if ((launched.status() == SystemCallError::kRemote) && attached) {
      auto asked = SystemCallError::kSuccess;
      second = co_await sessionTerminal(opening.remote, asked);
      if (!second) {
        transport.stop();
        status = asked;
        co_return base::Process();
      }
      auto again = loader.launchRequest();
      describe(again, opening, kept);
      giveTerminal(again, *second);
      launched = co_await again.send();
    }
    transport.stop();
    if (!launched.ok()) {
      status = launched.status();
      // A name that runs nothing is usually a mistyped command, which the caller reports.
      if (status == SystemCallError::kNotFound) {
        base::logInfo("%s names nothing to open.", opening.name.c_str());
      } else if (!opening.retried || (status != SystemCallError::kAccessDenied)) {
        base::logWarning("%s could not be opened: %ld.", opening.name.c_str(),
                         static_cast<long>(status));
      }
      co_return base::Process();
    }
    auto session = launched.results().getSession();
    if (single) {
      instances_.push_back({application, session, std::move(openings)});
    }
    // A program a person asked for comes forward as its window opens, or at once if it opened one
    // already. Asked before anything else is waited for, so the window seldom opens first.
    auto process = launched.handles.process.take();
    if (second) {
      *attached = true;
      (void)co_await tellTerminal(opening.remote, second->number, process);
    }
    (void)co_await allowActivation(application.empty() ? opening.name : application, session,
                                   opening.requesters, opening.behind, opening.tab);
    if (!opening.intent.files.empty() && opening.restore.empty()) {
      (void)co_await remember(application, filesOf(opening.intent));
    }
    status = SystemCallError::kSuccess;
    co_return process;
  }

  // What a launch is asked for with whatever terminal the program gets.
  template <typename Request>
  static void describe(Request &request, const Asked &opening,
                       const std::vector<std::pair<std::string, bool>> &kept) {
    request.setName(opening.name.c_str());
    if (!kept.empty()) {
      auto folders = request.initKept(static_cast<unsigned>(kept.size()));
      for (unsigned index = 0; index < folders.size(); ++index) {
        folders[index].setPath(kept[index].first.c_str());
        folders[index].setWrite(kept[index].second);
      }
    }
    auto arguments = request.initArguments(static_cast<unsigned>(opening.arguments.size()));
    for (unsigned index = 0; index < arguments.size(); ++index) {
      arguments.set(index, opening.arguments[index].c_str());
    }
    request.setOpen(true);
    if (opening.approval) {
      auto approval = request.initApproval();
      approval.setGiven(true);
      auto uses = approval.initUses(static_cast<unsigned>(opening.approval->uses.size()));
      for (unsigned index = 0; index < uses.size(); ++index) {
        uses.set(index, opening.approval->uses[index].c_str());
      }
      auto folders = approval.initFiles(static_cast<unsigned>(opening.approval->files.size()));
      for (unsigned index = 0; index < folders.size(); ++index) {
        folders[index].setPath(opening.approval->files[index].path.c_str());
        folders[index].setWrite(opening.approval->files[index].write);
      }
    }
    request.setBackground(opening.background);
    request.setRemote(opening.remote);
  }

  // Has a program started with a terminal for its three streams, whose kind its environment says.
  template <typename Request>
  static void giveTerminal(Request &request, const SessionTerminal &terminal) {
    auto &handles = request.handles;
    handles.standardInRing = terminal.pages.duplicate();
    handles.standardInRingEvent = terminal.event.duplicate();
    handles.standardOutRing = terminal.pages.duplicate();
    handles.standardOutRingEvent = terminal.event.duplicate();
    handles.standardErrorRing = terminal.pages.duplicate();
    handles.standardErrorRingEvent = terminal.event.duplicate();
    std::vector<std::string> environment;
    if (!terminal.type.empty()) {
      environment.push_back("TERM=" + terminal.type);
    }
    if (!terminal.color.empty()) {
      environment.push_back("COLORTERM=" + terminal.color);
    }
    auto entries = request.initEnvironment(static_cast<unsigned>(environment.size()));
    for (unsigned index = 0; index < entries.size(); ++index) {
      entries.set(index, environment[index].c_str());
    }
  }

  // A second terminal in the remote session `session` from the SSH server, or nothing with `status`
  // saying why.
  base::Async<std::optional<SessionTerminal>> sessionTerminal(uint64_t session,
                                                              SystemCallError &status) {
    auto opened = co_await base::openService(executor_, "ssh");
    if (!opened.ok()) {
      status = opened.status();
      co_return std::nullopt;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Ssh::kInterfaceId);
    rpc::Ssh::Client ssh(transport);
    transport.start();
    auto request = ssh.terminalRequest();
    request.setSession(session);
    auto answer = co_await request.send();
    transport.stop();
    status = answer.status();
    if (!answer.ok()) {
      co_return std::nullopt;
    }
    auto results = answer.results();
    co_return SessionTerminal{.number = results.getTerminal(),
                              .pages = answer.handles.pages.take(),
                              .event = answer.handles.event.take(),
                              .type = results.getType().cStr(),
                              .color = results.getColor().cStr()};
  }

  // Says which program has that terminal. A failure leaves it without Ctrl-C, no more.
  base::Async<bool> tellTerminal(uint64_t session, uint32_t terminal,
                                 const base::Process &process) {
    auto opened = co_await base::openService(executor_, "ssh");
    if (!opened.ok()) {
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Ssh::kInterfaceId);
    rpc::Ssh::Client ssh(transport);
    transport.start();
    auto request = ssh.programRequest();
    request.setSession(session);
    request.setTerminal(terminal);
    request.handles.process = process.duplicate();
    auto answer = co_await request.send();
    transport.stop();
    if (!answer.ok()) {
      base::logWarning("A session was not told which program has its terminal: %ld.",
                       static_cast<long>(answer.status()));
    }
    co_return answer.ok();
  }

  // Has Linux open the application the first of `opening`'s arguments after the program names, with
  // its intent (VmManager.open). The grantor must see the files.
  base::Async<SystemCallError> openLinux(const Asked &opening) {
    if (opening.arguments.size() < 2) {
      co_return SystemCallError::kNotFound;
    }
    std::vector<std::string> paths;
    for (const auto &file : opening.intent.files) {
      paths.push_back(file.path);
    }
    if (!paths.empty()) {
      std::vector<std::string> types;
      if (auto status = co_await identify(opening.grantor, opening.asker, paths, types);
          status != SystemCallError::kSuccess) {
        co_return status;
      }
    }
    auto opened = co_await base::openService(executor_, "vms");
    if (!opened.ok()) {
      co_return opened.status();
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::VmManager::kInterfaceId);
    rpc::VmManager::Client vms(transport);
    transport.start();
    auto request = vms.openRequest();
    request.setApplication(opening.arguments[1].c_str());
    request.setUrl(opening.intent.url.c_str());
    auto files = request.initFiles(static_cast<unsigned>(paths.size()));
    for (unsigned index = 0; index < files.size(); ++index) {
      files.set(index, paths[index].c_str());
    }
    request.setAsker(opening.requesters.empty() ? 0 : opening.requesters.front());
    request.setBehind(opening.behind);
    request.setRemote(opening.remote != 0);
    auto answer = co_await request.send();
    transport.stop();
    co_return answer.ok() ? static_cast<SystemCallError>(answer.results().getStatus())
                          : answer.status();
  }

  // Has Linux bring back the window of `application`'s, named as the compositor names one, whose
  // restore id is `id` (VmManager.restore).
  base::Async<SystemCallError> restoreLinux(const std::string &application, const std::string &id) {
    auto guest = applications::programOf(application);
    auto entry = application.substr(
        std::min(guest.size() + applications::kEntrySeparator.size(), application.size()));
    if (guest.starts_with(applications::kIsolatedLinux)) {
      guest.erase(0, applications::kIsolatedLinux.size());
    } else if (applications::isLinux(guest)) {
      guest.clear();
    }
    auto opened = co_await base::openService(executor_, "vms");
    if (!opened.ok()) {
      co_return opened.status();
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::VmManager::kInterfaceId);
    rpc::VmManager::Client vms(transport);
    transport.start();
    auto request = vms.restoreRequest();
    request.setGuest(guest.c_str());
    request.setWindow(id.c_str());
    // A window without an entry has the name its program gave it there.
    refresh();
    const auto *kept = catalog_.forProgram(application);
    request.setApplication(kept && !kept->kept.empty() ? entry.c_str() : "");
    auto answer = co_await request.send();
    transport.stop();
    co_return answer.ok() ? static_cast<SystemCallError>(answer.results().getStatus())
                          : answer.status();
  }

  // The tunnel provider installed at `path`, or null, from the catalog as it is now.
  const applications::TunnelProvider *tunnelProvider(const std::string &path) {
    refresh();
    auto found = std::ranges::find_if(catalog_.tunnels(), [&](const auto &provider) {
      return filesystem::sameName(provider.path, path);
    });
    return (found == catalog_.tunnels().end()) ? nullptr : &*found;
  }

  // Starts a tunnel provider, once any this started before has ended, and returns its process, or
  // an invalid process with `status` saying why not.
  base::Async<base::Process> openTunnel(Asked opening, SystemCallError &status) {
    auto path = opening.name;
    if (auto earlier = tunnels_.extract(path)) {
      long code = 0;
      if (!earlier.mapped().tryExitCode(&code)) {
        base::logInfo("%s is ended, to be started again.", path.c_str());
        (void)base::processTerminate(earlier.mapped().handle(),
                                     signalledExitCode(kSignalNumberKill));
        (void)co_await base::Awaitable(executor_, earlier.mapped().handle());
      }
    }
    auto process = co_await open(std::move(opening), status);
    if (process.valid()) {
      try {
        tunnels_.insert_or_assign(
            path, process.duplicate(ProcessRights::kObserve | ProcessRights::kTerminate));
      } catch (const std::exception &thrown) {
        base::logWarning("%s could not be kept hold of: %s.", path.c_str(), thrown.what());
      }
    }
    co_return process;
  }

  // Whether the application declares a single instance (services/open.md#single-instances), by the
  // catalog as this request read it (refresh).
  bool single(const std::string &application) { return catalog_.single(application); }

  // The same for a program claiming its instance, from its own manifest as it is now
  // (Catalog::readSingle) rather than every bundle's: every program that opens a window claims, as
  // its first window opens.
  bool declaresSingle(const std::string &application) { return catalog_.readSingle(application); }

  // Reads the catalog again, so that what a request finds includes a bundle installed, replaced or
  // removed before it was made; the system's manifests are read once, since the system volume is
  // sealed. Once a request: by the lookup that starts its use of the catalog (installed, rank,
  // rankScheme, giveRelated) or by the request itself, and not by those that follow it in the same
  // request (installedProgram, related, single), so opening a bundle reads every bundle's manifest
  // once rather than at each step. A claim reads only the claiming application's
  // (declaresSingle).
  void refresh() { catalog_.read(); }

  // Makes the running program `session`, the application `application`, its instance, setting
  // `openings` to the end its openings arrive on; or gives `opening` to the instance already
  // running, its files as `session` sees them, setting `delivered`. With `rejoin`, nothing is
  // delivered, and an instance already running is kBusy. kExists when `session` holds the instance
  // already. See Open.claim.
  base::Async<SystemCallError> claim(uint64_t session, const std::string &application,
                                     const Opening &opening, bool rejoin, base::Channel &openings,
                                     bool &delivered) {
    delivered = false;
    auto held = co_await instancesLock_.lock();
    if (auto *running = instance(application)) {
      if ((running->session == session) && (running->openings.peerId() != 0)) {
        // It holds the instance already, as a program reading the openings it was started with
        // does when its window library joins too; the openings stay where they are.
        co_return SystemCallError::kExists;
      }
      if (running->session == session) {
        // It closed its openings and claims again: it is given a new channel below.
        forget(application);
      } else if (rejoin && (running->openings.peerId() != 0)) {
        co_return SystemCallError::kBusy;
      } else if (!rejoin) {
        auto status = co_await deliver(*running, opening, filesOf(opening.intent), session, 0,
                                       {session}, false, false);
        if (status != SystemCallError::kPeerClosed) {
          delivered = (status == SystemCallError::kSuccess);
          co_return status;
        }
        forget(application);
      } else {
        forget(application);
      }
    }

    base::ChannelPair pair;
    try {
      pair = base::Channel::create();
    } catch (const std::exception &thrown) {
      co_return base::errorOf(thrown);
    }
    instances_.push_back({application, session, std::move(pair.first)});
    openings = std::move(pair.second);
    co_return SystemCallError::kSuccess;
  }

  // The application `name` opens, as the Loader names it to its services: an installed bundle's
  // program by its path, a system program by its name. Empty for anything else.
  std::string identityOf(const std::string &name) {
    if (auto bundle = installedProgram(name); !bundle.empty()) {
      return bundle;
    }
    if (!name.starts_with('/')) {
      return systemProgram(name) ? name : std::string();
    }
    if (name.starts_with(kSystemApplications) &&
        (name.find('/', kSystemApplications.size()) == std::string::npos)) {
      return name.substr(kSystemApplications.size());
    }
    return {};
  }

  // Whether a folder may be chosen for `application`, named as the Loader names an application to
  // its services: a system program by its name, or an installed bundle's program by its path. Linux
  // and its isolated guests are named as a bundle's program and have no manifest.
  bool takesFolders(const std::string &application) {
    if (applications::isLinux(application)) {
      return true;
    }
    if (!application.starts_with('/')) {
      return !application.empty() && (application.find('/') == std::string::npos) &&
             systemProgram(application);
    }
    return filesystem::sameName(installedProgram(application), application);
  }

  // Whether `application` runs in a Linux guest: Linux, an isolated guest or a Linux tool.
  bool inLinux(const std::string &application) {
    return applications::isLinux(application) || catalog_.readLinuxTool(application);
  }

  // The installed application a sleeping window is for, named as Catalog::forProgram names one: the
  // entry it keeps for itself, or its first, or null. Reads the catalog for the request (refresh).
  const applications::Entry *installedFor(const std::string &application) {
    refresh();
    return catalog_.forProgram(application);
  }

  // The ids of the windows of `application`, which is not running, that are asleep: those something
  // is kept for.
  base::Async<std::vector<std::string>> asleep(std::string application) {
    std::vector<std::string> ids;
    auto status = SystemCallError::kSuccess;
    auto connection = co_await policy(status);
    if (!connection) {
      base::logWarning("Which windows of %s are asleep could not be read: %ld.",
                       application.c_str(), static_cast<long>(status));
      co_return ids;
    }
    auto request = connection->policy.windowsRequest();
    request.setApplication(application.c_str());
    if (auto answer = co_await request.send(); answer.ok()) {
      for (auto id : answer.results().getIds()) {
        ids.emplace_back(id.cStr());
      }
    }
    co_return ids;
  }

  // Sets what `opening` comes back to the window it names with: what its application kept for the
  // window, and of the files in it, those on its recent documents, which it was given before. False
  // where it kept nothing.
  base::Async<bool> recall(const std::string &application, Asked &opening) {
    auto status = SystemCallError::kSuccess;
    auto connection = co_await policy(status);
    if (!connection) {
      base::logWarning("What a window of %s held could not be read: %ld.", application.c_str(),
                       static_cast<long>(status));
      co_return false;
    }
    auto request = connection->policy.windowRequest();
    request.setApplication(application.c_str());
    request.setId(opening.restore.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      co_return false;
    }
    auto kept = window::read(answer.results().getRestore());
    opening.arguments.insert(opening.arguments.end(), kept.arguments.begin(), kept.arguments.end());
    opening.intent.url = kept.url;
    if (kept.files.empty()) {
      co_return true;
    }
    auto recentRequest = connection->policy.recentRequest();
    recentRequest.setApplication(application.c_str());
    auto recent = co_await recentRequest.send();
    for (const auto &file : kept.files) {
      auto &opened =
          opening.intent.files.emplace_back(IntentFile{file.path, false, file.line, file.column});
      if (!recent.ok()) {
        continue;
      }
      for (auto given : recent.results().getFiles()) {
        if (filesystem::view::same(given.getPath().cStr(), file.path)) {
          opened.write = given.getWrite();
          opening.held.emplace_back(file.path, opened.write);
          break;
        }
      }
    }
    co_return true;
  }

  // The folders a person chose for `application`, each a path and whether it may be changed, as
  // the Policy service keeps them; none, with `status` set, if it could not be asked.
  base::Async<std::vector<std::pair<std::string, bool>>>
  chosenFolders(const std::string &application, SystemCallError &status) {
    std::vector<std::pair<std::string, bool>> found;
    if (!applications::keptFor(application)) {
      co_return found;
    }
    auto connection = co_await policy(status);
    if (!connection) {
      base::logWarning("The folders chosen for %s could not be read: %ld.", application.c_str(),
                       static_cast<long>(status));
      co_return found;
    }
    auto request = connection->policy.foldersRequest();
    request.setApplication(application.c_str());
    auto answer = co_await request.send();
    status = answer.status();
    if (answer.ok()) {
      for (auto folder : answer.results().getFolders()) {
        found.emplace_back(folder.getPath().cStr(), folder.getWrite());
      }
    }
    co_return found;
  }

private:
  // A single-instance application's running instance: its session, and the end of the channel its
  // openings are written to, whose reader it is. See services/open.md#single-instances.
  struct Running {
    std::string application;
    uint64_t session = 0;
    base::Channel openings;
  };

  // The running instance of `application`, or null. Only while instancesLock_ is held, since the
  // list changes under it.
  Running *instance(const std::string &application) {
    auto found = std::ranges::find_if(instances_, [&](const Running &running) {
      return application.starts_with('/') ? running.application == application
                                          : filesystem::sameName(running.application, application);
    });
    return (found == instances_.end()) ? nullptr : &*found;
  }

  void forget(const std::string &application) {
    std::erase_if(instances_, [&](const Running &running) {
      return application.starts_with('/') ? running.application == application
                                          : filesystem::sameName(running.application, application);
    });
  }

  // An intent's files, each its path and whether it may be changed.
  static std::vector<std::pair<std::string, bool>> filesOf(const Intent &intent) {
    std::vector<std::pair<std::string, bool>> files;
    for (const auto &file : intent.files) {
      files.emplace_back(file.path, file.write);
    }
    return files;
  }

  // Gives the running instance an opening: first `files`, each a path and whether it may be
  // changed, as `grantor` sees them when it is not zero, for `asker`, with the files beside them it
  // declares it reads with them; then it lets the instance bring a window forward as
  // allowActivation does, and writes the opening itself. kPeerClosed when it has ended, crashed or
  // stopped taking openings, so another is to be started; kBusy when it has left too many unread.
  base::Async<SystemCallError> deliver(Running &running, const Opening &opening,
                                       std::vector<std::pair<std::string, bool>> files,
                                       uint64_t grantor, uint64_t asker,
                                       const std::vector<uint64_t> &requesters, bool behind,
                                       bool tab) {
    if ((running.openings.peerId() == 0) || co_await crashed(running.session)) {
      co_return SystemCallError::kPeerClosed;
    }
    // The list changes only under the lock, which the caller holds throughout, so `running` stays.
    std::vector<std::string> paths;
    for (const auto &file : files) {
      paths.push_back(file.first);
    }
    if (!files.empty()) {
      auto status =
          co_await widen(running.session, files, false, grantor, nullptr, nullptr, false, asker);
      if (status == SystemCallError::kNotFound) {
        co_return SystemCallError::kPeerClosed;
      }
      if (status != SystemCallError::kSuccess) {
        co_return status;
      }
      (void)co_await giveRelated(running.session, running.application, paths, grantor, asker);
    }

    // Allowed first, so an instance quick to bring its window forward as it reads the opening is
    // not refused.
    (void)co_await allowActivation(running.application, running.session, requesters, behind, tab);
    auto status = writeOpening(running.openings, opening);
    if (status == SystemCallError::kNotReady) {
      base::logWarning("%s's running instance has left its openings unread.",
                       running.application.c_str());
      co_return SystemCallError::kBusy;
    }
    if (status != SystemCallError::kSuccess) {
      co_return status;
    }
    if (!files.empty() && opening.restore.empty()) {
      (void)co_await remember(running.application, files);
    }
    co_return SystemCallError::kSuccess;
  }

  // Whether a program crashed. One held for a debugger, which would read nothing it was given, has
  // ended once this answers.
  base::Async<bool> crashed(uint64_t session) {
    auto opened = co_await base::openService(executor_, "crashreporter");
    if (!opened.ok()) {
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::CrashReporter::kInterfaceId);
    rpc::CrashReporter::Client reporter(transport);
    transport.start();
    auto request = reporter.letGoRequest();
    request.setSession(session);
    auto answer = co_await request.send();
    transport.stop();
    co_return answer.ok() && answer.results().getCrashed();
  }

  // Lets a program it opened, or the running instance given an opening, bring one of its windows
  // forward, as a person opening it expects, when one of `requesters` is a program a person is
  // using (services/windows.md, Activation). One that cannot still runs, or has its opening. With
  // `behind`, it goes to the workspace lent to one of them instead, if any is, and with `tab`, in
  // the stack of the window that program is used in.
  base::Async<bool> allowActivation(std::string application, uint64_t session,
                                    std::vector<uint64_t> requesters, bool behind, bool tab) {
    if (requesters.empty()) {
      co_return false;
    }
    auto opened = co_await base::openService(executor_, "windows");
    if (!opened.ok()) {
      base::logWarning(
          "%s may not bring its window forward, as the compositor is unavailable: %ld.",
          application.c_str(), static_cast<long>(opened.status()));
      co_return false;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(),
                                rpc::Compositor::kInterfaceId);
    rpc::Compositor::Client compositor(transport);
    transport.start();
    auto status = SystemCallError::kNotReady;
    for (auto requester : requesters) {
      auto request = compositor.allowActivationRequest();
      request.setSession(session);
      request.setAsker(requester);
      request.setBehind(behind);
      request.setTab(tab);
      status = (co_await request.send()).status();
      if (status != SystemCallError::kNotReady) {
        break;
      }
    }
    transport.stop();
    if (status == SystemCallError::kNotReady) {
      // Routine: the program that asked is not one a person is using, so what opens stays behind.
      base::logDebug("%s opens without coming forward.", application.c_str());
    } else if (status != SystemCallError::kSuccess) {
      base::logWarning("%s may not bring its window forward: %ld.", application.c_str(),
                       static_cast<long>(status));
    }
    co_return status == SystemCallError::kSuccess;
  }

  bool readRegistry() {
    const int descriptor = ::open(applications::kTypesPath, O_RDONLY);
    if (descriptor < 0) {
      return false;
    }
    char buffer[4096];
    for (;;) {
      auto count = ::read(descriptor, buffer, sizeof(buffer));
      if (count <= 0) {
        ::close(descriptor);
        return count == 0;
      }
      registry_.append(buffer, static_cast<size_t>(count));
    }
  }

  base::Executor &executor_;
  applications::Catalog catalog_;

  // The tunnel providers started, each by its program's path, running or not.
  std::map<std::string, base::Process> tunnels_;

  bool typesRead_ = false;
  std::string registry_;
  applications::Types types_;
  Look look_;

  // The running instances of single-instance applications, and the lock held while one is found,
  // started or given an opening, so that an opening made while the first starts it finds it rather
  // than starting another.
  std::vector<Running> instances_;
  base::AsyncMutex instancesLock_;
};

// A URL's scheme in lower case, or empty for one without a valid scheme.
std::string schemeOf(std::string_view url) {
  auto colon = url.find(':');
  std::string scheme;
  for (auto character : url.substr(0, (colon == std::string_view::npos) ? 0 : colon)) {
    scheme.push_back(((character >= 'A') && (character <= 'Z'))
                         ? static_cast<char>(character + ('a' - 'A'))
                         : character);
  }
  return applications::isScheme(scheme) ? scheme : std::string();
}

// The scheme of a URL Open.url and Open.urlHandlers take, or empty for one they refuse: one with
// no scheme, longer than an intent carries or holding a control character.
std::string urlScheme(std::string_view url) {
  if ((url.size() > Intent::kMaximumUrl) || std::ranges::any_of(url, [](char character) {
        auto byte = static_cast<unsigned char>(character);
        return (byte < 0x20) || (byte == 0x7f);
      })) {
    return {};
  }
  return schemeOf(url);
}

// Makes `opening` start the application `handler` is: its program, given the arguments of the entry
// it keeps, for an entry's handler, before the intent (services/open.md#kept-entries).
void openWith(Asked &opening, const applications::Handler &handler) {
  opening.name = handler.path;
  opening.arguments.push_back(handler.program);
  opening.arguments.insert(opening.arguments.end(), handler.arguments.begin(),
                           handler.arguments.end());
}

// Whether an intent is within the bounds one may carry, with paths a view could hold.
bool checkIntent(const Intent &intent) {
  if ((intent.url.size() > Intent::kMaximumUrl) || (intent.files.size() > Intent::kMaximumFiles)) {
    return false;
  }
  return std::ranges::all_of(
      intent.files, [](const IntentFile &file) { return filesystem::view::checkPath(file.path); });
}

// One caller's connection, which knows who the caller is from what the Loader said as it connected.
class Connection final : public rpc::Open::Service {
public:
  // `requesters` are the session's own and those of the programs that launched it, nearest first.
  Connection(Broker &broker, uint64_t session, std::vector<uint64_t> requesters,
             std::string application, bool kept, bool mayCommand, bool mayGive, bool mayFolders,
             bool mayEntries, bool mayTunnel, bool mayRestore, bool mayLinux, bool mayRemote,
             uint64_t remote)
      : broker_(broker), session_(session), requesters_(std::move(requesters)),
        application_(std::move(application)), kept_(kept), mayCommand_(mayCommand),
        mayGive_(mayGive), mayFolders_(mayFolders), mayEntries_(mayEntries), mayTunnel_(mayTunnel),
        mayRestore_(mayRestore), mayLinux_(mayLinux), mayRemote_(mayRemote), remote_(remote) {}

  base::rpc::Handled application(ApplicationContext context) override {
    std::string path = context.params().getPath().cStr();
    std::string name = context.params().getEntry().cStr();
    std::string kept = context.params().getKept().cStr();

    Asked opening;
    opening.requesters = requesters_;
    opening.remote = remote_;
    opening.behind = context.params().getBehind();
    opening.grantor = session_;
    auto given = context.params().getIntent();
    opening.intent.url = given.getUrl().cStr();
    opening.intent.type = given.getType().cStr();
    for (auto file : given.getFiles()) {
      opening.intent.files.push_back(
          {file.getPath().cStr(), file.getWrite(), file.getLine(), file.getColumn()});
    }
    if (!checkIntent(opening.intent)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    const auto *entry = broker_.installed(path, name, kept);
    if (!entry) {
      const auto &asked = kept.empty() ? name : kept;
      base::logWarning("%s asked to open %s, which is not an installed application%s%s.",
                       application_.c_str(), path.c_str(),
                       asked.empty() ? "" : (kept.empty() ? " with the entry " : " keeping "),
                       asked.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    opening.name = entry->path;
    opening.arguments.push_back(entry->program);
    if (!name.empty() || !kept.empty()) {
      opening.arguments.insert(opening.arguments.end(), entry->arguments.begin(),
                               entry->arguments.end());
    }
    if (auto status = co_await approve(opening); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    auto status = SystemCallError::kSuccess;
    auto delivered = false;
    auto attached = false;
    auto process = co_await broker_.open(std::move(opening), status, &delivered, &attached);
    if (!process.valid() && !delivered) {
      context.fail(status);
      co_return;
    }
    context.results().setAttached(attached);
    reply(context, process, delivered);
    co_return;
  }

  base::rpc::Handled handlers(HandlersContext context) override {
    std::vector<std::string> paths;
    for (auto file : context.params().getFiles()) {
      paths.emplace_back(file.cStr());
    }
    std::vector<std::string> types;
    if (auto status = co_await typesOf(paths, types); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    // Nothing waits between ranking and replying, so the catalog the ranking points into stays as
    // it is.
    const auto *registry = broker_.types();
    auto common = registry->common(types);
    auto ranked = broker_.rank(types);
    auto results = context.results();
    auto listed = results.initTypes(static_cast<unsigned>(types.size()));
    for (unsigned index = 0; index < listed.size(); ++index) {
      listed.set(index, types[index].c_str());
    }
    results.setType(common.c_str());
    results.setDescription(registry->find(common)->description.c_str());
    auto handlers = results.initHandlers(static_cast<unsigned>(ranked.size()));
    for (unsigned index = 0; index < handlers.size(); ++index) {
      handlers[index].setApplication(ranked[index].handler->application().c_str());
      handlers[index].setName(ranked[index].handler->name.c_str());
      handlers[index].setChosen(ranked[index].chosen);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled files(FilesContext context) override {
    Asked opening;
    opening.requesters = requesters_;
    opening.remote = remote_;
    opening.grantor = session_;
    opening.tab = context.params().getTab();
    std::vector<std::string> paths;
    for (auto file : context.params().getFiles()) {
      paths.emplace_back(file.getPath().cStr());
      opening.intent.files.push_back(
          {paths.back(), file.getWrite(), file.getLine(), file.getColumn()});
    }
    std::string wanted = context.params().getApplication().cStr();
    std::vector<std::string> types;
    if (auto status = co_await typesOf(paths, types); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    const applications::Handler *handler = nullptr;
    for (const auto &candidate : broker_.rank(types)) {
      if (wanted.empty() || (candidate.handler->application() == wanted)) {
        handler = candidate.handler;
        break;
      }
    }
    if (!handler) {
      base::logInfo("%s asked to open %s%s, which %s.", application_.c_str(), paths.front().c_str(),
                    (paths.size() > 1) ? " and others" : "",
                    wanted.empty() ? "no installed application opens"
                                   : (wanted + " does not open").c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    std::string chosen = handler->application();
    openWith(opening, *handler);
    opening.intent.type = (types.size() == 1) ? types.front() : broker_.types()->common(types);
    if (auto status = co_await approve(opening); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    auto status = SystemCallError::kSuccess;
    auto delivered = false;
    auto process = co_await broker_.open(std::move(opening), status, &delivered);
    if (!process.valid() && !delivered) {
      context.fail(status);
      co_return;
    }
    context.results().setApplication(chosen.c_str());
    reply(context, process, delivered);
    co_return;
  }

  // Plumbing: the first rule whose pattern matches the text makes a URL or a file of it, which the
  // application chosen for it opens. The text is matched by the helper, and the file's type found
  // by it, as for any file. See services/open.md#plumbing.
  base::rpc::Handled plumb(PlumbContext context) override {
    std::string_view given(context.params().getText().cStr());
    auto space = [](char character) {
      return (character == ' ') || (character == '\t') || (character == '\n') ||
             (character == '\r');
    };
    while (!given.empty() && space(given.front())) {
      given.remove_prefix(1);
    }
    while (!given.empty() && space(given.back())) {
      given.remove_suffix(1);
    }
    std::string text(given);
    std::string folder = context.params().getFolder().cStr();
    auto program = context.params().getProgram();
    if (text.empty() || (text.size() > kMaximumPlumb) ||
        std::ranges::any_of(text,
                            [](char character) {
                              auto byte = static_cast<unsigned char>(character);
                              return (byte < 0x20) || (byte == 0x7f);
                            }) ||
        (!folder.empty() && !filesystem::view::checkPath(folder))) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    std::vector<settings::opening::Rule> rules;
    std::vector<std::string> problems;
    std::string error;
    if (!settings::opening::rules(rules, problems, error)) {
      base::logWarning("Nothing is plumbed, since %s.", error.c_str());
    }
    for (const auto &problem : problems) {
      base::logWarning("Plumbing leaves out a rule: %s.", problem.c_str());
    }
    std::vector<std::string> patterns;
    for (const auto &rule : rules) {
      patterns.push_back(rule.pattern);
    }
    auto matched = -1;
    std::vector<std::string> captures;
    if (!patterns.empty()) {
      if (auto status = co_await broker_.match(text, patterns, matched, captures);
          status != SystemCallError::kSuccess) {
        base::logWarning("The plumbing rules could not be matched: %ld.",
                         static_cast<long>(status));
        context.fail(status);
        co_return;
      }
    }
    if (matched < 0) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    const auto &rule = rules[static_cast<size_t>(matched)];

    Asked opening;
    opening.requesters = requesters_;
    opening.remote = remote_;
    std::string chosen;
    auto results = context.results();
    if (!rule.url.empty()) {
      auto url = settings::opening::expand(rule.url, captures);
      auto scheme = schemeOf(url);
      auto ranked = !scheme.empty() && (url.size() <= Intent::kMaximumUrl)
                        ? broker_.rankScheme(scheme)
                        : std::vector<Ranked>{};
      if (ranked.empty()) {
        base::logInfo("%s plumbed %s by the rule %s, which nothing installed opens.",
                      application_.c_str(), url.c_str(), rule.name.c_str());
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      chosen = ranked.front().handler->application();
      openWith(opening, *ranked.front().handler);
      opening.intent.url = url;
      results.setUrl(url.c_str());
    } else {
      auto file = settings::opening::expand(rule.file, captures);
      if (!file.starts_with('/')) {
        if (folder.empty()) {
          context.fail(SystemCallError::kNotFound);
          co_return;
        }
        file = folder + "/" + file;
      }
      file = ui::files::normalize(file);
      auto number = [&](const std::string &written) {
        auto expanded = settings::opening::expand(written, captures);
        uint32_t value = 0;
        for (auto character : expanded) {
          if ((character < '0') || (character > '9') || (value > 100'000'000)) {
            return uint32_t(0);
          }
          value = value * 10 + static_cast<uint32_t>(character - '0');
        }
        return value;
      };

      // The file is the program's, when the caller names one it launched.
      std::vector<std::string> types;
      if (auto status = co_await typesOf({file}, types, program);
          status != SystemCallError::kSuccess) {
        context.fail(status);
        co_return;
      }
      auto ranked = broker_.rank(types);
      if (ranked.empty()) {
        base::logInfo("%s plumbed %s, which no installed application opens.", application_.c_str(),
                      file.c_str());
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
      chosen = ranked.front().handler->application();
      openWith(opening, *ranked.front().handler);
      opening.grantor = program ? program : session_;
      opening.asker = program ? session_ : 0;
      opening.intent.type = types.front();
      opening.intent.files.push_back({file, true, number(rule.line), number(rule.column)});
      results.setFile(file.c_str());
    }

    if (auto status = co_await approve(opening); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    // A file is given to write where its owner may write it, and to read where it may only read it,
    // which the Loader alone knows: a refusal of the first is a file seen only to read.
    auto status = SystemCallError::kSuccess;
    auto delivered = false;
    auto retry = opening;
    opening.retried = !opening.intent.files.empty();
    auto process = co_await broker_.open(std::move(opening), status, &delivered);
    if (!process.valid() && !delivered && (status == SystemCallError::kAccessDenied) &&
        !retry.intent.files.empty()) {
      retry.intent.files.front().write = false;
      process = co_await broker_.open(std::move(retry), status, &delivered);
    }
    if (!process.valid() && !delivered) {
      context.fail(status);
      co_return;
    }
    results.setApplication(chosen.c_str());
    reply(context, process, delivered);
    co_return;
  }

  // A URL opened by its scheme alone, as plumbing opens one a rule made. See Open.url.
  base::rpc::Handled url(UrlContext context) override {
    std::string url = context.params().getUrl().cStr();
    auto scheme = urlScheme(url);
    if (scheme.empty()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto ranked = broker_.rankScheme(scheme);
    if (ranked.empty()) {
      base::logInfo("%s asked to open %s, which nothing installed opens.", application_.c_str(),
                    url.c_str());
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    Asked opening;
    opening.requesters = requesters_;
    opening.remote = remote_;
    opening.grantor = session_;
    std::string chosen = ranked.front().handler->application();
    openWith(opening, *ranked.front().handler);
    opening.intent.url = url;
    if (auto status = co_await approve(opening); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    auto status = SystemCallError::kSuccess;
    auto delivered = false;
    auto process = co_await broker_.open(std::move(opening), status, &delivered);
    if (!process.valid() && !delivered) {
      context.fail(status);
      co_return;
    }
    context.results().setApplication(chosen.c_str());
    reply(context, process, delivered);
    co_return;
  }

  // The applications Open.url would choose among, in its order. See Open.urlHandlers.
  base::rpc::Handled urlHandlers(UrlHandlersContext context) override {
    auto scheme = urlScheme(context.params().getUrl().cStr());
    if (scheme.empty()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    // Nothing waits between ranking and replying, so the catalog the ranking points into stays as
    // it is.
    auto ranked = broker_.rankScheme(scheme);
    auto handlers = context.results().initHandlers(static_cast<unsigned>(ranked.size()));
    for (unsigned index = 0; index < handlers.size(); ++index) {
      handlers[index].setApplication(ranked[index].handler->application().c_str());
      handlers[index].setName(ranked[index].handler->name.c_str());
      handlers[index].setChosen(ranked[index].chosen);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled remoteCommand(RemoteCommandContext context) override {
    if (!mayRemote_) {
      base::logWarning("%s asked to run a remote client's command without open:remote.",
                       application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    Asked opening;
    opening.requesters = requesters_;
    opening.remote = context.params().getSession();
    for (auto argument : context.params().getArguments()) {
      opening.arguments.emplace_back(argument.cStr());
    }
    if (!opening.remote || opening.arguments.empty() || opening.arguments.front().empty()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    opening.name = opening.arguments.front();
    opening.given = std::make_shared<SessionTerminal>(
        SessionTerminal{.pages = context.paramHandles.pages.take(),
                        .event = context.paramHandles.event.take(),
                        .type = context.params().getType().cStr(),
                        .color = context.params().getColor().cStr()});
    // As for `command`.
    opening.instance = false;
    broker_.refresh();
    if (auto status = co_await approve(opening); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    auto status = SystemCallError::kSuccess;
    auto process = co_await broker_.open(std::move(opening), status);
    if (!process.valid()) {
      context.fail(status);
      co_return;
    }
    reply(context, process, ProcessRights::kAttention | ProcessRights::kDuplicate);
    co_return;
  }

  base::rpc::Handled command(CommandContext context) override {
    if (!mayCommand_) {
      base::logWarning("%s asked to run a command without open:command.", application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    Asked opening;
    opening.requesters = requesters_;
    opening.remote = remote_;
    for (auto argument : context.params().getArguments()) {
      opening.arguments.emplace_back(argument.cStr());
    }
    if (opening.arguments.empty() || opening.arguments.front().empty()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    opening.name = opening.arguments.front();
    opening.terminal = context.params().getTerminal();
    // Only the program knows what its arguments mean, so one declaring a single instance claims it
    // as it starts rather than being given them here.
    opening.instance = false;
    broker_.refresh();
    if (auto status = co_await approve(opening); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    auto status = SystemCallError::kSuccess;
    auto process = co_await broker_.open(std::move(opening), status);
    if (!process.valid()) {
      context.fail(status);
      co_return;
    }

    reply(context, process);
    co_return;
  }

  // The powerbox: a file dialog in a dialog of the caller's window, and the file chosen given to
  // the caller as it is answered. See services/open.md#the-powerbox.
  base::rpc::Handled choose(ChooseContext context) override {
    auto window = context.paramHandles.dialog.take();
    if (!window.valid() || application_.empty()) {
      context.fail(window.valid() ? SystemCallError::kAccessDenied : SystemCallError::kInvalid);
      co_return;
    }

    ui::files::FileDialog::Request request;
    auto save = context.params().getMode() == ::DialogMode::SAVE;
    auto folder = context.params().getMode() == ::DialogMode::FOLDER;
    auto write = folder && context.params().getWrite();

    // A folder chosen for another application, as the Privacy page asks, is kept for it alone.
    std::string other = context.params().getApplication().cStr();
    if (!other.empty()) {
      if (!mayFolders_) {
        base::logWarning("%s asked to choose a folder for %s without open:folders.",
                         application_.c_str(), other.c_str());
        context.fail(SystemCallError::kAccessDenied);
        co_return;
      }
      if (!folder || !broker_.takesFolders(other)) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
    }
    const auto &owner = other.empty() ? application_ : other;
    const auto ownerKept = other.empty() ? kept_ : true;

    // A file on a boot partition is given to save only once the person allows it on the trusted
    // path, and only to a program a file given widens: one that sees the whole namespace is refused
    // it in the dialog, as a folder there is to change. A folder is refused for what it holds of a
    // snapshot of the user volume too. Without the mount table nothing is given, since a file on a
    // boot partition given as chosen could be written. See services/open.md#the-powerbox.
    GuardedMounts mounts;
    auto whole = false;
    if (save || folder) {
      auto listed = co_await broker_.guardedMounts();
      if (!listed) {
        base::logWarning("%s was shown no file dialog: the mount table could not be read.",
                         application_.c_str());
        context.fail(SystemCallError::kUnexpected);
        co_return;
      }
      mounts = std::move(*listed);
      whole = save && !mounts.boots.empty() && co_await broker_.seesWhole(session_);
    }

    request.mode = save     ? ui::files::FileDialog::Mode::Save
                   : folder ? ui::files::FileDialog::Mode::Folder
                            : ui::files::FileDialog::Mode::Open;
    request.title = context.params().getTitle().cStr();
    request.path = context.params().getPath().cStr();
    request.name = context.params().getName().cStr();
    if (save) {
      request.check = [boots = mounts.boots, whole](const std::string &path) {
        const auto *boot = bootMountOf(boots, path);
        if (!boot) {
          return checkSaving(path);
        }
        ui::files::FileDialog::Check check;
        if (whole) {
          check.refused = ui::files::leaf(path) + " is on " + boot->label +
                          ", a boot partition this program may not change.";
        }
        return check;
      };
    }
    // VmManager knows the folders of Linux's guests by where they are, so one chosen for one, or by
    // a program in it, is checked and kept with its links followed.
    auto forLinux = broker_.inLinux(owner);
    if (folder) {
      request.check = [mounts, write, forLinux](const std::string &path) {
        return checkFolder(mounts, forLinux ? resolvedFolder(path) : path, write);
      };
      request.note = folderNote(owner, ownerKept, write);
    }
    for (auto filter : context.params().getFilters()) {
      auto &kept = request.filters.emplace_back();
      kept.name = filter.getName().cStr();
      for (auto extension : filter.getExtensions()) {
        kept.extensions.emplace_back(extension.cStr());
      }
    }

    // Stopped if the caller goes while it is shown.
    auto chooser =
        std::make_unique<Chooser>(broker_.executor(), broker_.look(), std::move(request));
    choosers_.push_back(chooser.get());
    if (ended_) {
      chooser->stop();
    }
    auto chosen = co_await chooser->run(std::move(window));
    std::erase(choosers_, chooser.get());
    chooser.reset();
    if (!chosen) {
      context.fail(SystemCallError::kCanceled);
      co_return;
    }

    // Read again, since a boot partition or a snapshot may have been mounted while the dialog was
    // shown.
    std::optional<BootMount> boot;
    if (save || folder) {
      auto now = co_await broker_.guardedMounts();
      if (!now) {
        base::logWarning("%s was not given %s: the mount table could not be read.",
                         application_.c_str(), chosen->c_str());
        context.fail(SystemCallError::kUnexpected);
        co_return;
      }
      if (folder) {
        auto path = forLinux ? resolvedFolder(*chosen) : *chosen;
        if (auto check = checkFolder(*now, path, write); !check.refused.empty()) {
          base::logWarning("%s was not given %s. %s", owner.c_str(), path.c_str(),
                           check.refused.c_str());
          context.fail(SystemCallError::kAccessDenied);
          co_return;
        }
        co_await chooseFolder(context, path, write, other);
        co_return;
      }
      if (const auto *found = bootMountOf(now->boots, *chosen)) {
        boot = *found;
      }
    }
    if (boot && !co_await broker_.allowBootFile(application_, *chosen, boot->label)) {
      base::logInfo("%s was not given %s to save: the person did not allow it.",
                    application_.c_str(), chosen->c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    if (auto status = co_await broker_.widen(session_, *chosen, save, save);
        status != SystemCallError::kSuccess) {
      base::logWarning("%s could not be given %s: %ld.", application_.c_str(), chosen->c_str(),
                       static_cast<long>(status));
      context.fail(status);
      co_return;
    }

    // The home directory's configuration and a boot file are given to save only while the person
    // who chose them is there to, so they are kept for no later run.
    std::string_view reader;
    if (!(save && (boot || homeDotFile(*chosen, reader)))) {
      (void)co_await broker_.remember(application_, {{*chosen, save}});
    }
    (void)co_await broker_.giveRelated(session_, application_, {*chosen}, 0);
    context.results().setPath(chosen->c_str());
    context.reply();
    co_return;
  }

  // Keeps a launch entry for this application, through the Policy service, which the catalog
  // lists. See services/open.md#kept-entries.
  base::rpc::Handled keepEntry(KeepEntryContext context) override {
    if (!mayKeepEntries(context)) {
      co_return;
    }
    auto given = context.params().getEntry();

    // The pictures become an icon set here, which is checked and kept as it is, so the Policy
    // service is handed one thing it can check whole.
    std::vector<drawing::Picture> pictures;
    for (auto picture : given.getIcon()) {
      auto pixels = picture.getPixels();
      if ((picture.getWidth() != picture.getHeight()) ||
          (picture.getWidth() > kMaximumEntryPicture)) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
      pictures.push_back(
          {picture.getWidth(), picture.getHeight(), {pixels.begin(), pixels.size()}});
    }
    std::vector<uint8_t> icon;
    if (!pictures.empty()) {
      icon = (pictures.size() <= kMaximumEntryPictures)
                 ? drawing::Icons::pictured(applications::kKeptIcon, SkSize::Make(16, 16), pictures)
                 : std::vector<uint8_t>();
      if (icon.empty()) {
        context.fail(SystemCallError::kInvalid);
        co_return;
      }
    }

    std::vector<std::string> types;
    std::vector<std::string> schemes;
    if (!opensOf(given, types, schemes)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    std::string name = given.getName().cStr();
    if (broker_.systemName(name)) {
      base::logWarning("%s asked to keep an entry named %s, which a program of the system's is "
                       "called.",
                       application_.c_str(), name.c_str());
      context.fail(SystemCallError::kExists);
      co_return;
    }

    auto status = SystemCallError::kSuccess;
    auto connection = co_await broker_.policy(status);
    if (!connection) {
      context.fail(status);
      co_return;
    }
    auto request = connection->policy.keepEntryRequest();
    request.setApplication(application_.c_str());
    auto entry = request.initEntry();
    entry.setId(given.getId());
    entry.setName(given.getName());
    entry.setArguments(given.getArguments());
    entry.setKeywords(given.getKeywords());
    auto keptTypes = entry.initTypes(static_cast<unsigned>(types.size()));
    for (unsigned index = 0; index < keptTypes.size(); ++index) {
      keptTypes.set(index, types[index].c_str());
    }
    auto keptSchemes = entry.initSchemes(static_cast<unsigned>(schemes.size()));
    for (unsigned index = 0; index < keptSchemes.size(); ++index) {
      keptSchemes.set(index, schemes[index].c_str());
    }
    request.setIcon(kj::arrayPtr(icon.data(), icon.size()));
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    context.reply();
    co_return;
  }

  // What an entry kept as `given` opens, as the system can match it: the registry's types that its
  // types and extensions name, and its schemes written as a manifest's are, in lower case, each
  // once. False for more than a manifest's `opens` may declare.
  bool opensOf(::KeptEntry::Reader given, std::vector<std::string> &types,
               std::vector<std::string> &schemes) {
    auto namedTypes = given.getTypes();
    auto extensions = given.getExtensions();
    auto namedSchemes = given.getSchemes();
    if ((namedTypes.size() + extensions.size() > loader::Opens::kMaximumTypes) ||
        (namedSchemes.size() > loader::Opens::kMaximumSchemes)) {
      return false;
    }
    auto lower = [](std::string_view text) {
      std::string lowered(text);
      for (auto &character : lowered) {
        character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
      }
      return lowered;
    };
    auto add = [](std::vector<std::string> &into, std::string text) {
      if (!text.empty() && !std::ranges::contains(into, text)) {
        into.push_back(std::move(text));
      }
    };
    if ((namedTypes.size() != 0) || (extensions.size() != 0)) {
      if (const auto *registry = broker_.types()) {
        for (auto type : namedTypes) {
          auto name = lower(type.cStr());
          if (registry->find(name)) {
            add(types, std::move(name));
          }
        }
        for (auto extension : extensions) {
          auto name = lower(extension.cStr());
          if (!name.empty() && (name.find_first_of("./") == std::string::npos)) {
            add(types, registry->byExtension("file." + name));
          }
        }
      }
    }
    for (auto scheme : namedSchemes) {
      auto name = lower(scheme.cStr());
      if (applications::isScheme(name)) {
        add(schemes, std::move(name));
      }
    }
    return true;
  }

  base::rpc::Handled forgetEntry(ForgetEntryContext context) override {
    if (!mayKeepEntries(context)) {
      co_return;
    }
    auto status = SystemCallError::kSuccess;
    auto connection = co_await broker_.policy(status);
    if (!connection) {
      context.fail(status);
      co_return;
    }
    auto request = connection->policy.forgetEntryRequest();
    request.setApplication(application_.c_str());
    request.setId(context.params().getId());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled entries(EntriesContext context) override {
    if (!mayKeepEntries(context)) {
      co_return;
    }
    auto status = SystemCallError::kSuccess;
    auto connection = co_await broker_.policy(status);
    if (!connection) {
      context.fail(status);
      co_return;
    }
    auto request = connection->policy.entriesRequest();
    request.setApplication(application_.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    context.results().setEntries(answer.results().getEntries());
    context.reply();
    co_return;
  }

  // What this application was given before, given again. See services/open.md#recent-documents.
  base::rpc::Handled recent(RecentContext context) override {
    if (!kept_ || !applications::keptFor(application_)) {
      context.results().initFiles(0);
      context.reply();
      co_return;
    }
    auto status = SystemCallError::kSuccess;
    auto connection = co_await broker_.policy(status);
    if (!connection) {
      context.fail(status);
      co_return;
    }
    auto request = connection->policy.recentRequest();
    request.setApplication(application_.c_str());
    auto answer = co_await request.send();
    if (!answer.ok()) {
      context.fail(answer.status());
      co_return;
    }
    std::vector<std::pair<std::string, bool>> files;
    for (auto file : answer.results().getFiles()) {
      files.emplace_back(file.getPath().cStr(), file.getWrite());
    }
    if (!files.empty()) {
      if (auto widened = co_await broker_.widen(session_, files, false, 0);
          widened != SystemCallError::kSuccess) {
        context.fail(widened);
        co_return;
      }
      std::vector<std::string> paths;
      for (const auto &file : files) {
        paths.push_back(file.first);
      }
      (void)co_await broker_.giveRelated(session_, application_, paths, 0);
    }
    auto listed = context.results().initFiles(static_cast<unsigned>(files.size()));
    for (unsigned index = 0; index < listed.size(); ++index) {
      listed[index].setPath(files[index].first.c_str());
      listed[index].setWrite(files[index].second);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetRecent(ForgetRecentContext context) override {
    auto status = SystemCallError::kSuccess;
    auto connection = co_await broker_.policy(status);
    if (!connection) {
      context.fail(status);
      co_return;
    }
    auto request = connection->policy.forgetRecentRequest();
    request.setApplication(application_.c_str());
    request.setPath(context.params().getPath());
    auto forgotten = co_await request.send();
    if (!forgotten.ok()) {
      context.fail(forgotten.status());
      co_return;
    }
    context.reply();
    co_return;
  }

  // Gives the caller a folder a person chose for it, or `other` when it names another application,
  // and keeps it for that application to see whenever it is opened. See
  // services/open.md#chosen-folders.
  base::Async<bool> chooseFolder(ChooseContext &context, const std::string &path, bool write,
                                 const std::string &other) {
    if (other.empty()) {
      if (auto status = co_await broker_.widen(session_, path, write, false);
          status != SystemCallError::kSuccess) {
        base::logWarning("%s could not be given %s: %ld.", application_.c_str(), path.c_str(),
                         static_cast<long>(status));
        context.fail(status);
        co_return false;
      }
    }
    const auto &application = other.empty() ? application_ : other;
    if ((!other.empty() || kept_) && applications::keptFor(application)) {
      auto status = SystemCallError::kSuccess;
      auto connection = co_await broker_.policy(status);
      if (!connection) {
        context.fail(status);
        co_return false;
      }
      auto keep = connection->policy.keepFolderRequest();
      keep.setApplication(application.c_str());
      keep.setPath(path.c_str());
      keep.setWrite(write);
      auto kept = co_await keep.send();
      if (!kept.ok()) {
        context.fail(kept.status());
        co_return false;
      }
    }
    context.results().setPath(path.c_str());
    context.reply();
    co_return true;
  }

  // Files dropped on a program's window, which the compositor hands over. See
  // services/open.md#dropped-files.
  base::rpc::Handled give(GiveContext context) override {
    if (!mayGive_) {
      base::logWarning("%s asked to give files without open:give.", application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    std::vector<std::pair<std::string, bool>> files;
    for (auto file : context.params().getFiles()) {
      files.emplace_back(file.getPath().cStr(), file.getWrite());
    }
    if (files.empty() || (files.size() > window::kMaximumDragFiles) ||
        !std::ranges::all_of(
            files, [](const auto &file) { return filesystem::view::checkPath(file.first); })) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    std::string target;
    std::vector<std::pair<std::string, bool>> given;
    auto status = co_await broker_.widen(context.params().getSession(), files, false,
                                         context.params().getGrantor(), &target, &given);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    // Kept with the rights given, which the grantor's view may have lowered to reading. One the
    // grantor sees only part of with those rights, given with what it reads or does not see below
    // it held back, is not kept, since giving it again whole would give more.
    std::vector<std::pair<std::string, bool>> kept;
    for (const auto &[path, write] : files) {
      std::vector<std::pair<std::string, bool>> under;
      std::ranges::copy_if(given, std::back_inserter(under), [&](const auto &grant) {
        return filesystem::view::holds(path, grant.first);
      });
      if ((under.size() == 1) && filesystem::view::same(under.front().first, path)) {
        kept.push_back(under.front());
      }
    }
    (void)co_await broker_.remember(target, kept);

    // And the files beside them it reads with them, as far as the grantor sees them.
    std::vector<std::string> paths;
    for (const auto &file : files) {
      paths.push_back(file.first);
    }
    (void)co_await broker_.giveRelated(context.params().getSession(), target, paths,
                                       context.params().getGrantor());
    context.reply();
    co_return;
  }

  // Whether a program may offer files as its own, cut, copied or dragged, which the compositor
  // asks. See Open.sees and services/windows.md#files-cut-and-copied.
  base::rpc::Handled sees(SeesContext context) override {
    if (!mayGive_) {
      base::logWarning("%s asked whether files may be offered without open:give.",
                       application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    std::vector<std::pair<std::string, bool>> files;
    for (auto file : context.params().getFiles()) {
      files.emplace_back(file.getPath().cStr(), file.getWrite());
    }
    if (files.empty() || !std::ranges::all_of(files, [](const auto &file) {
          return filesystem::view::checkPath(file.first);
        })) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto status = co_await broker_.sees(context.params().getSession(), files);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  // A program claiming its application's instance as it starts, or handing its opening to the one
  // running. See Open.claim and services/open.md#single-instances.
  base::rpc::Handled claim(ClaimContext context) override {
    if (application_.empty() || !broker_.declaresSingle(application_)) {
      // Routine: the window library claims for every program that opens a window.
      base::logDebug("%s claimed a single instance, which it does not declare.",
                     application_.empty() ? "A program" : application_.c_str());
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    auto given = context.params().getOpening();
    Opening opening;
    opening.intent.url = given.getIntent().getUrl().cStr();
    opening.intent.type = given.getIntent().getType().cStr();
    for (auto file : given.getIntent().getFiles()) {
      opening.intent.files.push_back(
          {file.getPath().cStr(), file.getWrite(), file.getLine(), file.getColumn()});
    }
    for (auto argument : given.getArguments()) {
      opening.arguments.emplace_back(argument.cStr());
    }
    if (!checkIntent(opening.intent)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    base::Channel openings;
    auto delivered = false;
    auto status = co_await broker_.claim(session_, application_, opening,
                                         context.params().getRejoin(), openings, delivered);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setDelivered(delivered);
    if (!delivered) {
      context.handles.openings = std::move(openings);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled tunnel(TunnelContext context) override {
    std::string path = context.params().getPath().cStr();
    if (!mayTunnel_) {
      base::logWarning("%s asked to start a tunnel provider without open:tunnel.",
                       application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    const auto *provider = broker_.tunnelProvider(path);
    if (!provider) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    Asked opening;
    opening.name = provider->path;
    opening.arguments.push_back(provider->program);
    opening.arguments.insert(opening.arguments.end(), provider->arguments.begin(),
                             provider->arguments.end());
    opening.terminal = false;
    opening.instance = false;
    opening.background = true;
    if (auto status = co_await approve(opening); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    if (!opening.approval || !std::ranges::contains(opening.approval->uses, loader::kTunnelUse)) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }

    auto status = SystemCallError::kSuccess;
    auto process = co_await broker_.openTunnel(std::move(opening), status);
    if (!process.valid()) {
      context.fail(status);
      co_return;
    }
    reply(context, process, ProcessRights::kAttention | ProcessRights::kTerminate);
    co_return;
  }

  // Starts what runs the host's commands for the applications of a Linux guest. See
  // services/vms.md#desktop-commands-of-applications.
  base::rpc::Handled linux(LinuxContext context) override {
    std::string guest = context.params().getGuest().cStr();
    if (!mayLinux_) {
      base::logWarning("%s asked to run commands for Linux without open:linux.",
                       application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    if (!applications::isLinux(guest)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    Asked opening;
    opening.name = kLinuxCommand;
    opening.arguments = {kLinuxCommand, "--serve", guest};
    opening.terminal = false;
    opening.instance = false;
    opening.background = true;
    auto status = SystemCallError::kSuccess;
    auto process = co_await broker_.open(std::move(opening), status);
    if (!process.valid()) {
      context.fail(status);
      co_return;
    }
    reply(context, process, ProcessRights::kAttention | ProcessRights::kTerminate);
    co_return;
  }

  // Opens an application to come back to a window of its own that is asleep, with what it kept for
  // the window through the compositor. See services/restore.md.
  base::rpc::Handled restore(RestoreContext context) override {
    std::string application = context.params().getApplication().cStr();
    std::string id = context.params().getId().cStr();
    if (!mayRestore_) {
      base::logWarning("%s asked to restore a window without open:restore.", application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    if (!window::usableRestoreId(id)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    // Linux's programs are its guest's to bring back.
    if (broker_.inLinux(applications::programOf(application))) {
      if (auto status = co_await broker_.restoreLinux(application, id);
          status != SystemCallError::kSuccess) {
        context.fail(status);
        co_return;
      }
      reply(context, base::Process(), true);
      co_return;
    }
    const auto *entry = broker_.installedFor(application);
    if (!entry) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }

    Asked opening;
    opening.name = entry->path;
    opening.terminal = false;
    opening.restore = id;
    opening.arguments.push_back(entry->program);
    auto arguments = entry->arguments;
    if (!co_await broker_.recall(applications::programOf(application), opening)) {
      opening.arguments.insert(opening.arguments.end(), arguments.begin(), arguments.end());
    }
    if (auto status = co_await approve(opening); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }

    auto status = SystemCallError::kSuccess;
    auto delivered = false;
    auto process = co_await broker_.open(std::move(opening), status, &delivered);
    if (!process.valid() && !delivered) {
      context.fail(status);
      co_return;
    }
    reply(context, process, delivered);
    co_return;
  }

  // The caller's connection has ended: any dialog it is waiting on is closed.
  void ended() {
    ended_ = true;
    for (auto *chooser : choosers_) {
      chooser->stop();
    }
  }

private:
  // Whether this caller may keep launch entries for itself, failing the call if not: an
  // application, opened as itself or started by the Loader, given open:entries.
  template <typename Context> bool mayKeepEntries(Context &context) {
    if (!mayEntries_) {
      base::logWarning("%s asked about the entries it keeps without open:entries.",
                       application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      return false;
    }
    if (!kept_ || !applications::keptFor(application_)) {
      base::logWarning("%s asked about the entries it keeps, but is not an application opened as "
                       "itself, so nothing is kept for it.",
                       application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      return false;
    }
    return true;
  }

  // The types of `paths`, files this caller names, as the helper reads them, or by their names
  // alone when the helper failed, as an unmarked file's would be. kInvalid for no paths, too many
  // or one a view could not hold; kNotFound and kAccessDenied as the helper finds.
  // `grantor` is the program whose files they are, this caller or one it launched.
  base::Async<SystemCallError> typesOf(const std::vector<std::string> &paths,
                                       std::vector<std::string> &types, uint64_t grantor = 0) {
    if (paths.empty() || (paths.size() > Intent::kMaximumFiles) ||
        !std::ranges::all_of(
            paths, [](const std::string &path) { return filesystem::view::checkPath(path); })) {
      co_return SystemCallError::kInvalid;
    }
    auto status = co_await broker_.identify(grantor ? grantor : session_, grantor ? session_ : 0,
                                            paths, types);
    if ((status == SystemCallError::kSuccess) || (status == SystemCallError::kNotFound) ||
        (status == SystemCallError::kAccessDenied) || (status == SystemCallError::kInvalid)) {
      co_return status;
    }
    base::logWarning("%s's files are known by their names alone, as the sniffer failed: %ld.",
                     application_.c_str(), static_cast<long>(status));
    types.clear();
    for (const auto &path : paths) {
      auto named = broker_.types()->byExtension(path);
      types.push_back(named.empty() ? std::string(applications::kDataType) : named);
    }
    co_return SystemCallError::kSuccess;
  }

  // For an opening of an installed application, what the person approved of it, asking first if
  // they have not answered everything it declares; the opening then starts exactly the program
  // reviewed. kSuccess for anything else, which has nothing kept for it to approve. See
  // services/policy.md.
  base::Async<SystemCallError> approve(Asked &opening) {
    auto program = broker_.installedProgram(opening.name);
    if (program.empty()) {
      co_return SystemCallError::kSuccess;
    }
    Approval approval;
    if (auto status = co_await broker_.review(program, opening.remote != 0, approval);
        status != SystemCallError::kSuccess) {
      if (status != SystemCallError::kCanceled) {
        base::logWarning("%s could not be opened, as what it may do was not approved: %ld.",
                         program.c_str(), static_cast<long>(status));
      }
      co_return status;
    }
    opening.name = std::move(program);
    opening.approval = std::move(approval);
    co_return SystemCallError::kSuccess;
  }

  // Replies with what waiting for the process and reading its exit code need, and no more but the
  // rights a method adds; or, for an opening given to a running instance, with nothing but that.
  template <typename Context>
  static void reply(Context &context, const base::Process &process, bool delivered) {
    if (delivered) {
      context.results().setDelivered(true);
      context.reply();
      return;
    }
    reply(context, process);
  }

  template <typename Context>
  static void reply(Context &context, const base::Process &process,
                    ProcessRights added = ProcessRights::kNone) {
    try {
      context.handles.process =
          process.duplicate(ProcessRights::kObserve | ProcessRights::kTransfer | added);
    } catch (const std::exception &thrown) {
      context.fail(base::errorOf(thrown));
      return;
    }
    context.reply();
  }

  Broker &broker_;
  const uint64_t session_;
  const std::vector<uint64_t> requesters_;
  const std::string application_;
  // Whether the caller is an application of its own, which recent documents and chosen folders are
  // kept for (Provider.connect's `kept`).
  const bool kept_;
  const bool mayCommand_;
  const bool mayGive_;
  const bool mayFolders_;
  const bool mayEntries_;
  const bool mayTunnel_;
  const bool mayRestore_;
  const bool mayLinux_;
  const bool mayRemote_;

  // The remote session the caller belongs to, or zero.
  const uint64_t remote_;
  std::vector<Chooser *> choosers_;
  bool ended_ = false;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Broker &broker)
      : executor_(executor), broker_(broker) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::erase_if(callers_, [](const Caller &caller) {
      return caller.server->finished() && caller.server->idle();
    });

    auto mayCommand = false, mayGive = false, mayFolders = false, mayEntries = false,
         mayTunnel = false, mayRestore = false, mayLinux = false, mayRemote = false;
    for (auto scope : context.params().getScopes()) {
      mayCommand = mayCommand || (std::string_view(scope.cStr()) == kCommandScope);
      mayGive = mayGive || (std::string_view(scope.cStr()) == kGiveScope);
      mayFolders = mayFolders || (std::string_view(scope.cStr()) == kFoldersScope);
      mayEntries = mayEntries || (std::string_view(scope.cStr()) == kEntriesScope);
      mayTunnel = mayTunnel || (std::string_view(scope.cStr()) == kTunnelScope);
      mayRestore = mayRestore || (std::string_view(scope.cStr()) == kRestoreScope);
      mayLinux = mayLinux || (std::string_view(scope.cStr()) == kLinuxScope);
      mayRemote = mayRemote || (std::string_view(scope.cStr()) == kRemoteScope);
    }

    std::vector<uint64_t> requesters{context.params().getSession()};
    for (auto launcher : context.params().getLaunchers()) {
      requesters.push_back(launcher);
    }

    Caller caller;
    caller.connection = std::make_unique<Connection>(
        broker_, context.params().getSession(), std::move(requesters),
        context.params().getApplication().cStr(), context.params().getKept(), mayCommand, mayGive,
        mayFolders, mayEntries, mayTunnel, mayRestore, mayLinux, mayRemote,
        context.params().getRemote());
    caller.server = std::make_unique<rpc::Open::Server>(
        executor_, context.paramHandles.client.take(), *caller.connection);
    caller.server->onEnded([](void *connection) { static_cast<Connection *>(connection)->ended(); },
                           caller.connection.get());
    caller.server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

private:
  // The server is declared after what it answers through, so it is destroyed first.
  struct Caller {
    std::unique_ptr<Connection> connection;
    std::unique_ptr<rpc::Open::Server> server;
  };

  base::Executor &executor_;
  Broker &broker_;
  std::vector<Caller> callers_;
};
} // namespace
} // namespace desktop::open

int main(int, char *[], char *[]) {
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

  try {
    desktop::open::Broker broker(executor);
    desktop::open::ProviderImplementation provided(executor, broker);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();

    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The Open service stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
