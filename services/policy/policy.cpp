/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a person has approved applications to do
 *   Desktop Policy Service
 **********************************************************/
#include "../../library/window/restore.h"
#include "../keys/wire.h"
#include "../loader/manifest.h"
#include "../ssh/publickey.h"
#include "allowsheet.h"
#include "approvals.h"
#include "entries.h"
#include "folders.h"
#include "keyanswers.h"
#include "keysheet.h"
#include "pairingsheet.h"
#include "proposals.h"
#include "recents.h"
#include "remoteitem.h"
#include "remotelogin.h"
#include "restores.h"
#include "sheet.h"
#include "stamp.h"

#include <algorithm>
#include <applications/catalog.h>
#include <applications/identity.h>
#include <bar/publisher.h>
#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/server.h>
#include <base/timer.h>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <drawing/icons.h>
#include <fcntl.h>
#include <filesystem/name.h>
#include <filesystem/view.h>
#include <keys.rpc.h>
#include <map>
#include <memory>
#include <network/hosts.h>
#include <openssl/evp.h>
#include <optional>
#include <policy.rpc.h>
#include <service_registry.rpc.h>
#include <set>
#include <settings/sandbox.h>
#include <settings/state.h>
#include <ssh.rpc.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>
#include <window.rpc.h>

// Keeps what a person approved each application to do and the files they chose for it, and asks
// them on the trusted path: the policy service of security.md. See services/policy.md.
namespace desktop::policy {
namespace {

// The scope of `policy` that lets a caller ask what an application may have, which only the Open
// service holds, the one that lets it ask whether a sandbox may use one of the person's keys, which
// only the key agent holds, the one that lets it show a Bluetooth pairing's passkey, which only the
// bluetooth service holds, the one that lets it list and take back what is kept, which only
// Settings holds for its Privacy page, the one that lets it ask which folders Linux sees, which
// only VmManager holds, the one that lets it keep what brings programs back to their windows, which
// only the compositor holds, the one that lets it ask the person to change settings, which the
// person's own programs hold, and the one that lets it ask who may log in, which only the SSH
// server holds.
constexpr const char *kOpenScope = "open";
constexpr const char *kKeysScope = "keys";
constexpr const char *kBluetoothScope = "bluetooth";
constexpr const char *kManageScope = "manage";
constexpr const char *kVmsScope = "vms";
constexpr const char *kWindowsScope = "windows";
constexpr const char *kProposeScope = "propose";
constexpr const char *kSshScope = "ssh";

// What a Linux guest given no hosts is asked about of the network, each a use as a bundle's
// manifest writes it. See services/policy.md#linux.
constexpr const char *kLinuxNetwork[] = {"network:internet", "network:local"};

// The most hosts one guest is asked about at once, which the sheet has room for.
constexpr size_t kMostHosts = 12;

// The largest passkey, which has six digits.
constexpr uint32_t kLargestPasskey = 999999;

// Where the answers are kept, which no file view lets be written (kProtected in
// services/vfs/vfs.cpp).
constexpr const char *kProgram = "Policy";
constexpr const char *kApprovalsFile = "Approvals.json";
constexpr const char *kRecentFile = "Recent.json";

// The most files one keepRecent names.
constexpr size_t kMostKept = 64;
constexpr const char *kFoldersFile = "Folders.json";
constexpr const char *kKeysFile = "Keys.json";
constexpr const char *kWindowsFile = "Windows.json";
constexpr const char *kRemoteLoginFile = "RemoteLogin.json";

// The name its bar item is served under, and how often and how long apart the SSH server is started
// before it is given up on.
constexpr const char *kItemService = "bar.remotelogin";
constexpr int kServerStarts = 5;
constexpr auto kServerRetry = std::chrono::milliseconds(500);

// How long Settings waits for a computer to add.
constexpr auto kAddingTime = std::chrono::minutes(2);

// The most windows one retainWindows names.
constexpr size_t kMostWindows = 1024;

// The entries applications keep for themselves, and the folder of the icon sets they name, which
// the application catalog reads (Roots::kept in user-include/applications/catalog.h).
constexpr const char *kEntriesFile = "Entries.json";
constexpr const char *kIconsFolder = "Entries";

// How many bytes of an icon set's SHA-256 name it, in hexadecimal: enough that no two pictures
// share a name, whoever chose them.
constexpr size_t kIconNameBytes = 16;

int64_t now() { return static_cast<int64_t>(std::time(nullptr)); }

std::string leafOf(std::string_view path) {
  auto slash = path.rfind('/');
  return std::string((slash == std::string_view::npos) ? path : path.substr(slash + 1));
}

// A file on a boot partition an application asks to save, as the Open service described it: the
// program asking, as the Loader names it, the file as the person chose it, and the label of the
// volume it is on.
struct BootFile {
  std::string application;
  std::string path;
  std::string volume;
};

// The bundle directory of an installed bundle's program, such as /User/Apps/Doom for
// /User/Apps/Doom/Doom, or empty for any other path.
std::string bundleOf(const std::string &program) {
  if (!filesystem::view::checkPath(program)) {
    return {};
  }
  auto bundle = program.substr(0, program.rfind('/'));
  auto parts = filesystem::view::components(program);
  if ((parts.size() < 2) ||
      !filesystem::sameName(parts[parts.size() - 1], parts[parts.size() - 2]) ||
      !loader::installedBundle(bundle)) {
    return {};
  }
  return bundle;
}

// Reads a file whole. False, with `missing` set, for one that is not there.
bool readFile(const std::string &path, std::string &text, bool &missing) {
  missing = false;
  auto *file = std::fopen(path.c_str(), "rb");
  if (!file) {
    missing = (errno == ENOENT);
    return false;
  }
  char buffer[4096];
  size_t read = 0;
  while ((read = std::fread(buffer, 1, sizeof(buffer), file)) > 0) {
    text.append(buffer, read);
  }
  auto failed = std::ferror(file) != 0;
  std::fclose(file);
  return !failed;
}

// Replaces the file at `path` with `bytes`, in one rename, so that a reader finds the old file or
// the new one, making the directories that lead to it, as a new user volume lacks /User/State.
// False if it could not be written.
bool writeFile(const std::string &path, const void *bytes, size_t length) {
  for (auto slash = path.find('/', 1); slash != std::string::npos;
       slash = path.find('/', slash + 1)) {
    (void)::mkdir(path.substr(0, slash).c_str(), 0700);
  }
  auto temporary = path + ".tmp." + std::to_string(static_cast<long long>(::getpid()));
  ::unlink(temporary.c_str());
  auto descriptor = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (descriptor < 0) {
    return false;
  }
  size_t written = 0;
  while (written < length) {
    auto count = ::write(descriptor, static_cast<const char *>(bytes) + written, length - written);
    if ((count < 0) && (errno == EINTR)) {
      continue;
    }
    if (count <= 0) {
      ::close(descriptor);
      ::unlink(temporary.c_str());
      return false;
    }
    written += static_cast<size_t>(count);
  }
  auto committed = (::fsync(descriptor) == 0);
  committed = (::close(descriptor) == 0) && committed;
  if (!committed || (::rename(temporary.c_str(), path.c_str()) != 0)) {
    ::unlink(temporary.c_str());
    return false;
  }
  return true;
}

// The name an icon set is kept under: the first kIconNameBytes of its SHA-256, in lower-case
// hexadecimal, which an icon is named as. Empty if it could not be taken.
std::string iconName(const std::vector<uint8_t> &bytes) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int length = 0;
  if ((EVP_Digest(bytes.data(), bytes.size(), digest, &length, EVP_sha256(), nullptr) != 1) ||
      (length < kIconNameBytes)) {
    return {};
  }
  static constexpr char kHex[] = "0123456789abcdef";
  std::string name;
  for (size_t index = 0; index < kIconNameBytes; ++index) {
    name += kHex[digest[index] >> 4];
    name += kHex[digest[index] & 0xf];
  }
  return name;
}

// One review: an application, what it declares, and what its manifest says each is for.
struct Asked {
  std::string program;
  std::string bundle;
  std::string name;
  std::vector<Item> items;
  std::vector<std::pair<std::string, std::string>> reasons;

  // Whether it is a Linux tool (loader::LinuxTool).
  bool linux = false;
};

// The reason a manifest gives for `item`, or nothing.
std::string reasonFor(const Asked &asked, const Item &item) {
  for (const auto &[about, reason] : asked.reasons) {
    if (about == item.name) {
      return reason;
    }
  }
  return {};
}

// What a launch of the application may have, from the items approved.
void fill(::Approval::Builder approval, const std::vector<Item> &approved) {
  approval.setGiven(true);
  std::vector<const Item *> uses, folders;
  for (const auto &item : approved) {
    if (item.kind == Item::Kind::kUse) {
      uses.push_back(&item);
    } else if (item.kind == Item::Kind::kFolder) {
      folders.push_back(&item);
    }
  }
  auto useList = approval.initUses(static_cast<unsigned>(uses.size()));
  for (unsigned index = 0; index < useList.size(); ++index) {
    useList.set(index, uses[index]->name.c_str());
  }
  auto folderList = approval.initFiles(static_cast<unsigned>(folders.size()));
  for (unsigned index = 0; index < folderList.size(); ++index) {
    folderList[index].setPath(folders[index]->name.c_str());
    folderList[index].setWrite(folders[index]->write);
  }
}

// Items as the interface spells them, with what each allows in the review sheet's words.
void fillItems(capnp::List<::Item>::Builder list, const std::vector<Item> &items) {
  for (unsigned index = 0; index < list.size(); ++index) {
    const auto &item = items[index];
    auto entry = list[index];
    switch (item.kind) {
    case Item::Kind::kUse:
      entry.setKind(::Item::Kind::USE);
      break;
    case Item::Kind::kFolder:
      entry.setKind(::Item::Kind::FOLDER);
      break;
    }
    entry.setName(item.name.c_str());
    entry.setWrite(item.write);
    entry.setText(meaningOf(item).text.c_str());
  }
}

// An item as a request spells it, or nothing for a kind this does not know.
std::optional<Item> itemOf(::Item::Reader item) {
  Item read;
  switch (item.getKind()) {
  case ::Item::Kind::USE:
    read.kind = Item::Kind::kUse;
    break;
  case ::Item::Kind::FOLDER:
    read.kind = Item::Kind::kFolder;
    break;
  default:
    return std::nullopt;
  }
  read.name = item.getName().cStr();
  read.write = item.getWrite();
  return read;
}

// A key a client offers while a computer is being added, and the sheet that asks about it. Kept by
// the SSH server's call, and ended by the server closing its connection as the client goes.
struct OfferedKey {
  std::vector<uint8_t> key;
  std::string address;
  bool ended = false;
  AllowSheet *sheet = nullptr;

  void end() {
    ended = true;
    if (sheet) {
      sheet->end();
    }
  }
};

// Settings' wait for a computer to add: what its key gets, whether the one who waits has gone,
// whether the time is up, the key the person is asked about now, and what came of it. See
// services/policy.md#adding-a-computer.
struct AddingComputer {
  AddingComputer(base::Executor &executor, RemoteKey wanted)
      : wanted(std::move(wanted)), changed(executor) {}

  const RemoteKey wanted;
  bool ended = false;
  bool late = false;
  std::shared_ptr<OfferedKey> offered;
  std::optional<SystemCallError> status;
  std::string problem;
  base::Waiters changed;
};

// Settings a program proposes to change: who it is, as Provider.connect gives it, and what it
// proposes. Kept by the call that asks the person, and ended by its caller going.
struct ProposalAsk {
  std::string guest;
  std::string sandbox;
  std::string application;
  std::vector<uint64_t> programs;
  std::vector<Proposed> proposed;

  // The caller has gone, and what is waited for on its behalf: its window, or the sheet.
  bool ended = false;
  std::unique_ptr<base::rpc::Client> compositor;
  AllowSheet *sheet = nullptr;

