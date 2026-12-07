/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <base/log.h>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

// Symbolic links made at run time, through the C library as a program makes and follows them, on a
// desktopfs volume and on /tmp. See services/files.md#symbolic-links.
namespace desktop::links_test {
namespace {

struct Checks {
  std::string where;
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("Links on %s: %s (errno %d).", where.c_str(), message, errno);
      ++failures;
    }
    return okay;
  }
};

std::string readAll(const std::string &path) {
  auto descriptor = open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    return "(unopened)";
  }

  std::string contents;
  char buffer[64];
  ssize_t got = 0;
  while ((got = read(descriptor, buffer, sizeof(buffer))) > 0) {
    contents.append(buffer, static_cast<size_t>(got));
  }
  close(descriptor);
  return contents;
}

std::string linkText(const std::string &path) {
  char buffer[256];
  auto length = readlink(path.c_str(), buffer, sizeof(buffer));
  return (length < 0) ? std::string("(unread)") : std::string(buffer, static_cast<size_t>(length));
}

bool fails(int result, int wanted) { return (result != 0) && (errno == wanted); }

// One directory's worth: `root` is made, used and removed again.
void exercise(Checks &checks, const std::string &root) {
  auto at = [&](const char *name) { return root + "/" + name; };

  // A volume keeps what an earlier run left if that run stopped partway.
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
  if (!checks.check(mkdir(root.c_str(), 0755) == 0, "making the test's directory failed")) {
    return;
  }

  // A link to a name that does not exist yet: the link is there, and what it names is not.
  struct stat described = {};
  struct stat followed = {};
  checks.check(symlink("target.txt", at("link").c_str()) == 0, "symlink failed");
  checks.check((lstat(at("link").c_str(), &described) == 0) && S_ISLNK(described.st_mode) &&
                   (described.st_size == 10) && described.st_ino,
               "lstat did not describe the new link");
  checks.check(linkText(at("link")) == "target.txt", "readlink did not return the target");
  checks.check(fails(stat(at("link").c_str(), &followed), ENOENT),
               "stat of a dangling link did not fail with ENOENT");
  checks.check(fails(symlink("elsewhere", at("link").c_str()), EEXIST),
               "making a link over an existing name did not fail with EEXIST");

  errno = 0;
  checks.check(open(at("link").c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644) < 0 && (errno == EEXIST),
               "O_CREAT | O_EXCL through a dangling link did not fail with EEXIST");

  // O_CREAT alone makes what the link names, and the link then leads to it.
  auto descriptor = open(at("link").c_str(), O_CREAT | O_WRONLY, 0644);
  checks.check((descriptor >= 0) && (write(descriptor, "linked", 6) == 6),
               "O_CREAT through a dangling link did not make its target");
  if (descriptor >= 0) {
    close(descriptor);
  }

  struct stat target = {};
  checks.check((stat(at("target.txt").c_str(), &target) == 0) && S_ISREG(target.st_mode) &&
                   (stat(at("link").c_str(), &followed) == 0) &&
                   (followed.st_ino == target.st_ino) && (followed.st_ino != described.st_ino),
               "stat through the link did not reach its target");
  checks.check(readAll(at("link")) == "linked", "reading through the link read something else");

  // There are no hard links: link() is refused rather than aborting the program.
  auto source = at("target.txt");
  auto hard = at("hard");
  checks.check(fails(link(source.c_str(), hard.c_str()), EPERM) &&
                   fails(linkat(AT_FDCWD, source.c_str(), AT_FDCWD, hard.c_str(), 0), EPERM),
               "link or linkat did not fail with EPERM");

  errno = 0;
  checks.check((open(at("link").c_str(), O_RDONLY | O_NOFOLLOW) < 0) && (errno == ELOOP),
               "O_NOFOLLOW at a link did not fail with ELOOP");

  // A listing shows the link as a link.
  auto *listing = opendir(root.c_str());
  auto listed = false;
  while (auto *entry = listing ? readdir(listing) : nullptr) {
    listed |= !strcmp(entry->d_name, "link") && (entry->d_type == DT_LNK);
  }
  if (listing) {
    closedir(listing);
  }
  checks.check(listed, "readdir did not list the link as DT_LNK");

  // An absolute target means the same thing from anywhere.
  auto absolute = at("target.txt");
  checks.check((symlink(absolute.c_str(), at("absolute").c_str()) == 0) &&
                   (readAll(at("absolute")) == "linked"),
               "an absolute link did not reach its target");

  // Directories: a link to one is walked through, and is not one itself.
  checks.check((mkdir(at("directory").c_str(), 0755) == 0) &&
                   (mkdir(at("directory/inner").c_str(), 0755) == 0) &&
                   (symlink("directory", at("shortcut").c_str()) == 0),
               "making a link to a directory failed");
  descriptor = open(at("shortcut/made.txt").c_str(), O_CREAT | O_WRONLY, 0644);
  checks.check(descriptor >= 0, "creating a file through a link to a directory failed");
  if (descriptor >= 0) {
    close(descriptor);
  }
  checks.check((stat(at("directory/made.txt").c_str(), &followed) == 0) &&
                   (stat(at("shortcut").c_str(), &followed) == 0) && S_ISDIR(followed.st_mode) &&
                   (lstat(at("shortcut").c_str(), &described) == 0) && S_ISLNK(described.st_mode),
               "a link to a directory did not lead into it");
  checks.check(fails(rmdir(at("shortcut").c_str()), ENOTDIR),
               "rmdir of a link to a directory did not fail with ENOTDIR");

  // ".." in a target is the parent of the directory the link is in, wherever the walk came from.
  // Reached through `elsewhere/far`, a link to directory/inner, it is directory rather than
  // elsewhere, which is what resolving it as text would give.
  checks.check((symlink("../made.txt", at("directory/inner/up").c_str()) == 0) &&
                   (mkdir(at("elsewhere").c_str(), 0755) == 0) &&
                   (symlink("../directory/inner", at("elsewhere/far").c_str()) == 0),
               "making links with .. in them failed");
  checks.check((stat(at("directory/inner/up").c_str(), &followed) == 0) &&
                   (stat(at("elsewhere/far/up").c_str(), &target) == 0) &&
                   (followed.st_ino == target.st_ino) &&
                   (stat(at("directory/made.txt").c_str(), &described) == 0) &&
                   (target.st_ino == described.st_ino),
               ".. in a link's target did not reach the link's parent");

  // A link that leads to itself ends the walk rather than going on.
  checks.check((symlink("loop", at("loop").c_str()) == 0) &&
                   fails(stat(at("loop").c_str(), &followed), ELOOP),
               "a link to itself did not fail with ELOOP");

  // Renaming and removing act on the link, never on what it leads to.
  checks.check((rename(at("link").c_str(), at("renamed").c_str()) == 0) &&
                   (linkText(at("renamed")) == "target.txt") &&
                   fails(lstat(at("link").c_str(), &described), ENOENT),
               "renaming a link did not move the link");
  checks.check((unlink(at("renamed").c_str()) == 0) &&
                   fails(lstat(at("renamed").c_str(), &described), ENOENT) &&
                   (stat(at("target.txt").c_str(), &followed) == 0),
               "unlink of a link did not remove just the link");
  checks.check((unlink(at("shortcut").c_str()) == 0) &&
                   (stat(at("directory").c_str(), &followed) == 0) && S_ISDIR(followed.st_mode),
               "unlink of a link to a directory did not remove just the link");

  // Everything here is a name of its own, so a removal reaching through a link would show here.
  const char *removed[] = {
      "elsewhere/far", "elsewhere", "directory/inner/up", "directory/inner", "directory/made.txt",
      "directory",     "loop",      "absolute",           "target.txt"};
  for (const auto *name : removed) {
    if (lstat(at(name).c_str(), &described)) {
      checks.check(false, "a name the test made has gone");
      continue;
    }
    auto result = S_ISDIR(described.st_mode) ? rmdir(at(name).c_str()) : unlink(at(name).c_str());
    checks.check(result == 0, "removing what the test made failed");
  }
  checks.check(rmdir(root.c_str()) == 0, "the test left something behind");
}

