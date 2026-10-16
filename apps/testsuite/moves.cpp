/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

// rename() between two directories of one volume: a file or a directory moves with what it holds,
// replaces a destination of its own kind, and is refused where POSIX refuses it. See
// Directory.rename in services/filesystem.capnp.
namespace desktop::moves_test {
namespace {

struct Checks {
  const std::string &root;
  int failures = 0;

  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("Moves on %s: %s (errno %d).", root.c_str(), message, errno);
      ++failures;
    }
    return okay;
  }

  // Whether a call failed with the error POSIX gives for it.
  bool refused(int result, int expected, const char *message) {
    auto error = errno;
    if ((result == 0) || (error != expected)) {
      desktop::base::logError("Moves on %s: %s (returned %d, errno %d, wanted %d).", root.c_str(),
                              message, result, error, expected);
      ++failures;
      return false;
    }
    return true;
  }
};

bool writeFile(const std::string &path, const char *text) {
  auto descriptor = open(path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
  if (descriptor < 0) {
    return false;
  }
  auto length = static_cast<ssize_t>(strlen(text));
  auto ok = write(descriptor, text, static_cast<size_t>(length)) == length;
  return (close(descriptor) == 0) && ok;
}

std::string contentsOf(const std::string &path) {
  auto descriptor = open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    return "(missing)";
  }
  char read[64] = {};
  auto got = pread(descriptor, read, sizeof(read) - 1, 0);
  close(descriptor);
  return (got < 0) ? "(unreadable)" : std::string(read, static_cast<size_t>(got));
}

bool exists(const std::string &path) {
  struct stat described = {};
  return lstat(path.c_str(), &described) == 0;
}

// Removes whatever an earlier run left, deepest first; each may be absent.
void clear(const std::string &base) {
  for (const char *leftover :
       {"/a/x",       "/a/z",       "/a/file",    "/a/dir",     "/a/full",
        "/a/emptied", "/a/d/inner", "/a/d",       "/a/sub",     "/a",
        "/b/y",       "/b/z",       "/b/file",    "/b/dir",     "/b/full/kept",
        "/b/full",    "/b/emptied", "/b/d/inner", "/b/d/later", "/b/d",
        "/b"}) {
    (void)std::remove((base + leftover).c_str());
  }
}
} // namespace

