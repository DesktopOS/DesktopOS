/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/channel.h>
#include <base/log.h>
#include <base/rpc/client.h>
#include <base/system/object.h>
#include <base/vfs.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

// Restricted directory channels: Directory.restrict gives a channel through which nothing can be
// changed, and everything opened through it is restricted too. Checked on a volume served by
// library/filesystem and on /tmp, each its own implementation. See services/files.md#file-views.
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
    denied(below.send().wait().status(), "a directory opened through a restricted one created");
  }

  // The unrestricted channel is not narrowed by the restricted one.
  auto writable = open.createRequest();
  writable.setName("made");
  checks.expect(writable.send().wait().ok(), scratch,
                "restricting a channel narrowed the one it came from");

  (void)unlink((scratch + "/made").c_str());
  (void)unlink((scratch + "/file").c_str());
  (void)rmdir((scratch + "/inner").c_str());
  (void)rmdir(scratch.c_str());
}
} // namespace
} // namespace desktop::views_test

// `root` is a writable directory on a volume.
int useRestrictedDirectories(const std::string &root) {
  using namespace desktop::views_test;
  Checks checks;
  restricted(checks, root + "/restricted");
  restricted(checks, "/tmp/restricted");
  return checks.failures;
}
