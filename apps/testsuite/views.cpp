/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/channel.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/spawn.h>
#include <base/system/object.h>
#include <base/vfs.h>
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <spawn.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// Restricted directory channels: Directory.restrict gives a channel through which nothing can be
// changed, and everything opened through it is restricted too. Checked on a volume served by
// library/filesystem and on /tmp, each its own implementation.
//
// File views: a program given one by a restricted launch sees only its grants, at their real
// paths, each read-only or writable, and what it launches sees no more. Checked through
// AccessProbe's file actions. See services/files.md#file-views.
//
// Sandbox profiles: `sandbox` runs a command under a profile from the settings, and only a program
// given loader:profile may ask for a profile launch. See library/loader.md#sandbox-profiles.
namespace desktop::views_test {
namespace {

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool expect(bool okay, const std::string &where, const char *what) {
    if (!okay) {
      desktop::base::logError("Restricted directories: in %s, %s.", where.c_str(), what);
      ++failures;
    }
    return okay;
  }
};

// Whether the pageset a File channel maps can be written through.
bool mapsWritable(base::Channel file) {
  base::rpc::Client transport(std::move(file), rpc::File::kInterfaceId);
  rpc::File::Client client(transport);
  auto mapped = client.mapRequest().send().wait();
  if (!mapped.ok()) {
    return false;
  }

  auto pages = mapped.handles.pages.take();
  ObjectInfo info = {};
  if (base::objectInfo(pages.handle(), &info) != SystemCallError::kSuccess) {
    return false;
  }
  return !mapped.results().getReadOnly() &&
         (static_cast<uint64_t>(info.rights) & static_cast<uint64_t>(PagesetRights::kWrite));
}

// `scratch` is a writable directory this may fill, made and removed here.
void restricted(Checks &checks, const std::string &scratch) {
  (void)mkdir(scratch.c_str(), 0755);
  (void)mkdir((scratch + "/inner").c_str(), 0755);
  if (FILE *file = fopen((scratch + "/file").c_str(), "w")) {
    fputs("restricted", file);
    fclose(file);
  }

  base::Channel root;
  uint64_t device = 0;
  if (!checks.expect(vfs::openRoot(root, device) == SystemCallError::kSuccess, scratch,
                     "the root could not be opened")) {
    return;
  }
  base::rpc::Client rootTransport(std::move(root), rpc::Directory::kInterfaceId);
  rpc::Directory::Client rootClient(rootTransport);
  auto opened = vfs::openPath(rootClient, scratch, device);
  if (!checks.expect(opened.ok() && opened.directory.valid(), scratch,
                     "the scratch directory could not be opened")) {
    return;
  }

  base::rpc::Client openTransport(std::move(opened.directory), rpc::Directory::kInterfaceId);
  rpc::Directory::Client open(openTransport);

  // Through the unrestricted channel, the file maps for writing.
  auto plain = open.openRequest();
  plain.setName("file");
  auto plainFile = plain.send().wait();
  checks.expect(plainFile.ok() && mapsWritable(plainFile.handles.file.take()), scratch,
                "an unrestricted channel's file did not map for writing");

  auto made = open.restrictRequest().send().wait();
  if (!checks.expect(made.ok(), scratch, "restrict failed")) {
    return;
  }
  base::rpc::Client restrictedTransport(made.handles.directory.take(),
                                        rpc::Directory::kInterfaceId);
  rpc::Directory::Client readOnly(restrictedTransport);

  auto info = readOnly.infoRequest().send().wait();
  checks.expect(info.ok() && info.results().getReadOnly(), scratch,
                "a restricted channel did not report itself read-only");

  auto listed = readOnly.listRequest();
  listed.setCursor(0);
  auto list = listed.send().wait();
  checks.expect(list.ok() && (list.results().getEntries().size() >= 2), scratch,
                "a restricted channel could not list");

  auto reading = readOnly.openRequest();
  reading.setName("file");
  auto readFile = reading.send().wait();
  checks.expect(readFile.ok() && readFile.handles.file.valid(), scratch,
                "a restricted channel could not open a file");
  if (readFile.ok()) {
    checks.expect(!mapsWritable(readFile.handles.file.take()), scratch,
                  "a restricted channel's file mapped for writing");
  }

  auto denied = [&](SystemCallError status, const char *what) {
    checks.expect(status == SystemCallError::kAccessDenied, scratch, what);
  };

  auto create = readOnly.createRequest();
  create.setName("made");
  create.setMode(0644);
  denied(create.send().wait().status(), "a restricted channel created a file");

  auto link = readOnly.createLinkRequest();
  link.setName("link");
  link.setTarget("file");
  auto linked = link.send().wait().status();
  checks.expect((linked == SystemCallError::kAccessDenied) || (linked == SystemCallError::kNoCall),
                scratch, "a restricted channel made a link");

  auto remove = readOnly.removeRequest();
  remove.setName("file");
  denied(remove.send().wait().status(), "a restricted channel removed a file");

  auto rename = readOnly.renameRequest();
  rename.setName("file");
  rename.setTo("renamed");
  denied(rename.send().wait().status(), "a restricted channel renamed a file");

  auto touch = readOnly.setModifiedRequest();
  touch.setName("file");
  touch.setModified(1);
  denied(touch.send().wait().status(), "a restricted channel set a time");

  // Moving a name into a restricted directory from an unrestricted one is refused as well.
  auto again = readOnly.restrictRequest().send().wait();
  if (again.ok()) {
    auto into = open.renameRequest();
    into.setName("file");
    into.setTo("moved");
    into.handles.into = again.handles.directory.take();
    denied(into.send().wait().status(), "a name was moved into a restricted directory");
  }

  // A directory opened through it is restricted too.
  auto inner = readOnly.openDirectoryRequest();
  inner.setName("inner");
  auto innerOpened = inner.send().wait();
  if (checks.expect(innerOpened.ok(), scratch, "a restricted channel could not open a directory")) {
    base::rpc::Client innerTransport(innerOpened.handles.directory.take(),
                                     rpc::Directory::kInterfaceId);
    rpc::Directory::Client innerClient(innerTransport);
    auto below = innerClient.createRequest();
    below.setName("made");
    below.setMode(0644);
    denied(below.send().wait().status(), "a directory opened through a restricted one created");
  }

  // The unrestricted channel is not narrowed by the restricted one.
  auto writable = open.createRequest();
  writable.setName("made");
  writable.setMode(0644);
  checks.expect(writable.send().wait().ok(), scratch,
                "restricting a channel narrowed the one it came from");

  (void)unlink((scratch + "/made").c_str());
  (void)unlink((scratch + "/file").c_str());
  (void)rmdir((scratch + "/inner").c_str());
  (void)rmdir(scratch.c_str());
}
// AccessProbe's exit codes; see apps/accessprobe/accessprobe.cpp.
constexpr int kAllowed = 0;
constexpr int kMissing = 2;
constexpr int kRefused = 13;

constexpr const char *kProbe = "/Desktop/Apps/AccessProbe";

// One grant as a test writes it.
struct Grant {
  std::string path;
  bool write = false;
};

// AccessProbe's exit code when started with `arguments`, restricted to the baseline and the view
// `grants`, with the private /tmp `temporary` if it is not empty; a negated errno if spawn refused
// it.
int probe(const std::vector<Grant> &grants, std::vector<std::string> arguments,
          const std::string &temporary = "") {
  const char *uses[] = {"logger", "vfs", "loader"};
  std::vector<base::SpawnFileGrant> files;
  for (const auto &grant : grants) {
    files.push_back({grant.path.c_str(), grant.write});
  }
  base::SpawnRestriction restriction;
  restriction.uses = uses;
  restriction.useCount = 3;
  restriction.view = true;
  restriction.files = files.data();
  restriction.fileCount = files.size();
  restriction.temporary = temporary.empty() ? nullptr : temporary.c_str();

  arguments.insert(arguments.begin(), kProbe);
  std::vector<const char *> pointers;
  for (const auto &argument : arguments) {
    pointers.push_back(argument.c_str());
  }
  const char *environment[] = {nullptr};
  base::SpawnRequest request;
  request.name = kProbe;
  request.arguments = pointers.data();
  request.argumentCount = pointers.size();
  request.environment = environment;
  request.restriction = &restriction;

  uint64_t child = 0;
  if (auto error = base::spawn(request, &child)) {
    return -error;
  }
  uint64_t ended = 0;
  int status = 0;
  if (base::waitFor(child, true, &ended, &status) || !WIFEXITED(status)) {
    return -EIO;
  }
  return WEXITSTATUS(status);
}

bool writeFile(const std::string &path) {
  FILE *file = fopen(path.c_str(), "w");
  if (!file) {
    return false;
  }
  fputs("view", file);
  return !fclose(file);
}

// `root` is a writable directory on a volume.
void viewed(Checks &checks, const std::string &root) {
  const auto top = root + "/views";
  const auto inside = top + "/inside";
  const auto readable = top + "/readable";
  const auto outside = top + "/outside";
  (void)mkdir(top.c_str(), 0755);
  (void)mkdir(inside.c_str(), 0755);
  (void)mkdir(readable.c_str(), 0755);
  (void)mkdir(outside.c_str(), 0755);
  if (!checks.expect(writeFile(readable + "/file") && writeFile(outside + "/file") &&
                         writeFile("/tmp/views-file"),
                     top, "the files to look for could not be written")) {
    return;
  }

  const std::vector<Grant> view = {{"/Desktop"}, {inside, true}, {readable}, {"/dev", true}};
  auto expect = [&](const std::vector<Grant> &grants, std::vector<std::string> arguments,
                    int wanted, const char *what) {
    auto got = probe(grants, std::move(arguments));
    if (got != wanted) {
      desktop::base::logError("File views: %s gave %d, wanted %d.", what, got, wanted);
      ++checks.failures;
    }
  };

  expect(view, {"read", outside + "/file"}, kMissing, "a file outside the view");
  expect(view, {"read", readable + "/file"}, kAllowed, "a file in a read-only grant");
  expect(view, {"write", readable + "/new"}, kRefused, "writing in a read-only grant");
  expect(view, {"remove", readable + "/file"}, kRefused, "removing in a read-only grant");
  expect(view, {"write", inside + "/new"}, kAllowed, "writing in a writable grant");
  expect(view, {"remove", inside + "/new"}, kAllowed, "removing in a writable grant");
  expect(view, {"read", kProbe}, kAllowed, "the system volume, granted to read");
  expect(view, {"read", "/tmp/views-file"}, kMissing, "/tmp, not granted");
  expect(view, {"lists", top, "inside"}, kAllowed, "listing a directory leading to a grant");
  expect({{"/Desktop"}, {"/User/Home", true}}, {"lists", "/", "Home"}, kAllowed,
         "listing a link to a link that leads to a grant");
  expect(view, {"lists", top, "outside"}, kMissing, "listing a name outside the view");
  expect(view, {"write", top + "/made"}, kRefused, "writing in a directory leading to a grant");

  // Names are matched ignoring case, as the file system matches them, and the namespace's links
  // reach what they lead to: the data volume is /User in the suite.
  expect({{"/desktop"}, {inside, true}}, {"read", kProbe}, kAllowed,
         "a grant spelled in another case");

  // What it launches sees no more, and a view it asks for must be within its own.
  auto spec = [](const char *rights, const std::string &path) { return rights + path; };
  expect(view, {"launch", "read", outside + "/file"}, kMissing,
         "a file outside the view, from a program the restricted one launched");
  expect(view,
         {"launch", "--uses", "logger,vfs,loader", "--files",
          spec("r:", "/Desktop") + "," + spec("r:", inside), "read", readable + "/file"},
         kMissing, "a file outside a narrower view asked for");
  expect(view,
         {"launch", "--uses", "logger,vfs,loader", "--files",
          spec("r:", "/Desktop") + "," + spec("r:", inside), "write", inside + "/narrowed"},
         kRefused, "writing where a narrower view asked for gives only reading");
  expect(view,
         {"launch", "--uses", "logger,vfs,loader", "--files",
          spec("r:", "/Desktop") + "," + spec("w:", readable), "read", readable + "/file"},
         kRefused, "a view wider than the launcher's");

  // A program its launcher cannot see is missing to it, as anything else outside its view is.
  expect({{inside, true}}, {"launch", "read", inside}, kMissing,
         "launching a program outside the launcher's view");

  // A malformed view is refused as such.
  expect({{"relative"}}, {"read", kProbe}, -EINVAL, "a grant that is not an absolute path");

  // What the namespace protects stays read-only however it is granted.
  (void)mkdir("/User/Home/views", 0755);
  // The home directory's dot entries, the person's configuration, are missing under a grant of
  // the whole directory, listed or not, and seen, only to read, where a grant names one.
  const std::string dotted = "/User/Home/.views-config";
  (void)writeFile(dotted);
  expect({{"/Desktop"}, {"/User/Home", true}}, {"read", dotted}, kMissing,
         "a dot entry under a grant of the home directory");
  // Writing one there and making a new one are refused alike, so neither says which exist.
  expect({{"/Desktop"}, {"/User/Home", true}}, {"write", dotted}, kRefused,
         "writing a dot entry under a writable grant of the home directory");
  expect({{"/Desktop"}, {"/User/Home", true}}, {"write", "/User/Home/.views-made"}, kRefused,
         "making a dot entry under a writable grant of the home directory");
  expect({{"/Desktop"}, {"/User/Home", true}}, {"lists", "/User/Home", ".views-config"}, kMissing,
         "listing the home directory's dot entries under a grant of it");
  expect({{"/Desktop"}, {"/User/Home", true}, {dotted, false}}, {"read", dotted}, kAllowed,
         "a dot entry a grant names");
  expect({{"/Desktop"}, {"/User/Home", true}, {dotted, true}}, {"write", dotted}, kRefused,
         "writing a dot entry a grant names, which no person chose");
  (void)unlink(dotted.c_str());
  expect({{"/Desktop"}, {"/User/Home", true}}, {"write", "/User/Home/views/file"}, kAllowed,
         "a file under a writable grant beside a protected one");
  auto madeSettings = !mkdir("/User/Settings", 0700);
  expect({{"/Desktop"}, {"/User", true}}, {"write", "/User/Settings/views.json"}, kRefused,
         "the settings under a writable grant");
  if (madeSettings) {
    (void)rmdir("/User/Settings");
  }

  // What the namespace hides is missing however it is granted, the key store among it, which the
  // suite, holding no vfs:keys, cannot see or write either; useKeyAgent checks that once the store
  // holds something.
  (void)mkdir("/User/State", 0755);
  expect({{"/Desktop"}, {"/User", true}}, {"read", "/User/State/KeyAgent/Keys.json"}, kMissing,
         "the key store under a writable grant");
  expect({{"/Desktop"}, {"/User", true}}, {"lists", "/User/State", "Keys"}, kMissing,
         "listing the directory holding the key store");
  expect({{"/Desktop"}, {"/User", true}}, {"write", "/User/State/KeyAgent/made"}, kMissing,
         "writing in the key store under a writable grant");
  expect({{"/Desktop"}, {"/User/State/KeyAgent", true}}, {"read", "/User/State/KeyAgent/Keys.json"},
         kMissing, "the key store granted by name");
  expect({{"/Desktop"}, {"/User", true}}, {"write", "/User/State/views-beside-keys"}, kAllowed,
         "a file beside the key store under a writable grant");
  (void)unlink("/User/State/views-beside-keys");
  (void)unlink("/User/Home/views/file");
  (void)rmdir("/User/Home/views");

  (void)unlink("/tmp/views-file");
  (void)unlink((readable + "/file").c_str());
  (void)unlink((outside + "/file").c_str());
  (void)unlink((inside + "/narrowed").c_str());
  for (const auto &directory : {inside, readable, outside, top}) {
    (void)rmdir(directory.c_str());
  }
}
// A private /tmp: seen by programs given its name and by nothing else, the shared /tmp included,
// and nested inside the one its launcher sees.
void temporary(Checks &checks) {
  const std::vector<Grant> view = {{"/Desktop"}, {"/dev", true}};
  auto expect = [&](std::vector<std::string> arguments, const std::string &name, int wanted,
                    const char *what) {
    auto got = probe(view, std::move(arguments), name);
    if (got != wanted) {
      desktop::base::logError("Private /tmp: %s gave %d, wanted %d.", what, got, wanted);
      ++checks.failures;
    }
  };

  expect({"write", "/tmp/views-private"}, "views-a", kAllowed, "writing a private /tmp");
  checks.expect(access("/tmp/views-private", F_OK) != 0, "/tmp",
                "a file written in a private /tmp appeared in the shared one");
  expect({"read", "/tmp/views-private"}, "views-a", kAllowed,
         "reading a private /tmp from another program given its name");
  expect({"read", "/tmp/views-private"}, "views-b", kMissing,
         "reading a private /tmp from a program given another name");
  expect({"launch", "read", "/tmp/views-private"}, "views-a", kAllowed,
         "reading a private /tmp from a program launched by one given its name");
  expect({"launch", "--uses", "logger,vfs,loader", "--temporary", "inner", "read",
          "/tmp/views-private"},
         "views-a", kMissing, "reading a private /tmp from inside a nested one");
  expect({"remove", "/tmp/views-private"}, "views-a", kAllowed, "removing in a private /tmp");
  expect({"read", kProbe}, "views/a", -EINVAL, "a private /tmp named with a slash");
}
// Runs `program` with `arguments` through posix_spawn and returns its exit code, or -1.
int run(const char *program, std::vector<std::string> arguments) {
  arguments.insert(arguments.begin(), program);
  std::vector<char *> pointers;
  for (auto &argument : arguments) {
    pointers.push_back(argument.data());
  }
  pointers.push_back(nullptr);
  char *environment[] = {nullptr};
  pid_t child = -1;
  if (posix_spawn(&child, program, nullptr, nullptr, pointers.data(), environment)) {
    return -1;
  }
  int status = 0;
  if ((waitpid(child, &status, 0) != child) || !WIFEXITED(status)) {
    return -1;
  }
  return WEXITSTATUS(status);
}

void profiles(Checks &checks, const std::string &root) {
  constexpr const char *kSandbox = "/Desktop/Tools/sandbox";
  constexpr const char *kSettings = "/User/Settings/System/Sandbox.json";
  const auto inside = root + "/sandboxed";
  (void)mkdir(inside.c_str(), 0755);
  auto madeSettings = !mkdir("/User/Settings", 0700);
  auto madeSystem = !mkdir("/User/Settings/System", 0700);
  if (FILE *file = fopen(kSettings, "w")) {
    fprintf(file,
            "{\"profiles\": {\"Suite\": {\"uses\": [\"devices\", \"audio\"], \"jit\": true, "
            "\"files\": {\"/Desktop\": \"read\", \"%s\": \"write\"}, \"temporary\": true}}}",
            inside.c_str());
    fclose(file);
  }

  auto expect = [&](std::vector<std::string> arguments, int wanted, const char *what) {
    auto got = run(kSandbox, std::move(arguments));
    if (got != wanted) {
      desktop::base::logError("Sandbox profiles: %s gave %d, wanted %d.", what, got, wanted);
      ++checks.failures;
    }
  };

  expect({"Suite", "--", kProbe, "write", inside + "/file"}, kAllowed,
         "writing where the profile grants it");
  expect({"Suite", "--", kProbe, "read", root + "/declared"}, kMissing,
         "a path the profile does not grant");
  expect({"Suite", "--", kProbe, "service", "stats"}, kRefused,
         "a service the profile does not keep");
  expect({"Suite", "--", kProbe, "service", "devices"}, kAllowed,
         "a service the profile keeps, beside one the program does not declare");
  expect({"Suite", "--", kProbe, "write", "/tmp/sandboxed"}, kAllowed, "the profile's /tmp");
  checks.expect(access("/tmp/sandboxed", F_OK) != 0, "/tmp",
                "a file written in a profile's /tmp appeared in the shared one");
  expect({"suite", kProbe, "read", inside + "/file"}, kAllowed,
         "a profile named in another case, without --");
  expect({"Full access", "--", kProbe, "service", "stats"}, kAllowed,
         "full access, which restricts nothing");
  expect({"Nonexistent", "--", kProbe, "service", "logger"}, 2, "a profile that is not defined");

  // A profile launch from a program not given loader:profile is bounded by its own authority, as
  // any launch is: here the probe gets nothing it declares beyond what the suite has.
  auto opened = base::openService("loader");
  if (checks.expect(opened.ok(), "/", "the loader could not be opened")) {
    base::rpc::Client transport(opened.handles.service.take(), rpc::Loader::kInterfaceId);
    rpc::Loader::Client loader(transport);
    auto request = loader.launchRequest();
    request.setName(kProbe);
    auto arguments = request.initArguments(3);
    arguments.set(0, kProbe);
    arguments.set(1, "service");
    arguments.set(2, "stats");
    request.setProfile(true);
    auto launched = request.send().wait();
    if (checks.expect(launched.ok(), "/", "a profile launch without loader:profile failed")) {
      base::Process child = launched.handles.process.take();
      long code = -1;
      auto ended = false;
      for (int waited = 0; !ended && (waited < 1000); ++waited) {
        ended = child.tryExitCode(&code);
        if (!ended) {
          usleep(10'000);
        }
      }
      checks.expect(ended && (code == kAllowed), "/",
                    "a profile launch without loader:profile did not run as an ordinary one");
    }
  }

  (void)unlink(kSettings);
  if (madeSystem) {
    (void)rmdir("/User/Settings/System");
  }
  if (madeSettings) {
    (void)rmdir("/User/Settings");
  }
  (void)unlink((inside + "/file").c_str());
  (void)rmdir(inside.c_str());
}
// A boot partition mounted at `mount`, holding `file`, is read only to AccessProbe, which does not
// declare vfs:boot: started as the suite starts it, seeing the whole namespace, and restricted to a
// view granting the mount to write. Each reads it and changes nothing on it. See
// services/files.md#boot-partitions.
void bootPartition(Checks &checks, const std::string &mount, const std::string &file) {
  const auto made = mount + "/BootGuardProbe.txt";
  auto expect = [&](int got, int wanted, const char *what) {
    if (got != wanted) {
      desktop::base::logError("Boot partitions: %s gave %d, wanted %d.", what, got, wanted);
      ++checks.failures;
    }
  };
  expect(run(kProbe, {"read", file}), kAllowed, "reading one with the whole namespace");
  expect(run(kProbe, {"write", file}), kRefused, "writing one with the whole namespace");
  expect(run(kProbe, {"write", made}), kRefused, "making a file on one with the whole namespace");
  expect(run(kProbe, {"remove", file}), kRefused, "removing from one with the whole namespace");

  const std::vector<Grant> granted = {{"/Desktop"}, {mount, true}};
  expect(probe(granted, {"read", file}), kAllowed, "reading one granted to write");
  expect(probe(granted, {"write", file}), kRefused, "writing one granted to write");
  expect(probe(granted, {"write", made}), kRefused, "making a file on one granted to write");
  expect(probe(granted, {"remove", file}), kRefused, "removing from one granted to write");
  if (access(made.c_str(), F_OK) == 0) {
    desktop::base::logError("Boot partitions: a probe made %s.", made.c_str());
    ++checks.failures;
    (void)unlink(made.c_str());
  }
}
} // namespace
} // namespace desktop::views_test

// `mount` is where a boot partition is mounted, and `file` a file on it.
int useBootPartitionViews(const std::string &mount, const std::string &file) {
  using namespace desktop::views_test;
  Checks checks;
  bootPartition(checks, mount, file);
  return checks.failures;
}

// `root` is a writable directory on a volume.
int useRestrictedDirectories(const std::string &root) {
  using namespace desktop::views_test;
  Checks checks;
  restricted(checks, root + "/restricted");
  restricted(checks, "/tmp/restricted");
  return checks.failures;
}

// `root` is a writable directory on a volume.
int useFileViews(const std::string &root) {
  using namespace desktop::views_test;
  Checks checks;
  viewed(checks, root);
  temporary(checks);
  return checks.failures;
}

// `root` is a writable directory on a volume.
int useSandboxProfiles(const std::string &root) {
  using namespace desktop::views_test;
  Checks checks;
  profiles(checks, root);
  return checks.failures;
}