  void end() {
    ended = true;
    if (compositor) {
      compositor->close();
    }
    if (sheet) {
      sheet->end();
    }
  }

  // Who the sheet says is asking.
  std::string asker() const {
    if (!guest.empty()) {
      return leafOf(guest);
    }
    return sandbox.empty() ? "A program" : "A program in " + askerOf(sandbox, application);
  }
};

// The fingerprint of a public key as SSH sends it, as ssh-keygen -l prints it.
std::string fingerprintOf(const std::vector<uint8_t> &blob) {
  unsigned char digest[EVP_MAX_MD_SIZE];
  unsigned int length = 0;
  if (EVP_Digest(blob.data(), blob.size(), digest, &length, EVP_sha256(), nullptr) != 1) {
    return {};
  }
  auto text = keys::base64({digest, length});
  text.erase(std::ranges::find(text, '='), text.end());
  return "SHA256:" + text;
}

// A key that may log in as the interface spells it.
void fillRemoteKey(::RemoteKey::Builder into, const RemoteKey &key) {
  std::string problem;
  auto read = ssh::readPublicKey(key.key, problem);
  into.setKey(key.key.c_str());
  into.setName(key.name.c_str());
  into.setFingerprint(read ? fingerprintOf(read->blob).c_str() : "");
  into.setProfile(key.profile.c_str());
  into.setRun(key.run);
  into.setAdded(key.added);
  into.setUsed(key.used);
  into.setAddress(key.from.c_str());
}

// Keeps the answers and the files given to programs, and shows one sheet at a time, for every
// caller.
class Keeper : public bar::Actions {
public:
  explicit Keeper(base::Executor &executor)
      : executor_(executor), turn_(executor), remoteChanged_(executor), item_(executor, *this) {}

  // What `program` may have of what it declares, asking the person first if anything is
  // unanswered; kSuccess with `approved` set, or why not. For a `remote` session, which nobody at
  // the computer answers for, kRemote where they would be asked, here and in the calls below.
  base::Async<SystemCallError> review(std::string program, bool remote,
                                      std::vector<Item> &approved) {
    Asked asked;
    if (auto status = read(program, asked); status != SystemCallError::kSuccess) {
      co_return status;
    }

    if (remote && unsettled(asked)) {
      co_return SystemCallError::kRemote;
    }

    // One sheet at a time, since the compositor shows one trusted window; the answers are read
    // again once it is this review's turn, since the one before may have answered them.
    while (busy_) {
      co_await turn_;
    }
    busy_ = true;
    auto status = co_await ask(asked, approved);
    busy_ = false;
    turn_.notify();
    co_return status;
  }

  // Puts `files`, each a path and whether it may be changed, on the recent documents of
  // `application`, unless it is a program nothing is kept for.
  SystemCallError keepRecent(const std::string &application,
                             const std::vector<std::pair<std::string, bool>> &files) {
    for (const auto &[path, write] : files) {
      if (!filesystem::view::checkPath(path)) {
        return SystemCallError::kInvalid;
      }
    }
    if (!applications::keptFor(application)) {
      return SystemCallError::kSuccess;
    }
    auto recents = loadRecents();
    auto at = now();
    for (const auto &[path, write] : files) {
      recents.add(application, path, write, at);
    }
    return keepRecents(recents) ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
  }

  // The recent documents of `application`, most recent first, forgetting any no longer there.
  std::vector<Recent> recent(const std::string &application) {
    auto recents = loadRecents();
    if (prune(recents)) {
      (void)keepRecents(recents);
    }
    return recents.of(application);
  }

  bool forgetRecent(const std::string &application, const std::string &path) {
    auto recents = loadRecents();
    return recents.forget(application, path) && keepRecents(recents);
  }

  // Keeps, forgets and finds how programs come back to their windows, for the compositor and the
  // Open service.
  SystemCallError keepWindow(const std::string &application, window::Restore restore) {
    if (application.empty() || !window::acceptable(restore)) {
      return SystemCallError::kInvalid;
    }
    auto restores = loadRestores();
    if (!restores.keep(application, std::move(restore)) || keepRestores(restores)) {
      return SystemCallError::kSuccess;
    }
    return SystemCallError::kUnexpected;
  }
  SystemCallError forgetWindow(const std::string &application, const std::string &id) {
    auto restores = loadRestores();
    if (!restores.forget(application, id)) {
      return SystemCallError::kNotFound;
    }
    return keepRestores(restores) ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
  }
  SystemCallError retainWindows(const std::vector<std::pair<std::string, std::string>> &windows) {
    auto restores = loadRestores();
    if (!restores.retain(windows) || keepRestores(restores)) {
      return SystemCallError::kSuccess;
    }
    return SystemCallError::kUnexpected;
  }
  std::vector<std::string> windows(const std::string &application) {
    return loadRestores().ids(application);
  }

  std::optional<window::Restore> window(const std::string &application, const std::string &id) {
    auto restores = loadRestores();
    const auto *found = restores.find(application, id);
    return found ? std::optional(*found) : std::nullopt;
  }

  // Keeps `path` for `application` to see whenever it is opened, setting `kept` unless it is a
  // program nothing is kept for. One for Linux is kept as an answer to its folder sheet is, where
  // guestAccess finds it.
  SystemCallError keepFolder(const std::string &application, const std::string &path, bool write,
                             bool &kept) {
    kept = false;
    if (!filesystem::view::checkPath(path)) {
      return SystemCallError::kInvalid;
    }
    if (!applications::keptFor(application)) {
      return SystemCallError::kSuccess;
    }
    if (isGuest(application)) {
      auto approvals = load();
      approvals.approveFolder(application, filesystem::view::normal(path), write);
      kept = keepAnswers(approvals);
      return kept ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
    }
    auto folders = loadFolders();
    if (!folders.add(application, path, write)) {
      return SystemCallError::kOutOfBounds;
    }
    kept = keepFolders(folders);
    return kept ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
  }

  // Whether `application` is a Linux tool, an installed bundle whose manifest has a `linux`
  // section.
  bool linuxTool(const std::string &application) {
    Asked asked;
    return !bundleOf(application).empty() &&
           (read(application, asked) == SystemCallError::kSuccess) && asked.linux;
  }

  // Whether `application` runs in a Linux guest of its own or is Linux itself, whose folders are
  // approved as its guest's are.
  bool isGuest(const std::string &application) {
    return applications::isLinux(application) || linuxTool(application);
  }

  bool forgetFolder(const std::string &application, const std::string &path) {
    auto folders = loadFolders();
    return folders.forget(application, path) && keepFolders(folders);
  }

  // Keeps `entry` for `application`, with its icon from the set `icon` when that is not empty.
  SystemCallError keepEntry(const std::string &application, loader::KeptEntry entry,
                            const std::vector<uint8_t> &icon) {
    if (!applications::keptFor(application)) {
      return SystemCallError::kInvalid;
    }
    entry.application = application;
    entry.launch.icon.clear();
    if (!icon.empty()) {
      auto set = drawing::Icons::copy(icon);
      if (!set || !set->find(applications::kKeptIcon)) {
        return SystemCallError::kInvalid;
      }
      entry.launch.icon = iconName(icon);
      if (entry.launch.icon.empty()) {
        return SystemCallError::kUnexpected;
      }
    }
    std::string error;
    if (!loader::checkKeptEntry(entry, error)) {
      base::logWarning("%s's entry was not kept: %s.", application.c_str(), error.c_str());
      return SystemCallError::kInvalid;
    }

    auto entries = loadEntries();
    const auto name = entry.launch.icon;
    auto wrote = false;
    if (!name.empty()) {
      auto path = iconPath(name);
      struct stat status{};
      if (::stat(path.c_str(), &status) != 0) {
        if (!writeFile(path, icon.data(), icon.size())) {
          base::logWarning("%s's entry's icon could not be kept (errno %d).", application.c_str(),
                           errno);
          return SystemCallError::kUnexpected;
        }
        wrote = true;
      }
    }

    // As when Linux starts, whose applications are kept again each time.
    if (!wrote && std::ranges::contains(entries.of(application), entry)) {
      return SystemCallError::kSuccess;
    }

    std::string replaced;
    if (entries.add(std::move(entry), replaced) == Entries::Added::kFull) {
      if (wrote) {
        dropIcon(entries, name);
      }
      return SystemCallError::kOutOfBounds;
    }
    if (!keepEntries(entries)) {
      return SystemCallError::kUnexpected;
    }
    dropIcon(entries, replaced);
    return SystemCallError::kSuccess;
  }

  bool forgetEntry(const std::string &application, const std::string &id) {
    auto entries = loadEntries();
    std::string icon;
    if (!entries.forget(application, id, icon) || !keepEntries(entries)) {
      return false;
    }
    dropIcon(entries, icon);
    return true;
  }

  // The entries applications keep, read for each use, so that a change another program with the
  // whole namespace wrote, as the test suite does, is followed.
  Entries loadEntries() {
    Entries entries;
    std::string text;
    auto missing = false;
    if (!readFile(settings::state::file(kProgram, kEntriesFile), text, missing)) {
      if (!missing) {
        base::logWarning("The entries applications keep could not be read (errno %d).", errno);
      }
    } else if (!entries.load(text)) {
      base::logWarning("The entries applications keep could not be read, so none are kept.");
    }
    return entries;
  }

  // Everything kept but entries, by application, ordered by name: answers from `approvals` and
  // folders from `folders`, which this reads, and the files given.
  struct Kept {
    const Review *review = nullptr;
    std::vector<Recent> recent;
    std::vector<const Folder *> folders;
  };
  std::map<std::string, Kept> list(Approvals &approvals, Folders &folders) {
    approvals = load();
    folders = loadFolders();
    auto recents = loadRecents();
    if (prune(recents)) {
      (void)keepRecents(recents);
    }
    std::map<std::string, Kept> kept;
    for (const auto &[application, review] : approvals.all()) {
      // A stamp alone is kept of the bundle, not for the application, so it is not listed.
      if (!review.approved.empty() || !review.declined.empty()) {
        kept[application].review = &review;
      }
    }
    for (const auto &held : recents.all()) {
      if (kept[held.application].recent.empty()) {
        kept[held.application].recent = recents.of(held.application);
      }
    }
    for (const auto &folder : folders.all()) {
      kept[folder.application].folders.push_back(&folder);
    }
    return kept;
  }

  // The folders chosen for applications, read for each use, so that a change another program with
  // the whole namespace wrote, as the test suite does, is followed.
  Folders loadFolders() {
    Folders folders;
    settings::Value value;
    settings::Diagnostic error;
    auto missing = false;
    if (settings::state::read(settings::state::file(kProgram, kFoldersFile), value, missing,
                              error) &&
        !folders.load(value)) {
      base::logWarning("The folders chosen for applications could not be read, so none are kept.");
    } else if (!missing && !error.message.empty()) {
      base::logWarning("The folders chosen for applications could not be read: %s.",
                       error.format().c_str());
    }
    return folders;
  }

  // Declines what was approved for `program`; false if it was not.
  bool revoke(const std::string &program, const Item &item) {
    auto approvals = load();
    return approvals.revoke(program, item) && keepAnswers(approvals);
  }

  // Forgets every answer for `program`; false if there were none.
  bool forgetAnswers(const std::string &program) {
    auto approvals = load();
    return approvals.forget(program) && keepAnswers(approvals);
  }

  // Whether the use of a key `use` describes may go ahead, asking the person first if nothing kept
  // answers it; kSuccess with `allowed` set, or kNoCall if no sheet could be shown.
  base::Async<SystemCallError> useKey(KeyUse use, bool &allowed) {
    if (kept(use, allowed)) {
      co_return SystemCallError::kSuccess;
    }
    if (use.remote) {
      co_return SystemCallError::kRemote;
    }
    while (busy_) {
      co_await turn_;
    }
    busy_ = true;
    auto status = SystemCallError::kSuccess;
    // The sheet before may have answered this.
    if (!kept(use, allowed)) {
      status = co_await askKey(use, allowed);
    }
    busy_ = false;
    turn_.notify();
    co_return status;
  }

