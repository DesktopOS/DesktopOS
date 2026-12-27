/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <applications/catalog.h>
#include <base/channel.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cerrno>
#include <cstdio>
#include <exception>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <open.rpc.h>
#include <open/intent.h>
#include <open/recent.h>
#include <policy.rpc.h>
#include <settings/json.h>
#include <settings/opening.h>
#include <settings/value.h>
#include <spawn.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <window.rpc.h>
#include <window/window.h>

// Opening: the Open service starts a program as itself, bounded by its own declaration and seeing
// what an opened program sees (its data directory, the system volume, a private /tmp, what its
// manifest's `files` adds and the files of its intent), and only a caller given open:command runs
// command lines. It opens files with the application chosen for their type, which a helper seeing
// only them reads, and gives a running single instance each later opening of its application.
// Loader.widen, Loader.share and Open.give add to a running program's view. Checked through
// AccessProbe, run as a command line and installed as bundles with launch entries and with `opens`.
// See library/loader.md#opened-programs and services/open.md.
namespace desktop::opening_test {
namespace {

// AccessProbe's exit codes; see apps/accessprobe/accessprobe.cpp.
constexpr int kAllowed = 0;
constexpr int kFailed = 1;
constexpr int kMissing = 2;
constexpr int kRefused = 13;

constexpr const char *kProbe = "/Desktop/Apps/AccessProbe";

// A URL the probe ignores, given so that it has an intent and so runs without a Terminal, which a
// program opened with none and no windows would get.
constexpr const char *kNoTerminal = "probe:none";

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  void expect(int got, int wanted, const char *what) {
    if (got != wanted) {
      desktop::base::logError("Opening: %s gave %d, wanted %d.", what, got, wanted);
      ++failures;
    }
  }
};

// Waits up to ten seconds for `process` to end. Its exit code, or kFailed.
int exitOf(const base::Process &process) {
  long code = kFailed;
  for (int waited = 0; waited < 1000; ++waited) {
    if (process.tryExitCode(&code)) {
      return static_cast<int>(code);
    }
    usleep(10'000);
  }
  return kFailed;
}

// Runs a command line through the Open service, as the launcher does, and returns its exit code,
// or a negated status if the service refused it.
int command(std::vector<std::string> arguments) {
  auto opened = base::openService("open");
  if (!opened.ok()) {
    return -static_cast<int>(opened.status());
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  auto request = broker.commandRequest();
  auto list = request.initArguments(static_cast<unsigned>(arguments.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    list.set(index, arguments[index].c_str());
  }
  auto answer = request.send().wait();
  if (!answer.ok()) {
    return -static_cast<int>(answer.status());
  }
  return exitOf(answer.handles.process.take());
}

// Opens the application at `path` with the launch entry `entry`, or the entry it keeps as `kept`,
// and an intent of `url` and `files`, and returns its exit code, or a negated status if the service
// refused it.
int application(const std::string &path, const std::string &entry, const std::string &url,
                const std::vector<std::string> &files = {}, const std::string &kept = {}) {
  auto opened = base::openService("open");
  if (!opened.ok()) {
    return -static_cast<int>(opened.status());
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  auto request = broker.applicationRequest();
  request.setPath(path.c_str());
  request.setEntry(entry.c_str());
  request.setKept(kept.c_str());
  auto intent = request.initIntent();
  intent.setUrl(url.c_str());
  auto given = intent.initFiles(static_cast<unsigned>(files.size()));
  for (unsigned index = 0; index < given.size(); ++index) {
    given[index].setPath(files[index].c_str());
  }
  auto answer = request.send().wait();
  if (!answer.ok()) {
    return -static_cast<int>(answer.status());
  }
  return exitOf(answer.handles.process.take());
}

// Starts `program` with `arguments` through posix_spawn and returns its exit code, or -1.
int run(const std::string &program, std::vector<std::string> arguments) {
  arguments.insert(arguments.begin(), program);
  std::vector<char *> pointers;
  for (auto &argument : arguments) {
    pointers.push_back(argument.data());
  }
  pointers.push_back(nullptr);
  char *environment[] = {nullptr};
  pid_t child = -1;
  if (posix_spawn(&child, program.c_str(), nullptr, nullptr, pointers.data(), environment)) {
    return -1;
  }
  int status = 0;
  if ((waitpid(child, &status, 0) != child) || !WIFEXITED(status)) {
    return -1;
  }
  return WEXITSTATUS(status);
}

bool write(const std::string &path, const std::string &bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  return bool(out.flush());
}

std::string read(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// What the Policy service keeps of what a person approved applications to do. The suite writes it,
// as only a program seeing the whole namespace may, so opening an installed bundle asks no one: the
// review sheet itself needs a person. See services/policy.md.
const std::string kApprovals = "/User/State/Policy/Approvals.json";
const std::string kFolders = "/User/State/Policy/Folders.json";
const std::string kRecent = "/User/State/Policy/Recent.json";

// Answers OpenProbe's review sheet: its use of the local network, and its folder `declared`, each
// approved or declined. Its use of `open` is not asked about.
bool answer(const std::string &program, const std::string &declared, bool local, bool folder) {
  (void)mkdir("/User/State/Policy", 0700);
  auto use = R"({"uses": "network:local"})";
  auto folderItem = R"({"folder": ")" + declared + R"(", "write": true})";
  auto approved =
      std::string(local ? use : "") + ((local && folder) ? ", " : "") + (folder ? folderItem : "");
  auto declined = std::string(local ? "" : use) + ((!local && !folder) ? ", " : "") +
                  (folder ? "" : folderItem);
  return write(kApprovals, R"({"applications": {")" + program + R"(": {"approved": [)" + approved +
                               R"(], "declined": [)" + declined + "]}}}");
}

// The Privacy page's calls, with OpenProbe's answers approving both what it declares: what is kept
// is listed, and what is taken away is gone from its next opening. See services/policy.md.
void privacy(Checks &checks, const std::string &program, const std::string &declared) {
  auto opened = base::openService("policy");
  if (!opened.ok()) {
    checks.expect(static_cast<int>(opened.status()), 0, "opening the Policy service");
    return;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Policy::kInterfaceId);
  rpc::Policy::Client policy(transport);

  // How many items are listed as approved, each with the words that describe it, or -1 for an
  // application not listed.
  auto approvedOf = [&] {
    int approved = -1;
    auto listed = policy.listRequest().send().wait();
    if (listed.ok()) {
      for (auto kept : listed.results().getApplications()) {
        if (std::string(kept.getApplication().cStr()) == program) {
          approved = 0;
          for (auto item : kept.getApproved()) {
            approved += (item.getText().size() != 0) ? 1 : 0;
          }
        }
      }
    }
    return approved;
  };
  auto revoke = [&] {
    auto request = policy.revokeRequest();
    request.setProgram(program.c_str());
    auto item = request.initItem();
    item.setKind(::Item::Kind::USE);
    item.setName("network:local");
    return static_cast<int>(request.send().wait().status());
  };
  auto forget = [&] {
    auto request = policy.forgetAnswersRequest();
    request.setProgram(program.c_str());
    return static_cast<int>(request.send().wait().status());
  };

  checks.expect(approvedOf(), 2, "what the Privacy page lists as approved, with its words");
  checks.expect(revoke(), 0, "revoking a service approved");
  checks.expect(application(program, "Network", kNoTerminal), kRefused,
                "a service revoked on the Privacy page");
  checks.expect(approvedOf(), 1, "what is listed once one is revoked");
  checks.expect(revoke(), static_cast<int>(SystemCallError::kNotFound),
                "revoking what is no longer approved");
  checks.expect(forget(), 0, "forgetting an application's answers");
  // Still listed, by the recent documents the Intent entry's opening gave it, with nothing
  // approved.
  checks.expect(approvedOf(), 0, "an application whose answers are forgotten");
  checks.expect(forget(), static_cast<int>(SystemCallError::kNotFound),
                "forgetting answers there are none of");
  checks.expect(answer(program, declared, true, true), true, "approving what OpenProbe declares");
}

// A folder chosen for `program` in a Choose Folder dialog, which the Policy service reads for each
// opening: it sees the folder whenever it is opened, the Privacy page lists it, and once revoked
// there it does not. The suite writes what a person's choice would keep. See
// services/open.md#chosen-folders.
void chosenFolder(Checks &checks, const std::string &program, const std::string &folder) {
  auto kept = read(kFolders);
  checks.expect(write(kFolders, R"({"folders": [{"application": ")" + program + R"(", "path": ")" +
                                    folder + R"(", "write": false}]})"),
                true, "choosing a folder for OpenProbe");
  checks.expect(application(program, "Folder", kNoTerminal), kAllowed,
                "a file in a folder chosen for an opened bundle");

  auto opened = base::openService("policy");
  if (!opened.ok()) {
    checks.expect(static_cast<int>(opened.status()), 0, "opening the Policy service");
    return;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Policy::kInterfaceId);
  rpc::Policy::Client policy(transport);
  auto listed = false;
  auto list = policy.listRequest().send().wait();
  if (list.ok()) {
    for (auto entry : list.results().getApplications()) {
      for (auto chosen : entry.getFolders()) {
        listed = listed || ((std::string(entry.getApplication().cStr()) == program) &&
                            (std::string(chosen.getPath().cStr()) == folder) && !chosen.getWrite());
      }
    }
  }
  checks.expect(listed, true, "a chosen folder the Privacy page lists");
  auto forget = [&] {
    auto request = policy.forgetFolderRequest();
    request.setApplication(program.c_str());
    request.setPath(folder.c_str());
    return static_cast<int>(request.send().wait().status());
  };
  checks.expect(forget(), 0, "revoking a chosen folder");
  checks.expect(application(program, "Folder", kNoTerminal), kMissing,
                "a file in a folder revoked on the Privacy page");
  checks.expect(forget(), static_cast<int>(SystemCallError::kNotFound),
                "revoking a folder no longer chosen");
  if (kept.empty()) {
    (void)unlink(kFolders.c_str());
  } else {
    (void)write(kFolders, kept);
  }
}

// The documents an application was given before, which Open.recent gives it again: none until it
// is given one, then that one, until the Privacy page forgets them. The suite writes what a dialog
// would keep. See services/open.md#recent-documents.
void recentDocuments(Checks &checks, const std::string &program, const std::string &file) {
  auto kept = read(kRecent);
  (void)unlink(kRecent.c_str());
  checks.expect(application(program, "Recent", kNoTerminal), kMissing,
                "a file an opened bundle was never given");
  checks.expect(write(kRecent, R"({"recent": [{"application": ")" + program + R"(", "path": ")" +
                                   file + R"(", "write": false, "used": 1}]})"),
                true, "giving OpenProbe a file");
  checks.expect(application(program, "Recent", kNoTerminal), kAllowed,
                "a recent document given again");

  auto opened = base::openService("policy");
  if (!opened.ok()) {
    checks.expect(static_cast<int>(opened.status()), 0, "opening the Policy service");
    return;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Policy::kInterfaceId);
  rpc::Policy::Client policy(transport);
  auto forget = policy.forgetRecentRequest();
  forget.setApplication(program.c_str());
  checks.expect(static_cast<int>(forget.send().wait().status()), 0,
                "forgetting an application's recent documents");
  checks.expect(application(program, "Recent", kNoTerminal), kMissing,
                "a recent document once forgotten");

  // The library's calls, as an application's Open Recent menu makes them: the suite's own list,
  // then none once forgotten.
  checks.expect(write(kRecent, R"({"recent": [{"application": "TestSuite", "path": ")" + file +
                                   R"(", "write": true, "used": 1}]})"),
                true, "giving the suite a file");
  base::Executor executor;
  std::vector<open::RecentFile> listed{{"unchanged"}};
  auto forgotten = false, again = true;
  auto calls = [&]() -> base::Task {
    listed = co_await open::recentDocuments(executor);
    forgotten = co_await open::forgetRecent(executor, {});
    again = co_await open::forgetRecent(executor, {});
    executor.stop();
  };
  executor.spawn(calls());
  executor.run();
  checks.expect(listed == std::vector<open::RecentFile>{{file, true}}, true,
                "an application's recent documents, as its library lists them");
  checks.expect(forgotten && !again, true,
                "an application's recent documents forgotten once through its library");
  if (kept.empty()) {
    (void)unlink(kRecent.c_str());
  } else {
    (void)write(kRecent, kept);
  }
}