// What a directory descriptor walks from: the directory it holds, so a walk reaches it whatever
// has happened to the name it was opened by.
void descriptorWalks(Checks &checks, const std::string &root) {
  auto before = root + "/before";
  auto after = root + "/after";
  auto file = after + "/file";
  checks.check(mkdir(root.c_str(), 0777) == 0, "making the test's directory failed");
  checks.check(mkdir(before.c_str(), 0777) == 0, "making the directory to rename failed");

  auto writer = open((before + "/file").c_str(), O_CREAT | O_WRONLY, 0666);
  checks.check(writer >= 0, "making a file failed");
  checks.check(write(writer, "held", 4) == 4, "writing it failed");
  close(writer);

  auto directory = open(before.c_str(), O_RDONLY | O_DIRECTORY);
  checks.check(directory >= 0, "opening the directory failed");
  checks.check(rename(before.c_str(), after.c_str()) == 0, "renaming the directory failed");

  struct stat described{};
  checks.check(fstatat(directory, "file", &described, 0) == 0,
               "fstatat through a renamed directory's descriptor failed");
  auto reader = openat(directory, "file", O_RDONLY);
  checks.check(reader >= 0, "openat through a renamed directory's descriptor failed");
  close(reader);
  checks.check((fstatat(directory, ".", &described, 0) == 0) && S_ISDIR(described.st_mode),
               "fstatat of the descriptor's own directory was not a directory");
  // What rm -r asks of each name it meets, before removing it.
  checks.check(faccessat(directory, "file", R_OK | W_OK, 0) == 0,
               "faccessat through a directory's descriptor failed");
  checks.check((faccessat(directory, "missing", F_OK, 0) != 0) && (errno == ENOENT),
               "faccessat through a directory's descriptor found a name that is not there");

  // A path's own ".." is text, resolved against the name the descriptor was opened by, which the
  // rename above took away.
  checks.check(fstatat(directory, "../before", &described, 0) != 0,
               "a path's own .. did not resolve against the descriptor's name");

  // A link climbing out of the directory, on /User out of the volume too, and back into it, which
  // only comes out right if the walk knows where the descriptor really is.
  std::string climbing = "../after/file";
  if (root.starts_with("/User/")) {
    auto below = root.substr(5) + "/after";
    climbing.clear();
    for (auto steps = std::count(below.begin(), below.end(), '/') + 1; steps; --steps) {
      climbing += "../";
    }
    auto volume = linkText("/User");
    climbing += volume.substr(volume.rfind('/') + 1) + below + "/file";
  }
  checks.check(symlink(climbing.c_str(), (after + "/inner").c_str()) == 0, "making a link failed");
  checks.check(fstatat(directory, "inner", &described, 0) == 0,
               "a link climbing out of the directory did not reach back in");
  auto deeper = openat(directory, "inner/", O_RDONLY | O_DIRECTORY);
  checks.check((deeper < 0) && (errno == ENOTDIR), "a file opened as a directory");

  checks.check(unlink((after + "/inner").c_str()) == 0, "removing the link failed");
  close(directory);
  checks.check(unlink(file.c_str()) == 0, "removing the file failed");
  checks.check(rmdir(after.c_str()) == 0, "removing the directory failed");
  checks.check(rmdir(root.c_str()) == 0, "the test left something behind");
}
} // namespace
} // namespace desktop::links_test