  // Asks the person whether an application may change a file on a boot partition, once no other
  // sheet is shown; kSuccess with `allowed` set, or kNoCall if no sheet could be shown. Nothing is
  // kept, so every choosing asks. See services/policy.md#boot-files.
  base::Async<SystemCallError> bootFile(BootFile file, bool &allowed) {
    while (busy_) {
      co_await turn_;
    }
    auto asker = leafOf(file.application);
    auto leaf = leafOf(file.path);
    std::optional<bool> answer;
    auto status = co_await ask(
        {"Change a boot file", "boot file sheet", "Allow " + asker + " to change " + leaf + "?",
         leaf + " is on " + file.volume +
             ", a partition this computer starts from. Files there run before any of the "
             "system's protections: a change can stop the computer from starting, or take it "
             "over. If you allow it, " +
             asker + " can change this file until it quits.",
         file.path},
        answer);
    if (status != SystemCallError::kSuccess) {
      co_return status;
    }
    allowed = answer.value_or(false);
    base::logInfo("%s asked to change %s: %s.", file.application.c_str(), file.path.c_str(),
                  allowed ? "allowed" : "not allowed");
    co_return SystemCallError::kSuccess;
  }

  // Asks the person to change the settings `asking` proposes, once they are at the window its
  // program runs in and no other sheet is shown, and changes them. Sets `outcome`, and `problem`
  // where it is refused or failed; kBusy while its asker has another waiting, kCanceled once its
  // caller has gone, or kNoCall if no sheet could be shown. See
  // services/policy.md#proposed-settings.
  base::Async<SystemCallError> propose(std::shared_ptr<ProposalAsk> asking,
                                       ::ProposalOutcome &outcome, std::string &problem) {
    std::vector<Change> changes;
    if (!readProposed({}, asking->proposed, changes, problem)) {
      outcome = ::ProposalOutcome::REFUSED;
      co_return SystemCallError::kSuccess;
    }
    if (changes.empty()) {
      outcome = ::ProposalOutcome::CHANGED;
      co_return SystemCallError::kSuccess;
    }
    // One at a time from each, so that a program cannot leave a person a queue of sheets.
    auto asker = asking->asker();
    if (!proposing_.insert(asker).second) {
      co_return SystemCallError::kBusy;
    }
    std::optional<bool> answer;
    auto status = co_await askToChange(*asking, changes, answer);
    proposing_.erase(asker);
    if (status != SystemCallError::kSuccess) {
      co_return status;
    }
    outcome = ::ProposalOutcome::DECLINED;
    if (answer.value_or(false)) {
      outcome = makeChanges({}, changes, problem) ? ::ProposalOutcome::CHANGED
                                                  : ::ProposalOutcome::FAILED;
    }
    for (const auto &change : changes) {
      base::logInfo("%s proposed %s.%s: %s.", asker.c_str(), change.domain.c_str(),
                    change.path.c_str(),
                    (outcome == ::ProposalOutcome::CHANGED)    ? "changed"
                    : (outcome == ::ProposalOutcome::DECLINED) ? "declined"
                                                               : "failed");
    }
    co_return SystemCallError::kSuccess;
  }

  // What a guest asks for: its identity, the folder `path`, empty for none, and with `network` what
  // of the network it may reach: `hosts`, or with none, the internet and the local network.
  struct GuestAsk {
    std::string guest;
    std::string path;
    bool network = false;
    std::vector<std::string> hosts;

    // Whether a remote session's command asks.
    bool remote = false;
  };

  // Whether the Linux guest may use the folder it asks for, and what of the network it may reach,
  // asking the person once no other sheet is shown about whatever nothing kept answers: a folder an
  // approved one holds is approved, and one declined is declined. Allow keeps the folder and each
  // network use as checked, and Don't Allow declines the folder, or the network when only that is
  // asked; Escape keeps nothing. kSuccess with `shared` set, or kNoCall if no sheet could be shown.
  // See services/policy.md#linux.
  base::Async<SystemCallError> shareFolder(GuestAsk asking, bool &shared) {
    shared = false;
    const auto &path = asking.path;
    auto settled = [&] {
      return (path.empty() || guestAnswer(asking.guest, path, shared)) &&
             unansweredNetwork(asking).empty();
    };
    if (settled()) {
      co_return SystemCallError::kSuccess;
    }
    if (asking.remote) {
      base::logInfo("%s asks for more than it was given from a remote session, so not now.",
                    leafOf(asking.guest).c_str());
      co_return SystemCallError::kRemote;
    }
    while (busy_) {
      co_await turn_;
    }
    // The sheet before may have answered this.
    if (settled()) {
      co_return SystemCallError::kSuccess;
    }
    auto folder = !path.empty() && !guestAnswer(asking.guest, path, shared);
    auto uses = unansweredNetwork(asking);

    auto name = leafOf(asking.guest);
    auto programs = programsIn(asking.guest);
    Request request;
    request.window = folder ? "Share a folder with " + name : name + " and the network";
    request.name = (folder ? "folder sheet for " : "network sheet for ") + name;
    if (folder) {
      request.title = "Allow " + name + " to use " + leafOf(path) + "?";
      request.introduction = programs + " can read and change everything in this folder.";
      request.path = path;
      request.lead = uses.empty() ? "" : "They can also:";
    } else {
      request.title = "Allow " + name + " to use the network?";
      request.lead = programs + " can:";
    }
    for (const auto &use : uses) {
      request.choices.push_back(meaningForLinux(use));
    }
    request.footnote = "You can change this in Settings > Privacy.";

    std::optional<bool> answer;
    std::vector<bool> checked;
    auto status = co_await ask(std::move(request), answer, &checked);
    if (status != SystemCallError::kSuccess) {
      co_return status;
    }
    if (folder) {
      shared = answer.value_or(false);
    }
    if (answer) {
      std::vector<Item> approved, declined;
      if (folder) {
        (*answer ? approved : declined).push_back({Item::Kind::kFolder, path, true});
      }
      // Don't Allow is about the folder when there is one, and leaves the network to be asked.
      if (*answer || !folder) {
        for (size_t index = 0; index < uses.size(); ++index) {
          auto allowed = *answer && (index < checked.size()) && checked[index];
          (allowed ? approved : declined).push_back(uses[index]);
        }
      }
      // Read again, so nothing written while the sheet was shown is lost.
      auto approvals = load();
      approvals.answer(asking.guest, approved, declined);
      keepAnswers(approvals);
    }
    if (folder) {
      base::logInfo("%s asked to use %s: %s.", name.c_str(), path.c_str(),
                    shared ? "allowed" : "not allowed");
    }
    co_return SystemCallError::kSuccess;
  }

  // Whether the Linux guest `guest` may use the computer's game controllers. See letUse.
  base::Async<SystemCallError> useControllers(std::string guest, bool &allowed) {
    auto name = leafOf(guest);
    Request request;
    request.window = name + " and game controllers";
    request.name = "controllers sheet for " + name;
    request.title = "Allow " + name + " to use game controllers?";
    request.introduction =
        programsIn(guest) + " can read what you press on them, and change their settings.";
    co_return co_await letUse(std::move(guest), kLinuxControllers, "use game controllers",
                              std::move(request), allowed);
  }

  // Whether the applications of the Linux guest `guest` may run the host's commands under the
  // `Inspect` profile. See letUse.
  base::Async<SystemCallError> useDesktop(std::string guest, bool &allowed) {
    auto name = leafOf(guest);
    Request request;
    request.window = name + " and this computer";
    request.name = "desktop sheet for " + name;
    request.title = "Allow " + name + " to see your settings and what the computer is doing?";
    request.introduction = programsIn(guest) + " can also ask you to change settings.";
    co_return co_await letUse(std::move(guest), std::string(loader::kInspectUse),
                              "run commands under Inspect", std::move(request), allowed);
  }

  // Whether the Linux guest `guest` has the use named `entry`, asking the person with `request`
  // once no other sheet is shown where nothing kept answers it. Allow and Don't Allow are kept, and
  // Escape keeps nothing. kSuccess with `allowed` set, or kNoCall if no sheet could be shown.
  // `what` says for the log what the guest asked to do.
  base::Async<SystemCallError> letUse(std::string guest, std::string entry, const char *what,
                                      Request request, bool &allowed) {
    const Item use{Item::Kind::kUse, std::move(entry), false};
    request.footnote = "You can change this in Settings > Privacy.";
    auto settled = [&] {
      auto approvals = load();
      const auto *review = approvals.find(guest);
      allowed = review && std::ranges::contains(review->approved, use);
      return allowed || (review && std::ranges::contains(review->declined, use));
    };
    while (!settled()) {
      if (busy_) {
        co_await turn_;
        continue;
      }
      std::optional<bool> answer;
      auto status = co_await ask(std::move(request), answer);
      if (status != SystemCallError::kSuccess) {
        co_return status;
      }
      allowed = answer.value_or(false);
      if (answer) {
        // Read again, so nothing written while the sheet was shown is lost.
        auto approvals = load();
        approvals.answer(guest, *answer ? std::vector{use} : std::vector<Item>{},
                         *answer ? std::vector<Item>{} : std::vector{use});
        keepAnswers(approvals);
      }
      base::logInfo("%s asked to %s: %s.", leafOf(guest).c_str(), what,
                    allowed ? "allowed" : "not allowed");
      break;
    }
    co_return SystemCallError::kSuccess;
  }

  // A guest's programs, as a sheet names them. The guest every command shares is Linux to a person;
  // another is known by its name.
  static std::string programsIn(const std::string &guest) {
    return filesystem::sameName(guest, applications::kLinux) ? "Programs in Linux"
           : applications::isLinux(guest)                    ? "Programs in this Linux guest"
                                                             : leafOf(guest);
  }

  // What is approved for the Linux guest: the folders, in the order they were, the network's uses
  // and game controllers.
  std::vector<Item> guestAccess(const std::string &guest) {
    auto approvals = load();
    const auto *review = approvals.find(guest);
    return review ? review->approved : std::vector<Item>{};
  }

  // Forgets every answer about a guest that is removed.
  void forgetGuest(const std::string &guest) {
    auto approvals = load();
    if (approvals.forget(guest)) {
      keepAnswers(approvals);
    }
  }

  // Waits until a person is at the window a proposal's program runs in, and then shows its sheet.
  base::Async<SystemCallError> askToChange(ProposalAsk &asking, const std::vector<Change> &changes,
                                           std::optional<bool> &answer) {
    auto count = changes.size();
    auto what = (count == 1) ? std::string("a setting") : std::to_string(count) + " settings";
    // On a connection of its own, whose end withdraws it.
    if (auto opened = co_await base::openService(executor_, "windows"); opened.ok()) {
      asking.compositor = std::make_unique<base::rpc::Client>(
          executor_, opened.handles.service.take(), rpc::Compositor::kInterfaceId);
      rpc::Compositor::Client compositor(*asking.compositor);
      asking.compositor->start();
      if (!asking.ended) {
        auto waiting = compositor.attendRequest();
        auto programs = waiting.initPrograms(static_cast<unsigned>(asking.programs.size()));
        for (unsigned index = 0; index < programs.size(); ++index) {
          programs.set(index, asking.programs[index]);
        }
        waiting.setApplication(asking.guest.c_str());
        waiting.setLine(("Change " + what + "?").c_str());
        // Asked even where there is no such window, as every other sheet is.
        (void)co_await waiting.send();
      }
      asking.compositor.reset();
    }
    while (busy_ && !asking.ended) {
      co_await turn_;
    }
    if (asking.ended) {
      co_return SystemCallError::kCanceled;
    }

    Request request;
    request.window = "Change settings";
    request.name = "settings sheet for " + asking.asker();
    request.title = asking.asker() + " wants to change " + what;
    for (const auto &change : changes) {
      request.changes.push_back(change.title + ": " + change.from + " to " + change.to);
    }
    request.allow = "Change";
    auto status = co_await ask(std::move(request), answer, nullptr, &asking.sheet);
    co_return asking.ended ? SystemCallError::kCanceled : status;
  }