// AccessProbe run as a command line, which the suite's open:command allows.
void commands(Checks &checks, const std::string &outside) {
  checks.expect(command({"AccessProbe", "read", kProbe}), kAllowed, "the system volume");
  checks.expect(command({"AccessProbe", "read", outside}), kMissing,
                "a file outside an opened program's view");
  checks.expect(command({"AccessProbe", "launch", "read", outside}), kMissing,
                "a file outside the view, from a program an opened one launched");
  checks.expect(command({"AccessProbe", "write", "/User/State/AccessProbe/opened"}), kAllowed,
                "writing an opened program's data directory");
  checks.expect(access("/User/State/AccessProbe/opened", F_OK), 0,
                "an opened program's data directory is the one under /User/State");
  checks.expect(command({"AccessProbe", "write", "/User/State/Opening"}), kRefused,
                "writing beside an opened program's data directory");
  auto madeSettings = !mkdir("/User/Settings", 0700);
  checks.expect(command({"AccessProbe", "write", "/User/Settings/opening.json"}), kRefused,
                "writing the settings from an opened program");
  if (madeSettings) {
    (void)rmdir("/User/Settings");
  }
  checks.expect(command({"AccessProbe", "write", "/tmp/opening"}), kAllowed,
                "writing an opened program's /tmp");
  checks.expect(access("/tmp/opening", F_OK) != 0, 1,
                "a file an opened program wrote in its /tmp appeared in the shared one");
  checks.expect(command({kProbe, "service", "windows"}), kRefused,
                "a service its declaration does not give it");

  // Opened, a program has its whole declaration, the system's uses in it included, as volumes is
  // in AccessProbe's. A command line passes on only the person's: the shell, opened with no
  // manifest, has full access, which starts AccessProbe with what of its declaration full access
  // covers. See library/loader.md#bounded-launches.
  checks.expect(command({kProbe, "service", "volumes"}), kAllowed,
                "a system use an opened program declares");
  checks.expect(command({"zsh", "-c", std::string(kProbe) + " service volumes"}), kRefused,
                "a system use, from a program a command line started");
  checks.expect(command({"zsh", "-c", std::string(kProbe) + " service stats"}), kAllowed,
                "a person's use, from a program a command line started");
  checks.expect(command({"/Desktop/Services/Policy"}),
                -static_cast<int>(SystemCallError::kAccessDenied),
                "a service's program started as a program");
  checks.expect(command({"/Desktop/Apps/Nonexistent"}),
                -static_cast<int>(SystemCallError::kNotFound), "a program that is not there");
  checks.expect(command({"/Desktop/Apps"}), -static_cast<int>(SystemCallError::kNotFound),
                "a directory run as a program");
  checks.expect(command({"/"}), -static_cast<int>(SystemCallError::kNotFound),
                "the root run as a program");
  (void)unlink("/User/State/AccessProbe/opened");
}

// An application installed as a bundle with launch entries, opened as the launcher opens one.
// The stamp the Policy service keeps of `program`'s bundle, as Approvals.json has it, or empty.
std::string stampKept(const std::string &program) {
  settings::Value value;
  settings::Diagnostic error;
  if (!settings::parseJson(read(kApprovals), value, error) || !value.isObject()) {
    return {};
  }
  const auto *applications = value.find("applications");
  const auto *kept =
      (applications && applications->isObject()) ? applications->find(program) : nullptr;
  const auto *stamp = (kept && kept->isObject()) ? kept->find("stamp") : nullptr;
  return (stamp && stamp->isString()) ? stamp->asString() : std::string();
}

// An opening stamps the bundle and opening it again unchanged keeps the stamp; a file in it written
// over with the time set back, its length the same, stamps differently. Opening a bundle changed
// since its stamp shows a sheet, which needs a person, so the suite writes its answers again
// without one, as it always does, and the next opening stamps afresh. See
// services/policy.md#changed-applications.
void stamps(Checks &checks, const std::string &program, const std::string &declared) {
  const auto bundle = program.substr(0, program.rfind('/'));
  const auto notes = bundle + "/Notes.txt";
  auto opened = [&] {
    return answer(program, declared, true, true) &&
           (application(program, "Bundle", kNoTerminal) == kAllowed);
  };
  checks.expect(write(notes, "first") && opened(), true, "opening a bundle to stamp it");
  auto first = stampKept(program);
  checks.expect(static_cast<int>(first.size()), 64, "the length of the stamp of an opened bundle");
  checks.expect(application(program, "Bundle", kNoTerminal), kAllowed,
                "opening an unchanged bundle again");
  checks.expect(stampKept(program) == first, true, "the stamp of a bundle opened again unchanged");

  struct stat before{};
  (void)stat(notes.c_str(), &before);
  struct timespec times[2] = {{0, UTIME_OMIT}, {before.st_mtime, 0}};
  checks.expect(write(notes, "FIRST") && !utimensat(AT_FDCWD, notes.c_str(), times, 0) && opened(),
                true, "opening a bundle changed with its time set back");
  auto second = stampKept(program);
  checks.expect((second.size() == 64) && (second != first), true,
                "the stamp of a bundle changed with its time set back");
  (void)unlink(notes.c_str());
  checks.expect(opened() && (stampKept(program) != second), true,
                "the stamp of a bundle a file was taken from");
}