int useSymbolicLinks(const std::string &dataRoot) {
  using namespace desktop::links_test;

  Checks volume{.where = dataRoot};
  exercise(volume, dataRoot + "/links");

  Checks temporary{.where = "/tmp"};
  exercise(temporary, "/tmp/links");

  // Where nothing may be written, a link is refused as anything else is.
  Checks descriptor{.where = "directory descriptors under /User"};
  descriptorWalks(descriptor, "/User/descriptors");
  Checks temporaryDescriptor{.where = "directory descriptors in /tmp"};
  descriptorWalks(temporaryDescriptor, "/tmp/descriptors");

  Checks readOnly{.where = "read-only directories"};
  readOnly.check(fails(symlink("x", "/Desktop/link"), EROFS),
                 "a link on the sealed system volume was not refused with EROFS");
  readOnly.check(fails(symlink("x", "/link"), EROFS),
                 "a link in the namespace was not refused with EROFS");
  readOnly.check(fails(symlink("x", "/dev/link"), EROFS),
                 "a link in /dev was not refused with EROFS");
  readOnly.check(fails(symlink("", "/tmp/empty"), ENOENT),
                 "an empty target was not refused with ENOENT");

  return volume.failures + temporary.failures + descriptor.failures + temporaryDescriptor.failures +
         readOnly.failures;
}