  // Shows `request` once it is this sheet's turn, which the caller waited for, and waits for the
  // person's answer, as AllowSheet::run gives it, and what was left checked; kNoCall if the sheet
  // could not be shown. `showing` is the sheet meanwhile, for ending it.
  base::Async<SystemCallError> ask(Request request, std::optional<bool> &answer,
                                   std::vector<bool> *checked = nullptr,
                                   AllowSheet **showing = nullptr) {
    busy_ = true;
    AllowSheet sheet(executor_, look_, std::move(request));
    if (showing) {
      *showing = &sheet;
    }
    auto shown = false;
    answer = co_await sheet.run(shown);
    if (showing) {
      *showing = nullptr;
    }
    if (checked) {
      *checked = sheet.checked();
    }
    busy_ = false;
    turn_.notify();
    co_return shown ? SystemCallError::kSuccess : SystemCallError::kNoCall;
  }

  // The network's uses the guest asks for that nothing kept for it answers. One that names no hosts
  // and was asked about some before is not asked about the whole internet.
  std::vector<Item> unansweredNetwork(const GuestAsk &asking) {
    std::vector<Item> uses;
    if (!asking.network) {
      return uses;
    }
    auto approvals = load();
    for (const auto &host : asking.hosts) {
      uses.push_back({Item::Kind::kUse, std::string(network::kHostUse) + host, false});
    }
    const auto *review = approvals.find(asking.guest);
    auto names = [](const Item &item) {
      return (item.kind == Item::Kind::kUse) && item.name.starts_with(network::kHostUse);
    };
    auto whole = [](const Item &item) {
      return (item.kind == Item::Kind::kUse) && (item.name == kLinuxNetwork[0]);
    };
    // What the whole internet holds needs no answer of its own.
    if (review && std::ranges::any_of(review->approved, whole)) {
      uses.clear();
    }
    auto given = review && (std::ranges::any_of(review->approved, names) ||
                            std::ranges::any_of(review->declined, names));
    if (asking.hosts.empty() && !given) {
      for (const auto *name : kLinuxNetwork) {
        uses.push_back({Item::Kind::kUse, name, false});
      }
    }
    return approvals.unanswered(asking.guest, uses);
  }

  // What a network use lets a Linux guest do, in a person's words.
  static Meaning meaningForLinux(const Item &use) {
    if (use.name == "network:internet") {
      return {"Connect to the internet", "They can send anything they can read, anywhere."};
    }
    if (use.name == "network:local") {
      return {"Connect to devices on your local network", "Such as printers and other computers."};
    }
    return meaningOf(use);
  }

  // Whether what is kept for the guest answers whether it may use `path`, setting `shared` if so.
  bool guestAnswer(const std::string &guest, const std::string &path, bool &shared) {
    auto approvals = load();
    const auto *review = approvals.find(guest);
    if (!review) {
      return false;
    }
    for (const auto &item : review->approved) {
      if ((item.kind == Item::Kind::kFolder) && filesystem::view::holds(item.name, path)) {
        shared = true;
        return true;
      }
    }
    for (const auto &item : review->declined) {
      if ((item.kind == Item::Kind::kFolder) && filesystem::view::same(item.name, path)) {
        shared = false;
        return true;
      }
    }
    return false;
  }

  // Shows a Bluetooth pairing's sheet once no other sheet is shown, unless it ended meanwhile, and
  // waits for its answer; `shown` says whether it was shown.
  base::Async<bool> pairDevice(PairingSheet &sheet, bool &shown) {
    shown = false;
    while (busy_ && !sheet.ended()) {
      co_await turn_;
    }
    if (sheet.ended()) {
      co_return true;
    }
    busy_ = true;
    auto paired = co_await sheet.run(shown);
    busy_ = false;
    turn_.notify();
    co_return paired;
  }

  // Wakes the sheets waiting for their turn, to see whether they ended.
  void nudge() { turn_.notify(); }

  base::Executor &executor() { return executor_; }
  Look &look() { return look_; }

  // Every answer about the person's keys.
  KeyAnswers keyAnswers() { return loadKeys(); }

  // Forgets the answer about `key` for `sandbox`; false if there was none.
  bool forgetKey(const std::string &sandbox, const std::string &key) {
    auto answers = loadKeys();
    return answers.forget(sandbox, key) && keepKeys(answers);
  }

  // Who may log in from another computer, read for each use as the approvals are, so that what the
  // test suite wrote is followed. `remoteGeneration` counts the changes made here, which
  // `remoteChanged` wakes those waiting for. See services/policy.md#remote-login.
  RemoteLogin remoteLogin() {
    RemoteLogin login;
    settings::Value value;
    settings::Diagnostic error;
    auto missing = false;
    if (settings::state::read(settings::state::file(kProgram, kRemoteLoginFile), value, missing,
                              error)) {
      if (!login.load(value)) {
        base::logWarning("Who may log in could not be read, so nobody may.");
      }
    } else if (!missing && !error.message.empty()) {
      base::logWarning("Who may log in could not be read, so nobody may: %s.",
                       error.format().c_str());
    }
    return login;
  }
  uint32_t remoteGeneration() const { return remoteGeneration_; }
  base::Waiters &remoteChanged() { return remoteChanged_; }

  // Turns Remote Login on, once the person agrees, or off. For a caller in a `remote` session,
  // kRemote where they would be asked, here and below; kCanceled if they did not agree.
  base::Async<SystemCallError> enableRemoteLogin(bool enabled, bool remote) {
    auto login = remoteLogin();
    if (login.enabled == enabled) {
      co_return SystemCallError::kSuccess;
    }
    if (enabled) {
      Request request;
      request.window = "Remote Login";
      request.name = "remote login sheet";
      request.title = "Let other computers log in to this one?";
      request.introduction = std::string("Whoever has a key you add can use this computer from ") +
                             (login.tunnels ? "a VPN." : "the local network or a VPN.");
      request.footnote = "Passwords are not accepted.";
      request.allow = "Turn On";
      if (auto status = co_await agree(std::move(request), remote);
          status != SystemCallError::kSuccess) {
        co_return status;
      }
      // Read again, so nothing kept while the sheet was shown is lost.
      login = remoteLogin();
    }
    login.enabled = enabled;
    base::logInfo("Remote Login was turned %s.", enabled ? "on" : "off");
    co_return keepRemoteLogin(login);
  }

  // Lets only VPNs reach it, or the local network too, once the person agrees if it is on.
  base::Async<SystemCallError> limitRemoteLogin(bool tunnels, bool remote) {
    auto login = remoteLogin();
    if (login.tunnels == tunnels) {
      co_return SystemCallError::kSuccess;
    }
    if (login.enabled && !tunnels) {
      Request request;
      request.window = "Remote Login";
      request.name = "remote login sheet";
      request.title = "Let the local network log in to this computer?";
      request.introduction = "Whoever has a key you added can then use this computer from the "
                             "local network, as well as from a VPN.";
      if (auto status = co_await agree(std::move(request), remote);
          status != SystemCallError::kSuccess) {
        co_return status;
      }
      login = remoteLogin();
    }
    login.tunnels = tunnels;
    co_return keepRemoteLogin(login);
  }

  // Keeps `key`, whose public key is as a line of a .pub file has it, once the person agrees if it
  // is given more than it has. kSuccess with `problem` a sentence for them if it cannot be kept.
  // `offered` is where the key came from if a client offered it.
  base::Async<SystemCallError> keepRemoteKey(RemoteKey key, bool remote, std::string &problem,
                                             OfferedKey *offered = nullptr) {
    auto read = ssh::readPublicKey(key.key, problem);
    if (!read) {
      co_return SystemCallError::kSuccess;
    }
    key.key = read->text();
    if (!RemoteLogin::usableName(key.name)) {
      problem = "Give the key a name of 1 to " + std::to_string(RemoteLogin::kLongestName) +
                " characters.";
      co_return SystemCallError::kSuccess;
    }
    settings::sandbox::Profile profile;
    if (!readProfile(key.profile, profile, problem)) {
      co_return SystemCallError::kSuccess;
    }
    key.profile = profile.name;
    auto held = co_await agentHolds(read->text());
    if (held.value_or(true)) {
      problem =
          held ? "This computer's key agent holds this key. Use one made on the other computer."
               : "Could not check the key with the key agent.";
      co_return SystemCallError::kSuccess;
    }

    auto login = remoteLogin();
    auto known = login.find(key.key) != nullptr;
    if (login.widens(key, settings::sandbox::kFullAccess)) {
      Request request;
      request.window = "Remote Login";
      request.name = "remote key sheet";
      request.title = known ? "Give " + key.name + " more access?"
                            : "Let " + key.name + " log in to this computer?";
      if (offered) {
        request.introduction = "ssh at " + offered->address + " offers this key:";
        request.footnote = "This computer's fingerprint, which ssh shows when it first connects: " +
                           fingerprintOf(remoteHost_);
      }
      request.path = ssh::kindOf(read->type) + " " + fingerprintOf(read->blob);
      request.changes.push_back(
          profile.full ? "It can run programs, read and change your files, and use your keys."
                       : "What it runs is confined to the " + profile.name + " profile.");
      if (key.run) {
        request.changes.push_back("It can start system programs with all they can do, such as "
                                  "installing the system.");
      }
      if (auto status = co_await agree(std::move(request), remote, offered);
          status != SystemCallError::kSuccess) {
        co_return status;
      }
      login = remoteLogin();
    }
    if (!known) {
      key.added = now();
    }
    auto name = key.name;
    if (!login.keep(std::move(key))) {
      problem =
          "Only " + std::to_string(RemoteLogin::kMostKeys) + " keys can be kept. Remove one first.";
      co_return SystemCallError::kSuccess;
    }
    base::logInfo("%s may log in under %s.", name.c_str(), profile.name.c_str());
    co_return keepRemoteLogin(login);
  }

  SystemCallError removeRemoteKey(const std::string &key) {
    auto login = remoteLogin();
    if (!login.remove(key)) {
      return SystemCallError::kNotFound;
    }
    return keepRemoteLogin(login);
  }

  // The key kept as `offered`, as SSH sends it, for the SSH server; kNotFound while it is off or
  // for a key not kept, and kAccessDenied for one the key agent holds. Sets `adding` instead for
  // one not kept that `offerRemoteKey` would ask about.
  base::Async<SystemCallError> admitRemoteKey(std::vector<uint8_t> offered, RemoteKey &key,
                                              bool &adding) {
    auto kept = [&](const RemoteLogin &login) -> const RemoteKey * {
      // Compared as bytes, before anything reads what a stranger sent.
      auto text = keys::base64(offered);
      for (const auto &each : login.keys()) {
        if (std::string_view(each.key).substr(each.key.find(' ') + 1) == text) {
          return login.enabled ? &each : nullptr;
        }
      }
      return nullptr;
    };
    auto login = remoteLogin();
    const auto *found = kept(login);
    if (std::string problem; !found && login.enabled && adding_ && !adding_->offered &&
                             ssh::readPublicKey(std::span<const uint8_t>(offered), problem)) {
      adding = true;
      co_return SystemCallError::kSuccess;
    }
    if (!found) {
      co_return SystemCallError::kNotFound;
    }
    auto held = co_await agentHolds(found->key);
    if (held.value_or(true)) {
      base::logWarning(held ? "%s was refused: this computer's key agent holds its key."
                            : "%s was refused: the key agent could not be asked about its key.",
                       found->name.c_str());
      co_return SystemCallError::kAccessDenied;
    }
    login = remoteLogin();
    found = kept(login);
    if (!found) {
      co_return SystemCallError::kNotFound;
    }
    key = *found;
    co_return SystemCallError::kSuccess;
  }