void bundled(Checks &checks, const std::string &root, const std::string &outside) {
  const std::string apps = "/User/Apps";
  const auto bundle = apps + "/OpenProbe";
  const auto program = bundle + "/OpenProbe";
  const auto manifest = bundle + "/Manifest.json";
  const auto declared = root + "/opening-declared";
  const auto given = root + "/opening-given";
  const auto chosen = root + "/opening-chosen";
  auto madeApps = !mkdir(apps.c_str(), 0755);
  auto kept = read(kApprovals);
  auto remove = [&] {
    (void)unlink(manifest.c_str());
    (void)unlink(program.c_str());
    (void)rmdir(bundle.c_str());
    (void)unlink((declared + "/file").c_str());
    (void)rmdir(declared.c_str());
    (void)unlink(given.c_str());
    (void)unlink((chosen + "/file").c_str());
    (void)rmdir(chosen.c_str());
  };
  remove();

  auto image = read(kProbe);
  char text[2048];
  std::snprintf(text, sizeof(text),
                R"({"program": "OpenProbe", "uses": ["open", "network:local"],
                    "files": {"%s": "write"},
                    "application": {"launch": [
                      {"name": "Intent", "arguments": ["intent", "probe:given", "%s"]},
                      {"name": "Outside", "arguments": ["read", "%s"]},
                      {"name": "Declared", "arguments": ["write", "%s/file"]},
                      {"name": "Bundle", "arguments": ["read", "%s"]},
                      {"name": "Folder", "arguments": ["read", "%s/file"]},
                      {"name": "Recent", "arguments": ["recent", "%s"]},
                      {"name": "Command", "arguments": ["command", "AccessProbe", "read", "%s"]},
                      {"name": "Open", "arguments": ["service", "open"]},
                      {"name": "Network", "arguments": ["service", "network"]}
                    ]}})",
                declared.c_str(), given.c_str(), outside.c_str(), declared.c_str(),
                manifest.c_str(), chosen.c_str(), outside.c_str(), kProbe);
  if (image.empty() || mkdir(bundle.c_str(), 0755) || !write(program, image) ||
      chmod(program.c_str(), 0755) || !write(manifest, text) || mkdir(declared.c_str(), 0755) ||
      !write(given, "given") || mkdir(chosen.c_str(), 0755) || !write(chosen + "/file", "chosen") ||
      !answer(program, declared, true, true)) {
    desktop::base::logError("Opening: the bundle could not be written (errno %d).", errno);
    ++checks.failures;
    remove();
    return;
  }

  checks.expect(application(program, "Outside", kNoTerminal), kMissing,
                "a file outside an opened bundle's view");
  stamps(checks, program, declared);
  checks.expect(application(program, "Declared", kNoTerminal), kAllowed,
                "a folder an opened bundle's manifest declares");
  checks.expect(application(program, "Bundle", kNoTerminal), kAllowed,
                "an opened bundle's own directory");
  checks.expect(application(program, "Intent", "probe:given", {given}), kAllowed,
                "a file given with an intent");
  checks.expect(application(program, "Intent", "probe:other", {given}), kFailed,
                "an intent other than the one asked for");
  checks.expect(application(program, "Command", kNoTerminal), kRefused,
                "a command line from a program without open:command");
  checks.expect(application(program, "Nonexistent", kNoTerminal),
                -static_cast<int>(SystemCallError::kNotFound), "an entry the bundle does not have");
  checks.expect(application(root + "/OpenProbe", "", kNoTerminal),
                -static_cast<int>(SystemCallError::kNotFound), "a program that is not installed");
  checks.expect(application(program, "Network", kNoTerminal), kAllowed,
                "a service an opened bundle was approved");
  checks.expect(command({"OpenProbe", "service", "network"}), kAllowed,
                "a service a bundle opened by its bare name was approved");

  // What the person declined on its review sheet, it does not have, however it is opened; what a
  // sheet does not ask about, it has whatever was answered.
  checks.expect(answer(program, declared, false, false), true, "declining what OpenProbe declares");
  checks.expect(application(program, "Network", kNoTerminal), kRefused,
                "a service an opened bundle was declined");
  checks.expect(command({"OpenProbe", "service", "network"}), kRefused,
                "a service a bundle opened by its bare name was declined");
  checks.expect(command({program, "service", "network"}), kRefused,
                "a service a bundle opened by its path was declined");
  checks.expect(application(program, "Declared", kNoTerminal), kMissing,
                "a folder an opened bundle was declined");
  checks.expect(application(program, "Open", kNoTerminal), kAllowed,
                "a service no sheet asks about, with everything asked declined");
  checks.expect(answer(program, declared, true, true), true, "approving what OpenProbe declares");
  privacy(checks, program, declared);
  checks.expect(application(program, "Folder", kNoTerminal), kMissing,
                "a file in a folder no one chose for an opened bundle");
  chosenFolder(checks, program, chosen);
  recentDocuments(checks, program, outside);

  // The same bundle anywhere but /User/Apps runs as a command line does: its manifest still bounds
  // what it uses, but it sees what a terminal would and is given no data directory.
  const auto copy = root + "/OpenProbe";
  const auto copied = copy + "/OpenProbe";
  const auto copiedManifest = copy + "/Manifest.json";
  const std::string state = "/User/State/OpenProbe";
  (void)rmdir(state.c_str());
  if (mkdir(copy.c_str(), 0755) || !write(copied, image) || chmod(copied.c_str(), 0755) ||
      !write(copiedManifest, text)) {
    desktop::base::logError("Opening: the copied bundle could not be written (errno %d).", errno);
    ++checks.failures;
  } else {
    checks.expect(command({copied, "read", outside}), kAllowed,
                  "a file outside an opened view, from a bundle that is not installed");
    checks.expect(command({copied, "service", "windows"}), kRefused,
                  "a service a bundle that is not installed does not declare");
    checks.expect(access(state.c_str(), F_OK) != 0, 1,
                  "a bundle that is not installed was given a data directory");
  }
  (void)unlink(copiedManifest.c_str());
  (void)unlink(copied.c_str());
  (void)rmdir(copy.c_str());

  // An intent passes on only files its caller sees.
  checks.expect(
      run(kProbe, {"launch", "--uses", "logger,vfs,loader,open", "--files",
                   "r:/Desktop,r:" + bundle, "open", program, "Intent", "probe:given", given}),
      kRefused, "an intent with a file its caller does not see");
  checks.expect(
      run(kProbe, {"launch", "--uses", "logger,vfs,loader,open", "--files", "r:/Desktop,r:" + given,
                   "open", program, "Intent", "probe:given", given}),
      kAllowed, "an intent with a file its caller sees");

  remove();
  if (kept.empty()) {
    (void)unlink(kApprovals.c_str());
  } else {
    (void)write(kApprovals, kept);
  }
  if (madeApps) {
    (void)rmdir(apps.c_str());
  }
}

// AccessProbe's exit codes for kept entries: a name the system has, and an entry refused.
constexpr int kTaken = 17;
constexpr int kInvalidEntry = 22;

// The entries the catalog lists that `program` keeps, by id, with their names.
std::vector<std::pair<std::string, std::string>> keptBy(const std::string &program) {
  applications::Catalog catalog;
  catalog.read();
  std::vector<std::pair<std::string, std::string>> found;
  for (const auto &entry : catalog.entries()) {
    if ((entry.path == program) && !entry.kept.empty()) {
      found.emplace_back(entry.kept, entry.name);
    }
  }
  return found;
}

// What an opening answered: its status, whether it was given to a running instance, and otherwise
// the process it started.
struct Answered {
  SystemCallError status = SystemCallError::kSuccess;
  bool delivered = false;
  base::Process process;
};

template <typename Response> Answered answered(Response &answer) {
  Answered result;
  result.status = answer.status();
  if (answer.ok()) {
    result.delivered = answer.results().getDelivered();
    if (!result.delivered) {
      result.process = answer.handles.process.take();
    }
  }
  return result;
}

// Opens the application at `path` with the launch entry `entry` and an intent of `url`, `behind` or
// not, or with `file` and no entry when `file` is not empty, or the URL alone with no path, and
// says how.
Answered openSingle(const std::string &path, const std::string &entry, const std::string &url,
                    const std::string &file = {}, bool behind = false) {
  auto connection = base::openService("open");
  if (!connection.ok()) {
    return {.status = connection.status()};
  }
  base::rpc::Client transport(connection.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  if (!file.empty()) {
    auto request = broker.filesRequest();
    request.initFiles(1)[0].setPath(file.c_str());
    request.setApplication(path.c_str());
    auto answer = request.send().wait();
    return answered(answer);
  }
  if (path.empty()) {
    auto request = broker.urlRequest();
    request.setUrl(url.c_str());
    auto answer = request.send().wait();
    return answered(answer);
  }
  auto request = broker.applicationRequest();
  request.setPath(path.c_str());
  request.setEntry(entry.c_str());
  request.setBehind(behind);
  request.initIntent().setUrl(url.c_str());
  auto answer = request.send().wait();
  return answered(answer);
}

// Whether an opening was given to a running instance.
bool delivered(const Answered &answer) {
  return (answer.status == SystemCallError::kSuccess) && answer.delivered &&
         !answer.process.valid();
}

// A single-instance application: the first opening starts it, and each later one, by entry, by
// file, by URL or by a copy of it started directly, is given to the running instance rather than
// starting another; once that has ended, the next opening starts it again. SingleProbe, a bundle of
// AccessProbe, records what it is given. See services/open.md#single-instances.
void single(Checks &checks, const std::string &root) {
  const std::string bundle = "/User/Apps/SingleProbe";
  const auto program = bundle + "/SingleProbe";
  const auto manifest = bundle + "/Manifest.json";
  const std::string record = "/User/State/SingleProbe/openings";
  const auto sound = root + "/single-sound.flac";
  auto madeApps = !mkdir("/User/Apps", 0755);
  auto kept = read(kApprovals);
  auto remove = [&] {
    for (const auto &path : {manifest, program, record, sound}) {
      (void)unlink(path.c_str());
    }
    (void)rmdir(bundle.c_str());
  };
  remove();

  auto image = read(kProbe);
  (void)mkdir("/User/State/Policy", 0700);
  if (image.empty() || mkdir(bundle.c_str(), 0755) || !write(program, image) ||
      chmod(program.c_str(), 0755) ||
      !write(manifest, R"({"program": "SingleProbe", "uses": ["open"], "application": {
                            "instances": "single",
                            "launch": [{"name": "Single", "arguments": ["instance"]},
                                       {"name": "Again", "arguments": ["instance", "again"]}],
                            "opens": {"types": ["audio/flac"], "schemes": ["single"]}}})") ||
      !write(kApprovals,
             R"({"applications": {")" + program + R"(": {"approved": [], "declined": []}}})") ||
      !write(sound, std::string("fLaC\0\0\0\x22", 8))) {
    desktop::base::logError("Opening: SingleProbe could not be written (errno %d).", errno);
    ++checks.failures;
    remove();
    return;
  }

  auto first = openSingle(program, "Single", "single:first");
  checks.expect(first.status == SystemCallError::kSuccess && !first.delivered &&
                    first.process.valid(),
                true, "the first opening of a single-instance application starts it");
  checks.expect(delivered(openSingle(program, "Again", "single:again")), true,
                "an entry of a running single instance is given to it");
  checks.expect(delivered(openSingle(program, "", "", sound)), true,
                "a file opened with a running single instance is given to it");
  checks.expect(delivered(openSingle("", "", "single:url")), true,
                "a URL opened with a running single instance is given to it");
  checks.expect(run(program, {"instance", "direct"}), kAllowed,
                "a copy started directly hands its arguments to the running instance");
  checks.expect(run(kProbe, {"instance"}), kRefused,
                "a program declaring no single instance claiming one");
  checks.expect(delivered(openSingle(program, "Single", "single:end")), true,
                "ending the running instance with an opening");
  checks.expect(first.process.valid() ? exitOf(first.process) : kFailed, kAllowed,
                "the single instance ending");
  auto openings = read(record);
  auto wanted = "single:first||\n"
                "single:again|instance again |\n"
                "||" +
                sound +
                " read \n"
                "single:url||\n"
                "|direct |\n"
                "single:end|instance |\n";
  checks.expect(openings == wanted, true, "what a single instance was given, in order");
  if (openings != wanted) {
    desktop::base::logError("Opening: SingleProbe recorded \"%s\".", openings.c_str());
  }

  // Once it has ended, the next opening starts it again.
  (void)unlink(record.c_str());
  auto again = openSingle(program, "Single", "single:end");
  checks.expect(again.status == SystemCallError::kSuccess && !again.delivered &&
                    again.process.valid(),
                true, "an opening after the single instance ended starts another");
  checks.expect(again.process.valid() ? exitOf(again.process) : kFailed, kAllowed,
                "the second instance ending");
  checks.expect(read(record) == "single:end||\n", true, "what the second instance was given");

  remove();
  if (kept.empty()) {
    (void)unlink(kApprovals.c_str());
  } else {
    (void)write(kApprovals, kept);
  }
  if (madeApps) {
    (void)rmdir("/User/Apps");
  }
}

