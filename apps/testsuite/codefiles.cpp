/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <base/rpc/client.h>
#include <base/vfs.h>
#include <cerrno>
#include <fcntl.h>
#include <filesystem.capnp.h>
#include <filesystem.rpc.h>
#include <fstream>
#include <iterator>
#include <spawn.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// Code files: a program or library something is running cannot be written, shortened or opened for
// writing until it ends, and one something has open for writing cannot start, as Linux's ETXTBSY
// has it. The kernel keeps a pageset from being shown as part of a program's image and mapped
// writable at once. Checked on a volume and on /tmp, with a copy of toybox run as `cat`, which
// waits for its input to end. See library/loader.md#code-files.
namespace desktop::codefiles_test {
namespace {

// The toybox binary every command in /Desktop/Tools is, which runs the command its name says.
constexpr const char *kToybox = "/Desktop/Tools/cat";

struct Checks {
  int failures = 0;

  bool expect(bool okay, const std::string &where, const char *what) {
    if (!okay) {
      desktop::base::logError("Code files: %s: %s (errno %d).", where.c_str(), what, errno);
      ++failures;
    }
    return okay;
  }
};

bool copy(const std::string &from, const std::string &to) {
  std::ifstream in(from, std::ios::binary);
  std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::ofstream out(to, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  return !bytes.empty() && bool(out.flush()) && !chmod(to.c_str(), 0755);
}

// Starts `program` as `cat` reading the returned descriptor's pipe, so it runs until that is
// closed. -1, with errno set, if it could not be started.
int start(const std::string &program, pid_t &child) {
  int pipe[2];
  if (::pipe(pipe)) {
    return -1;
  }

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, pipe[0], STDIN_FILENO);
  char name[] = "cat";
  char *arguments[] = {name, nullptr};
  char *environment[] = {nullptr};
  auto error = posix_spawn(&child, program.c_str(), &actions, nullptr, arguments, environment);
  posix_spawn_file_actions_destroy(&actions);
  close(pipe[0]);
  if (error) {
    close(pipe[1]);
    errno = error;
    return -1;
  }
  return pipe[1];
}

// Ends a `cat` start() began, and waits for it.
void stop(int input, pid_t child) {
  close(input);
  int status = 0;
  (void)waitpid(child, &status, 0);
}

// Opens `path` for writing, waiting up to ten seconds for a program that ran from it to be gone
// entirely, since the Loader lets go of a process's memory a moment after it ends.
int openOnceEnded(const std::string &path) {
  for (int waited = 0; waited < 1000; ++waited) {
    auto descriptor = open(path.c_str(), O_WRONLY);
    if ((descriptor >= 0) || (errno != ETXTBSY)) {
      return descriptor;
    }
    usleep(10'000);
  }
  return -1;
}

// File.setSize on `path` directly, as a caller that never maps the file would shorten it.
SystemCallError setSize(const std::string &path, uint64_t size) {
  base::Channel root;
  uint64_t device = 0;
  if (auto status = vfs::openRoot(root, device); status != SystemCallError::kSuccess) {
    return status;
  }
  base::rpc::Client rootTransport(std::move(root), rpc::Directory::kInterfaceId);
  rpc::Directory::Client rootClient(rootTransport);
  auto opened = vfs::openPath(rootClient, path, device);
  if (!opened.ok()) {
    return opened.status;
  }
  base::rpc::Client fileTransport(std::move(opened.file), rpc::File::kInterfaceId);
  rpc::File::Client file(fileTransport);
  auto request = file.setSizeRequest();
  request.setSize(size);
  return request.send().wait().status();
}

void check(Checks &checks, const std::string &directory) {
  const auto program = directory + "/cat";
  (void)unlink(program.c_str());
  if (!checks.expect(copy(kToybox, program), program, "the program could not be copied")) {
    return;
  }
  struct stat before = {};
  (void)stat(program.c_str(), &before);

  // While it runs, nothing can write it.
  pid_t child = -1;
  auto input = start(program, child);
  if (!checks.expect(input >= 0, program, "a copied program did not start")) {
    (void)unlink(program.c_str());
    return;
  }
  auto writing = open(program.c_str(), O_WRONLY);
  checks.expect((writing < 0) && (errno == ETXTBSY), program,
                "a running program was opened for writing");
  if (writing >= 0) {
    close(writing);
  }
  checks.expect((truncate(program.c_str(), 0) != 0) && (errno == ETXTBSY), program,
                "a running program was truncated");
  checks.expect(setSize(program, 0) == SystemCallError::kBusy, program,
                "a running program was shortened through File.setSize");
  auto reading = open(program.c_str(), O_RDONLY);
  checks.expect(reading >= 0, program, "a running program could not be opened for reading");
  if (reading >= 0) {
    close(reading);
  }

  // Another copy starts beside it: running a program twice is not writing it.
  pid_t second = -1;
  auto secondInput = start(program, second);
  checks.expect(secondInput >= 0, program, "a running program could not be started again");
  if (secondInput >= 0) {
    stop(secondInput, second);
  }
  stop(input, child);

  struct stat after = {};
  checks.expect(!stat(program.c_str(), &after) && (after.st_size == before.st_size), program,
                "a running program changed length");

  // Once it ends, it can be written, and while it is open for writing it cannot start.
  writing = openOnceEnded(program);
  checks.expect(writing >= 0, program, "a program that ended could not be opened for writing");
  if (writing >= 0) {
    pid_t refused = -1;
    auto refusedInput = start(program, refused);
    checks.expect((refusedInput < 0) && (errno == ETXTBSY), program,
                  "a program open for writing was started");
    if (refusedInput >= 0) {
      stop(refusedInput, refused);
    }
    close(writing);
  }

  // Closed, it starts again.
  input = start(program, child);
  checks.expect(input >= 0, program, "a program closed after writing did not start");
  if (input >= 0) {
    stop(input, child);
  }

  // Removing a running program is not writing it, as an update that renames a new file into place
  // relies on.
  input = start(program, child);
  if (input >= 0) {
    checks.expect(!unlink(program.c_str()), program, "a running program could not be removed");
    stop(input, child);
  }
  (void)unlink(program.c_str());
}
} // namespace
} // namespace desktop::codefiles_test

// `root` is a writable directory on a volume.
int useCodeFiles(const std::string &root) {
  using namespace desktop::codefiles_test;
  Checks checks;
  check(checks, root);
  check(checks, "/tmp");
  return checks.failures;
}