  // Has the first key a client offers that is not kept asked about, for `kAddingTime`, and kept as
  // `adding` says if the person agrees. One at a time.
  base::Async<SystemCallError> addRemoteComputer(std::shared_ptr<AddingComputer> adding,
                                                 bool remote) {
    if (remote) {
      co_return SystemCallError::kRemote;
    }
    if (adding_) {
      co_return SystemCallError::kBusy;
    }
    settings::sandbox::Profile profile;
    if (!readProfile(adding->wanted.profile, profile, adding->problem)) {
      co_return SystemCallError::kSuccess;
    }
    if (!remoteLogin().enabled) {
      adding->problem = "Turn on Remote Login first.";
      co_return SystemCallError::kSuccess;
    }
    adding_ = adding;
    executor_.spawn(limitAdding(adding));
    while (!adding->ended && !adding->status && (!adding->late || adding->offered)) {
      co_await adding->changed;
    }
    adding_.reset();
    if (adding->offered) {
      adding->offered->end();
      nudge();
    }
    co_return adding->status.value_or(adding->ended ? SystemCallError::kCanceled
                                                    : SystemCallError::kTimedOut);
  }

  // Asks the person about a key a client has proved it holds, for the computer being added, and
  // gives it as it is kept. One whose client goes before they answer leaves the wait for another to
  // go on.
  base::Async<SystemCallError> offerRemoteKey(std::shared_ptr<OfferedKey> offered, RemoteKey &key) {
    auto adding = adding_;
    std::string problem;
    auto read = ssh::readPublicKey(std::span<const uint8_t>(offered->key), problem);
    if (!adding || adding->offered || !read || !remoteLogin().enabled) {
      co_return SystemCallError::kNotFound;
    }
    adding->offered = offered;
    auto wanted = adding->wanted;
    wanted.key = read->text();
    if (wanted.name.empty()) {
      wanted.name = offered->address;
    }
    auto status = co_await keepRemoteKey(std::move(wanted), false, problem, offered.get());
    adding->offered.reset();
    if (!offered->ended || (status == SystemCallError::kSuccess)) {
      adding->status = status;
      adding->problem = problem;
    }
    adding->changed.notify();
    if (status != SystemCallError::kSuccess) {
      co_return status;
    }
    if (!problem.empty()) {
      co_return SystemCallError::kAccessDenied;
    }
    auto login = remoteLogin();
    const auto *found = login.find(read->text());
    if (!login.enabled || !found) {
      co_return SystemCallError::kNotFound;
    }
    key = *found;
    co_return SystemCallError::kSuccess;
  }

  // Lists a session of `key` from `address` and gives its number, or zero if the key is not kept.
  uint64_t beginRemoteSession(const std::string &key, const std::string &address) {
    auto login = remoteLogin();
    const auto *kept = login.find(key);
    if (!login.enabled || !kept) {
      return 0;
    }
    sessions_.push_back({++lastSession_, key, kept->name, address, now()});
    login.used(key, address, now());
    (void)keepRemoteLogin(login);
    return lastSession_;
  }

  // Whether the session goes on, which it does until the person ends it or takes its key away.
  bool remoteSessionGoesOn(uint64_t session) const {
    return std::ranges::contains(sessions_, session, &RemoteSession::session);
  }

  // Lists the session no more, which its server hears of; false if it was not listed.
  bool endRemoteSession(uint64_t session) {
    auto ended =
        std::erase_if(sessions_, [&](const auto &each) { return each.session == session; });
    if (ended) {
      changeRemoteLogin();
    }
    return ended;
  }

  const std::vector<RemoteSession> &remoteSessions() const { return sessions_; }

  // The key the server that is running proves this computer with, as SSH sends it, or empty.
  const std::vector<uint8_t> &remoteHost() const { return remoteHost_; }
  void setRemoteHost(std::vector<uint8_t> key) {
    remoteHost_ = std::move(key);
    changeRemoteLogin();
  }

  // Serves the Shell's bar the item that shows who is logged in.
  void connectItem(base::Channel client) { item_.connect(std::move(client)); }

  // The item's, whose one action ends the session it names.
  base::Async<bar::Form> activate(std::string entry) override {
    if (auto session = sessionOf(entry)) {
      (void)endRemoteSession(*session);
    }
    co_return bar::Form{};
  }

private:
  // Asks the person to agree to `request` once no other sheet is shown: kSuccess if they do,
  // kCanceled if not, kNoCall if it could not be shown, or kRemote at once for a `remote` session.
  // The sheet closes, and they have not agreed, if the client that `offered` a key goes.
  base::Async<SystemCallError> agree(Request request, bool remote, OfferedKey *offered = nullptr) {
    if (remote) {
      co_return SystemCallError::kRemote;
    }
    while (busy_ && !(offered && offered->ended)) {
      co_await turn_;
    }
    if (offered && offered->ended) {
      co_return SystemCallError::kCanceled;
    }
    std::optional<bool> answer;
    if (auto status =
            co_await ask(std::move(request), answer, nullptr, offered ? &offered->sheet : nullptr);
        status != SystemCallError::kSuccess) {
      co_return status;
    }
    co_return answer.value_or(false) ? SystemCallError::kSuccess : SystemCallError::kCanceled;
  }

  // Reads the sandbox profile `name`, or sets `problem` to a sentence for the person.
  static bool readProfile(const std::string &name, settings::sandbox::Profile &profile,
                          std::string &problem) {
    std::string error;
    if (!settings::sandbox::read(name, profile, error)) {
      problem = "There is no profile named " + name + ".";
      return false;
    }
    return true;
  }

  // Ends the wait for a computer to add once its time is up, unless a key is being asked about.
  base::Task limitAdding(std::shared_ptr<AddingComputer> adding) {
    auto timer = base::Timer::create();
    timer.setAfter(kAddingTime);
    (void)co_await base::Awaitable(executor_, timer.handle());
    adding->late = true;
    adding->changed.notify();
  }

  // Whether this computer's key agent holds `key`, so that programs here could log in with it, or
  // nothing if the agent could not be asked. See services/ssh.md#keys.
  base::Async<std::optional<bool>> agentHolds(std::string key) {
    auto opened = co_await base::openService(executor_, "keys");
    if (!opened.ok()) {
      base::logWarning("The key agent could not be reached: %ld.",
                       static_cast<long>(opened.status()));
      co_return std::nullopt;
    }
    base::rpc::Client transport(executor_, opened.handles.service.take(), rpc::Keys::kInterfaceId);
    rpc::Keys::Client agent(transport);
    transport.start();
    auto listed = co_await agent.listRequest().send();
    transport.stop();
    if (!listed.ok()) {
      base::logWarning("The key agent did not say which keys it holds: %ld.",
                       static_cast<long>(listed.status()));
      co_return std::nullopt;
    }
    for (auto held : listed.results().getKeys()) {
      std::string problem;
      auto read = ssh::readPublicKey(std::string_view(held.getLine().cStr()), problem);
      if (read && (read->text() == key)) {
        co_return true;
      }
    }
    co_return false;
  }

  SystemCallError keepRemoteLogin(const RemoteLogin &login) {
    settings::Diagnostic error;
    if (!settings::state::write(settings::state::file(kProgram, kRemoteLoginFile), login.save(),
                                error)) {
      base::logWarning("Who may log in could not be kept: %s.", error.format().c_str());
      return SystemCallError::kUnexpected;
    }
    std::erase_if(sessions_,
                  [&](const auto &each) { return !login.enabled || !login.find(each.key); });
    changeRemoteLogin();
    if (login.enabled) {
      executor_.spawn(startServer());
    }
    return SystemCallError::kSuccess;
  }

  // Has those following Remote Login, and the bar, hear what it is now.
  void changeRemoteLogin() {
    ++remoteGeneration_;
    remoteChanged_.notify();
    item_.publish(remoteItem(sessions_));
  }

  // Has the SSH server run, which one does until it hears that Remote Login is off. One told so
  // just now may be on its way out, and the next open starts another.
  base::Task startServer() {
    if (starting_) {
      co_return;
    }
    starting_ = true;
    for (auto attempt = 0; attempt < kServerStarts; ++attempt) {
      auto opened = co_await base::openService(executor_, "ssh");
      if (opened.ok()) {
        base::rpc::Client transport(executor_, opened.handles.service.take(),
                                    rpc::Ssh::kInterfaceId);
        rpc::Ssh::Client server(transport);
        transport.start();
        auto started = (co_await server.startedRequest().send()).ok();
        transport.stop();
        if (started) {
          starting_ = false;
          co_return;
        }
      }
      auto timer = base::Timer::create();
      timer.setAfter(kServerRetry);
      (void)co_await base::Awaitable(executor_, timer.handle());
    }
    starting_ = false;
    base::logWarning("The SSH server could not be started.");
  }

  // Whether a kept answer decides `use`, setting `allowed` if so: one for its sandbox, unless the
  // key asks at every use, when only a refusal does.
  bool kept(const KeyUse &use, bool &allowed) {
    if (use.sandbox.empty()) {
      return false;
    }
    auto answers = loadKeys();
    const auto *answer = answers.find(use.sandbox, use.key);
    if (!answer || (use.every && answer->allowed)) {
      return false;
    }
    allowed = answer->allowed;
    return true;
  }

  base::Async<SystemCallError> askKey(const KeyUse &use, bool &allowed) {
    KeySheet sheet(executor_, look_, use);
    auto shown = false;
    auto answer = co_await sheet.run(shown);
    if (!shown) {
      co_return SystemCallError::kNoCall;
    }
    allowed = answer.value_or(false);
    base::logInfo("%s asked to use %s: %s.", askerOf(use.sandbox, use.application).c_str(),
                  keyText(use.key, use.name).c_str(),
                  !answer ? "refused this time" : (allowed ? "allowed" : "not allowed"));
    // Escape and closing keep nothing, and neither does a key that asks at every use, nor a program
    // in no sandbox, which is asked only for such a key.
    if (answer && !use.every && !use.sandbox.empty()) {
      auto answers = loadKeys();
      answers.answer({use.sandbox, use.key, use.name, allowed, now()});
      keepKeys(answers);
    }
    co_return SystemCallError::kSuccess;
  }

  // The answers about keys as they are kept now, read for every use as the approvals are, so what
  // another program with the whole namespace wrote, such as the test suite, is followed.
  KeyAnswers loadKeys() {
    KeyAnswers answers;
    settings::Value value;
    settings::Diagnostic error;
    auto missing = false;
    if (settings::state::read(settings::state::file(kProgram, kKeysFile), value, missing, error)) {
      if (!answers.load(value)) {
        base::logWarning("The answers about keys could not be read.");
      }
    } else if (!missing && !error.message.empty()) {
      base::logWarning("The answers about keys could not be read: %s.", error.format().c_str());
    }
    return answers;
  }

  bool keepKeys(const KeyAnswers &answers) {
    settings::Diagnostic error;
    if (!settings::state::write(settings::state::file(kProgram, kKeysFile), answers.save(),
                                error)) {
      base::logWarning("The answers about keys could not be kept: %s.", error.format().c_str());
      return false;
    }
    return true;
  }

