/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <spawn.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// Permission bits through the C library, as programs set and read them: stored whole on a volume
// and in /tmp, only the owner's write bit on FAT, fixed elsewhere. See
// services/files.md#permissions.
namespace desktop::permissions_test {
namespace {

struct Checks {
  std::string where;
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool check(bool okay, const char *message) {
    if (!okay) {
      desktop::base::logError("Permissions on %s: %s (errno %d).", where.c_str(), message, errno);
      ++failures;
    }
    return okay;
  }
};

// The permission bits of a path, or -1 if it cannot be described.
int modeOf(const std::string &path, bool follow = true) {
  struct stat described{};
  auto result = follow ? stat(path.c_str(), &described) : lstat(path.c_str(), &described);
  return result ? -1 : static_cast<int>(described.st_mode & 07777);
}

bool fails(int result, int wanted) { return (result == -1) && (errno == wanted); }

bool writeOne(int descriptor) { return write(descriptor, "x", 1) == 1; }

// A volume or tree that stores every bit: the data volume and /tmp.
void storesModes(Checks &checks, const std::string &root) {
  auto at = [&](const char *name) { return root + "/" + name; };

  // A volume keeps what an earlier run left if that run stopped partway, read-only modes included,
  // which stop nothing being removed.
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
  if (!checks.check(mkdir(root.c_str(), 0777) == 0, "making the test's directory failed")) {
    return;
  }
  checks.check(modeOf(root) == 0755, "mkdir did not apply the umask");

  // The umask applies to what a creation asks for, and only there.
  auto file = at("file");
  auto made = open(file.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0666);
  checks.check(made >= 0, "creating a file failed");
  close(made);
  checks.check(modeOf(file) == 0644, "open(O_CREAT) did not apply the umask");

  auto previous = umask(077);
  auto secret = at("secret");
  made = open(secret.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0666);
  close(made);
  umask(previous);
  checks.check(modeOf(secret) == 0600, "a umask of 077 was not applied");

  // Every bit is kept, those no one checks included.
  checks.check(chmod(file.c_str(), 0640) == 0, "chmod failed");
  checks.check(modeOf(file) == 0640, "chmod's mode was not kept");
  checks.check(chmod(file.c_str(), 07777) == 0, "chmod with every bit failed");
  checks.check(modeOf(file) == 07777, "setuid, setgid and sticky were not kept");
  checks.check(chmod(file.c_str(), 0644) == 0, "chmod back failed");

  // fchmod reaches the file, and fstat through the descriptor agrees with stat.
  auto descriptor = open(file.c_str(), O_RDONLY);
  struct stat described{};
  checks.check((descriptor >= 0) && (fchmod(descriptor, 0604) == 0) &&
                   (fstat(descriptor, &described) == 0) && ((described.st_mode & 07777) == 0604),
               "fchmod did not change what fstat reports");
  close(descriptor);
  checks.check(modeOf(file) == 0604, "fchmod's mode was not kept");
  checks.check(fchmodat(AT_FDCWD, file.c_str(), 0644, 0) == 0, "fchmodat failed");

  // A file made read-only by the open that makes it is written through that descriptor, as Git
  // writes the objects it makes 0444.
  auto object = at("object");
  made = open(object.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0444);
  checks.check((made >= 0) && writeOne(made), "the descriptor making a 0444 file could not write");
  close(made);
  checks.check(modeOf(object) == 0444, "the file was not made 0444");

  // Which nothing may open for writing once made.
  checks.check(fails(open(object.c_str(), O_WRONLY), EACCES),
               "a file whose owner may not write it opened for writing");
  checks.check(fails(access(object.c_str(), W_OK), EACCES), "access(W_OK) did not say EACCES");
  checks.check(fails(truncate(object.c_str(), 0), EACCES), "truncate wrote a read-only file");
  descriptor = open(object.c_str(), O_RDONLY);
  checks.check(descriptor >= 0, "a read-only file could not be read");
  close(descriptor);

  // The owner may date it and give itself the write bit back.
  struct timespec times[2] = {{0, UTIME_OMIT}, {946684800, 0}};
  checks.check(utimensat(AT_FDCWD, object.c_str(), times, 0) == 0,
               "the owner could not date a file it may not write");
  checks.check(chmod(object.c_str(), 0644) == 0, "chmod u+w failed");
  descriptor = open(object.c_str(), O_WRONLY);
  checks.check(descriptor >= 0, "chmod u+w did not let the file be written");
  close(descriptor);

  // A descriptor opened for writing goes on writing after the mode takes the write bit away.
  descriptor = open(object.c_str(), O_WRONLY | O_APPEND);
  checks.check(descriptor >= 0, "opening for writing failed");
  checks.check(chmod(object.c_str(), 0444) == 0, "chmod u-w failed");
  checks.check(writeOne(descriptor), "a descriptor opened for writing stopped writing");
  close(descriptor);

  // A read-only file is removed as its directory allows, and a rename keeps its mode.
  auto renamed = at("renamed");
  checks.check(rename(object.c_str(), renamed.c_str()) == 0, "renaming a read-only file failed");
  checks.check(modeOf(renamed) == 0444, "rename did not keep the mode");
  checks.check(unlink(renamed.c_str()) == 0, "a read-only file in a writable directory stayed");

  // A directory whose owner may not write it takes no names and gives none up.
  auto closed = at("closed");
  checks.check(mkdir(closed.c_str(), 0755) == 0, "making a directory failed");
  auto inside = closed + "/inside";
  made = open(inside.c_str(), O_CREAT | O_WRONLY, 0644);
  close(made);
  checks.check(chmod(closed.c_str(), 0555) == 0, "chmod of a directory failed");
  checks.check(modeOf(closed) == 0555, "a directory's mode was not kept");
  checks.check(fails(open((closed + "/new").c_str(), O_CREAT | O_WRONLY, 0644), EACCES),
               "a directory whose owner may not write it took a name");
  checks.check(fails(mkdir((closed + "/below").c_str(), 0755), EACCES),
               "a directory whose owner may not write it took a directory");
  checks.check(fails(unlink(inside.c_str()), EACCES),
               "a directory whose owner may not write it gave up a name");
  checks.check(fails(rename(inside.c_str(), at("out").c_str()), EACCES),
               "a name was moved out of a directory whose owner may not write it");
  checks.check(fails(access(closed.c_str(), W_OK), EACCES),
               "access(W_OK) on a directory did not say EACCES");
  checks.check(chmod(closed.c_str(), 0755) == 0, "chmod back of a directory failed");
  checks.check(unlink(inside.c_str()) == 0, "the directory still refused once writable");
  checks.check(rmdir(closed.c_str()) == 0, "removing the directory failed");

  // A link's own mode is fixed; chmod through it changes what it names.
  auto link = at("link");
  checks.check(symlink("file", link.c_str()) == 0, "making a link failed");
  checks.check(modeOf(link, false) == 0777, "a link's mode is not 0777");
  checks.check(fails(fchmodat(AT_FDCWD, link.c_str(), 0600, AT_SYMLINK_NOFOLLOW), EOPNOTSUPP),
               "lchmod did not say EOPNOTSUPP");
  checks.check(chmod(link.c_str(), 0600) == 0, "chmod through a link failed");
  checks.check(modeOf(file) == 0600, "chmod through a link did not change what it names");

  checks.check(fails(chmod(at("missing").c_str(), 0644), ENOENT), "chmod of nothing succeeded");

  // Owners: the one user may have what it already has, and give it to no one else.
  checks.check(chown(file.c_str(), getuid(), getgid()) == 0, "chown to the user failed");
  checks.check(fails(chown(file.c_str(), 0, 0), EPERM), "chown to root was not EPERM");

  checks.check(unlink(link.c_str()) == 0, "removing the link failed");
  checks.check(unlink(file.c_str()) == 0, "removing the file failed");
  checks.check(unlink(secret.c_str()) == 0, "removing the secret failed");
  checks.check(rmdir(root.c_str()) == 0, "the test left something behind");
}

// The owner's read bit decides what may be opened to read or listed, and its execute bit which
// directories may be searched, on a volume that stores them.
void checksReadAndSearch(Checks &checks, const std::string &root) {
  auto at = [&](const char *name) { return root + "/" + name; };

  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
  if (!checks.check(mkdir(root.c_str(), 0755) == 0, "making the test's directory failed")) {
    return;
  }

  // A file its owner may not read is described, and not opened to read.
  auto file = at("file");
  auto made = open(file.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644);
  checks.check((made >= 0) && writeOne(made), "creating a file failed");
  close(made);
  auto reading = open(file.c_str(), O_RDONLY);
  checks.check(reading >= 0, "opening a readable file failed");
  checks.check(chmod(file.c_str(), 0200) == 0, "chmod 0200 failed");
  checks.check(modeOf(file) == 0200, "a file its owner may not read could not be described");
  checks.check(fails(open(file.c_str(), O_RDONLY), EACCES),
               "a file its owner may not read opened to read");
  checks.check(fails(open(file.c_str(), O_WRONLY), EACCES),
               "a file its owner may only write opened to write, which pages cannot do");
  checks.check(fails(access(file.c_str(), R_OK), EACCES), "access(R_OK) did not say EACCES");
  checks.check(access(file.c_str(), F_OK) == 0, "access(F_OK) did not find the file");

  // What was opened before goes on reading.
  char byte = 0;
  checks.check((reading >= 0) && (pread(reading, &byte, 1, 0) == 1) && (byte == 'x'),
               "a descriptor opened to read stopped reading");
  close(reading);

  checks.check(chmod(file.c_str(), 0000) == 0, "chmod 0000 failed");
  checks.check(modeOf(file) == 0, "a file with no bits could not be described");
  checks.check(chmod(file.c_str(), 0644) == 0, "chmod back failed");
  reading = open(file.c_str(), O_RDONLY);
  checks.check(reading >= 0, "chmod u+r did not let the file be read");
  close(reading);

  // A directory its owner may not read is not listed, and what is in it is still reached.
  auto closed = at("closed");
  checks.check(mkdir(closed.c_str(), 0755) == 0, "making a directory failed");
  auto inside = closed + "/inside";
  made = open(inside.c_str(), O_CREAT | O_WRONLY, 0644);
  close(made);
  checks.check(chmod(closed.c_str(), 0300) == 0, "chmod 0300 failed");
  auto *listing = opendir(closed.c_str());
  checks.check(!listing && (errno == EACCES), "a directory its owner may not read was listed");
  if (listing) {
    closedir(listing);
  }
  checks.check(modeOf(inside) == 0644, "a name in a directory that cannot be read was not found");

  // One its owner may not search hides what is in it, but is listed.
  checks.check(chmod(closed.c_str(), 0600) == 0, "chmod 0600 failed");
  checks.check(modeOf(inside) == -1 && (errno == EACCES),
               "a name in a directory that cannot be searched was described");
  checks.check(fails(open(inside.c_str(), O_RDONLY), EACCES),
               "a name in a directory that cannot be searched was opened");
  checks.check(fails(access(inside.c_str(), F_OK), EACCES),
               "access() found a name in a directory that cannot be searched");
  checks.check(fails(open((closed + "/new").c_str(), O_CREAT | O_WRONLY, 0644), EACCES),
               "a directory that cannot be searched took a name");
  checks.check(fails(chdir(closed.c_str()), EACCES), "chdir into a directory it cannot search");
  checks.check(fails(access(closed.c_str(), X_OK), EACCES), "access(X_OK) did not say EACCES");
  listing = opendir(closed.c_str());
  auto named = false;
  while (listing) {
    auto *entry = readdir(listing);
    if (!entry) {
      break;
    }
    named = named || (std::string(entry->d_name) == "inside");
  }
  if (listing) {
    closedir(listing);
  }
  checks.check(named, "a directory that cannot be searched was not listed");

  checks.check(chmod(closed.c_str(), 0755) == 0, "chmod back of a directory failed");
  checks.check(unlink(inside.c_str()) == 0, "removing the name failed");
  checks.check(rmdir(closed.c_str()) == 0, "removing the directory failed");
  checks.check(unlink(file.c_str()) == 0, "removing the file failed");
  checks.check(rmdir(root.c_str()) == 0, "the test left something behind");
}

// Starts `program` as `true` and waits for it, returning posix_spawn's answer.
int run(const std::string &program) {
  const char *arguments[] = {"true", nullptr};
  const char *environment[] = {nullptr};
  pid_t child = -1;
  auto error =
      posix_spawn(&child, program.c_str(), nullptr, nullptr, const_cast<char *const *>(arguments),
                  const_cast<char *const *>(environment));
  if (!error) {
    int status = 0;
    (void)waitpid(child, &status, 0);
  }
  return error;
}

// A program runs only if its owner may run it.
void checksExecute(Checks &checks, const std::string &root) {
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
  if (!checks.check(mkdir(root.c_str(), 0755) == 0, "making the test's directory failed")) {
    return;
  }

  // Toybox, which runs the command its name says. Written with the umask's 0644, as a download is.
  auto program = root + "/true";
  {
    std::ifstream in("/Desktop/Tools/toybox", std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::ofstream out(program, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    checks.check(!bytes.empty() && bool(out.flush()), "copying a program failed");
  }
  checks.check(modeOf(program) == 0644, "the copy is not 0644");
  checks.check(fails(access(program.c_str(), X_OK), EACCES), "access(X_OK) found it runnable");
  checks.check(run(program) == EACCES, "a program its owner may not run was started");
  checks.check(chmod(program.c_str(), 0755) == 0, "chmod +x failed");
  checks.check(access(program.c_str(), X_OK) == 0, "access(X_OK) did not find it runnable");
  checks.check(run(program) == 0, "a program its owner may run was not started");
  checks.check(chmod(program.c_str(), 0311) == 0, "chmod 0311 failed");
  checks.check(run(program) == EACCES, "a program its owner may not read was started");

  checks.check(unlink(program.c_str()) == 0, "removing the program failed");
  checks.check(rmdir(root.c_str()) == 0, "the test left something behind");
}

// FAT, which keeps only a file's read-only attribute, and reports what it allows.
void keepsWhatFatCan(Checks &checks, const std::string &root) {
  auto at = [&](const char *name) { return root + "/" + name; };

  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
  if (!checks.check(mkdir(root.c_str(), 0755) == 0, "making the test's directory failed")) {
    return;
  }
  checks.check(modeOf(root) == 0755, "a directory is not 0755");

  auto file = at("file");
  auto made = open(file.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0644);
  checks.check((made >= 0) && writeOne(made), "creating a file failed");
  close(made);
  checks.check(modeOf(file) == 0755, "a writable file is not 0755");

  // Only the owner's write bit is kept, as the read-only attribute, and chmod does not fail for
  // the rest.
  checks.check(chmod(file.c_str(), 0444) == 0, "chmod 0444 failed");
  checks.check(modeOf(file) == 0555, "the read-only attribute was not set");
  checks.check(fails(open(file.c_str(), O_WRONLY), EACCES),
               "a file with the read-only attribute opened for writing");
  checks.check(chmod(file.c_str(), 0600) == 0, "chmod 0600 failed");
  checks.check(modeOf(file) == 0755, "the read-only attribute was not cleared");

  // Made read-only by the open that makes it, and written through it; a rename keeps the
  // attribute, and a directory's write permission decides its removal.
  auto object = at("object");
  made = open(object.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0444);
  checks.check((made >= 0) && writeOne(made), "the descriptor making a 0444 file could not write");
  close(made);
  checks.check(modeOf(object) == 0555, "the file was not made read-only");
  auto renamed = at("renamed");
  checks.check(rename(object.c_str(), renamed.c_str()) == 0, "renaming a read-only file failed");
  checks.check(modeOf(renamed) == 0555, "rename lost the read-only attribute");
  checks.check(unlink(renamed.c_str()) == 0, "a read-only file could not be removed");

  // A directory keeps nothing.
  checks.check(chmod(root.c_str(), 0500) == 0, "chmod of a directory failed");
  checks.check(modeOf(root) == 0755, "a directory's mode changed");

  checks.check(unlink(file.c_str()) == 0, "removing the file failed");
  checks.check(rmdir(root.c_str()) == 0, "the test left something behind");
}

// What has a fixed mode, and where nothing may change one.
void fixedModes(Checks &checks) {
  checks.check(modeOf("/") == 0555, "the namespace's root is not 0555");
  checks.check(modeOf("/tmp") == 01777, "/tmp is not 01777");
  checks.check(modeOf("/dev/null") == 0666, "/dev/null is not 0666");
  checks.check(modeOf("/dev") == 0555, "/dev is not 0555");
  checks.check(modeOf("/etc/hosts") == 0644, "/etc/hosts is not 0644");
  checks.check(modeOf("/etc/passwd") == 0444, "the made /etc/passwd is not 0444");
  checks.check(modeOf("/Desktop/Tools/toybox") == 0755, "a program is not 0755");
  checks.check(modeOf("/Desktop/Data/Types.json") == 0644, "a system file is not 0644");

  checks.check(fails(chmod("/Desktop/Tools/toybox", 0700), EROFS),
               "chmod on the sealed system volume was not EROFS");
  checks.check(fails(chmod("/etc/hosts", 0600), EROFS),
               "chmod of a fixed file in /etc was not EROFS");
  checks.check(fails(chmod("/etc/passwd", 0600), EPERM), "chmod of a made file was not EPERM");
  checks.check(fails(chmod("/dev/null", 0600), EPERM), "chmod of a device was not EPERM");
  checks.check(fails(chmod("/Volumes", 0700), EROFS), "chmod in the namespace was not EROFS");
}
} // namespace
} // namespace desktop::permissions_test

int usePermissions(const std::string &dataRoot, const std::string &bootRoot) {
  using namespace desktop::permissions_test;

  Checks volume{.where = dataRoot};
  storesModes(volume, dataRoot + "/permissions");
  checksReadAndSearch(volume, dataRoot + "/permissions");
  checksExecute(volume, dataRoot + "/permissions");

  Checks temporary{.where = "/tmp"};
  storesModes(temporary, "/tmp/permissions");
  checksReadAndSearch(temporary, "/tmp/permissions");

  Checks fat{.where = bootRoot};
  if (!bootRoot.empty()) {
    keepsWhatFatCan(fat, bootRoot + "/permissions");
  }

  Checks fixed{.where = "fixed names"};
  fixedModes(fixed);

  return volume.failures + temporary.failures + fat.failures + fixed.failures;
}