// An application's socket in /dev: there while the application itself listens on it, reached by the
// person's programs and those given it by name, and by no others, and told which program connected.
// SocketProbe is a bundle of AccessProbe. See services/local-sockets.md#application-sockets.
void sockets(Checks &checks) {
  const std::string bundle = "/User/Apps/SocketProbe";
  const auto program = bundle + "/SocketProbe";
  const auto manifest = bundle + "/Manifest.json";
  const std::string path = "/dev/SocketProbe";
  auto madeApps = !mkdir("/User/Apps", 0755);
  auto kept = read(kApprovals);
  auto remove = [&] {
    (void)unlink(manifest.c_str());
    (void)unlink(program.c_str());
    (void)rmdir(bundle.c_str());
  };
  remove();

  auto image = read(kProbe);
  (void)mkdir("/User/State/Policy", 0700);
  if (image.empty() || mkdir(bundle.c_str(), 0755) || !write(program, image) ||
      chmod(program.c_str(), 0755) ||
      !write(manifest,
             R"({"program": "SocketProbe", "uses": ["sockets:dev/SocketProbe"],
                 "application": {"launch": [
                   {"name": "Answer", "arguments": ["answer", "/dev/SocketProbe"]},
                   {"name": "Other", "arguments": ["answer", "/dev/OtherProbe"]},
                   {"name": "Device", "arguments": ["answer", "/dev/null"]}]}})") ||
      !write(kApprovals,
             R"({"applications": {")" + program + R"(": {"approved": [], "declined": []}}})")) {
    desktop::base::logError("Opening: SocketProbe could not be written (errno %d).", errno);
    ++checks.failures;
    remove();
    return;
  }

  // Only the application, opened as itself, listens, and only on its own name.
  checks.expect(run(program, {"ask", path, program}), kMissing, "a socket nothing listens on");
  checks.expect(run(program, {"answer", path}), kRefused,
                "an application started by another program listening");
  checks.expect(run(kProbe, {"answer", path}), kRefused, "another program listening");
  checks.expect(application(program, "Other", kNoTerminal), kRefused,
                "an application listening on another's name");
  checks.expect(application(program, "Device", kNoTerminal), kTaken,
                "an application listening on a device's name");

  for (int round = 0; round < 2; ++round) {
    auto answering = openSingle(program, "Answer", kNoTerminal);
    struct stat status{};
    for (int tries = 0; (tries < 200) && stat(path.c_str(), &status); ++tries) {
      usleep(50'000);
    }
    auto listed = std::filesystem::directory_iterator("/dev");
    checks.expect(S_ISSOCK(status.st_mode) &&
                      std::any_of(begin(listed), end(listed),
                                  [&](const auto &entry) { return entry.path() == path; }),
                  true, "an application's socket in /dev");
    checks.expect(run(program, {"ask", path, program}), kAllowed, "the application's own command");
    checks.expect(run(kProbe, {"ask", path, "AccessProbe"}), kAllowed, "another program asking");
    checks.expect(run(kProbe, {"launch", "--uses", "sockets:dev/SocketProbe,vfs,loader,logger",
                               "ask", path, "AccessProbe"}),
                  kAllowed, "a restricted program given the socket");
    checks.expect(run(kProbe, {"launch", "--uses", "sockets:dev/SocketProbe,vfs,loader,logger",
                               "--files", "r:/Desktop,w:" + path, "ask", path, "AccessProbe"}),
                  kAllowed, "a program that sees only the socket in /dev");
    checks.expect(run(kProbe, {"launch", "--uses", "sockets:dev/OtherProbe,vfs,loader,logger",
                               "ask", path, "AccessProbe"}),
                  kRefused, "a program given another socket");
    checks.expect(
        run(kProbe, {"launch", "--uses", "vfs,loader,logger", "ask", path, "AccessProbe"}),
        kRefused, "a program given no socket");
    checks.expect(application(program, "Answer", kNoTerminal), kTaken,
                  "a second instance listening on the same name");

    // Its name is free at once for the next.
    checks.expect(run(program, {"ask", path, "end"}), kAllowed, "asking the application to end");
    checks.expect(answering.process.valid() ? exitOf(answering.process) : kFailed, kAllowed,
                  "the application ending");
  }
  struct stat status{};
  for (int tries = 0; (tries < 100) && !stat(path.c_str(), &status); ++tries) {
    usleep(50'000);
  }
  checks.expect(run(program, {"ask", path, program}), kMissing, "a socket whose application ended");

  remove();
  if (kept.empty()) {
    (void)unlink(kApprovals.c_str());
  } else {
    (void)write(kApprovals, kept);
  }
  if (madeApps) {
    (void)rmdir("/User/Apps");
  }
}

// The ordinary windows `application` has open, as the Loader names it, and whether one of them has
// focus; a count of -1 if the compositor could not say.
struct Listed {
  int count = -1;
  bool focused = false;
};

Listed windowsOf(const std::string &application) {
  Listed listed;
  auto connection = base::openService("windows");
  if (!connection.ok()) {
    return listed;
  }
  base::rpc::Client transport(connection.handles.service.take(), rpc::Compositor::kInterfaceId);
  rpc::Compositor::Client compositor(transport);
  auto request = compositor.windowsRequest();
  request.setSince(0);
  auto answer = request.send().wait();
  if (!answer.ok()) {
    return listed;
  }
  listed.count = 0;
  for (auto window : answer.results().getWindows()) {
    if ((std::string_view(window.getApplication().cStr()) == application) &&
        (window.getKind() == ::WindowKind::WINDOW)) {
      ++listed.count;
      listed.focused = listed.focused || window.getFocused();
    }
  }
  return listed;
}

// Waits up to ten seconds for `application` to have `count` windows open, and with `focused` for
// one of them to have focus.
bool awaitWindows(const std::string &application, int count, bool focused = false) {
  for (int waited = 0; waited < 1000; ++waited) {
    auto listed = windowsOf(application);
    if ((listed.count == count) && (!focused || listed.focused)) {
      return true;
    }
    usleep(10'000);
  }
  return false;
}

// Starts `program` through the Loader, as a shell would, with every right to its process.
base::Process launched(const std::string &program, std::vector<std::string> arguments = {}) {
  auto connection = base::openService("loader");
  if (!connection.ok()) {
    return base::Process();
  }
  base::rpc::Client transport(connection.handles.service.take(), rpc::Loader::kInterfaceId);
  rpc::Loader::Client loader(transport);
  auto request = loader.launchRequest();
  request.setName(program.c_str());
  arguments.insert(arguments.begin(), program);
  auto list = request.initArguments(static_cast<unsigned>(arguments.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    list.set(index, arguments[index].c_str());
  }
  auto answer = request.send().wait();
  if (!answer.ok()) {
    desktop::base::logError("Opening: %s could not be started: %ld.", program.c_str(),
                            static_cast<long>(answer.status()));
    return base::Process();
  }
  return answer.handles.process.take();
}

// Ends a process the suite started, and waits for it.
void endProcess(base::Process &process) {
  if (!process.valid()) {
    return;
  }
  try {
    process.terminate(0);
  } catch (const std::exception &) {
  }
  (void)exitOf(process);
}

// Settings runs once: started from a shell it claims its instance, and opened again by its entry or
// a settings: URL, or run again as a command line, it is given the opening rather than started. See
// apps/settings/README.md.
void settingsOnce(Checks &checks) {
  auto first = launched("Settings", {"--domain", "system.display"});
  if (!first.valid()) {
    ++checks.failures;
    return;
  }

  // It has claimed its instance once its window is open.
  auto open = awaitWindows("Settings", 1);
  checks.expect(open, true, "Settings started from a shell opening one window");
  if (open) {
    const std::string settings = "/Desktop/Apps/Settings";
    checks.expect(delivered(openSingle(settings, "Settings", "settings:privacy")), true,
                  "opening Settings again gives the running window the domain");
    checks.expect(delivered(openSingle("", "", "settings:system.appearance")), true,
                  "a settings: URL reaches the running Settings");
    checks.expect(command({"Settings", "--domain", "system.display"}), kAllowed,
                  "Settings run again as a command line hands over its domain and ends");
    checks.expect(windowsOf("Settings").count, 1,
                  "the windows Settings has open once opened again");
  }
  endProcess(first);
}

// A program on the window library that declares a single instance and does nothing more: opening
// its first window joins the instance, so a copy started again hands over and ends before showing
// one, and an opening brings its window forward from behind another program's, the suite's, whose
// windows take the focus as the desktop's do. SingleDemo, a bundle of ui-demo, is such a program.
// See services/open.md#single-instances.
void windowedSingle(Checks &checks) {
  const std::string bundle = "/User/Apps/SingleDemo";
  const auto program = bundle + "/SingleDemo";
  const auto manifest = bundle + "/Manifest.json";
  auto madeApps = !mkdir("/User/Apps", 0755);
  auto kept = read(kApprovals);
  auto remove = [&] {
    (void)unlink(manifest.c_str());
    (void)unlink(program.c_str());
    (void)rmdir(bundle.c_str());
  };
  remove();

  auto image = read("/Desktop/Tools/ui-demo");
  (void)mkdir("/User/State/Policy", 0700);
  if (image.empty() || mkdir(bundle.c_str(), 0755) || !write(program, image) ||
      chmod(program.c_str(), 0755) ||
      !write(manifest, R"({"program": "SingleDemo", "uses": ["windows", "open"],
                          "application": {"instances": "single",
                                          "launch": [{"name": "SingleDemo"}]}})") ||
      !write(kApprovals,
             R"({"applications": {")" + program + R"(": {"approved": [], "declined": []}}})")) {
    desktop::base::logError("Opening: SingleDemo could not be written (errno %d).", errno);
    ++checks.failures;
    remove();
    return;
  }

  auto first = launched(program);
  base::Executor executor;
  window::Window cover(executor);
  if (!first.valid() || !awaitWindows(program, 1)) {
    desktop::base::logError("Opening: SingleDemo did not open its window.");
    ++checks.failures;
  } else {
    checks.expect(command({program}), kAllowed,
                  "a second copy of a window library program handing over before its window");
    checks.expect(windowsOf(program).count, 1, "the windows a single window program has open");
    auto opened = false;
    executor.spawn([](base::Executor &executor, window::Window &cover, bool &opened) -> base::Task {
      opened = co_await cover.open("Opening cover");
      executor.stop();
    }(executor, cover, opened));
    executor.run();
    checks.expect(opened && !windowsOf(program).focused, true,
                  "another program's window taking focus");
    checks.expect(delivered(openSingle(program, "SingleDemo", "", {}, true)), true,
                  "opening a running window library program behind");
    usleep(300'000);
    checks.expect(windowsOf(program).focused, false,
                  "a program opened behind bringing its window forward");
    checks.expect(delivered(openSingle(program, "SingleDemo", "")), true,
                  "opening a running window library program");
    checks.expect(awaitWindows(program, 1, true), true,
                  "an opening bringing a window library program's window forward");
  }
  cover.stop();
  executor.drain();
  cover.close();
  endProcess(first);

  remove();
  if (kept.empty()) {
    (void)unlink(kApprovals.c_str());
  } else {
    (void)write(kApprovals, kept);
  }
  if (madeApps) {
    (void)rmdir("/User/Apps");
  }
}

// An opened bundle saves its own settings, which are in its data directory rather than under the
// /User/Settings no view lets it write. SettingsFixture has no manifest, and so would see
// everything, so it is given one for the length of the check. See library/settings.md.
void ownSettings(Checks &checks) {
  const std::string manifest = "/User/Apps/SettingsFixture/Manifest.json";
  const std::string saved = "/User/State/SettingsFixture/Settings.json";
  if (!write(manifest, R"({"program": "SettingsFixture"})")) {
    desktop::base::logError("Opening: %s could not be written (errno %d).", manifest.c_str(),
                            errno);
    ++checks.failures;
    return;
  }
  checks.expect(command({"SettingsFixture", "save", "9"}), 0,
                "an opened bundle saving its own setting");
  checks.expect(run("/User/Apps/SettingsFixture/SettingsFixture", {}), 9,
                "reading the setting an opened bundle saved");
  (void)unlink(manifest.c_str());
  (void)unlink(saved.c_str());
}

// What Open.handlers answered: its status, each file's type, the type they share, and the
// applications in order, each with whether the person chose it.
struct Handled {
  SystemCallError status = SystemCallError::kSuccess;
  std::vector<std::string> types;
  std::string type;
  std::vector<std::pair<std::string, bool>> handlers;
};

Handled handlers(const std::vector<std::string> &files) {
  Handled handled;
  auto opened = base::openService("open");
  if (!opened.ok()) {
    handled.status = opened.status();
    return handled;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  auto request = broker.handlersRequest();
  auto given = request.initFiles(static_cast<unsigned>(files.size()));
  for (unsigned index = 0; index < given.size(); ++index) {
    given.set(index, files[index].c_str());
  }
  auto answer = request.send().wait();
  handled.status = answer.status();
  if (answer.ok()) {
    for (auto type : answer.results().getTypes()) {
      handled.types.emplace_back(type.cStr());
    }
    handled.type = answer.results().getType().cStr();
    for (auto handler : answer.results().getHandlers()) {
      handled.handlers.emplace_back(handler.getApplication().cStr(), handler.getChosen());
    }
  }
  return handled;
}

// Opens `files` with `application`, or what the service chooses, and returns its exit code, or a
// negated status if the service refused.
int files(const std::vector<std::string> &files, const std::string &application = {}) {
  auto opened = base::openService("open");
  if (!opened.ok()) {
    return -static_cast<int>(opened.status());
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  auto request = broker.filesRequest();
  auto given = request.initFiles(static_cast<unsigned>(files.size()));
  for (unsigned index = 0; index < given.size(); ++index) {
    given[index].setPath(files[index].c_str());
  }
  request.setApplication(application.c_str());
  auto answer = request.send().wait();
  if (!answer.ok()) {
    return -static_cast<int>(answer.status());
  }
  return exitOf(answer.handles.process.take());
}

// What Open.plumb answered: its status, the application it opened, and that application's exit
// code.
struct Plumbed {
  SystemCallError status = SystemCallError::kSuccess;
  std::string application;
  int exit = kFailed;
};

Plumbed plumb(const std::string &text, const std::string &folder = {}, uint64_t program = 0) {
  Plumbed plumbed;
  auto opened = base::openService("open");
  if (!opened.ok()) {
    plumbed.status = opened.status();
    return plumbed;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  auto request = broker.plumbRequest();
  request.setText(text.c_str());
  request.setFolder(folder.c_str());
  request.setProgram(program);
  auto answer = request.send().wait();
  plumbed.status = answer.status();
  if (answer.ok()) {
    plumbed.application = answer.results().getApplication().cStr();
    plumbed.exit = exitOf(answer.handles.process.take());
  }
  return plumbed;
}

// What Open.url answered, as plumb has it.
Plumbed openUrl(const std::string &url) {
  Plumbed plumbed;
  auto opened = base::openService("open");
  if (!opened.ok()) {
    plumbed.status = opened.status();
    return plumbed;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  auto request = broker.urlRequest();
  request.setUrl(url.c_str());
  auto answer = request.send().wait();
  plumbed.status = answer.status();
  if (answer.ok()) {
    plumbed.application = answer.results().getApplication().cStr();
    plumbed.exit = exitOf(answer.handles.process.take());
  }
  return plumbed;
}

// The applications Open.urlHandlers names for `url`, by identity, or its status as a negative
// number in a list of one.
std::vector<std::string> urlHandlers(const std::string &url) {
  auto opened = base::openService("open");
  if (!opened.ok()) {
    return {std::to_string(-static_cast<int>(opened.status()))};
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  auto request = broker.urlHandlersRequest();
  request.setUrl(url.c_str());
  auto answer = request.send().wait();
  if (!answer.ok()) {
    return {std::to_string(-static_cast<int>(answer.status()))};
  }
  std::vector<std::string> handlers;
  for (auto handler : answer.results().getHandlers()) {
    handlers.emplace_back(handler.getApplication().cStr());
  }
  return handlers;
}

// Launch entries an application keeps for itself: an installed bundle given open:entries keeps
// one, which the catalog lists and Open.application opens it with, replaces it by its id and
// forgets it; a name the system has is refused, and so is a program not opened as itself or not
// given the scope. An entry that opens files' types and URLs' schemes is a handler, after those
// applications declare, that opens its program with its arguments and the intent. EntryProbe, a
// bundle of AccessProbe, keeps them. See services/open.md#kept-entries.
void keptEntries(Checks &checks, const std::string &root) {
  const std::string apps = "/User/Apps";
  const auto bundle = apps + "/EntryProbe";
  const auto program = bundle + "/EntryProbe";
  const auto manifest = bundle + "/Manifest.json";
  auto madeApps = !mkdir(apps.c_str(), 0755);
  auto approvals = read(kApprovals);
  auto remove = [&] {
    (void)unlink(manifest.c_str());
    (void)unlink(program.c_str());
    (void)rmdir(bundle.c_str());
  };
  remove();

  const auto notes = root + "/opening-notes.md";
  auto image = read(kProbe);
  char text[4096];
  std::snprintf(text, sizeof(text),
                R"({"program": "EntryProbe", "uses": ["open", "open:entries"],
          "application": {"launch": [
            {"name": "Keep", "arguments": ["keep", "web/one", "Web One", "read", "%s"]},
            {"name": "Again", "arguments": ["keep", "web/one", "Web Again", "read",
                                            "%s/Missing"]},
            {"name": "Taken", "arguments": ["keep", "web/taken", "settings"]},
            {"name": "Empty", "arguments": ["keep", "web/empty", ""]},
            {"name": "Kept", "arguments": ["kept", "web/one"]},
            {"name": "Forget", "arguments": ["forget", "web/one"]},
            {"name": "Notes", "arguments": ["keep", "--opens",
              "type:Text/Markdown,ext:WASM,ext:.md,type:application/x-unheard,ext:unheard",
              "web/notes", "Web Notes", "intent", "", "%s"]},
            {"name": "Link", "arguments": ["keep", "--opens", "scheme:Web+Probe,scheme:no scheme",
              "web/link", "Web Link", "intent", "web+probe:link"]},
            {"name": "Unnote", "arguments": ["forget", "web/notes"]},
            {"name": "Unlink", "arguments": ["forget", "web/link"]}
          ]}})",
                manifest.c_str(), bundle.c_str(), notes.c_str());
  if (image.empty() || mkdir(bundle.c_str(), 0755) || !write(program, image) ||
      chmod(program.c_str(), 0755) || !write(manifest, text) || !write(notes, "# Notes\n")) {
    desktop::base::logError("Opening: the entry bundle could not be written (errno %d).", errno);
    ++checks.failures;
    remove();
    return;
  }

  checks.expect(application(program, "Keep", kNoTerminal), kAllowed, "keeping an entry");
  auto kept = keptBy(program);
  checks.expect(kept == std::vector<std::pair<std::string, std::string>>{{"web/one", "Web One"}},
                true, "the catalog listing the entry kept");
  checks.expect(application(program, "", kNoTerminal, {}, "web/one"), kAllowed,
                "opening a kept entry with its arguments");
  checks.expect(application(program, "Kept", kNoTerminal), kAllowed, "the entry among those kept");

  // Its icon is kept beside the entries, as a set the catalog names.
  applications::Catalog catalog;
  catalog.read();
  auto found =
      std::ranges::find(catalog.entries(), std::string("web/one"), &applications::Entry::kept);
  checks.expect((found != catalog.entries().end()) && !found->icon.empty() &&
                    (access(catalog.iconOf(*found).set.c_str(), R_OK) == 0),
                true, "a kept entry's icon set");

  checks.expect(application(program, "Again", kNoTerminal), kAllowed, "keeping an entry again");
  checks.expect(keptBy(program) ==
                    std::vector<std::pair<std::string, std::string>>{{"web/one", "Web Again"}},
                true, "an entry kept again by its id replacing the one before");
  checks.expect(application(program, "", kNoTerminal, {}, "web/one"), kMissing,
                "a kept entry opening with its new arguments");
  checks.expect(application(program, "Taken", kNoTerminal), kTaken,
                "an entry named like a system program");
  checks.expect(application(program, "Empty", kNoTerminal), kInvalidEntry, "an entry with no name");

  // Only an application opened as itself keeps entries, and only given the scope: the bundle's
  // program started by the suite is not opened as itself, and the system's AccessProbe, opened, has
  // no open:entries.
  checks.expect(run(program, {"keep", "web/two", "Web Two"}), kRefused,
                "a program not opened as itself keeping an entry");
  checks.expect(command({"AccessProbe", "keep", "web/two", "Web Two"}), kRefused,
                "an application without open:entries keeping an entry");

  // An entry opening types and schemes keeps those the system can match, in lower case.
  const auto notesEntry = applications::entryIdentity(program, "web/notes");
  const auto linkEntry = applications::entryIdentity(program, "web/link");
  checks.expect(application(program, "Notes", kNoTerminal), kAllowed,
                "keeping an entry that opens types");
  checks.expect(application(program, "Link", kNoTerminal), kAllowed,
                "keeping an entry that opens a scheme");
  catalog.read();
  auto opener = [&](const std::string &id) -> const applications::Handler * {
    auto found = std::ranges::find(catalog.handlers(), id, &applications::Handler::kept);
    return (found != catalog.handlers().end()) ? &*found : nullptr;
  };
  checks.expect(opener("web/notes") &&
                    (opener("web/notes")->types ==
                     std::vector<std::string>{"text/markdown", "application/wasm"}) &&
                    opener("web/notes")->schemes.empty() && opener("web/link") &&
                    (opener("web/link")->schemes == std::vector<std::string>{"web+probe"}) &&
                    opener("web/link")->types.empty(),
                true, "an entry keeping the types and schemes the system can match");

  // It comes after the applications that declare a type, and opens its program with its
  // arguments and the intent where it is named, or where nothing declares the scheme.
  auto ranked = handlers({notes});
  checks.expect((ranked.status == SystemCallError::kSuccess) && (ranked.handlers.size() > 1) &&
                    (ranked.handlers.front().first != notesEntry) &&
                    (ranked.handlers.back() == std::pair<std::string, bool>{notesEntry, false}),
                true, "an entry ranked after the applications declaring its type");
  checks.expect(files({notes}, notesEntry), kAllowed,
                "a file opened with an entry, given its arguments and the file");
  auto linked = openUrl("web+probe:link");
  checks.expect((linked.status == SystemCallError::kSuccess) && (linked.application == linkEntry) &&
                    (linked.exit == kAllowed),
                true,
                "a URL opened with the entry for its scheme, given its arguments and the URL");
  checks.expect(application(program, "Unnote", kNoTerminal), kAllowed,
                "forgetting an entry that opens types");
  checks.expect(application(program, "Unlink", kNoTerminal), kAllowed,
                "forgetting an entry that opens a scheme");
  checks.expect(openUrl("web+probe:link").status == SystemCallError::kNotFound, true,
                "a forgotten entry opening nothing");

  checks.expect(application(program, "Forget", kNoTerminal), kAllowed, "forgetting an entry");
  checks.expect(keptBy(program).empty(), true, "the catalog no longer listing a forgotten entry");
  checks.expect(application(program, "Forget", kNoTerminal), kMissing,
                "forgetting an entry not kept");
  checks.expect(application(program, "", kNoTerminal, {}, "web/one"),
                -static_cast<int>(SystemCallError::kNotFound), "opening a forgotten entry");

  remove();
  (void)unlink(notes.c_str());
  if (approvals.empty()) {
    (void)unlink(kApprovals.c_str());
  } else {
    (void)write(kApprovals, approvals);
  }
  if (madeApps) {
    (void)rmdir(apps.c_str());
  }
}

// A program the suite launches to stand for a Terminal's shell: sleep, seeing only `view`, to
// read. Its session, or zero, with the process in `child`.
uint64_t sleeper(const std::vector<std::string> &view, base::Process &child) {
  auto opened = base::openService("loader");
  if (!opened.ok()) {
    return 0;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Loader::kInterfaceId);
  rpc::Loader::Client loader(transport);
  auto request = loader.launchRequest();
  request.setName("/Desktop/Tools/sleep");
  auto arguments = request.initArguments(2);
  arguments.set(0, "sleep");
  arguments.set(1, "20");
  auto restriction = request.initRestriction();
  auto uses = restriction.initUses(3);
  uses.set(0, "logger");
  uses.set(1, "vfs");
  uses.set(2, "time");
  restriction.setView(true);
  auto files = restriction.initFiles(static_cast<unsigned>(view.size()));
  for (unsigned index = 0; index < files.size(); ++index) {
    files[index].setPath(view[index].c_str());
  }
  auto launched = request.send().wait();
  if (!launched.ok()) {
    return 0;
  }
  child = launched.handles.process.take();
  return launched.results().getSession();
}

// Opening files by type: the service finds each file's type with a helper that sees only the files,
// and opens them with the application the person chose for the type, or the one that opens it most
// particularly. TypeProbe, a bundle of AccessProbe opening WebAssembly modules and text, records
// the intent it is opened with. See services/open.md#handlers.
void handled(Checks &checks, const std::string &root) {
  const std::string bundle = "/User/Apps/TypeProbe";
  const auto program = bundle + "/TypeProbe";
  const auto manifest = bundle + "/Manifest.json";
  const std::string record = "/User/State/TypeProbe/opened";
  const auto module = root + "/opening-module";
  const auto misnamed = root + "/opening-misnamed.flv";
  const auto text = root + "/opening-text.txt";
  const auto subtitles = root + "/opening-module.srt";
  const auto notes = root + "/opening-module.txt";
  const std::string choices = "/User/Settings/System/Opening.json";
  auto madeApps = !mkdir("/User/Apps", 0755);
  auto kept = read(kApprovals);
  auto keptChoices = read(choices);
  // Saving a choice makes the folders the settings are kept in.
  auto hadSettings = access("/User/Settings", F_OK) == 0;
  auto hadSystem = access("/User/Settings/System", F_OK) == 0;
  auto remove = [&] {
    for (const auto &path : {manifest, program, record, module, misnamed, text, subtitles, notes}) {
      (void)unlink(path.c_str());
    }
    (void)rmdir(bundle.c_str());
  };
  remove();

  auto image = read(kProbe);
  (void)mkdir("/User/State/Policy", 0700);
  if (image.empty() || mkdir(bundle.c_str(), 0755) || !write(program, image) ||
      chmod(program.c_str(), 0755) ||
      !write(manifest, R"({"program": "TypeProbe", "application": {"opens":
                            {"types": ["application/wasm", "text/plain"], "schemes": ["probe"],
                             "related": ["srt"]}}})") ||
      !write(kApprovals,
             R"({"applications": {")" + program + R"(": {"approved": [], "declined": []}}})") ||
      !write(module, std::string("\0asm\x01\0\0\0", 8)) || !write(misnamed, "plain words") ||
      !write(text, "words")) {
    desktop::base::logError("Opening: TypeProbe could not be written (errno %d).", errno);
    ++checks.failures;
    remove();
    return;
  }

  auto probed = handlers({module});
  checks.expect(probed.status == SystemCallError::kSuccess && probed.types.size() == 1 &&
                    probed.types[0] == "application/wasm" && !probed.handlers.empty() &&
                    probed.handlers[0].first == program && !probed.handlers[0].second,
                true, "the type of a file known by its contents, and the application opening it");
  auto named = handlers({misnamed});
  checks.expect(named.types == std::vector<std::string>{"text/plain"} &&
                    named.handlers.size() >= 3 && named.handlers[0].first == "Editor" &&
                    named.handlers[1].first == "Terminal",
                true, "a file whose contents contradict its name, opened by the system's handlers");
  auto mixed = handlers({text, module});
  checks.expect(mixed.type == "application/octet-stream" && mixed.handlers.size() == 1 &&
                    mixed.handlers[0].first == program,
                true, "only an application opening every file is offered for them together");
  auto folder = handlers({root});
  checks.expect(folder.types == std::vector<std::string>{"inode/directory"} &&
                    !folder.handlers.empty() && folder.handlers[0].first == "Files",
                true, "a folder, opened by Files");
  checks.expect(static_cast<int>(handlers({root + "/opening-absent"}).status),
                static_cast<int>(SystemCallError::kNotFound),
                "the type of a file that is not there");

  checks.expect(files({module}), kAllowed, "opening a file with the application that opens it");
  checks.expect(read(record) == "\napplication/wasm\n" + module + " 0:0\n", true,
                "the intent an application is opened for a file with");
  checks.expect(files({module}, "Terminal"), -static_cast<int>(SystemCallError::kNotFound),
                "opening a file with an application that does not open it");

  // The files beside it named for it with an extension it declares related are given too, to
  // read, and no others. See services/open.md#related-files.
  checks.expect(write(subtitles, "1") && write(notes, "notes"), true, "writing related files");
  checks.expect(files({module}), kAllowed, "opening a file with related files beside it");
  checks.expect(read(record) ==
                    "\napplication/wasm\n" + module + " 0:0\nbeside " + subtitles + "\n",
                true, "the files related to a file opened, given beside it");
  (void)unlink(subtitles.c_str());
  (void)unlink(notes.c_str());

  // The person's choice comes first, even over the system's own handler.
  std::string error;
  checks.expect(settings::opening::choose(settings::opening::kTypes, "text/plain", program, error),
                true, "choosing an application for text");
  auto chosen = handlers({text});
  checks.expect(!chosen.handlers.empty() && chosen.handlers[0].first == program &&
                    chosen.handlers[0].second,
                true, "the application chosen for a type comes first");
  checks.expect(files({text}), kAllowed, "opening a file with the application chosen for it");
  checks.expect(read(record) == "\ntext/plain\n" + text + " 0:0\n", true,
                "the application chosen for a type opened its file");
  if (keptChoices.empty()) {
    (void)unlink(choices.c_str());
  } else {
    (void)write(choices, keptChoices);
  }
  if (!hadSystem) {
    (void)rmdir("/User/Settings/System");
  }
  if (!hadSettings) {
    (void)rmdir("/User/Settings");
  }

  // Plumbing: the first of the system's rules that matches all of the text makes a URL or a file of
  // it, which the application chosen for its scheme or type opens, at the line it names.
  auto url = plumb("probe:hello");
  checks.expect(url.status == SystemCallError::kSuccess && url.application == program &&
                    url.exit == kAllowed && read(record) == "probe:hello\n\n",
                true, "plumbing a URL to the application opening its scheme");
  auto line = plumb("opening-module:12:3", root);
  checks.expect(line.status == SystemCallError::kSuccess && line.exit == kAllowed &&
                    read(record) == "\napplication/wasm\n" + module + " write 12:3\n",
                true, "plumbing a relative path:line:column, given to write");
  auto path = plumb("  " + module + "\n");
  checks.expect(path.status == SystemCallError::kSuccess &&
                    read(record) == "\napplication/wasm\n" + module + " write 0:0\n",
                true, "plumbing an absolute path with space around it");
  checks.expect(static_cast<int>(plumb("opening-module:12").status),
                static_cast<int>(SystemCallError::kNotFound),
                "plumbing a relative path with no folder");
  checks.expect(static_cast<int>(plumb("word").status),
                static_cast<int>(SystemCallError::kNotFound), "plumbing text no rule matches");
  checks.expect(static_cast<int>(plumb("nothing:here", root).status),
                static_cast<int>(SystemCallError::kNotFound),
                "plumbing a URL nothing installed opens");
  for (const auto &invalid : {std::string(), std::string("a\tb"), std::string(2000, 'a')}) {
    checks.expect(static_cast<int>(plumb(invalid).status),
                  static_cast<int>(SystemCallError::kInvalid),
                  "plumbing empty, control-holding or overlong text");
  }

  // A URL opened by its scheme, as a browser opens a link it does not show itself.
  auto opened = openUrl("Probe:opened");
  checks.expect(opened.status == SystemCallError::kSuccess && opened.application == program &&
                    opened.exit == kAllowed && read(record) == "Probe:opened\n\n",
                true, "opening a URL with the application opening its scheme");
  checks.expect(static_cast<int>(openUrl("nothing:here").status),
                static_cast<int>(SystemCallError::kNotFound), "opening a URL nothing opens");
  checks.expect(urlHandlers("probe:named") == std::vector<std::string>{program} &&
                    urlHandlers("nothing:here").empty() &&
                    urlHandlers("no scheme") == std::vector<std::string>{std::to_string(
                                                    -static_cast<int>(SystemCallError::kInvalid))},
                true, "naming the applications that open a URL");
  for (const auto &invalid : {std::string("no scheme"), std::string("probe:a\nb"),
                              "probe:" + std::string(open::Intent::kMaximumUrl, 'a')}) {
    checks.expect(static_cast<int>(openUrl(invalid).status),
                  static_cast<int>(SystemCallError::kInvalid),
                  "opening a URL without a scheme, with a control character or too long");
  }

  // A file the text names must be one the program the caller names sees, a program the caller
  // launched, as a Terminal names its shell; one the program sees only to read is given to read.
  base::Process blind;
  base::Process seeing;
  auto blindSession = sleeper({"/Desktop"}, blind);
  auto seeingSession = sleeper({"/Desktop", module}, seeing);
  checks.expect(blindSession && seeingSession, true, "starting programs to plumb for");
  checks.expect(static_cast<int>(plumb(module, {}, blindSession).status),
                static_cast<int>(SystemCallError::kAccessDenied),
                "plumbing a file the program named does not see");
  auto seen = plumb(module, {}, seeingSession);
  checks.expect(seen.status == SystemCallError::kSuccess &&
                    read(record) == "\napplication/wasm\n" + module + " 0:0\n",
                true, "plumbing a file the program named sees only to read");
  checks.expect(static_cast<int>(plumb(module, {}, 0x7fffffffffffull).status),
                static_cast<int>(SystemCallError::kAccessDenied),
                "plumbing for a program the caller did not launch");
  for (auto *child : {&blind, &seeing}) {
    if (child->valid()) {
      try {
        child->terminate(0);
      } catch (const std::exception &) {
      }
    }
  }

  // The helper reads only what its caller sees.
  checks.expect(run(kProbe, {"launch", "--uses", "logger,vfs,loader,open", "--files", "r:/Desktop",
                             "files", module}),
                kRefused, "opening a file its caller does not see");
  checks.expect(run(kProbe, {"launch", "--uses", "logger,vfs,loader,open", "--files",
                             "r:/Desktop,r:" + module, "files", module}),
                kAllowed, "opening a file its caller sees");

  remove();
  if (kept.empty()) {
    (void)unlink(kApprovals.c_str());
  } else {
    (void)write(kApprovals, kept);
  }
  if (madeApps) {
    (void)rmdir("/User/Apps");
  }
}

// A file view for a restricted launch: each a path and whether it may be written.
using View = std::vector<std::pair<std::string, bool>>;

// Starts AccessProbe restricted to the baseline and seeing `files` with `arguments` after its name,
// handing it the other end of `channel` as startup handle 1. Its session, or zero, with the
// process in `child`.
uint64_t launchProbe(Checks &checks, rpc::Loader::Client &loader,
                     const std::vector<std::string> &arguments, const View &files,
                     base::Channel &channel, base::Process &child) {
  auto pair = base::Channel::create();
  auto request = loader.launchRequest();
  request.setName(kProbe);
  auto given = request.initArguments(static_cast<unsigned>(arguments.size() + 1));
  given.set(0, kProbe);
  for (unsigned index = 0; index < arguments.size(); ++index) {
    given.set(index + 1, arguments[index].c_str());
  }
  auto restriction = request.initRestriction();
  auto uses = restriction.initUses(3);
  uses.set(0, "logger");
  uses.set(1, "vfs");
  uses.set(2, "loader");
  restriction.setView(true);
  auto seen = restriction.initFiles(static_cast<unsigned>(files.size()));
  for (unsigned index = 0; index < seen.size(); ++index) {
    seen[index].setPath(files[index].first.c_str());
    seen[index].setWrite(files[index].second);
  }
  request.initHandleIds(1).set(0, 1);
  request.handles.handles.emplace_back(
      base::OwnedHandle(Handle(static_cast<uint64_t>(pair.second.release()))));
  auto launched = request.send().wait();
  if (!launched.ok()) {
    checks.expect(static_cast<int>(launched.status()), 0, "starting the probe");
    return 0;
  }
  channel = std::move(pair.first);
  child = launched.handles.process.take();
  return launched.results().getSession();
}

// How a check gives the probe its file once it has found it out of reach, given the probe's
// session: the status of the call that gave it.
using Give = std::function<SystemCallError(rpc::Loader::Client &, uint64_t)>;

// Starts AccessProbe seeing `files`, waits for it to find `path` missing, or with `write` refused
// to be written, has `give` give it the file, and answers what the probe found then. With
// `inherits`, the probe starts another that sees what it sees, which does the finding, so the file
// is given to the program that launched it.
int widening(Checks &checks, const std::string &path, const View &files, bool write,
             const Give &give, bool inherits = false) {
  auto opened = base::openService("loader");
  if (!opened.ok()) {
    checks.expect(static_cast<int>(opened.status()), 0, "opening the Loader");
    return kFailed;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Loader::kInterfaceId);
  rpc::Loader::Client loader(transport);

  std::vector<std::string> arguments{inherits ? "inherits" : "widened", path};
  if (write) {
    arguments.emplace_back("write");
  }
  base::Channel channel;
  base::Process child;
  auto session = launchProbe(checks, loader, arguments, files, channel, child);
  if (!session) {
    return kFailed;
  }

  // Waits for the probe to find the file out of reach.
  char byte = 0;
  auto told = false;
  for (int waited = 0; !told && (waited < 1000); ++waited) {
    size_t size = 1;
    size_t handles = 0;
    try {
      told = channel.tryRead(&byte, &size, nullptr, &handles);
    } catch (const std::exception &) {
      break;
    }
    if (!told) {
      usleep(10'000);
    }
  }

  if (told) {
    auto status = give(loader, session);
    if (status != SystemCallError::kSuccess) {
      // Ends the probe at once rather than letting it wait out its ten seconds.
      channel = base::Channel();
      (void)exitOf(child);
      return -static_cast<int>(status);
    }
    channel.write(&byte, 1);
  }
  return exitOf(child);
}

// Gives the file through Loader.widen, `chosen` as the powerbox gives a file a person chose, as
// the files of `grantor` when it is not zero.
Give widen(const std::string &path, bool write, bool chosen, uint64_t grantor = 0) {
  return [=](rpc::Loader::Client &loader, uint64_t session) {
    auto request = loader.widenRequest();
    request.setSession(session);
    auto grants = request.initGrants(1);
    grants[0].setPath(path.c_str());
    grants[0].setWrite(write);
    request.setChosen(chosen);
    request.setGrantor(grantor);
    return request.send().wait().status();
  };
}

// A running AccessProbe holding the view it was started with, as the program files are handed on
// from, until it goes out of scope.
struct Holder {
  Holder(Checks &checks, const View &files) {
    auto opened = base::openService("loader");
    if (!opened.ok()) {
      checks.expect(static_cast<int>(opened.status()), 0, "opening the Loader");
      return;
    }
    base::rpc::Client transport(opened.handles.service.take(), rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(transport);
    session = launchProbe(checks, loader, {"wait"}, files, channel, process);
  }
  ~Holder() {
    if (channel.valid()) {
      char byte = 0;
      channel.write(&byte, 1);
      (void)exitOf(process);
    }
  }

  base::Channel channel;
  base::Process process;
  uint64_t session = 0;
};

// Loader.widen, which the suite's loader:open allows: a running program sees a file once it has
// been given it, and not before, and so does what it launched that sees what it sees. A startup
// file the namespace protects, which a program may not write though it may write the folder
// holding it, may be written once it is given as a file a person chose, and not when it is given
// otherwise. A file given as another program's is given only if that program sees it, and only as
// it does. See services/files.md#file-views and library/loader.md#opened-programs.
void widened(Checks &checks, const std::string &outside) {
  const View desktop = {{"/Desktop", false}};
  checks.expect(widening(checks, outside, desktop, false, widen(outside, false, false)), kAllowed,
                "a file given to a running program");
  checks.expect(widening(checks, outside, desktop, false, widen(outside, false, false), true),
                kAllowed, "a file given to a program, seen by what it launched");

  const std::string startup = "/User/Home/.zlogout";
  struct stat status{};
  auto existed = stat(startup.c_str(), &status) == 0;
  auto kept = existed ? read(startup) : std::string();
  const View home = {{"/Desktop", false}, {"/User/Home", true}};
  checks.expect(widening(checks, startup, home, true, widen(startup, true, false)), kRefused,
                "a startup file given to write, not chosen");
  checks.expect(widening(checks, startup, home, true, widen(startup, true, true)), kAllowed,
                "a startup file a person chose, given to write");
  if (existed) {
    (void)write(startup, kept);
  } else {
    (void)unlink(startup.c_str());
  }

  // A probe checking a write is refused first needs to see the file to read.
  const auto folder = outside.substr(0, outside.rfind('/'));
  const View reads = {{"/Desktop", false}, {folder, false}};
  Holder reading(checks, {{folder, false}});
  Holder blind(checks, desktop);
  checks.expect(
      widening(checks, outside, desktop, false, widen(outside, false, false, reading.session)),
      kAllowed, "a file given as the files of a program that sees it");
  checks.expect(
      widening(checks, outside, reads, true, widen(outside, true, false, reading.session)),
      kRefused, "a file given to write as the files of a program that only reads it");
  checks.expect(
      widening(checks, outside, desktop, false, widen(outside, false, false, blind.session)),
      -static_cast<int>(SystemCallError::kAccessDenied),
      "a file given as the files of a program that does not see it");
}

// A file on a boot partition, which no grant lets a program without vfs:boot write, may be written
// once given as a file a person chose, as the Open service gives one only once the person allowed
// it on the trusted path, and not when given otherwise. See services/open.md#the-powerbox.
void bootFile(Checks &checks, const std::string &file) {
  const View reads = {{"/Desktop", false}, {file.substr(0, file.rfind('/')), false}};
  checks.expect(widening(checks, file, reads, true, widen(file, true, false)), kRefused,
                "a boot file given to write, not chosen");
  checks.expect(widening(checks, file, reads, true, widen(file, true, true)), kAllowed,
                "a boot file a person chose, given to write");
}

// Loader.share: a program gives one it launched what it sees, and what that one launched sees it
// too; a program it did not launch it gives nothing. The suite sees the whole namespace. See
// library/loader.md#sharing-files.
void shared(Checks &checks, const std::string &outside) {
  auto share = [&](uint64_t session) {
    return [=](rpc::Loader::Client &loader, uint64_t probe) {
      auto request = loader.shareRequest();
      request.setSession(session ? session : probe);
      request.initPaths(1).set(0, outside.c_str());
      return request.send().wait().status();
    };
  };
  const View desktop = {{"/Desktop", false}};
  const View reads = {{"/Desktop", false}, {outside.substr(0, outside.rfind('/')), false}};
  checks.expect(widening(checks, outside, reads, true, share(0)), kAllowed,
                "a file shared with a program the suite launched, to write as the suite may");
  checks.expect(widening(checks, outside, desktop, false, share(0), true), kAllowed,
                "a file shared with a program, seen by what it launched");
  // The Loader's first start, a service that runs throughout, which the suite did not launch.
  checks.expect(widening(checks, outside, desktop, false, share(1)),
                -static_cast<int>(SystemCallError::kAccessDenied),
                "a file shared with a program the suite did not launch");
}

// Open.give, which the suite's open:give allows, as the compositor gives what was dropped on a
// window: the files of one program, as it sees them, given to another. See
// services/open.md#dropped-files.
void given(Checks &checks, const std::string &outside) {
  auto give = [&](uint64_t grantor, bool write) {
    return [=, &checks](rpc::Loader::Client &, uint64_t probe) {
      auto opened = base::openService("open");
      if (!opened.ok()) {
        checks.expect(static_cast<int>(opened.status()), 0, "opening the Open service");
        return opened.status();
      }
      base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
      rpc::Open::Client broker(transport);
      auto request = broker.giveRequest();
      request.setSession(probe);
      request.setGrantor(grantor);
      auto files = request.initFiles(1);
      files[0].setPath(outside.c_str());
      files[0].setWrite(write);
      return request.send().wait().status();
    };
  };
  const auto folder = outside.substr(0, outside.rfind('/'));
  Holder writing(checks, {{folder, true}});
  Holder blind(checks, {{"/Desktop", false}});
  const View desktop = {{"/Desktop", false}};
  const View reads = {{"/Desktop", false}, {folder, false}};
  checks.expect(widening(checks, outside, reads, true, give(writing.session, true)), kAllowed,
                "a file dropped, given to write as the program dragging it may");

  // What was dropped joins the recent documents only of an application opened as itself: the
  // program it was dropped on here is AccessProbe as the suite started it, which the suite drives,
  // so nothing is kept for it. See services/open.md#recent-documents.
  auto policyOpened = base::openService("policy");
  if (policyOpened.ok()) {
    base::rpc::Client transport(policyOpened.handles.service.take(), rpc::Policy::kInterfaceId);
    rpc::Policy::Client policy(transport);
    auto recorded = false;
    auto list = policy.listRequest().send().wait();
    if (list.ok()) {
      for (auto entry : list.results().getApplications()) {
        for (auto file : entry.getRecent()) {
          recorded =
              recorded || ((std::string(entry.getApplication().cStr()) == "AccessProbe") &&
                           (std::string(file.getPath().cStr()) == outside) && file.getWrite());
        }
      }
    }
    checks.expect(recorded, false,
                  "a file dropped on a program another started, among its recent documents");
    auto forget = policy.forgetRecentRequest();
    forget.setApplication("AccessProbe");
    (void)forget.send().wait();
  }
  checks.expect(widening(checks, outside, desktop, false, give(blind.session, false)),
                -static_cast<int>(SystemCallError::kAccessDenied),
                "a file dropped that the program dragging it does not see");
}

// Open.sees, which the suite's open:give allows, as the compositor asks before a window offers
// files cut, copied or dragged: a program may offer what it sees, and for a cut what it may change.
// See services/windows.md#files-cut-and-copied.
void offered(Checks &checks, const std::string &outside) {
  auto sees = [&](uint64_t session, const std::string &path, bool write) {
    auto opened = base::openService("open");
    if (!opened.ok()) {
      return opened.status();
    }
    base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
    rpc::Open::Client broker(transport);
    auto request = broker.seesRequest();
    request.setSession(session);
    auto files = request.initFiles(1);
    files[0].setPath(path.c_str());
    files[0].setWrite(write);
    return request.send().wait().status();
  };
  auto status = [](SystemCallError error) { return static_cast<int>(error); };
  const auto folder = outside.substr(0, outside.rfind('/'));
  Holder writing(checks, {{folder, true}});
  Holder reading(checks, {{folder, false}});
  Holder blind(checks, {{"/Desktop", false}});
  checks.expect(status(sees(writing.session, outside, true)), status(SystemCallError::kSuccess),
                "a file the program may change, offered as cut");
  checks.expect(status(sees(reading.session, outside, false)), status(SystemCallError::kSuccess),
                "a file the program reads, offered as copied");
  checks.expect(status(sees(reading.session, outside, true)),
                status(SystemCallError::kAccessDenied), "a file the program only reads, cut");
  checks.expect(status(sees(blind.session, outside, false)), status(SystemCallError::kAccessDenied),
                "a file the program does not see, offered");
  checks.expect(status(sees(blind.session, "/Desktop/../Home", false)),
                status(SystemCallError::kInvalid), "a path holding .., offered");
}

// The powerbox's refusals, which need no person: a dialog it was not given a window for, and a
// recent document never given. Choosing a file needs a person, so it is checked by hand; see
// services/open.md.
void powerbox(Checks &checks) {
  auto opened = base::openService("open");
  if (!opened.ok()) {
    checks.expect(static_cast<int>(opened.status()), 0, "opening the Open service");
    return;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);

  auto choose = broker.chooseRequest();
  checks.expect(static_cast<int>(choose.send().wait().status()),
                static_cast<int>(SystemCallError::kInvalid), "a file dialog without a window");

  auto forget = broker.forgetRecentRequest();
  forget.setPath("/Never/Given");
  checks.expect(static_cast<int>(forget.send().wait().status()),
                static_cast<int>(SystemCallError::kNotFound), "forgetting a document never given");
}
} // namespace
} // namespace desktop::opening_test

// `root` is a writable directory on a volume.
// `file` is a file on a boot partition.
int useBootFileGrants(const std::string &file) {
  using namespace desktop::opening_test;
  Checks checks;
  bootFile(checks, file);
  return checks.failures;
}

int useOpening(const std::string &root) {
  using namespace desktop::opening_test;
  Checks checks;
  const auto outside = root + "/opening-outside";
  if (!write(outside, "outside")) {
    desktop::base::logError("Opening: %s could not be written.", outside.c_str());
    return 1;
  }
  commands(checks, outside);
  bundled(checks, root, outside);
  keptEntries(checks, root);
  handled(checks, root);
  single(checks, root);
  sockets(checks);
  settingsOnce(checks);
  windowedSingle(checks);
  ownSettings(checks);
  widened(checks, outside);
  shared(checks, outside);
  given(checks, outside);
  offered(checks, outside);
  powerbox(checks);
  (void)unlink(outside.c_str());
  return checks.failures;
}