  // What the bundle `program` is in declares, and the reasons its manifest gives.
  SystemCallError read(const std::string &program, Asked &asked) {
    auto bundle = bundleOf(program);
    if (bundle.empty()) {
      base::logWarning("%s is not an installed application's program.", program.c_str());
      return SystemCallError::kInvalid;
    }
    asked.program = program;
    asked.bundle = bundle;
    asked.name = bundle.substr(bundle.rfind('/') + 1);

    std::string text;
    auto missing = false;
    auto path = bundle + "/Manifest.json";
    // Without a manifest it is not installed, and the Open service reviews only what is
    // (library/loader.md#installed-bundles).
    if (!readFile(path, text, missing)) {
      base::logWarning(missing ? "%s is missing, so it is not installed." : "%s could not be read.",
                       path.c_str());
      return SystemCallError::kNotFound;
    }

    loader::Declaration declaration;
    loader::Application application;
    std::string error;
    if (!loader::parseManifest(text, declaration, error) ||
        !loader::checkBundleDeclaration(declaration, asked.name, error)) {
      base::logWarning("%s is not a manifest the Loader would accept: %s.", path.c_str(),
                       error.c_str());
      return SystemCallError::kNotFound;
    }
    // Reasons only explain; a section the catalog would refuse just has none.
    if (loader::parseApplication(text, application, error)) {
      asked.reasons = std::move(application.reasons);
    }
    loader::LinuxTool tool;
    asked.linux = loader::parseLinuxTool(text, tool, error) && tool.provided;
    asked.items = asked.linux ? itemsOf(declaration, tool) : itemsOf(declaration);
    return SystemCallError::kSuccess;
  }

  // Whether the person would be asked anything before `asked` is opened.
  bool unsettled(const Asked &asked) {
    auto approvals = load();
    auto agreed = approvals.stampOf(asked.program);
    return !approvals.unanswered(asked.program, asked.items).empty() ||
           (!agreed.empty() && (stampOf(asked.bundle) != agreed));
  }

  // Asks the person about what is unanswered, and whether to open the bundle if it changed since
  // it was last opened, until neither is left: a bundle changed again while a sheet was shown is
  // asked about again, as that is not what the person agreed to open. Then keeps the bundle's
  // stamp. See services/policy.md#changed-applications.
  base::Async<SystemCallError> ask(const Asked &asked, std::vector<Item> &approved) {
    auto stamp = stampOf(asked.bundle);
    auto approvals = load();
    // What the person last agreed to open. A bundle with no stamp kept, one never opened or whose
    // answers were written without one or forgotten, is stamped without asking; one that cannot be
    // stamped now differs from any kept, so it is asked about.
    auto agreed = approvals.stampOf(asked.program);
    for (;;) {
      auto unanswered = approvals.unanswered(asked.program, asked.items);
      auto changed = !agreed.empty() && (stamp != agreed);
      if (unanswered.empty() && !changed) {
        break;
      }

      std::vector<Question> questions;
      for (const auto &item : unanswered) {
        questions.push_back({item, reasonFor(asked, item)});
      }
      auto asking = changed                                      ? Asking::kChanged
                    : (approvals.find(asked.program) != nullptr) ? Asking::kMore
                                                                 : Asking::kFirst;
      Sheet sheet(executor_, look_, asked.name, asked.program, std::move(questions), asking);
      auto shown = false;
      auto answers = co_await sheet.run(shown);
      if (!answers) {
        co_return shown ? SystemCallError::kCanceled : SystemCallError::kNoCall;
      }

      // Read again, so nothing written while the sheet was shown is lost.
      approvals = load();
      std::vector<Item> yes, no;
      for (size_t index = 0; index < unanswered.size(); ++index) {
        ((*answers)[index] ? yes : no).push_back(unanswered[index]);
      }
      approvals.answer(asked.program, yes, no);
      keepAnswers(approvals);
      agreed = stamp;
      stamp = stampOf(asked.bundle);
    }

    if (!stamp.empty() && (approvals.stampOf(asked.program) != stamp)) {
      approvals.keepStamp(asked.program, stamp);
      keepAnswers(approvals);
    }
    approved = approvals.approved(asked.program, asked.items);
    co_return SystemCallError::kSuccess;
  }

  // Keeps `approvals` as the answers, or logs why they could not be.
  bool keepAnswers(const Approvals &approvals) {
    settings::Diagnostic error;
    if (!settings::state::write(settings::state::file(kProgram, kApprovalsFile), approvals.save(),
                                error)) {
      base::logWarning("What was approved for applications could not be kept: %s.",
                       error.format().c_str());
      return false;
    }
    return true;
  }

  // The answers as they are kept now. Read for every review, so what another program with the whole
  // namespace wrote, such as the test suite, is followed.
  Approvals load() {
    Approvals approvals;
    settings::Value value;
    settings::Diagnostic error;
    auto missing = false;
    if (settings::state::read(settings::state::file(kProgram, kApprovalsFile), value, missing,
                              error)) {
      if (!approvals.load(value)) {
        base::logWarning("What was approved for applications could not be read.");
      }
    } else if (!missing && !error.message.empty()) {
      base::logWarning("What was approved for applications could not be read: %s.",
                       error.format().c_str());
    }
    return approvals;
  }

  // The recent documents, read for each use, so that a change another program with the whole
  // namespace wrote, as the test suite does, is followed.
  Recents loadRecents() {
    Recents recents;
    settings::Value value;
    settings::Diagnostic error;
    auto missing = false;
    if (settings::state::read(settings::state::file(kProgram, kRecentFile), value, missing,
                              error) &&
        !recents.load(value)) {
      base::logWarning("The recent documents could not be read, so none are kept.");
    } else if (!missing && !error.message.empty()) {
      base::logWarning("The recent documents could not be read: %s.", error.format().c_str());
    }
    return recents;
  }

  // How programs come back to their windows, read for each use as the recent documents are.
  Restores loadRestores() {
    Restores restores;
    settings::Value value;
    settings::Diagnostic error;
    auto missing = false;
    if (settings::state::read(settings::state::file(kProgram, kWindowsFile), value, missing,
                              error) &&
        !restores.load(value)) {
      base::logWarning("What windows hold could not be read, so none is kept.");
    } else if (!missing && !error.message.empty()) {
      base::logWarning("What windows hold could not be read: %s.", error.format().c_str());
    }
    return restores;
  }

  bool keepRestores(const Restores &restores) {
    settings::Diagnostic error;
    if (!settings::state::write(settings::state::file(kProgram, kWindowsFile), restores.save(),
                                error)) {
      base::logWarning("What windows hold could not be kept: %s.", error.format().c_str());
      return false;
    }
    return true;
  }

  bool keepFolders(const Folders &folders) {
    settings::Diagnostic error;
    if (!settings::state::write(settings::state::file(kProgram, kFoldersFile), folders.save(),
                                error)) {
      base::logWarning("The folders chosen for applications could not be kept: %s.",
                       error.format().c_str());
      return false;
    }
    return true;
  }

  bool keepEntries(const Entries &entries) {
    auto text = entries.save();
    if (!writeFile(settings::state::file(kProgram, kEntriesFile), text.data(), text.size())) {
      base::logWarning("The entries applications keep could not be kept (errno %d).", errno);
      return false;
    }
    return true;
  }

  static std::string iconPath(const std::string &name) {
    return settings::state::file(kProgram, std::string(kIconsFolder) + "/" + name + ".icons");
  }

  // Removes the icon set `name` once no entry names it.
  static void dropIcon(const Entries &entries, const std::string &name) {
    if (!name.empty() && !entries.uses(name)) {
      (void)::unlink(iconPath(name).c_str());
    }
  }

  bool keepRecents(const Recents &recents) {
    settings::Diagnostic error;
    if (!settings::state::write(settings::state::file(kProgram, kRecentFile), recents.save(),
                                error)) {
      base::logWarning("The recent documents could not be kept: %s.", error.format().c_str());
      return false;
    }
    return true;
  }

  // Forgets the documents no longer there, of those that may be looked for (Recents::lookedFor):
  // those whose folder is there without them. True if any were forgotten.
  static bool prune(Recents &recents) {
    std::vector<std::pair<std::string, std::string>> gone;
    for (const auto &recent : recents.all()) {
      if (!Recents::lookedFor(recent.path)) {
        continue;
      }
      struct stat status{};
      auto slash = recent.path.rfind('/');
      auto folder = (slash == 0) ? std::string("/") : recent.path.substr(0, slash);
      if ((::stat(recent.path.c_str(), &status) != 0) && (errno == ENOENT) &&
          (::stat(folder.c_str(), &status) == 0)) {
        gone.emplace_back(recent.application, recent.path);
      }
    }
    for (const auto &[application, path] : gone) {
      (void)recents.forget(application, path);
    }
    return !gone.empty();
  }

  base::Executor &executor_;
  Look look_;
  base::Waiters turn_;
  bool busy_ = false;

  // Who has a proposal waiting.
  std::set<std::string> proposing_;

  // The generation of what remoteLogin gives, never zero, which a caller has seen nothing at.
  base::Waiters remoteChanged_;
  uint32_t remoteGeneration_ = 1;

  // Who is logged in, and the number the last of them was given; the key the server proves this
  // computer with; whether the server is being started; and what the bar shows of it.
  std::vector<RemoteSession> sessions_;
  uint64_t lastSession_ = 0;
  std::vector<uint8_t> remoteHost_;
  bool starting_ = false;

  // The wait for a computer to add, while there is one.
  std::shared_ptr<AddingComputer> adding_;
  bar::Publisher item_;
};

// Who a caller is, as Provider.connect gives it.
struct CallerIdentity {
  std::string application;
  std::string sandbox;
  std::string guest;

  // Its session, and those that launched it, nearest first.
  std::vector<uint64_t> programs;

  // Whether it belongs to a remote session.
  bool remote = false;
};

// What a caller may ask, by the scopes of `policy` it was given.
struct Scopes {
  bool open = false;
  bool keys = false;
  bool bluetooth = false;
  bool manage = false;
  bool vms = false;
  bool windows = false;
  bool propose = false;
  bool ssh = false;
};

// One caller's connection, which knows what it may ask from the scopes the Loader gave it.
class Connection final : public rpc::Policy::Service {
public:
  Connection(Keeper &keeper, CallerIdentity identity, Scopes may)
      : keeper_(keeper), identity_(std::move(identity)), application_(identity_.application),
        may_(may) {}

  // As its caller goes, which nothing more is asked of a person for.
  void ended() {
    ended_ = true;
    keeper_.remoteChanged().notify();
    if (serves_) {
      keeper_.setRemoteHost({});
    }
    if (proposal_) {
      proposal_->end();
      keeper_.nudge();
    }
    if (adding_) {
      adding_->ended = true;
      adding_->changed.notify();
    }
    if (offered_) {
      offered_->end();
      keeper_.nudge();
    }
  }

  base::rpc::Handled review(ReviewContext context) override {
    std::string program = context.params().getProgram().cStr();
    if (!(may_.vms && keeper_.linuxTool(program)) && !mayOpen(context)) {
      co_return;
    }
    std::vector<Item> approved;
    auto status =
        co_await keeper_.review(std::move(program), context.params().getRemote(), approved);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    fill(context.results().initApproval(), approved);
    context.reply();
    co_return;
  }