int movesBetweenDirectories(const std::string &root) {
  Checks checks{root};
  auto base = root + "/moves";
  auto a = base + "/a";
  auto b = base + "/b";

  clear(base);
  (void)mkdir(base.c_str(), 0755);
  if (!checks.check((mkdir(a.c_str(), 0755) == 0) && (mkdir(b.c_str(), 0755) == 0),
                    "making the two directories failed")) {
    return checks.failures;
  }

  // A file keeps its identity and contents, and leaves nothing behind.
  {
    checks.check(writeFile(a + "/x", "moved"), "writing a file failed");
    struct stat before = {};
    struct stat after = {};
    checks.check(stat((a + "/x").c_str(), &before) == 0, "a written file is not there");
    checks.check(rename((a + "/x").c_str(), (b + "/y").c_str()) == 0,
                 "moving a file into another directory failed");
    checks.check(!exists(a + "/x"), "a moved file is still in the directory it left");
    checks.check(contentsOf(b + "/y") == "moved", "a moved file lost its contents");
    checks.check((stat((b + "/y").c_str(), &after) == 0) && (after.st_ino == before.st_ino),
                 "a moved file is not the same file");
  }

  // A destination file is replaced, and whoever has it open keeps what it held.
  {
    checks.check(writeFile(a + "/x", "replacement"), "writing a replacement failed");
    auto reader = open((b + "/y").c_str(), O_RDONLY);
    checks.check(reader >= 0, "opening the file to be replaced failed");
    checks.check(rename((a + "/x").c_str(), (b + "/y").c_str()) == 0,
                 "moving over a file in another directory failed");
    checks.check(contentsOf(b + "/y") == "replacement", "the destination was not replaced");
    if (reader >= 0) {
      char read[16] = {};
      checks.check((pread(reader, read, sizeof(read) - 1, 0) == 5) && !strcmp(read, "moved"),
                   "a file replaced by a move lost its contents for whoever had it open");
      close(reader);
    }
  }

  // A file open for writing while it moves goes on being written, under its new name.
  {
    auto writer = open((a + "/z").c_str(), O_CREAT | O_RDWR | O_TRUNC, 0644);
    if (checks.check(writer >= 0, "creating a file failed")) {
      checks.check(write(writer, "before ", 7) == 7, "writing before the move failed");
      checks.check(rename((a + "/z").c_str(), (b + "/z").c_str()) == 0,
                   "moving an open file failed");
      checks.check(write(writer, "and after", 9) == 9, "writing after the move failed");
      checks.check(ftruncate(writer, 16) == 0, "setting the length after the move failed");
      checks.check(close(writer) == 0, "closing a moved file failed");
      checks.check(contentsOf(b + "/z") == "before and after",
                   "what was written across a move did not reach the new name");
    }
  }

  // A directory moves with what is in it, and works as a directory afterward.
  {
    checks.check((mkdir((a + "/d").c_str(), 0755) == 0) && writeFile(a + "/d/inner", "inside"),
                 "making a directory to move failed");
    checks.check(rename((a + "/d").c_str(), (b + "/d").c_str()) == 0,
                 "moving a directory into another failed");
    checks.check(!exists(a + "/d"), "a moved directory is still where it was");
    checks.check(contentsOf(b + "/d/inner") == "inside", "a moved directory lost what it held");
    checks.check(writeFile(b + "/d/later", "later"), "creating in a moved directory failed");
    checks.check(contentsOf(b + "/d/later") == "later", "a moved directory does not keep files");
  }

  // An empty directory is replaced; a non-empty one is not.
  {
    checks.check((mkdir((a + "/emptied").c_str(), 0755) == 0) &&
                     (mkdir((b + "/emptied").c_str(), 0755) == 0),
                 "making two directories failed");
    checks.check(rename((a + "/emptied").c_str(), (b + "/emptied").c_str()) == 0,
                 "moving over an empty directory failed");
    checks.check(!exists(a + "/emptied") && exists(b + "/emptied"),
                 "moving over an empty directory left the wrong names");

    checks.check((mkdir((a + "/full").c_str(), 0755) == 0) &&
                     (mkdir((b + "/full").c_str(), 0755) == 0) &&
                     writeFile(b + "/full/kept", "kept"),
                 "making a non-empty directory failed");
    errno = 0;
    checks.refused(rename((a + "/full").c_str(), (b + "/full").c_str()), ENOTEMPTY,
                   "moving over a non-empty directory was not refused");
    checks.check(contentsOf(b + "/full/kept") == "kept",
                 "a refused move changed the directory it would have replaced");
  }

  // A file and a directory do not replace each other.
  {
    checks.check(writeFile(a + "/file", "file") && writeFile(b + "/file", "file") &&
                     (mkdir((a + "/dir").c_str(), 0755) == 0) &&
                     (mkdir((b + "/dir").c_str(), 0755) == 0),
                 "making files and directories failed");
    errno = 0;
    checks.refused(rename((a + "/file").c_str(), (b + "/dir").c_str()), EISDIR,
                   "a file replaced a directory");
    errno = 0;
    checks.refused(rename((a + "/dir").c_str(), (b + "/file").c_str()), ENOTDIR,
                   "a directory replaced a file");
  }

  // A directory cannot go inside itself, at any depth.
  {
    checks.check(mkdir((a + "/sub").c_str(), 0755) == 0, "making a subdirectory failed");
    errno = 0;
    checks.refused(rename(a.c_str(), (a + "/inside").c_str()), EINVAL,
                   "a directory moved into itself");
    errno = 0;
    checks.refused(rename(a.c_str(), (a + "/sub/inside").c_str()), EINVAL,
                   "a directory moved below itself");
    checks.check(exists(a + "/sub"), "a refused move changed the directory");
  }

  // Another mount is out of reach.
  if (root != "/tmp") {
    errno = 0;
    checks.refused(rename((b + "/y").c_str(), "/tmp/moved-across"), EXDEV,
                   "a move onto another mount was not refused");
  }

  clear(base);
  checks.check(rmdir(base.c_str()) == 0, "removing what the test made failed");
  return checks.failures;
}
} // namespace desktop::moves_test