  base::rpc::Handled keepRecent(KeepRecentContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    auto params = context.params();
    if (params.getFiles().size() > kMostKept) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    std::vector<std::pair<std::string, bool>> files;
    for (auto file : params.getFiles()) {
      files.emplace_back(file.getPath().cStr(), file.getWrite());
    }
    auto status = keeper_.keepRecent(params.getApplication().cStr(), files);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled recent(RecentContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    auto kept = keeper_.recent(context.params().getApplication().cStr());
    auto files = context.results().initFiles(static_cast<unsigned>(kept.size()));
    for (unsigned index = 0; index < files.size(); ++index) {
      files[index].setPath(kept[index].path.c_str());
      files[index].setWrite(kept[index].write);
      files[index].setUsed(kept[index].used);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetRecent(ForgetRecentContext context) override {
    if (!may_.open && !mayManage(context)) {
      co_return;
    }
    if (!keeper_.forgetRecent(context.params().getApplication().cStr(),
                              context.params().getPath().cStr())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled list(ListContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    Approvals approvals;
    Folders folders;
    auto kept = keeper_.list(approvals, folders);
    auto applications = context.results().initApplications(static_cast<unsigned>(kept.size()));
    unsigned index = 0;
    for (const auto &[application, held] : kept) {
      auto entry = applications[index++];
      entry.setApplication(application.c_str());
      if (held.review) {
        fillItems(entry.initApproved(static_cast<unsigned>(held.review->approved.size())),
                  held.review->approved);
        fillItems(entry.initDeclined(static_cast<unsigned>(held.review->declined.size())),
                  held.review->declined);
      }
      auto recent = entry.initRecent(static_cast<unsigned>(held.recent.size()));
      for (unsigned file = 0; file < recent.size(); ++file) {
        recent[file].setPath(held.recent[file].path.c_str());
        recent[file].setWrite(held.recent[file].write);
        recent[file].setUsed(held.recent[file].used);
      }
      auto chosen = entry.initFolders(static_cast<unsigned>(held.folders.size()));
      for (unsigned folder = 0; folder < chosen.size(); ++folder) {
        chosen[folder].setPath(held.folders[folder]->path.c_str());
        chosen[folder].setWrite(held.folders[folder]->write);
      }
    }
    auto answers = keeper_.keyAnswers();
    auto keys = context.results().initKeys(static_cast<unsigned>(answers.all().size()));
    for (unsigned index = 0; index < keys.size(); ++index) {
      const auto &answer = answers.all()[index];
      keys[index].setSandbox(answer.sandbox.c_str());
      keys[index].setKey(answer.key.c_str());
      keys[index].setName(answer.name.c_str());
      keys[index].setAllowed(answer.allowed);
      keys[index].setAnswered(answer.answered);
      keys[index].setAsker(askerOf(answer.sandbox, {}).c_str());
      keys[index].setText(keyText(answer.key, answer.name).c_str());
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled revoke(RevokeContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    auto item = itemOf(context.params().getItem());
    if (!item) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (!keeper_.revoke(context.params().getProgram().cStr(), *item)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetAnswers(ForgetAnswersContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    if (!keeper_.forgetAnswers(context.params().getProgram().cStr())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled useKey(UseKeyContext context) override {
    if (!may_.keys) {
      base::logWarning("%s asked about a key without policy:keys.", application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto params = context.params();
    KeyUse use{params.getSandbox().cStr(), params.getApplication().cStr(),
               params.getKey().cStr(),     params.getName().cStr(),
               params.getEvery(),          params.getRemote()};
    if (use.key.empty()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto allowed = false;
    auto status = co_await keeper_.useKey(std::move(use), allowed);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setAllowed(allowed);
    context.reply();
    co_return;
  }

  base::rpc::Handled bootFile(BootFileContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    auto params = context.params();
    BootFile file{params.getApplication().cStr(), params.getPath().cStr(),
                  params.getVolume().cStr()};
    if (file.path.empty()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto allowed = false;
    auto status = co_await keeper_.bootFile(std::move(file), allowed);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setAllowed(allowed);
    context.reply();
    co_return;
  }

  base::rpc::Handled pairDevice(PairDeviceContext context) override {
    if (!mayBluetooth(context)) {
      co_return;
    }
    auto params = context.params();
    if (params.getPasskey() > kLargestPasskey) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (pairing_) {
      context.fail(SystemCallError::kBusy);
      co_return;
    }
    // Made before anything waits, so an endPairing that follows at once finds it.
    std::string device = params.getDevice().cStr();
    auto sheet = std::make_shared<PairingSheet>(
        keeper_.executor(), keeper_.look(),
        PairingPrompt{device, params.getPasskey(), params.getCompare()});
    pairing_ = sheet;
    auto shown = false;
    auto paired = co_await keeper_.pairDevice(*sheet, shown);
    pairing_.reset();
    base::logInfo("Pairing with %s %s.", device.c_str(),
                  sheet->ended() ? "ended" : (paired ? "confirmed" : "canceled"));
    if (!shown && !sheet->ended()) {
      context.fail(SystemCallError::kNoCall);
      co_return;
    }
    context.results().setPaired(paired);
    context.reply();
    co_return;
  }

  base::rpc::Handled endPairing(EndPairingContext context) override {
    if (!mayBluetooth(context)) {
      co_return;
    }
    if (pairing_) {
      pairing_->end();
      // It may be waiting for another sheet.
      keeper_.nudge();
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetKey(ForgetKeyContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    if (!keeper_.forgetKey(context.params().getSandbox().cStr(),
                           context.params().getKey().cStr())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled keepFolder(KeepFolderContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    auto params = context.params();
    auto kept = false;
    auto status = keeper_.keepFolder(params.getApplication().cStr(), params.getPath().cStr(),
                                     params.getWrite(), kept);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setKept(kept);
    context.reply();
    co_return;
  }

  base::rpc::Handled folders(FoldersContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    auto kept = keeper_.loadFolders().of(context.params().getApplication().cStr());
    auto folders = context.results().initFolders(static_cast<unsigned>(kept.size()));
    for (unsigned index = 0; index < folders.size(); ++index) {
      folders[index].setPath(kept[index].path.c_str());
      folders[index].setWrite(kept[index].write);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled guestAccess(GuestAccessContext context) override {
    std::string guest = context.params().getGuest().cStr();
    if (!mayAskFor(context, guest)) {
      co_return;
    }
    auto results = context.results();
    std::vector<Item> kept;
    std::vector<std::string> reached;
    for (auto &item : keeper_.guestAccess(guest)) {
      if (item.kind == Item::Kind::kFolder) {
        kept.push_back(std::move(item));
      } else if (item.name == "network:local") {
        results.setLocal(true);
      } else if (item.name == "network:internet") {
        results.setInternet(true);
      } else if (item.name == kLinuxControllers) {
        results.setControllers(true);
      } else if (item.name.starts_with(network::kHostUse)) {
        reached.push_back(item.name.substr(network::kHostUse.size()));
      }
    }
    auto folders = results.initFolders(static_cast<unsigned>(kept.size()));
    for (unsigned index = 0; index < folders.size(); ++index) {
      folders[index].setPath(kept[index].name.c_str());
      folders[index].setWrite(kept[index].write);
    }
    auto hosts = results.initHosts(static_cast<unsigned>(reached.size()));
    for (unsigned index = 0; index < hosts.size(); ++index) {
      hosts.set(index, reached[index].c_str());
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled shareFolder(ShareFolderContext context) override {
    Keeper::GuestAsk asking;
    asking.guest = context.params().getGuest().cStr();
    if (!mayAskFor(context, asking.guest)) {
      co_return;
    }
    asking.path = context.params().getPath().cStr();
    asking.network = context.params().getNetwork();
    asking.remote = context.params().getRemote();
    for (auto host : context.params().getHosts()) {
      asking.hosts.emplace_back(host.cStr());
    }
    if ((asking.hosts.size() > kMostHosts) || !std::ranges::all_of(asking.hosts, network::isHost) ||
        (!asking.path.empty() &&
         (!filesystem::view::checkPath(asking.path) || filesystem::view::withheld(asking.path)))) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    if (!asking.path.empty()) {
      asking.path = filesystem::view::normal(asking.path);
    }
    auto shared = false;
    auto status = co_await keeper_.shareFolder(std::move(asking), shared);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setShared(shared);
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetGuest(ForgetGuestContext context) override {
    std::string guest = context.params().getGuest().cStr();
    if (!mayAskFor(context, guest)) {
      co_return;
    }
    // What is answered about Linux is a person's to forget, and about a tool its bundle's.
    if (!guest.starts_with(applications::kIsolatedLinux)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    keeper_.forgetGuest(guest);
    context.reply();
    co_return;
  }

  base::rpc::Handled useControllers(UseControllersContext context) override {
    std::string guest = context.params().getGuest().cStr();
    if (!mayAskFor(context, guest)) {
      co_return;
    }
    if (!applications::isLinux(guest)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto allowed = false;
    auto status = co_await keeper_.useControllers(std::move(guest), allowed);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setAllowed(allowed);
    context.reply();
    co_return;
  }

  base::rpc::Handled useDesktop(UseDesktopContext context) override {
    std::string guest = context.params().getGuest().cStr();
    if (!mayAskFor(context, guest)) {
      co_return;
    }
    if (!applications::isLinux(guest)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto allowed = false;
    auto status = co_await keeper_.useDesktop(std::move(guest), allowed);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setAllowed(allowed);
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetFolder(ForgetFolderContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    if (!keeper_.forgetFolder(context.params().getApplication().cStr(),
                              context.params().getPath().cStr())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled keepEntry(KeepEntryContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    auto params = context.params();
    auto given = params.getEntry();
    loader::KeptEntry entry;
    entry.id = given.getId().cStr();
    entry.launch.name = given.getName().cStr();
    for (auto argument : given.getArguments()) {
      entry.launch.arguments.emplace_back(argument.cStr());
    }
    for (auto keyword : given.getKeywords()) {
      entry.launch.keywords.emplace_back(keyword.cStr());
    }
    // The Open service has turned extensions into the types they name.
    for (auto type : given.getTypes()) {
      entry.opens.types.emplace_back(type.cStr());
    }
    for (auto scheme : given.getSchemes()) {
      entry.opens.schemes.emplace_back(scheme.cStr());
    }
    auto icon = params.getIcon();
    auto status = keeper_.keepEntry(params.getApplication().cStr(), std::move(entry),
                                    std::vector<uint8_t>(icon.begin(), icon.end()));
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled entries(EntriesContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    auto kept = keeper_.loadEntries().of(context.params().getApplication().cStr());
    auto entries = context.results().initEntries(static_cast<unsigned>(kept.size()));
    for (unsigned index = 0; index < entries.size(); ++index) {
      fillEntry(entries[index], kept[index]);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetEntry(ForgetEntryContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    if (!keeper_.forgetEntry(context.params().getApplication().cStr(),
                             context.params().getId().cStr())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled keepWindow(KeepWindowContext context) override {
    if (!mayWindows(context)) {
      co_return;
    }
    auto status = keeper_.keepWindow(context.params().getApplication().cStr(),
                                     window::read(context.params().getRestore()));
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetWindow(ForgetWindowContext context) override {
    if (!mayWindows(context)) {
      co_return;
    }
    auto status = keeper_.forgetWindow(context.params().getApplication().cStr(),
                                       context.params().getId().cStr());
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled retainWindows(RetainWindowsContext context) override {
    if (!mayWindows(context)) {
      co_return;
    }
    auto named = context.params().getWindows();
    if (named.size() > kMostWindows) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    std::vector<std::pair<std::string, std::string>> windows;
    for (auto window : named) {
      windows.emplace_back(window.getApplication().cStr(), window.getId().cStr());
    }
    if (auto status = keeper_.retainWindows(windows); status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled window(WindowContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    auto found =
        keeper_.window(context.params().getApplication().cStr(), context.params().getId().cStr());
    if (!found) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    desktop::window::write(*found, context.results().initRestore());
    context.reply();
    co_return;
  }

  base::rpc::Handled windows(WindowsContext context) override {
    if (!mayOpen(context)) {
      co_return;
    }
    auto kept = keeper_.windows(context.params().getApplication().cStr());
    auto ids = context.results().initIds(static_cast<unsigned>(kept.size()));
    for (unsigned index = 0; index < ids.size(); ++index) {
      ids.set(index, kept[index].c_str());
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled propose(ProposeContext context) override {
    if (!may_.propose) {
      base::logWarning("%s proposed settings without policy:propose.", application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    if (identity_.remote) {
      context.fail(SystemCallError::kRemote);
      co_return;
    }
    if (proposal_) {
      context.fail(SystemCallError::kBusy);
      co_return;
    }
    auto asking = std::make_shared<ProposalAsk>();
    asking->guest = identity_.guest;
    asking->sandbox = identity_.sandbox;
    asking->application = identity_.application;
    asking->programs = identity_.programs;
    for (auto change : context.params().getChanges()) {
      asking->proposed.push_back({change.getKey().cStr(), change.getValue().cStr()});
    }
    proposal_ = asking;
    auto outcome = ::ProposalOutcome::DECLINED;
    std::string problem;
    auto status = co_await keeper_.propose(asking, outcome, problem);
    proposal_.reset();
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setOutcome(outcome);
    context.results().setProblem(problem.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled remoteLogin(RemoteLoginContext context) override {
    if (!may_.ssh && !mayManage(context)) {
      co_return;
    }
    while ((keeper_.remoteGeneration() == context.params().getSeen()) && !ended_) {
      co_await keeper_.remoteChanged();
    }
    auto login = keeper_.remoteLogin();
    context.results().setGeneration(keeper_.remoteGeneration());
    auto into = context.results().initLogin();
    into.setEnabled(login.enabled);
    into.setTunnels(login.tunnels);
    auto keys = into.initKeys(static_cast<unsigned>(login.keys().size()));
    for (unsigned index = 0; index < keys.size(); ++index) {
      fillRemoteKey(keys[index], login.keys()[index]);
    }
    if (const auto &host = keeper_.remoteHost(); !host.empty()) {
      into.setFingerprint(fingerprintOf(host).c_str());
    }
    const auto &listed = keeper_.remoteSessions();
    auto sessions = into.initSessions(static_cast<unsigned>(listed.size()));
    for (unsigned index = 0; index < sessions.size(); ++index) {
      sessions[index].setSession(listed[index].session);
      sessions[index].setKey(listed[index].key.c_str());
      sessions[index].setName(listed[index].name.c_str());
      sessions[index].setAddress(listed[index].address.c_str());
      sessions[index].setBegan(listed[index].began);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled enableRemoteLogin(EnableRemoteLoginContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    answer(context,
           co_await keeper_.enableRemoteLogin(context.params().getEnabled(), identity_.remote));
    co_return;
  }

  base::rpc::Handled limitRemoteLogin(LimitRemoteLoginContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    answer(context,
           co_await keeper_.limitRemoteLogin(context.params().getTunnels(), identity_.remote));
    co_return;
  }

  base::rpc::Handled keepRemoteKey(KeepRemoteKeyContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    auto params = context.params();
    RemoteKey key{params.getLine().cStr(), params.getName().cStr(), params.getProfile().cStr(),
                  params.getRun()};
    std::string problem;
    auto status = co_await keeper_.keepRemoteKey(std::move(key), identity_.remote, problem);
    context.results().setProblem(problem.c_str());
    answer(context, status);
    co_return;
  }

  base::rpc::Handled removeRemoteKey(RemoveRemoteKeyContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    answer(context, keeper_.removeRemoteKey(context.params().getKey().cStr()));
    co_return;
  }

  base::rpc::Handled admitRemoteKey(AdmitRemoteKeyContext context) override {
    if (!maySsh(context)) {
      co_return;
    }
    auto offered = context.params().getKey();
    RemoteKey key;
    auto adding = false;
    auto status = co_await keeper_.admitRemoteKey({offered.begin(), offered.end()}, key, adding);
    if (adding) {
      context.results().setAdding(true);
    } else if (status == SystemCallError::kSuccess) {
      fillRemoteKey(context.results().initKey(), key);
    }
    answer(context, status);
    co_return;
  }

  base::rpc::Handled addRemoteComputer(AddRemoteComputerContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    if (adding_) {
      context.fail(SystemCallError::kBusy);
      co_return;
    }
    auto params = context.params();
    auto adding = std::make_shared<AddingComputer>(
        keeper_.executor(),
        RemoteKey{{}, params.getName().cStr(), params.getProfile().cStr(), params.getRun()});
    adding_ = adding;
    auto status = co_await keeper_.addRemoteComputer(adding, identity_.remote);
    adding_.reset();
    context.results().setProblem(adding->problem.c_str());
    answer(context, status);
    co_return;
  }

  base::rpc::Handled offerRemoteKey(OfferRemoteKeyContext context) override {
    if (!maySsh(context)) {
      co_return;
    }
    if (offered_) {
      context.fail(SystemCallError::kBusy);
      co_return;
    }
    auto params = context.params();
    auto offered = std::make_shared<OfferedKey>();
    offered->key.assign(params.getKey().begin(), params.getKey().end());
    offered->address = params.getAddress().cStr();
    offered_ = offered;
    RemoteKey key;
    auto status = co_await keeper_.offerRemoteKey(offered, key);
    offered_.reset();
    if (status == SystemCallError::kSuccess) {
      fillRemoteKey(context.results().initKey(), key);
    }
    answer(context, status);
    co_return;
  }

  base::rpc::Handled remoteSession(RemoteSessionContext context) override {
    if (!maySsh(context)) {
      co_return;
    }
    auto session = keeper_.beginRemoteSession(context.params().getKey().cStr(),
                                              context.params().getAddress().cStr());
    if (!session) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    while (!ended_ && keeper_.remoteSessionGoesOn(session)) {
      co_await keeper_.remoteChanged();
    }
    (void)keeper_.endRemoteSession(session);
    context.reply();
    co_return;
  }

  base::rpc::Handled serveRemoteLogin(ServeRemoteLoginContext context) override {
    if (!maySsh(context)) {
      co_return;
    }
    auto key = context.params().getKey();
    serves_ = true;
    keeper_.setRemoteHost({key.begin(), key.end()});
    context.reply();
    co_return;
  }

  base::rpc::Handled endRemoteSession(EndRemoteSessionContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    answer(context, keeper_.endRemoteSession(context.params().getSession())
                        ? SystemCallError::kSuccess
                        : SystemCallError::kNotFound);
    co_return;
  }

private:
  // Replies, or fails the call where `status` says it failed.
  template <typename Context> static void answer(Context &context, SystemCallError status) {
    if (status == SystemCallError::kSuccess) {
      context.reply();
    } else {
      context.fail(status);
    }
  }

  // Whether the caller was given policy:ssh, failing the call if not.
  template <typename Context> bool maySsh(Context &context) {
    if (!may_.ssh) {
      base::logWarning("%s asked for what the SSH server asks without policy:ssh.",
                       application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
    }
    return may_.ssh;
  }

  static void fillEntry(::KeptEntry::Builder into, const loader::KeptEntry &entry) {
    into.setId(entry.id.c_str());
    into.setName(entry.launch.name.c_str());
    auto arguments = into.initArguments(static_cast<unsigned>(entry.launch.arguments.size()));
    for (unsigned index = 0; index < arguments.size(); ++index) {
      arguments.set(index, entry.launch.arguments[index].c_str());
    }
    auto keywords = into.initKeywords(static_cast<unsigned>(entry.launch.keywords.size()));
    for (unsigned index = 0; index < keywords.size(); ++index) {
      keywords.set(index, entry.launch.keywords[index].c_str());
    }
    auto types = into.initTypes(static_cast<unsigned>(entry.opens.types.size()));
    for (unsigned index = 0; index < types.size(); ++index) {
      types.set(index, entry.opens.types[index].c_str());
    }
    auto schemes = into.initSchemes(static_cast<unsigned>(entry.opens.schemes.size()));
    for (unsigned index = 0; index < schemes.size(); ++index) {
      schemes.set(index, entry.opens.schemes[index].c_str());
    }
  }

  // Whether the caller was given policy:open, failing the call if not.
  template <typename Context> bool mayOpen(Context &context) {
    if (!may_.open) {
      base::logWarning("%s asked for what the Open service asks without policy:open.",
                       application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
    }
    return may_.open;
  }

  // Whether the caller was given policy:bluetooth, failing the call if not.
  template <typename Context> bool mayBluetooth(Context &context) {
    if (!may_.bluetooth) {
      base::logWarning("%s asked to show a pairing without policy:bluetooth.",
                       application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
    }
    return may_.bluetooth;
  }

  // Whether the caller was given policy:manage, failing the call if not.
  template <typename Context> bool mayManage(Context &context) {
    if (!may_.manage) {
      base::logWarning("%s asked for what the Privacy page asks without policy:manage.",
                       application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
    }
    return may_.manage;
  }

  // Whether the caller was given policy:windows, failing the call if not.
  template <typename Context> bool mayWindows(Context &context) {
    if (!may_.windows) {
      base::logWarning("%s asked for what the compositor asks without policy:windows.",
                       application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
    }
    return may_.windows;
  }

  // Whether the caller was given policy:vms and `guest` is a Linux guest, failing the call if not.
  template <typename Context> bool mayAskFor(Context &context, const std::string &guest) {
    if (!may_.vms) {
      base::logWarning("%s asked what Linux may use without policy:vms.", application_.c_str());
      context.fail(SystemCallError::kAccessDenied);
      return false;
    }
    if (!keeper_.isGuest(guest)) {
      context.fail(SystemCallError::kInvalid);
      return false;
    }
    return true;
  }

  Keeper &keeper_;
  const CallerIdentity identity_;
  const std::string &application_;
  const Scopes may_;

  // The caller has gone, which a wait for a change to Remote Login ends at.
  bool ended_ = false;

  // Whether it is the SSH server, which named this computer's key.
  bool serves_ = false;

  // What it proposed and waits for an answer to.
  std::shared_ptr<ProposalAsk> proposal_;

  // Its wait for a computer to add, if it is Settings', and the key it has the person asked about,
  // if it is the SSH server.
  std::shared_ptr<AddingComputer> adding_;
  std::shared_ptr<OfferedKey> offered_;

  // The pairing sheet pairDevice is showing, or waiting to show.
  std::shared_ptr<PairingSheet> pairing_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Keeper &keeper)
      : executor_(executor), keeper_(keeper) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::erase_if(callers_, [](const Caller &caller) {
      return caller.server->finished() && caller.server->idle();
    });

    if (context.params().getService() == kItemService) {
      keeper_.connectItem(context.paramHandles.client.take());
      context.reply();
      co_return;
    }

    Scopes may;
    for (auto each : context.params().getScopes()) {
      std::string_view scope(each.cStr());
      may.open = may.open || (scope == kOpenScope);
      may.keys = may.keys || (scope == kKeysScope);
      may.bluetooth = may.bluetooth || (scope == kBluetoothScope);
      may.manage = may.manage || (scope == kManageScope);
      may.vms = may.vms || (scope == kVmsScope);
      may.windows = may.windows || (scope == kWindowsScope);
      may.propose = may.propose || (scope == kProposeScope);
      may.ssh = may.ssh || (scope == kSshScope);
    }
    CallerIdentity identity{context.params().getApplication().cStr(),
                            context.params().getSandbox().cStr(),
                            context.params().getGuest().cStr(),
                            {context.params().getSession()},
                            context.params().getRemote() != 0};
    for (auto launcher : context.params().getLaunchers()) {
      identity.programs.push_back(launcher);
    }

    Caller caller;
    caller.connection = std::make_unique<Connection>(keeper_, std::move(identity), may);
    caller.server = std::make_unique<rpc::Policy::Server>(
        executor_, context.paramHandles.client.take(), *caller.connection);
    if (may.propose || may.manage || may.ssh) {
      caller.server->onEnded(
          [](void *connection) { static_cast<Connection *>(connection)->ended(); },
          caller.connection.get());
    }
    caller.server->start();
    callers_.push_back(std::move(caller));

    context.reply();
    co_return;
  }

private:
  // The server is declared after what it answers through, so it is destroyed first.
  struct Caller {
    std::unique_ptr<Connection> connection;
    std::unique_ptr<rpc::Policy::Server> server;
  };

  base::Executor &executor_;
  Keeper &keeper_;
  std::vector<Caller> callers_;
};
} // namespace
} // namespace desktop::policy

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
    desktop::policy::Keeper keeper(executor);
    desktop::policy::ProviderImplementation provided(executor, keeper);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();

    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The Policy service stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
