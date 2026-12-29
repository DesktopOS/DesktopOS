/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   AccessProbe
 *   Desktop Core Program
 **********************************************************/
#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <base/async.h>
#include <base/channel.h>
#include <base/event.h>
#include <base/executor.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/spawn.h>
#include <base/system/object.h>
#include <base/system/process.h>
#include <base/system/vmar.h>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <desktop/types.h>
#include <device.capnp.h>
#include <device.rpc.h>
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <keys.capnp.h>
#include <keys.rpc.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <logger.capnp.h>
#include <logger.rpc.h>
#include <mutex>
#include <netdb.h>
#include <netinet/in.h>
#include <network.capnp.h>
#include <network.rpc.h>
#include <network/tunnel.h>
#include <open.rpc.h>
#include <open/instance.h>
#include <open/intent.h>
#include <optional>
#include <poll.h>
#include <service_registry.capnp.h>
#include <signal.h>
#include <span>
#include <spawn.h>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>
#include <volume.capnp.h>
#include <volume.rpc.h>
#include <window.capnp.h>
#include <window.rpc.h>

// A program for the suite to start under a known manifest, which reports whether it was let open
// what it asked for. The suite's own manifest grants it nearly everything, so refusals have to be
// checked from a program with less. See library/loader.md#declared-use.
//
//   AccessProbe service <name>   opens the service <name>
//   AccessProbe device <name>    opens `devices`, then the device <name>
//   AccessProbe list             opens `devices` and lists every device
//   AccessProbe rescan           opens `devices` and asks it to rescan
//   AccessProbe partition        asks the partition layer to change the table of a disk no machine
//                                has; finding no such disk counts as allowed
//   AccessProbe entries          asks it what the firmware starts; a machine whose firmware keeps
//                                no entries counts as allowed
//   AccessProbe logger <call>    asks the Logger to clear a level no tag has (`levels`), to read
//                                the kernel's log (`read`) or to keep it (`keep`); a cleared level
//                                that was not set counts as allowed
//   AccessProbe windows <call>   asks the compositor to rename a workspace no workspace has
//                                (`workspace`), to make a panel (`panel`), an overlay
//                                (`overlay`) or a trusted window (`trusted`), to list the windows
//                                (`automate`), to let a program that has ended bring a window
//                                forward (`activate`), to wait for a person to be at the window
//                                of no program (`attend`), to read the clipboard's history
//                                (`history`), to take a screenshot of the screen
//                                (`screenshot`), to type nothing into the current window
//                                (`insert`), to put an item on the bar (`bar`), which it
//                                serves nothing on, to copy /Desktop/Apps as a file manager's files
//                                (`copyfiles`) from a window of its own and end, or to read the
//                                clipboard (`clipboard`) from
//                                a window of its own, which takes focus; renaming nothing counts as
//                                allowed. Given a channel as startup handle 1, `clipboard` then
//                                writes a byte to it, waits for one back and reads again, exiting
//                                with that read's answer, or kFailed if the first was refused

//   AccessProbe reach <address> <port>
//                                starts a TCP connection to an IPv4 address without waiting for it;
//                                kAllowed unless the network service refused it
//   AccessProbe connect <address> <port>
//                                connects to an IPv4 address: kAllowed once connected, kMissing if
//                                refused as by a port nothing listens on
//   AccessProbe listen <address> listens at an IPv4 address, on a port the service chooses
//   AccessProbe send <address> <port>
//                                sends a datagram to an IPv4 address
//   AccessProbe pair [<uses> <sandbox>]
//                                listens on loopback and starts itself to connect there, exiting
//                                with its code; restricted to <uses> in that private /tmp if named
//   AccessProbe lookup <name>    looks a name up; kRefused for EAI_FAIL, which a refusal gives
//   AccessProbe tunnel <address,...> <prefix,...>
//                                provides a tunnel with those addresses and routes, and reflects
//                                what is sent into it: see probeTunnel
//   AccessProbe provide <address,...> <prefix,...>
//                                the same as an installed provider runs, with no one to talk to,
//                                until it is ended or is sent a datagram for port 9, which fails it
//   AccessProbe answer <path>    listens on a local socket at <path> and tells each program that
//                                connects its name, as SO_PEERSEC gives it, until one asks it to
//                                end; kTaken if something listens there already
//   AccessProbe ask <path> <name>
//                                connects to it: kAllowed if it is told <name>, kMissing if nothing
//                                is there. <name> `end` ends what listens instead
//   AccessProbe execute          tries every way a program could make or change code
//   AccessProbe placement        opens the test plugin and checks that its reference to a name
//                                only TestSuite defines is null here, though TestSuite may have
//                                made the relocated copy of the plugin's data this process shares
//   AccessProbe handles          takes the handles it was started with: see probeHandles
//   AccessProbe descriptor <n> <absent>
//                                writes kDescriptorMessage to descriptor <n>, which posix_spawn
//                                placed, and checks that <absent> is not open
//   AccessProbe given <n> file <position> | device
//                                checks that standard descriptor <n> is a regular file at
//                                <position>, or a character device, rather than a stream relayed
//                                to it, and writes kDescriptorMessage to it
//   AccessProbe stream [<id>]    starts itself as `stream <id>`, passing on its standard input, the
//                                Stream it was given, where <id> is that channel's object; the
//                                child checks its own is another channel to the same stream, a
//                                clone rather than a duplicate, and reads from it
//   AccessProbe copy             writes its standard input to its standard output until its end
//   AccessProbe terminal         prints the rows and columns of the terminal that is its input and
//                                its output: kMissing if either is none
//   AccessProbe launch [--uses <a,b,...>] [--files <r:path,w:path,...>] [--temporary <name>]
//                      [--memory <bytes>] <arguments>
//                                starts itself with <arguments>, restricted to the comma-separated
//                                uses if given, to the file view if given, with a private /tmp
//                                if named and with a memory ceiling if given, and exits with its
//                                code
//   AccessProbe limit <bytes>    checks that its page limit holds <bytes>, rounded up to pages, or
//                                that it has none for 0
//   AccessProbe run <program> <arguments>
//                                starts <program> with <arguments> and exits with its code
//   AccessProbe remote <program> <arguments>
//                                the same, asking for it to be in a remote session, which the
//                                Loader refuses it
//   AccessProbe read <path>      opens <path> and reads it
//   AccessProbe write <path>     creates or truncates <path> and writes to it
//   AccessProbe remove <path>    removes <path>
//   AccessProbe lists <dir> <name>
//                                lists <dir>, kAllowed if <name> is in it and kMissing if not
//   AccessProbe command <program> <arguments>
//                                asks the Open service to run <program> with <arguments> as a
//                                command line, and exits with its code
//   AccessProbe open <path> <entry> <url> [<file>...]
//                                asks the Open service to open the application at <path> with its
//                                entry <entry>, and an intent of <url> and <file>s to read, and
//                                exits with its code
//   AccessProbe intent <url> [<file>...]
//                                checks that it was opened with an intent of <url> and <file>s,
//                                and reads each
//   AccessProbe instance [<argument>...]
//                                runs as its application's single instance, recording each opening
//                                in `openings` in its data directory, one to a line, reading each
//                                file given, until it is opened with the URL single:end; started
//                                with an instance running, hands it <argument>s and exits; kRefused
//                                when it may not claim the instance
//   AccessProbe widened <path> [write]
//                                checks that <path> is missing, or with `write` that writing it is
//                                refused, writes a byte to the channel it was given as startup
//                                handle 1, waits for a byte back, and then reads <path>, or writes
//                                it
//   AccessProbe inherits <path> [write]
//                                starts AccessProbe widened <path> [write] seeing what it sees,
//                                with its startup handle 1, and exits with its code
//   AccessProbe wait             waits until startup handle 1 is written to or closed
//   AccessProbe recent <path>    checks that <path> is missing, asks the Open service for its
//                                recent documents, and reads <path> if it is among them: kMissing
//                                if it is not
//   AccessProbe keep [--opens <what>] <id> <name> [<argument>...]
//                                asks the Open service to keep a launch entry for its application,
//                                <id> named <name>, opening it with <argument>s, with an icon, and
//                                opening what <what> lists, each item type:<type>, ext:<extension>
//                                or scheme:<scheme>, separated by commas: kTaken for a name the
//                                system has, kInvalidEntry for one it refuses
//   AccessProbe forget <id>      asks it to forget that entry: kMissing if none is kept
//   AccessProbe kept <id>        asks it for the entries kept: kMissing if <id> is not among them
//   AccessProbe agent <key>      asks the key agent on /dev/ssh-agent for its keys, then to sign
//                                with the one named <key>: kMissing if it is not among them,
//                                kRefused if connecting or signing is refused
//   AccessProbe password <host>  asks the key agent for the https password kept for <host>:
//                                kMissing if none is kept, kRefused if it is not given
//   AccessProbe keys wireless    asks the key agent for the Wi-Fi networks' keys
//   AccessProbe secret <name> [<file>]
//                                asks the key agent for its own secret <name>, and prints it in
//                                hexadecimal, or writes it to <file>, as a program opened with no
//                                streams must: kRefused if it is not given
//   AccessProbe sign <key>       asks the key agent to sign with its own key <key>, the public half
//                                in hexadecimal: kMissing if it has no such key, kRefused if it may
//                                have none
//   AccessProbe kill <id>        asks with kill(<id>, 0) whether it may signal process <id>:
//                                kRefused for EPERM, kMissing for ESRCH
//   AccessProbe kill collected   starts `AccessProbe service logger`, collects it, and then asks
//                                the same of the child it collected, which SIGKILL must not find
//
// The exit code is kAllowed, kRefused for kAccessDenied, kMissing for a path that is not there,
// kAtComputer for what a person would be asked at the computer from a remote session, or kFailed
// for anything else, so the suite can tell a refusal from a failure. `execute` is kAllowed only if
// every way worked and kRefused only if every one was refused, so a route left open or closed by
// mistake shows as kFailed.
namespace {

using desktop::SystemCallError;

constexpr int kAllowed = 0;
constexpr int kFailed = 1;
constexpr int kMissing = 2;
constexpr int kRefused = 13;
constexpr int kAtComputer = 66;

// The exit code for a file operation that failed with `error`.
int exitForErrno(int error) {
  if (error == ENOENT) {
    return kMissing;
  }
  return ((error == EACCES) || (error == EROFS) || (error == EPERM)) ? kRefused : kFailed;
}

int probeFile(const char *action, const char *path) {
  if (!strcmp(action, "read")) {
    int descriptor = open(path, O_RDONLY);
    if (descriptor < 0) {
      return exitForErrno(errno);
    }
    char byte = 0;
    auto read = ::read(descriptor, &byte, 1);
    close(descriptor);
    return (read >= 0) ? kAllowed : exitForErrno(errno);
  }
  if (!strcmp(action, "write")) {
    int descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (descriptor < 0) {
      return exitForErrno(errno);
    }
    auto written = ::write(descriptor, "probe", 5);
    auto error = errno;
    close(descriptor);
    return (written == 5) ? kAllowed : exitForErrno(error);
  }
  return !unlink(path) ? kAllowed : exitForErrno(errno);
}

int probeLists(const char *path, const char *name) {
  auto *directory = opendir(path);
  if (!directory) {
    return exitForErrno(errno);
  }
  auto found = false;
  while (auto *entry = readdir(directory)) {
    found = found || !strcmp(entry->d_name, name);
  }
  closedir(directory);
  return found ? kAllowed : kMissing;
}

int exitFor(SystemCallError status) {
  if (status == SystemCallError::kSuccess) {
    return kAllowed;
  }
  return (status == SystemCallError::kAccessDenied) ? kRefused
         : (status == SystemCallError::kRemote)     ? kAtComputer
                                                    : kFailed;
}

// What the execute probe writes over its own code: the same bytes it reads there, so the program
// runs on unchanged whether the write is allowed or not.
[[gnu::noinline]] int rewritten() { return kAllowed; }

// Each way to make executable memory or write to it, in order: mapping it, protecting memory to it,
// writing over executable memory with processWriteMemory, reaching it through a handle to its own
// address space, granting it to itself, and making it in a child through processCreate's
// address-space handle and by granting it to the child. kSuccess or kAccessDenied each, unless
// something else went wrong.
std::vector<SystemCallError> tryExecute() {
  constexpr size_t kPageSize = 0x1000;
  std::vector<SystemCallError> results;
  auto fromErrno = [](int error) {
    return error ? static_cast<SystemCallError>(error) : SystemCallError::kSuccess;
  };

  errno = 0;
  auto *mapped =
      mmap(nullptr, kPageSize, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  results.push_back(fromErrno(mapped == MAP_FAILED ? errno : 0));

  auto *data = mmap(nullptr, kPageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (data == MAP_FAILED) {
    results.push_back(SystemCallError::kNoMemory);
  } else {
    results.push_back(fromErrno(mprotect(data, kPageSize, PROT_READ | PROT_EXEC) ? errno : 0));
    munmap(data, kPageSize);
  }

  // The memory just mapped executable if there is any, and otherwise this program's own code. Its
  // code is a mapping of the file's pages, which processWriteMemory never writes, so only a refusal
  // can be seen there.
  auto code = reinterpret_cast<uintptr_t>(
      (mapped == MAP_FAILED) ? reinterpret_cast<void *>(&rewritten) : mapped);
  unsigned char bytes[16];
  memcpy(bytes, reinterpret_cast<const void *>(code), sizeof(bytes));
  size_t size = sizeof(bytes);
  results.push_back(
      desktop::base::processWriteMemory(desktop::kCurrentProcess, code, bytes, &size));
  if (mapped != MAP_FAILED) {
    munmap(mapped, kPageSize);
  }

  desktop::AddressSpaceHandle own;
  auto duplicated = desktop::base::handleDuplicate(desktop::kCurrentAddressSpace,
                                                   desktop::AddressSpaceRights::kAll, &own);
  results.push_back(duplicated);
  if (duplicated == SystemCallError::kSuccess) {
    desktop::base::handleClose(own);
  }

  results.push_back(desktop::base::processSetAddressSpaceRights(desktop::kCurrentProcess,
                                                                desktop::AddressSpaceRights::kAll));

  constexpr char kName[] = "execute-probe-child";
  desktop::ProcessHandle child;
  desktop::AddressSpaceHandle space;
  if (desktop::base::processCreate(kName, sizeof(kName) - 1, nullptr, 0, &child, &space) !=
      SystemCallError::kSuccess) {
    results.push_back(SystemCallError::kNoMemory);
    return results;
  }

  uintptr_t start = 0;
  desktop::VmarHandle reservation;
  if (desktop::base::vmarReserve(space, kPageSize, 0, &start, &reservation) !=
      SystemCallError::kSuccess) {
    results.push_back(SystemCallError::kNoMemory);
  } else {
    uintptr_t placed = 0;
    results.push_back(desktop::base::vmarAlloc(reservation, 0, kPageSize,
                                               desktop::MemoryPermissions::kReadExecute, &placed));
    desktop::base::handleClose(reservation);
  }

  results.push_back(
      desktop::base::processSetAddressSpaceRights(child, desktop::AddressSpaceRights::kAll));

  // Never started, so closing both handles ends it.
  desktop::base::handleClose(space);
  desktop::base::handleClose(child);
  return results;
}

int probeLimit(uint64_t bytes) {
  desktop::ProcessMemoryInfo info{};
  if (desktop::base::processMemoryInfo(desktop::kCurrentProcess, &info) !=
      SystemCallError::kSuccess) {
    return kFailed;
  }
  constexpr uint64_t kPage = 0x1000;
  return (info.pageLimit == (bytes + kPage - 1) / kPage) ? kAllowed : kFailed;
}

int probeExecute() {
  auto results = tryExecute();
  size_t allowed = 0;
  size_t refused = 0;
  for (auto result : results) {
    allowed += result == SystemCallError::kSuccess;
    refused += result == SystemCallError::kAccessDenied;
  }

  if (allowed == results.size()) {
    return rewritten();
  }
  if (refused == results.size()) {
    return kRefused;
  }

  for (size_t i = 0; i < results.size(); ++i) {
    fprintf(stderr, "AccessProbe execute: way %zu gave %d.\n", i, static_cast<int>(results[i]));
  }
  return kFailed;
}

// The handles a launch gave it, as apps/testsuite/launch.cpp gives them: a channel under 1, which
// it writes kHandlesMessage to, and an event under 2, whose peer it signals. Each can be taken only
// once, and nothing was given under 3. kAllowed if all of that holds.
constexpr char kHandlesMessage[] = "taken";

int probeHandles() {
  uint32_t ids[4] = {};
  if ((desktop::base::startupHandleIds(ids, 4) != 2) || (ids[0] != 1) || (ids[1] != 2)) {
    fprintf(stderr, "AccessProbe handles: given %u, %u.\n", ids[0], ids[1]);
    return kFailed;
  }

  desktop::base::Channel channel(
      desktop::ChannelHandle(static_cast<uint64_t>(desktop::base::takeStartupHandle(1))));
  desktop::base::Event event(
      desktop::EventHandle(static_cast<uint64_t>(desktop::base::takeStartupHandle(2))));
  if (!channel.valid() || !event.valid() || desktop::base::takeStartupHandle(1).isValid() ||
      desktop::base::takeStartupHandle(3).isValid() ||
      (desktop::base::startupHandleIds(ids, 4) != 0)) {
    return kFailed;
  }

  channel.write(kHandlesMessage, sizeof(kHandlesMessage));
  return event.signalPeer(0, desktop::userSignal(0)) ? kAllowed : kFailed;
}

constexpr char kDescriptorMessage[] = "descriptor";

int probeDescriptor(int descriptor, int absent) {
  errno = 0;
  if ((write(absent, "x", 1) != -1) || (errno != EBADF)) {
    return kFailed;
  }
  auto wrote = write(descriptor, kDescriptorMessage, sizeof(kDescriptorMessage));
  return (wrote == static_cast<ssize_t>(sizeof(kDescriptorMessage))) ? kAllowed : kFailed;
}

// A standard descriptor given as itself: a file, which reports its kind and position as the
// launcher's descriptor does, or a device. Either takes the write.
int probeGiven(int descriptor, const char *kind, const char *position) {
  struct stat status{};
  if (fstat(descriptor, &status)) {
    return kFailed;
  }
  if (!strcmp(kind, "file")) {
    if (!S_ISREG(status.st_mode) ||
        (lseek(descriptor, 0, SEEK_CUR) != static_cast<off_t>(strtoull(position, nullptr, 10)))) {
      return kFailed;
    }
  } else if (strcmp(kind, "device") || !S_ISCHR(status.st_mode)) {
    return kFailed;
  }

  auto wrote = write(descriptor, kDescriptorMessage, sizeof(kDescriptorMessage));
  return (wrote == static_cast<ssize_t>(sizeof(kDescriptorMessage))) ? kAllowed : kFailed;
}

int probeCopy() {
  char buffer[16 << 10];
  for (;;) {
    auto count = read(STDIN_FILENO, buffer, sizeof(buffer));
    if (count <= 0) {
      return count ? kFailed : kAllowed;
    }
    for (ssize_t written = 0; written < count;) {
      auto more = write(STDOUT_FILENO, buffer + written, static_cast<size_t>(count - written));
      if (more < 0) {
        return kFailed;
      }
      written += more;
    }
  }
}

int probeTerminal() {
  winsize size = {};
  if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO) || ioctl(STDOUT_FILENO, TIOCGWINSZ, &size)) {
    return kMissing;
  }
  printf("%d %d\n", size.ws_row, size.ws_col);
  return kAllowed;
}

// The object id of the Stream channel this process was given as its standard input, or zero.
uint64_t givenInput() {
  desktop::ObjectInfo described{};
  auto given = desktop::base::standardInChannel();
  return (given.isValid() &&
          (desktop::base::objectInfo(given, &described) == desktop::SystemCallError::kSuccess))
             ? described.id
             : 0;
}

// The parent passes its standard input on to the child, which must be given a channel of its own
// to the same stream: two processes calling on one channel could take each other's replies.
int probeStream(const char *self, const char *parent) {
  auto own = givenInput();
  if (!own) {
    return kFailed;
  }

  if (parent) {
    char byte = 0;
    return ((own != strtoull(parent, nullptr, 10)) && (read(0, &byte, 1) == 1)) ? kAllowed
                                                                                : kFailed;
  }

  auto id = std::to_string(own);
  const char *arguments[] = {self, "stream", id.c_str()};
  const char *environment[] = {nullptr};
  desktop::base::SpawnRequest request;
  request.name = self;
  request.arguments = arguments;
  request.argumentCount = 3;
  request.environment = environment;
  uint64_t child = 0;
  uint64_t ended = 0;
  int status = 0;
  if (desktop::base::spawn(request, &child) ||
      desktop::base::waitFor(child, true, &ended, &status) || !WIFEXITED(status)) {
    return kFailed;
  }

  // Still this process's own to read once the child is done with its.
  char byte = 0;
  return (WEXITSTATUS(status) == kAllowed) && (read(0, &byte, 1) == 1) ? kAllowed : kFailed;
}

// `text` split at its commas.
std::vector<std::string> split(const std::string &text) {
  std::vector<std::string> entries;
  for (size_t start = 0; start < text.size();) {
    auto end = std::min(text.find(',', start), text.size());
    entries.push_back(text.substr(start, end - start));
    start = end + 1;
  }
  return entries;
}

// Waits up to ten seconds for `process` to end. Its exit code, or kFailed.
int exitOf(const desktop::base::Process &process) {
  long code = kFailed;
  for (int waited = 0; waited < 1000; ++waited) {
    if (process.tryExitCode(&code)) {
      return static_cast<int>(code);
    }
    usleep(10'000);
  }
  return kFailed;
}

// The exit code of what the Open service started, kRefused if it refused, kMissing if it found no
// such program, or kFailed.
template <typename Response> int exitOfOpened(Response &opened) {
  if (!opened.ok()) {
    return (opened.status() == SystemCallError::kNotFound) ? kMissing : exitFor(opened.status());
  }
  return exitOf(opened.handles.process.take());
}

// Starts the program and arguments given through the Loader, in a remote session of this one's
// choosing, and exits with its code.
int probeRemote(std::vector<const char *> arguments) {
  auto opened = desktop::base::openService("loader");
  if (!opened.ok()) {
    return exitFor(opened.status());
  }
  desktop::base::rpc::Client transport(opened.handles.service.take(),
                                       desktop::rpc::Loader::kInterfaceId);
  desktop::rpc::Loader::Client loader(transport);
  auto request = loader.launchRequest();
  request.setName(arguments[0]);
  auto list = request.initArguments(static_cast<unsigned>(arguments.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    list.set(index, arguments[index]);
  }
  request.setRemote(1);
  auto answer = request.send().wait();
  return exitOfOpened(answer);
}

// Asks the Open service to run a command line, or with a path, entry and URL in `arguments`, to
// open an application with an intent of the URL and `files` to read.
int probeOpen(bool command, std::vector<const char *> arguments) {
  auto opened = desktop::base::openService("open");
  if (!opened.ok()) {
    return exitFor(opened.status());
  }
  desktop::base::rpc::Client transport(opened.handles.service.take(),
                                       desktop::rpc::Open::kInterfaceId);
  desktop::rpc::Open::Client broker(transport);
  if (command) {
    auto request = broker.commandRequest();
    auto list = request.initArguments(static_cast<unsigned>(arguments.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list.set(index, arguments[index]);
    }
    auto answer = request.send().wait();
    return exitOfOpened(answer);
  }

  auto request = broker.applicationRequest();
  request.setPath(arguments[0]);
  request.setEntry(arguments[1]);
  auto intent = request.initIntent();
  intent.setUrl(arguments[2]);
  auto files = intent.initFiles(static_cast<unsigned>(arguments.size() - 3));
  for (unsigned index = 0; index < files.size(); ++index) {
    files[index].setPath(arguments[index + 3]);
  }
  auto answer = request.send().wait();
  return exitOfOpened(answer);
}

// Whether `path` is out of reach until this program asks the Open service for its recent
// documents, and can be read once it has: kMissing if it is not among them.
int probeRecent(const char *path) {
  if (probeFile("read", path) != kMissing) {
    return kFailed;
  }
  auto opened = desktop::base::openService("open");
  if (!opened.ok()) {
    return exitFor(opened.status());
  }
  desktop::base::rpc::Client transport(opened.handles.service.take(),
                                       desktop::rpc::Open::kInterfaceId);
  desktop::rpc::Open::Client broker(transport);
  auto answer = broker.recentRequest().send().wait();
  if (!answer.ok()) {
    return exitFor(answer.status());
  }
  for (auto file : answer.results().getFiles()) {
    if (!strcmp(file.getPath().cStr(), path)) {
      return probeFile("read", path);
    }
  }
  return kMissing;
}

// Exit codes for what the Open service answers about kept entries beyond allowed and refused: a
// name the system has, an entry it refuses, and none kept by that id.
constexpr int kTaken = 17;
constexpr int kInvalidEntry = 22;

int exitForEntry(SystemCallError status) {
  switch (status) {
  case SystemCallError::kExists:
    return kTaken;
  case SystemCallError::kInvalid:
    return kInvalidEntry;
  case SystemCallError::kNotFound:
    return kMissing;
  default:
    return exitFor(status);
  }
}

// A square picture of one opaque color, `side` pixels, as an entry's icon carries one.
std::vector<uint8_t> solidPicture(uint32_t side) {
  std::vector<uint8_t> pixels;
  for (uint32_t index = 0; index < side * side; ++index) {
    pixels.insert(pixels.end(), {0x20, 0x40, 0xc0, 0xff});
  }
  return pixels;
}

// Keeps a launch entry for this application, `id` named `name` opening it with `arguments`, with
// an icon at 16 and 32 pixels (services/open.md#kept-entries); forgets it; or says whether it is
// kept, kMissing if not.
int probeEntry(const char *action, const char *id, const char *name,
               std::vector<const char *> arguments, std::string_view opens = {}) {
  auto opened = desktop::base::openService("open");
  if (!opened.ok()) {
    return exitFor(opened.status());
  }
  desktop::base::rpc::Client transport(opened.handles.service.take(),
                                       desktop::rpc::Open::kInterfaceId);
  desktop::rpc::Open::Client broker(transport);
  if (!strcmp(action, "forget")) {
    auto request = broker.forgetEntryRequest();
    request.setId(id);
    return exitForEntry(request.send().wait().status());
  }
  if (!strcmp(action, "kept")) {
    auto answer = broker.entriesRequest().send().wait();
    if (!answer.ok()) {
      return exitForEntry(answer.status());
    }
    for (auto entry : answer.results().getEntries()) {
      if (!strcmp(entry.getId().cStr(), id)) {
        return kAllowed;
      }
    }
    return kMissing;
  }

  auto request = broker.keepEntryRequest();
  auto entry = request.initEntry();
  entry.setId(id);
  entry.setName(name);
  auto list = entry.initArguments(static_cast<unsigned>(arguments.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    list.set(index, arguments[index]);
  }
  std::vector<std::string> types, extensions, schemes;
  while (!opens.empty()) {
    auto comma = opens.find(',');
    auto item = opens.substr(0, comma);
    opens = (comma == std::string_view::npos) ? std::string_view() : opens.substr(comma + 1);
    for (auto [prefix, into] :
         {std::pair<std::string_view, std::vector<std::string> *>{"type:", &types},
          {"ext:", &extensions},
          {"scheme:", &schemes}}) {
      if (item.starts_with(prefix)) {
        into->emplace_back(item.substr(prefix.size()));
      }
    }
  }
  auto texts = [](auto list, const std::vector<std::string> &from) {
    for (unsigned index = 0; index < list.size(); ++index) {
      list.set(index, from[index].c_str());
    }
  };
  texts(entry.initTypes(static_cast<unsigned>(types.size())), types);
  texts(entry.initExtensions(static_cast<unsigned>(extensions.size())), extensions);
  texts(entry.initSchemes(static_cast<unsigned>(schemes.size())), schemes);
  auto small = solidPicture(16);
  auto large = solidPicture(32);
  auto icon = entry.initIcon(2);
  icon[0].setWidth(16);
  icon[0].setHeight(16);
  icon[0].setPixels(kj::arrayPtr(small.data(), small.size()));
  icon[1].setWidth(32);
  icon[1].setHeight(32);
  icon[1].setPixels(kj::arrayPtr(large.data(), large.size()));
  return exitForEntry(request.send().wait().status());
}

// Asks the Open service to open `files`, to read, with the application it chooses for them, and
// returns that application's exit code.
int probeFiles(std::vector<const char *> files) {
  auto opened = desktop::base::openService("open");
  if (!opened.ok()) {
    return exitFor(opened.status());
  }
  desktop::base::rpc::Client transport(opened.handles.service.take(),
                                       desktop::rpc::Open::kInterfaceId);
  desktop::rpc::Open::Client broker(transport);
  auto request = broker.filesRequest();
  auto given = request.initFiles(static_cast<unsigned>(files.size()));
  for (unsigned index = 0; index < given.size(); ++index) {
    given[index].setPath(files[index]);
  }
  auto answer = request.send().wait();
  return exitOfOpened(answer);
}

// Opened with no arguments, as the Open service opens an application for files or a URL: records
// the intent's URL, type and files in `opened` in its data directory, one to a line, each file
// with where in it to start, and reads each file.
int probeOpened(const char *name) {
  auto intent = desktop::open::takeIntent();
  if (!intent || (intent->files.empty() && intent->url.empty())) {
    return kFailed;
  }
  std::string record = intent->url + "\n" + intent->type + "\n";
  for (const auto &file : intent->files) {
    record += file.path + (file.write ? " write" : "") + " " + std::to_string(file.line) + ":" +
              std::to_string(file.column) + "\n";
    if (auto read = probeFile("read", file.path.c_str())) {
      return read;
    }
    // Which files beside it named for it it was given too, as one declaring `related` extensions
    // is (services/open.md#related-files): of its stem with .srt and with .txt.
    auto slash = file.path.rfind('/');
    auto dot = file.path.rfind('.');
    auto stem =
        ((dot != std::string::npos) && (dot > slash + 1)) ? file.path.substr(0, dot) : file.path;
    for (const char *extension : {".srt", ".txt"}) {
      auto beside = stem + extension;
      if ((beside != file.path) && (probeFile("read", beside.c_str()) == kAllowed)) {
        record += "beside " + beside + "\n";
      }
    }
  }
  std::string program(name);
  auto path = "/User/State/" + program.substr(program.rfind('/') + 1) + "/opened";
  int descriptor = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (descriptor < 0) {
    return exitForErrno(errno);
  }
  auto written = write(descriptor, record.data(), record.size());
  close(descriptor);
  return (written == static_cast<ssize_t>(record.size())) ? kAllowed : kFailed;
}

// Whether this program was opened with an intent of `url` and `files`, reading each.
int probeIntent(const char *url, std::vector<const char *> files) {
  auto intent = desktop::open::takeIntent();
  if (!intent || (intent->url != url) || (intent->files.size() != files.size()) ||
      desktop::open::takeIntent()) {
    return kFailed;
  }
  for (size_t index = 0; index < files.size(); ++index) {
    if (intent->files[index].path != files[index]) {
      return kFailed;
    }
    if (auto read = probeFile("read", files[index])) {
      return read;
    }
  }
  return kAllowed;
}

// Runs as a single-instance application (services/open.md#single-instances): records each opening
// in `openings` in its data directory as its URL, its arguments and its files, each file followed
// by whether it could be read, until one has the URL single:end. Started while an instance runs,
// it hands that instance its arguments and exits.
int probeInstance(const char *name, std::vector<const char *> arguments) {
  desktop::base::Executor executor;
  if (!executor.valid()) {
    return kFailed;
  }
  desktop::open::Opening forwarded;
  forwarded.arguments.assign(arguments.begin(), arguments.end());
  desktop::open::Instance instance(executor, forwarded);
  if (instance.delivered()) {
    return kAllowed;
  }
  if (!instance.running()) {
    return kRefused;
  }

  std::string program(name);
  auto path = "/User/State/" + program.substr(program.rfind('/') + 1) + "/openings";
  int result = kAllowed;
  auto record = [&](const desktop::open::Opening &opening) {
    std::string line = opening.intent.url + "|";
    for (const auto &argument : opening.arguments) {
      line += argument + " ";
    }
    line += "|";
    for (const auto &file : opening.intent.files) {
      line +=
          file.path + (probeFile("read", file.path.c_str()) == kAllowed ? " read " : " unread ");
    }
    line += "\n";
    int descriptor = open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
    if ((descriptor < 0) ||
        (write(descriptor, line.data(), line.size()) != static_cast<ssize_t>(line.size()))) {
      result = kFailed;
    }
    if (descriptor >= 0) {
      close(descriptor);
    }
    if (opening.intent.url == "single:end") {
      instance.stop();
      executor.stop();
    }
  };
  record(instance.first());
  if (instance.running()) {
    instance.start(record);
    executor.run();
  }
  instance.stop();
  executor.drain();
  return result;
}

// Whether `path` is missing, or with `action` "write" refused to be written, until the launcher,
// told over startup handle 1, has widened this program's view, and can be read or written after.
int probeWidened(const char *path, const char *action) {
  desktop::base::Channel channel(
      desktop::ChannelHandle(static_cast<uint64_t>(desktop::base::takeStartupHandle(1))));
  if (!channel.valid() ||
      (probeFile(action, path) != (strcmp(action, "write") ? kMissing : kRefused))) {
    return kFailed;
  }
  try {
    char byte = 1;
    channel.write(&byte, 1);
    for (int waited = 0; waited < 1000; ++waited) {
      size_t size = 1;
      size_t handles = 0;
      if (channel.tryRead(&byte, &size, nullptr, &handles)) {
        return probeFile(action, path);
      }
      usleep(10'000);
    }
  } catch (const std::exception &) {
  }
  return kFailed;
}

// Starts `AccessProbe widened <path> [write]` seeing what this program sees, with this program's
// startup handle 1, and answers its exit code, or kFailed if it could not start: so a widening of
// this program's view is seen to reach a program it launched.
int probeInherits(const char *self, const char *path, const char *action) {
  auto handle = desktop::base::takeStartupHandle(1);
  if (!handle.isValid()) {
    return kFailed;
  }
  std::vector<const char *> arguments{self, "widened", path};
  if (!strcmp(action, "write")) {
    arguments.push_back("write");
  }
  const char *environment[] = {nullptr};
  desktop::base::SpawnHandle handles[] = {{1, handle}};
  desktop::base::SpawnRequest request;
  request.name = self;
  request.arguments = arguments.data();
  request.argumentCount = arguments.size();
  request.environment = environment;
  request.handles = handles;
  request.handleCount = 1;
  uint64_t child = 0;
  if (desktop::base::spawn(request, &child)) {
    return kFailed;
  }
  uint64_t ended = 0;
  int status = 0;
  if (desktop::base::waitFor(child, true, &ended, &status) || !WIFEXITED(status)) {
    return kFailed;
  }
  return WEXITSTATUS(status);
}

// Runs until startup handle 1 is written to or closed, or ten seconds pass, so that a test holds a
// running program with the view it was started with.
int probeWait() {
  desktop::base::Channel channel(
      desktop::ChannelHandle(static_cast<uint64_t>(desktop::base::takeStartupHandle(1))));
  if (!channel.valid()) {
    return kFailed;
  }
  try {
    for (int waited = 0; waited < 1000; ++waited) {
      char byte = 0;
      size_t size = 1;
      size_t handles = 0;
      if (channel.tryRead(&byte, &size, nullptr, &handles)) {
        return kAllowed;
      }
      usleep(10'000);
    }
  } catch (const std::exception &) {
    return kAllowed;
  }
  return kFailed;
}

// Starts `program` with `arguments`, restricted to `uses` if `restricted`, and to the file view
// `files` (`r:` or `w:` and a path, comma-separated) if `viewed`. Its exit code, kRefused if the
// Loader refused the launch, kMissing if it found no such program, or kFailed.
int probeLaunch(const char *program, bool restricted, const std::string &uses, bool viewed,
                const std::string &files, const std::string &temporary, uint64_t memory,
                std::vector<const char *> arguments) {
  auto entries = split(uses);
  std::vector<const char *> pointers;
  for (const auto &entry : entries) {
    pointers.push_back(entry.c_str());
  }

  auto granted = split(files);
  std::vector<desktop::base::SpawnFileGrant> grants;
  for (const auto &grant : granted) {
    grants.push_back({grant.c_str() + 2, grant.starts_with("w:")});
  }

  desktop::base::SpawnRestriction restriction;
  restriction.uses = pointers.data();
  restriction.useCount = pointers.size();
  restriction.view = viewed;
  restriction.files = grants.data();
  restriction.fileCount = grants.size();
  restriction.temporary = temporary.empty() ? nullptr : temporary.c_str();
  restriction.memory = memory;

  arguments.insert(arguments.begin(), program);
  const char *environment[] = {nullptr};
  desktop::base::SpawnRequest request;
  request.name = program;
  request.arguments = arguments.data();
  request.argumentCount = arguments.size();
  request.environment = environment;
  request.restriction =
      (restricted || viewed || !temporary.empty() || memory) ? &restriction : nullptr;

  uint64_t child = 0;
  if (auto error = desktop::base::spawn(request, &child)) {
    return (error == EACCES) ? kRefused : (error == ENOENT) ? kMissing : kFailed;
  }

  uint64_t ended = 0;
  int status = 0;
  if (desktop::base::waitFor(child, true, &ended, &status) || !WIFEXITED(status)) {
    return kFailed;
  }
  return WEXITSTATUS(status);
}

// One call to the Logger that needs more than the baseline. See services/logger/logger.capnp.
desktop::base::Task probeLogger(desktop::base::Executor &executor, std::string call, int &result) {
  auto opened = co_await desktop::base::openService(executor, "logger");
  if (!opened.ok()) {
    result = exitFor(opened.status());
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client transport(executor, opened.handles.service.take(),
                                       desktop::rpc::Logger::kInterfaceId);
  desktop::rpc::Logger::Client logger(transport);
  transport.start();

  auto status = SystemCallError::kNoCall;
  if (call == "levels") {
    auto request = logger.clearLevelRequest();
    request.setTag("AccessProbe has no level of its own");
    auto answered = co_await request.send();
    status = (answered.status() == SystemCallError::kNotFound) ? SystemCallError::kSuccess
                                                               : answered.status();
  } else if (call == "read") {
    auto answered = co_await logger.readRequest().send();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
  } else if (call == "keep") {
    auto request = logger.keepRequest();
    request.setPath("/tmp/AccessProbe.log");
    auto answered = co_await request.send();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
  }

  transport.stop();
  result = exitFor(status);
  executor.stop();
}

// Asks the partition layer to change the table of a disk no machine has, which is not found when
// the program may ask, or with `entries` for the firmware's boot entries, which not every machine
// has. See services/volumes/volume.capnp.
desktop::base::Task probeVolumes(desktop::base::Executor &executor, bool entries, int &result) {
  auto opened = co_await desktop::base::openService(executor, "volumes");
  if (!opened.ok()) {
    result = exitFor(opened.status());
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client transport(executor, opened.handles.service.take(),
                                       desktop::rpc::VolumeRegistry::kInterfaceId);
  desktop::rpc::VolumeRegistry::Client volumes(transport);
  transport.start();

  SystemCallError status;
  SystemCallError allowed;
  if (entries) {
    status = (co_await volumes.bootEntriesRequest().send()).status();
    allowed = SystemCallError::kNoCall;
  } else {
    auto request = volumes.layOutRequest();
    request.setDisk("AccessProbe has no disk");
    status = (co_await request.send()).status();
    allowed = SystemCallError::kNotFound;
  }
  transport.stop();
  result = exitFor((status == allowed) ? SystemCallError::kSuccess : status);
  executor.stop();
}

// One call to the compositor that only the desktop may make, or that only a program with focus may.
// See services/windows.md.
desktop::base::Task probeWindows(desktop::base::Executor &executor, std::string call, int &result) {
  auto opened = co_await desktop::base::openService(executor, "windows");
  if (!opened.ok()) {
    result = exitFor(opened.status());
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client transport(executor, opened.handles.service.take(),
                                       desktop::rpc::Compositor::kInterfaceId);
  desktop::rpc::Compositor::Client compositor(transport);
  transport.start();

  auto status = SystemCallError::kNoCall;
  if (call == "workspace") {
    auto request = compositor.renameWorkspaceRequest();
    request.setWorkspace(UINT32_MAX);
    request.setName("AccessProbe");
    auto answered = co_await request.send();
    status = (answered.status() == SystemCallError::kNotFound) ? SystemCallError::kSuccess
                                                               : answered.status();
  } else if (call == "history") {
    // A generation the history never has, so it answers at once.
    auto request = compositor.clipboardHistoryRequest();
    request.setSince(~uint64_t{0});
    auto answered = co_await request.send();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
  } else if (call == "insert") {
    // Empty text, which reaches no window: a caller given the scope hears it is invalid.
    auto answered = co_await compositor.insertTextRequest().send();
    status = answered.status() == SystemCallError::kInvalid ? SystemCallError::kSuccess
                                                            : answered.status();
  } else if (call == "bar") {
    auto pair = desktop::base::Channel::create();
    auto request = compositor.addBarItemRequest();
    request.handles.item = std::move(pair.second);
    auto answered = co_await request.send();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
  } else if (call == "screenshot") {
    auto request = compositor.screenshotRequest();
    request.setSubject(::ScreenshotSubject::SCREEN);
    auto answered = co_await request.send();
    // A caller given the scope hears kNotReady while the screen is dark, as it is once the suite
    // has run for ten minutes, which it does where the processor is emulated.
    status = (answered.ok() || (answered.status() == SystemCallError::kNotReady))
                 ? SystemCallError::kSuccess
                 : answered.status();
  } else if (call == "automate") {
    auto request = compositor.windowsRequest();
    request.setSince(0);
    auto answered = co_await request.send();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
  } else if (call == "activate") {
    // No program has session zero, so allowing it reaches nothing. The probe asks for itself,
    // which no person is using, so a caller given the scope hears kNotReady.
    auto request = compositor.allowActivationRequest();
    request.setSession(0);
    auto answered = co_await request.send();
    status = (answered.ok() || (answered.status() == SystemCallError::kNotReady))
                 ? SystemCallError::kSuccess
                 : answered.status();
  } else if (call == "attend") {
    auto answered = co_await compositor.attendRequest().send();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
  } else if ((call == "panel") || (call == "overlay") || (call == "trusted") ||
             (call == "clipboard") || (call == "copyfiles")) {
    auto request = compositor.createWindowRequest();
    request.setTitle("AccessProbe");
    request.setRole((call == "panel")     ? ::WindowRole::PANEL
                    : (call == "overlay") ? ::WindowRole::OVERLAY
                    : (call == "trusted") ? ::WindowRole::TRUSTED
                                          : ::WindowRole::TILED);
    auto made = co_await request.send();
    status = made.ok() ? SystemCallError::kSuccess : made.status();
    if (made.ok() && (call == "copyfiles")) {
      desktop::base::rpc::Client windowTransport(executor, made.handles.window.take(),
                                                 desktop::rpc::Window::kInterfaceId);
      desktop::rpc::Window::Client window(windowTransport);
      windowTransport.start();
      const std::string files = std::string("copy") + '\0' + "/Desktop/Apps";
      auto request = window.writeClipboardRequest();
      auto items = request.initItems(2);
      items[0].setFormat("application/x-desktop-files");
      items[0].setData(
          capnp::Data::Reader(reinterpret_cast<const capnp::byte *>(files.data()), files.size()));
      items[1].setFormat("text/plain");
      items[1].setData(
          capnp::Data::Reader(reinterpret_cast<const capnp::byte *>("/Desktop/Apps"), 13));
      auto written = co_await request.send();
      status = written.ok() ? SystemCallError::kSuccess : written.status();
      windowTransport.stop();
    }
    if (made.ok() && (call == "clipboard")) {
      desktop::base::rpc::Client windowTransport(executor, made.handles.window.take(),
                                                 desktop::rpc::Window::kInterfaceId);
      desktop::rpc::Window::Client window(windowTransport);
      windowTransport.start();
      auto read = [&]() -> desktop::base::Async<SystemCallError> {
        auto request = window.readClipboardRequest();
        request.setFormat("text/plain");
        auto answered = co_await request.send();
        co_return answered.ok() ? SystemCallError::kSuccess : answered.status();
      };
      status = co_await read();

      // Once something else has focus, if the launcher says when.
      desktop::base::Channel told(
          desktop::ChannelHandle(static_cast<uint64_t>(desktop::base::takeStartupHandle(1))));
      if (told.valid()) {
        auto first = status;
        status = SystemCallError::kNoCall;
        try {
          char byte = 1;
          told.write(&byte, 1);
          for (int waited = 0; waited < 1000; ++waited) {
            size_t size = 1;
            size_t handles = 0;
            if (told.tryRead(&byte, &size, nullptr, &handles)) {
              status =
                  (first == SystemCallError::kSuccess) ? co_await read() : SystemCallError::kNoCall;
              break;
            }
            usleep(10'000);
          }
        } catch (const std::exception &) {
        }
      }
      windowTransport.stop();
    }
  }

  transport.stop();
  result = exitFor(status);
  executor.stop();
}

desktop::base::Task probe(desktop::base::Executor &executor, std::string action, std::string name,
                          int &result) {
  auto opened =
      co_await desktop::base::openService(executor, action == "service" ? name.c_str() : "devices");
  if (!opened.ok() || (action == "service")) {
    result = exitFor(opened.ok() ? SystemCallError::kSuccess : opened.status());
    executor.stop();
    co_return;
  }

  desktop::base::rpc::Client transport(executor, opened.handles.service.take(),
                                       desktop::rpc::DeviceRegistry::kInterfaceId);
  desktop::rpc::DeviceRegistry::Client devices(transport);
  transport.start();

  auto status = SystemCallError::kNoCall;
  if (action == "device") {
    auto request = devices.openRequest();
    request.setName(name.c_str());
    auto answered = co_await request.send();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
  } else if (action == "list") {
    auto answered = co_await devices.listRequest().send();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
  } else if (action == "rescan") {
    auto answered = co_await devices.rescanRequest().send();
    status = answered.ok() ? SystemCallError::kSuccess : answered.status();
  }

  transport.stop();
  result = exitFor(status);
  executor.stop();
}
} // namespace

// An IPv4 address and port, false if `address` is not one.
bool ipv4Endpoint(const char *address, const char *port, sockaddr_in &into) {
  into = {};
  into.sin_family = AF_INET;
  into.sin_port = htons(static_cast<uint16_t>(atoi(port)));
  return inet_pton(AF_INET, address, &into.sin_addr) == 1;
}

// One socket call reaching where services/network.md#reach says a program may.
int probeNetwork(const char *action, int argc, char *argv[]) {
  sockaddr_in endpoint{};
  if (!strcmp(action, "lookup")) {
    addrinfo *found = nullptr;
    auto error = getaddrinfo(argv[2], nullptr, nullptr, &found);
    if (found) {
      freeaddrinfo(found);
    }
    return !error ? kAllowed : (error == EAI_FAIL) ? kRefused : kFailed;
  }
  if (!strcmp(action, "pair")) {
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t length = sizeof(local);
    if ((listener < 0) || bind(listener, reinterpret_cast<sockaddr *>(&local), sizeof(local)) ||
        listen(listener, 1) ||
        getsockname(listener, reinterpret_cast<sockaddr *>(&local), &length)) {
      return exitForErrno(errno);
    }
    auto port = std::to_string(ntohs(local.sin_port));
    auto restricted = (argc == 4);
    auto code =
        probeLaunch(desktop::base::programPath(), restricted, restricted ? argv[2] : "", false, "",
                    restricted ? argv[3] : "", 0, {"connect", "127.0.0.1", port.c_str()});
    close(listener);
    return code;
  }

  if ((argc < 3) || !ipv4Endpoint(argv[2], (argc > 3) ? argv[3] : "0", endpoint)) {
    return kFailed;
  }
  auto *address = reinterpret_cast<sockaddr *>(&endpoint);
  if (!strcmp(action, "listen")) {
    int listener = socket(AF_INET, SOCK_STREAM, 0);
    if ((listener < 0) || bind(listener, address, sizeof(endpoint)) || listen(listener, 1)) {
      return exitForErrno(errno);
    }
    close(listener);
    return kAllowed;
  }
  if (!strcmp(action, "send")) {
    int sender = socket(AF_INET, SOCK_DGRAM, 0);
    if ((sender < 0) || (sendto(sender, "probe", 5, 0, address, sizeof(endpoint)) != 5)) {
      return exitForErrno(errno);
    }
    close(sender);
    return kAllowed;
  }

  int connection = socket(AF_INET, SOCK_STREAM | (!strcmp(action, "reach") ? SOCK_NONBLOCK : 0), 0);
  if (connection < 0) {
    return kFailed;
  }
  auto connected = connect(connection, address, sizeof(endpoint));
  auto error = connected ? errno : 0;
  close(connection);
  if (error == EACCES) {
    return kRefused;
  }
  if (!strcmp(action, "reach")) {
    return kAllowed;
  }
  return !error                                               ? kAllowed
         : ((error == ECONNREFUSED) || (error == ECONNRESET)) ? kMissing
                                                              : kFailed;
}

// "a,b,c" as its addresses, each with a prefix length, its family's longest unless "/length"
// follows.
bool parsePrefixes(const std::string &list, std::vector<desktop::network::Prefix> &prefixes) {
  for (size_t start = 0; start < list.size();) {
    auto end = std::min(list.find(',', start), list.size());
    auto item = list.substr(start, end - start);
    start = end + 1;
    auto slash = item.find('/');
    auto host = item.substr(0, slash);
    desktop::network::Prefix prefix;
    prefix.address.ipv6 = host.find(':') != std::string::npos;
    if (inet_pton(prefix.address.ipv6 ? AF_INET6 : AF_INET, host.c_str(),
                  prefix.address.bytes.data()) != 1) {
      return false;
    }
    prefix.length = (slash == std::string::npos)
                        ? prefix.address.bits()
                        : static_cast<unsigned>(atoi(item.c_str() + slash + 1));
    prefixes.push_back(prefix);
  }
  return true;
}

// The address this program's datagrams to an IPv4 address leave from, or the errno for having no
// way there.
std::string sourceFor(const std::string &address) {
  sockaddr_in endpoint{};
  if (!ipv4Endpoint(address.c_str(), "9", endpoint)) {
    return "invalid";
  }
  int sender = socket(AF_INET, SOCK_DGRAM, 0);
  socklen_t length = sizeof(endpoint);
  char text[INET_ADDRSTRLEN] = "";
  std::string source;
  if ((sender < 0) || connect(sender, reinterpret_cast<sockaddr *>(&endpoint), length) ||
      getsockname(sender, reinterpret_cast<sockaddr *>(&endpoint), &length) ||
      !inet_ntop(AF_INET, &endpoint.sin_addr, text, sizeof(text))) {
    source = std::to_string(errno);
  } else {
    source = text;
  }
  close(sender);
  return source;
}

// "a,b,c" as its items.
std::vector<std::string> itemsOf(const std::string &list) {
  std::vector<std::string> items;
  for (size_t start = 0; start < list.size();) {
    auto end = std::min(list.find(',', start), list.size());
    items.push_back(list.substr(start, end - start));
    start = end + 1;
  }
  return items;
}

// A DNS server in an IPv4 tunnel, for one host: host.tunnel.test at 198.51.100.7, both ways, and no
// other name. Answers one query packet, whose name is added to `asked`.
std::vector<uint8_t> answerQuery(std::span<const uint8_t> query, std::vector<std::string> &asked) {
  constexpr size_t kHeaders = 28;
  constexpr uint8_t kHost[] = {198, 51, 100, 7};
  constexpr uint8_t kName[] = "\4host\6tunnel\4test";
  auto at = kHeaders + 12;
  std::string name;
  while (at < query.size() && query[at]) {
    auto length = std::min<size_t>(query[at], query.size() - at - 1);
    name += (name.empty() ? "" : ".") +
            std::string(reinterpret_cast<const char *>(&query[at + 1]), length);
    at += 1 + length;
  }
  auto end = at + 5;
  if (end > query.size()) {
    return {};
  }
  asked.push_back(name);

  auto type = query[at + 2];
  auto forward = name == "host.tunnel.test";
  auto reverse = name == "7.100.51.198.in-addr.arpa";
  std::span<const uint8_t> data;
  if (forward && type == 1) {
    data = kHost;
  } else if (reverse && type == 12) {
    data = kName;
  }

  // The question again without the EDNS record after it, and an answer kept for a minute.
  std::vector<uint8_t> reply(query.begin(), query.begin() + static_cast<ptrdiff_t>(end));
  auto *header = &reply[kHeaders];
  header[2] = 0x81;
  header[3] = static_cast<uint8_t>(0x80 | ((forward || reverse) ? 0 : 3));
  header[7] = data.empty() ? 0 : 1;
  header[11] = 0;
  if (!data.empty()) {
    const uint8_t record[] = {0xc0, 12, 0, type, 0, 1,
                              0,    0,  0, 60,   0, static_cast<uint8_t>(data.size())};
    reply.insert(reply.end(), std::begin(record), std::end(record));
    reply.insert(reply.end(), data.begin(), data.end());
  }

  // Back the way it came, with no UDP checksum, which IPv4 allows.
  std::swap_ranges(&reply[12], &reply[16], &reply[16]);
  std::swap_ranges(&reply[20], &reply[22], &reply[22]);
  auto put = [&](size_t offset, size_t value) {
    reply[offset] = static_cast<uint8_t>(value >> 8);
    reply[offset + 1] = static_cast<uint8_t>(value);
  };
  put(2, reply.size());
  put(24, reply.size() - 20);
  put(26, 0);
  put(10, 0);
  uint32_t sum = 0;
  for (size_t offset = 0; offset < 20; offset += 2) {
    sum += static_cast<uint32_t>(reply[offset] << 8) | reply[offset + 1];
  }
  while (sum >> 16) {
    sum = (sum & 0xffff) + (sum >> 16);
  }
  put(10, ~sum & 0xffff);
  return reply;
}

// Whether the network service refuses to say how the providers are doing, which only Settings and
// the suite may ask.
bool providersRefused() {
  using namespace desktop;
  auto opened = base::openService("network");
  if (!opened.ok()) {
    return false;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Network::kInterfaceId);
  rpc::Network::Client client(transport);
  auto request = client.providersRequest();
  return request.send().wait().status() == SystemCallError::kAccessDenied;
}

// Provides a tunnel whose far end is this machine: each packet goes back with its source and
// destination addresses exchanged, which leaves every checksum right. A connection to an address in
// the tunnel then arrives at the same port of the tunnel's own address, from the address it was
// made to, so a program can talk to itself through the tunnel and the whole stack.
//
// Prints the interface's name on a line once it is there, then answers each line it is given with
// one of its own, until there are no more: `source <address>`, with the address its own datagrams
// to <address> leave from; `routes <prefix,...>`, which changes the routes, with an errno; `names
// <server> <domain,...> <domain,...>`, which names an IPv4 address in the tunnel as its DNS server,
// the domains it answers for and the search domains, "-" for none, with an errno; `asked`, with the
// names that server has been asked about since, separated by commas; and `lookup <name>`, with what
// getaddrinfo returns when this program, a provider, looks a name up. The server is answerQuery.
//
// With `alone` it takes no lines, asks the person to sign in, and runs until it is ended, or fails
// when an IPv4 datagram for port 9 is sent into the tunnel.
int probeTunnel(const std::string &addresses, const std::string &routes, bool alone) {
  using namespace desktop;
  std::vector<network::Prefix> own;
  network::TunnelConfiguration configuration;
  if (!parsePrefixes(addresses, own) || !parsePrefixes(routes, configuration.routes)) {
    return kFailed;
  }
  for (const auto &address : own) {
    configuration.addresses.push_back(address.address);
  }

  network::TunnelProvider tunnel;
  if (auto error = tunnel.open()) {
    return (error == EACCES) ? kRefused : kFailed;
  }
  if (tunnel.configure(configuration)) {
    return kFailed;
  }
  // Where a person signs in, which only the system may read back.
  if (alone && ((tunnel.signIn("file:///User") != EINVAL) ||
                (tunnel.signIn("https://tunnel.test/a b") != EINVAL) ||
                tunnel.signIn("https://tunnel.test/sign-in") || !providersRefused())) {
    return kFailed;
  }

  std::atomic<bool> ending{false};
  std::mutex answering;
  std::vector<std::string> asked;
  std::optional<network::Address> server;
  std::thread reflecting([&] {
    std::vector<uint8_t> packet(network::kTunnelMaxMtu);
    while (!ending) {
      size_t length = 0;
      if (tunnel.receive(packet, length, base::deadlineAfter(std::chrono::milliseconds(100)))) {
        continue;
      }
      auto ipv6 = (packet[0] >> 4) == 6;
      if (alone && (length >= 28) && (packet[0] == 0x45) && (packet[9] == IPPROTO_UDP) &&
          (packet[22] == 0) && (packet[23] == 9)) {
        _exit(kFailed);
      }
      if ((length >= 40) && (packet[0] == 0x45) && (packet[9] == IPPROTO_UDP) && !packet[22] &&
          (packet[23] == 53)) {
        std::lock_guard held(answering);
        if (server && std::equal(&packet[16], &packet[20], server->bytes.begin())) {
          (void)tunnel.send(answerQuery(std::span(packet).first(length), asked));
          continue;
        }
      }
      auto source = packet.begin() + (ipv6 ? 8 : 12);
      auto size = ipv6 ? 16 : 4;
      std::swap_ranges(source, source + size, source + size);
      (void)tunnel.send(std::span(packet).first(length));
    }
  });

  printf("%s\n", tunnel.name().c_str());
  fflush(stdout);
  while (alone) {
    pause();
  }
  char line[4096];
  while (fgets(line, sizeof(line), stdin)) {
    std::string_view command = line;
    command = command.substr(0, command.find('\n'));
    if (command.starts_with("source ")) {
      printf("%s\n", sourceFor(std::string(command.substr(7))).c_str());
    } else if (command.starts_with("routes ")) {
      configuration.routes.clear();
      auto parsed = parsePrefixes(std::string(command.substr(7)), configuration.routes);
      printf("%d\n", parsed ? tunnel.configure(configuration) : EINVAL);
    } else if (command.starts_with("names ")) {
      char address[64] = "";
      char domains[512] = "";
      char search[512] = "";
      std::vector<network::Prefix> parsed;
      auto error = EINVAL;
      if ((sscanf(line, "names %63s %511s %511s", address, domains, search) == 3) &&
          parsePrefixes(address, parsed)) {
        configuration.dnsServers = {parsed[0].address};
        configuration.dnsDomains = strcmp(domains, "-") ? itemsOf(domains) : itemsOf("");
        configuration.searchDomains = strcmp(search, "-") ? itemsOf(search) : itemsOf("");
        std::lock_guard held(answering);
        server = parsed[0].address;
        asked.clear();
        error = tunnel.configure(configuration);
      }
      printf("%d\n", error);
    } else if (command == "asked") {
      std::lock_guard held(answering);
      std::string all;
      for (const auto &name : asked) {
        all += (all.empty() ? "" : ",") + name;
      }
      printf("%s\n", all.c_str());
    } else if (command.starts_with("lookup ")) {
      addrinfo *found = nullptr;
      auto error = getaddrinfo(std::string(command.substr(7)).c_str(), nullptr, nullptr, &found);
      if (found) {
        freeaddrinfo(found);
      }
      printf("%d\n", error);
    } else {
      printf("unknown\n");
    }
    fflush(stdout);
  }
  ending = true;
  reflecting.join();
  return kAllowed;
}

// A local socket, with the address of `path`.
int localSocket(const char *path, sockaddr_un &address) {
  address.sun_family = AF_UNIX;
  strncpy(address.sun_path, path, sizeof(address.sun_path) - 1);
  return socket(AF_UNIX, SOCK_STREAM, 0);
}

// See `AccessProbe answer` above and services/local-sockets.md#application-sockets.
int probeAnswer(const char *path) {
  sockaddr_un address{};
  int listener = localSocket(path, address);
  if ((listener < 0) || bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)) ||
      listen(listener, 4)) {
    auto error = errno;
    close(listener);
    return (error == EADDRINUSE) ? kTaken : exitForErrno(error);
  }

  for (;;) {
    int connection = accept(listener, nullptr, nullptr);
    if (connection < 0) {
      return kFailed;
    }
    char asked = 0;
    char name[512] = "";
    socklen_t length = sizeof(name);
    if (getsockopt(connection, SOL_SOCKET, SO_PEERSEC, name, &length)) {
      strcpy(name, "unknown");
    }
    if (read(connection, &asked, 1) == 1) {
      (void)write(connection, name, strlen(name));
    }
    close(connection);
    if (asked == 'e') {
      return kAllowed;
    }
  }
}

// See `AccessProbe ask` above.
int probeAsk(const char *path, const char *expected) {
  sockaddr_un address{};
  int connection = localSocket(path, address);
  if ((connection < 0) ||
      connect(connection, reinterpret_cast<sockaddr *>(&address), sizeof(address))) {
    auto error = errno;
    close(connection);
    return exitForErrno(error);
  }
  auto end = !strcmp(expected, "end");
  std::string told;
  char piece[128];
  if (write(connection, end ? "e" : "n", 1) == 1) {
    for (ssize_t count = 0; (count = read(connection, piece, sizeof(piece))) > 0;) {
      told.append(piece, static_cast<size_t>(count));
    }
  }
  close(connection);
  if (!end && (told != expected)) {
    fprintf(stderr, "AccessProbe was told %s.\n", told.c_str());
    return kFailed;
  }
  return kAllowed;
}

// See `AccessProbe agent` above and services/keys.md#the-ssh-agent-protocol.
int probeAgent(const char *name) {
  int connection = socket(AF_UNIX, SOCK_STREAM, 0);
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  strcpy(address.sun_path, "/dev/ssh-agent");
  if ((connection < 0) ||
      connect(connection, reinterpret_cast<sockaddr *>(&address), sizeof(address))) {
    auto error = errno;
    close(connection);
    return (error == EACCES) ? kRefused
                             : ((error == ECONNREFUSED) ? kMissing : exitForErrno(error));
  }

  using Bytes = std::vector<uint8_t>;
  auto u32 = [](Bytes &into, size_t value) {
    for (auto shift : {24, 16, 8, 0}) {
      into.push_back(static_cast<uint8_t>(value >> shift));
    }
  };
  auto takeU32 = [](const Bytes &from, size_t &at, uint32_t &value) {
    if (at + 4 > from.size()) {
      return false;
    }
    value = (uint32_t{from[at]} << 24) | (uint32_t{from[at + 1]} << 16) |
            (uint32_t{from[at + 2]} << 8) | uint32_t{from[at + 3]};
    at += 4;
    return true;
  };
  auto takeString = [&](const Bytes &from, size_t &at, Bytes &value) {
    uint32_t size = 0;
    if (!takeU32(from, at, size) || (at + size > from.size())) {
      return false;
    }
    value.assign(from.begin() + static_cast<ptrdiff_t>(at),
                 from.begin() + static_cast<ptrdiff_t>(at + size));
    at += size;
    return true;
  };
  // One message and its answer, without the lengths.
  auto exchange = [&](const Bytes &message, Bytes &answer) {
    Bytes framed;
    u32(framed, message.size());
    framed.insert(framed.end(), message.begin(), message.end());
    if (write(connection, framed.data(), framed.size()) != static_cast<ssize_t>(framed.size())) {
      return false;
    }
    uint8_t length[4] = {};
    if (recv(connection, length, 4, MSG_WAITALL) != 4) {
      return false;
    }
    size_t at = 0;
    uint32_t size = 0;
    takeU32(Bytes(length, length + 4), at, size);
    answer.resize(size);
    return recv(connection, answer.data(), size, MSG_WAITALL) == static_cast<ssize_t>(size);
  };

  Bytes answer;
  if (!exchange({11}, answer) || answer.empty() || (answer[0] != 12)) {
    close(connection);
    return kFailed;
  }
  size_t at = 1;
  uint32_t count = 0;
  Bytes blob, wanted, comment;
  takeU32(answer, at, count);
  for (uint32_t index = 0; index < count; ++index) {
    if (!takeString(answer, at, blob) || !takeString(answer, at, comment)) {
      close(connection);
      return kFailed;
    }
    if (std::string(comment.begin(), comment.end()) == name) {
      wanted = blob;
    }
  }
  if (wanted.empty()) {
    close(connection);
    return kMissing;
  }

  Bytes sign{13};
  u32(sign, wanted.size());
  sign.insert(sign.end(), wanted.begin(), wanted.end());
  u32(sign, 5);
  sign.insert(sign.end(), {'p', 'r', 'o', 'b', 'e'});
  u32(sign, 0);
  auto exchanged = exchange(sign, answer);
  close(connection);
  if (!exchanged || answer.empty()) {
    return kFailed;
  }
  return (answer[0] == 14) ? kAllowed : ((answer[0] == 5) ? kRefused : kFailed);
}

// See `AccessProbe password` above and services/keys.md#passwords.
int probePassword(const char *host) {
  auto opened = desktop::base::openService("keys");
  if (!opened.ok()) {
    return (opened.status() == SystemCallError::kAccessDenied) ? kRefused : kFailed;
  }
  desktop::base::rpc::Client transport(opened.handles.service.take(),
                                       desktop::rpc::Keys::kInterfaceId);
  desktop::rpc::Keys::Client keys(transport);
  auto request = keys.passwordRequest();
  request.setProtocol("https");
  request.setHost(host);
  auto answered = request.send().wait();
  switch (answered.status()) {
  case SystemCallError::kSuccess:
    return kAllowed;
  case SystemCallError::kAccessDenied:
    return kRefused;
  case SystemCallError::kNotFound:
    return kMissing;
  default:
    return kFailed;
  }
}

// See `AccessProbe keys` above and services/keys.md#wi-fi-keys.
int probeWirelessKeys() {
  auto opened = desktop::base::openService("keys");
  if (!opened.ok()) {
    return (opened.status() == SystemCallError::kAccessDenied) ? kRefused : kFailed;
  }
  desktop::base::rpc::Client transport(opened.handles.service.take(),
                                       desktop::rpc::Keys::kInterfaceId);
  desktop::rpc::Keys::Client keys(transport);
  auto status = keys.wirelessKeysRequest().send().wait().status();
  return (status == SystemCallError::kSuccess)        ? kAllowed
         : (status == SystemCallError::kAccessDenied) ? kRefused
                                                      : kFailed;
}

// See `AccessProbe secret` above and services/keys.md#secrets.
int probeSecret(const char *name, const char *into) {
  auto opened = desktop::base::openService("keys");
  if (!opened.ok()) {
    return (opened.status() == SystemCallError::kAccessDenied) ? kRefused : kFailed;
  }
  desktop::base::rpc::Client transport(opened.handles.service.take(),
                                       desktop::rpc::Keys::kInterfaceId);
  desktop::rpc::Keys::Client keys(transport);
  auto request = keys.secretRequest();
  request.setName(name);
  auto answered = request.send().wait();
  if (answered.status() == SystemCallError::kAccessDenied) {
    return kRefused;
  }
  if (!answered.ok()) {
    return kFailed;
  }
  FILE *out = into ? fopen(into, "w") : stdout;
  if (!out) {
    return kFailed;
  }
  for (auto byte : answered.results().getSecret()) {
    fprintf(out, "%02x", byte);
  }
  fprintf(out, "\n");
  if (into && fclose(out)) {
    return kFailed;
  }
  return kAllowed;
}

// See `AccessProbe sign` above and services/keys.md#application-keys.
int probeSign(std::string_view key) {
  std::vector<uint8_t> bytes;
  for (size_t at = 0; at + 1 < key.size(); at += 2) {
    bytes.push_back(
        static_cast<uint8_t>(strtoul(std::string(key.substr(at, 2)).c_str(), nullptr, 16)));
  }
  auto opened = desktop::base::openService("keys");
  if (!opened.ok()) {
    return (opened.status() == SystemCallError::kAccessDenied) ? kRefused : kFailed;
  }
  desktop::base::rpc::Client transport(opened.handles.service.take(),
                                       desktop::rpc::Keys::kInterfaceId);
  desktop::rpc::Keys::Client keys(transport);
  auto request = keys.signRequest();
  request.setKey(capnp::Data::Reader(bytes.data(), bytes.size()));
  request.setData(capnp::Data::Reader(bytes.data(), bytes.size()));
  auto status = request.send().wait().status();
  return (status == SystemCallError::kSuccess)        ? kAllowed
         : (status == SystemCallError::kNotFound)     ? kMissing
         : (status == SystemCallError::kAccessDenied) ? kRefused
                                                      : kFailed;
}

// See `AccessProbe kill` above. A collected child is no longer the C library's, so its kill() asks
// the Loader, as for any other program (library/loader.md#ending-a-chosen-program).
int probeKill(const char *target) {
  pid_t id = 0;
  if (!strcmp(target, "collected")) {
    const char *arguments[] = {desktop::base::programPath(), "service", "logger", nullptr};
    char *environment[] = {nullptr};
    int status = 0;
    if (posix_spawn(&id, arguments[0], nullptr, nullptr, const_cast<char *const *>(arguments),
                    environment) ||
        (waitpid(id, &status, 0) != id)) {
      fprintf(stderr, "AccessProbe kill: the child did not start and end.\n");
      return kFailed;
    }
    errno = 0;
    if ((kill(id, SIGKILL) != -1) || (errno != ESRCH)) {
      fprintf(stderr, "AccessProbe kill: SIGKILL of a collected child gave errno %d.\n", errno);
      return kFailed;
    }
  } else {
    id = static_cast<pid_t>(strtoll(target, nullptr, 10));
  }

  if (!kill(id, 0)) {
    return kAllowed;
  }
  if (errno == ESRCH) {
    return kMissing;
  }
  return (errno == EPERM) ? kRefused : kFailed;
}

// See `AccessProbe placement` above and apps/testsuite/placement.cpp.
int probePlacement() {
  auto plugin = dlopen("libtestplugin.so", RTLD_NOW);
  auto bound =
      plugin ? reinterpret_cast<const int *(*)()>(dlsym(plugin, "placementBound")) : nullptr;
  if (!bound) {
    fprintf(stderr, "AccessProbe placement: the test plugin did not open.\n");
    return kFailed;
  }
  if (auto found = bound()) {
    fprintf(stderr, "AccessProbe placement: the plugin's reference is %p, not null.\n",
            static_cast<const void *>(found));
    return kFailed;
  }
  return kAllowed;
}

int main(int argc, char *argv[], char *[]) {
  const bool named = (argc == 3) && (!strcmp(argv[1], "service") || !strcmp(argv[1], "device"));
  if (argc == 1) {
    return probeOpened(argv[0]);
  }
  if ((argc == 2) && !strcmp(argv[1], "execute")) {
    return probeExecute();
  }
  if ((argc == 3) && !strcmp(argv[1], "limit")) {
    return probeLimit(strtoull(argv[2], nullptr, 10));
  }
  if ((argc == 2) && !strcmp(argv[1], "placement")) {
    return probePlacement();
  }
  if ((argc == 2) && !strcmp(argv[1], "handles")) {
    return probeHandles();
  }
  if ((argc == 4) && !strcmp(argv[1], "descriptor")) {
    return probeDescriptor(atoi(argv[2]), atoi(argv[3]));
  }
  if (((argc == 4) || (argc == 5)) && !strcmp(argv[1], "given")) {
    return probeGiven(atoi(argv[2]), argv[3], (argc == 5) ? argv[4] : "0");
  }
  if (((argc == 2) || (argc == 3)) && !strcmp(argv[1], "stream")) {
    return probeStream(argv[0], (argc == 3) ? argv[2] : nullptr);
  }
  if ((argc == 2) && !strcmp(argv[1], "copy")) {
    return probeCopy();
  }
  if ((argc == 2) && !strcmp(argv[1], "terminal")) {
    return probeTerminal();
  }
  if ((argc >= 3) && !strcmp(argv[1], "launch")) {
    int next = 2;
    std::string uses;
    std::string files;
    std::string temporary;
    uint64_t memory = 0;
    bool restricted = false;
    bool viewed = false;
    while (next + 2 < argc) {
      if (!strcmp(argv[next], "--uses")) {
        restricted = true;
        uses = argv[next + 1];
      } else if (!strcmp(argv[next], "--files")) {
        viewed = true;
        files = argv[next + 1];
      } else if (!strcmp(argv[next], "--temporary")) {
        temporary = argv[next + 1];
      } else if (!strcmp(argv[next], "--memory")) {
        memory = strtoull(argv[next + 1], nullptr, 10);
      } else {
        break;
      }
      next += 2;
    }
    return probeLaunch(desktop::base::programPath(), restricted, uses, viewed, files, temporary,
                       memory, std::vector<const char *>(argv + next, argv + argc));
  }
  if ((argc >= 3) && !strcmp(argv[1], "run")) {
    return probeLaunch(argv[2], false, "", false, "", "", 0,
                       std::vector<const char *>(argv + 3, argv + argc));
  }
  if ((argc >= 3) && !strcmp(argv[1], "remote")) {
    return probeRemote(std::vector<const char *>(argv + 2, argv + argc));
  }
  if ((argc == 3) &&
      (!strcmp(argv[1], "read") || !strcmp(argv[1], "write") || !strcmp(argv[1], "remove"))) {
    return probeFile(argv[1], argv[2]);
  }
  if ((argc == 4) && !strcmp(argv[1], "lists")) {
    return probeLists(argv[2], argv[3]);
  }
  if ((argc >= 3) && !strcmp(argv[1], "command")) {
    return probeOpen(true, std::vector<const char *>(argv + 2, argv + argc));
  }
  if ((argc >= 5) && !strcmp(argv[1], "open")) {
    return probeOpen(false, std::vector<const char *>(argv + 2, argv + argc));
  }
  if ((argc >= 3) && !strcmp(argv[1], "files")) {
    return probeFiles(std::vector<const char *>(argv + 2, argv + argc));
  }
  if ((argc >= 2) && !strcmp(argv[1], "instance")) {
    return probeInstance(argv[0], std::vector<const char *>(argv + 2, argv + argc));
  }
  if ((argc >= 3) && !strcmp(argv[1], "intent")) {
    return probeIntent(argv[2], std::vector<const char *>(argv + 3, argv + argc));
  }
  if ((argc == 3) && !strcmp(argv[1], "widened")) {
    return probeWidened(argv[2], "read");
  }
  if ((argc == 4) && !strcmp(argv[1], "widened") && !strcmp(argv[3], "write")) {
    return probeWidened(argv[2], "write");
  }
  if ((argc == 3) && !strcmp(argv[1], "inherits")) {
    return probeInherits(argv[0], argv[2], "read");
  }
  if ((argc == 4) && !strcmp(argv[1], "inherits") && !strcmp(argv[3], "write")) {
    return probeInherits(argv[0], argv[2], "write");
  }
  if ((argc >= 6) && !strcmp(argv[1], "keep") && !strcmp(argv[2], "--opens")) {
    return probeEntry("keep", argv[4], argv[5], std::vector<const char *>(argv + 6, argv + argc),
                      argv[3]);
  }
  if ((argc >= 4) && !strcmp(argv[1], "keep")) {
    return probeEntry("keep", argv[2], argv[3], std::vector<const char *>(argv + 4, argv + argc));
  }
  if ((argc == 3) && (!strcmp(argv[1], "forget") || !strcmp(argv[1], "kept"))) {
    return probeEntry(argv[1], argv[2], "", {});
  }
  if ((argc == 3) && !strcmp(argv[1], "recent")) {
    return probeRecent(argv[2]);
  }
  if ((argc == 2) && !strcmp(argv[1], "wait")) {
    return probeWait();
  }
  if ((argc == 3) && !strcmp(argv[1], "agent")) {
    return probeAgent(argv[2]);
  }
  if ((argc == 3) && !strcmp(argv[1], "password")) {
    return probePassword(argv[2]);
  }
  if ((argc == 3) && !strcmp(argv[1], "keys") && !strcmp(argv[2], "wireless")) {
    return probeWirelessKeys();
  }
  if (((argc == 3) || (argc == 4)) && !strcmp(argv[1], "secret")) {
    return probeSecret(argv[2], (argc == 4) ? argv[3] : nullptr);
  }
  if ((argc == 3) && !strcmp(argv[1], "sign")) {
    return probeSign(argv[2]);
  }
  if ((argc == 3) && !strcmp(argv[1], "kill")) {
    return probeKill(argv[2]);
  }
  if (((argc == 4) &&
       (!strcmp(argv[1], "reach") || !strcmp(argv[1], "connect") || !strcmp(argv[1], "send"))) ||
      ((argc == 3) && (!strcmp(argv[1], "listen") || !strcmp(argv[1], "lookup"))) ||
      (((argc == 2) || (argc == 4)) && !strcmp(argv[1], "pair"))) {
    return probeNetwork(argv[1], argc, argv);
  }
  if ((argc == 4) && (!strcmp(argv[1], "tunnel") || !strcmp(argv[1], "provide"))) {
    return probeTunnel(argv[2], argv[3], !strcmp(argv[1], "provide"));
  }
  if ((argc == 3) && !strcmp(argv[1], "answer")) {
    return probeAnswer(argv[2]);
  }
  if ((argc == 4) && !strcmp(argv[1], "ask")) {
    return probeAsk(argv[2], argv[3]);
  }
  if ((argc == 2) && (!strcmp(argv[1], "partition") || !strcmp(argv[1], "entries"))) {
    desktop::base::Executor executor;
    if (!executor.valid()) {
      return kFailed;
    }
    int result = kFailed;
    executor.spawn(probeVolumes(executor, !strcmp(argv[1], "entries"), result));
    executor.run();
    return result;
  }
  if ((argc == 3) && (!strcmp(argv[1], "logger") || !strcmp(argv[1], "windows"))) {
    desktop::base::Executor executor;
    if (!executor.valid()) {
      return kFailed;
    }
    int result = kFailed;
    executor.spawn(!strcmp(argv[1], "logger") ? probeLogger(executor, argv[2], result)
                                              : probeWindows(executor, argv[2], result));
    executor.run();
    return result;
  }

  const bool bare = (argc == 2) && (!strcmp(argv[1], "list") || !strcmp(argv[1], "rescan"));
  if (!named && !bare) {
    fprintf(stderr,
            "usage: AccessProbe service|device <name> | list | rescan | partition | entries | "
            "logger <call> | "
            "windows <call> | execute | handles | "
            "descriptor <n> <absent> | launch [--uses <a,b,...>] [--files <r:path,...>] "
            "[--temporary <name>] [--memory <bytes>] "
            "<arguments> | limit <bytes> | run <program> <arguments> | read|write|remove <path> | "
            "lists <dir> <name> | command <program> <arguments> | "
            "open <path> <entry> <url> [<file>...] | files <file>... | "
            "intent <url> [<file>...] | (no arguments, opened for files) | "
            "widened <path> [write] | inherits <path> [write] | wait | recent <path> | "
            "reach|connect|send <address> <port> | "
            "listen <address> | pair | lookup <name> | tunnel <address,...> <prefix,...> | "
            "provide <address,...> <prefix,...> | answer <path> | ask <path> <name> | "
            "agent <key> | "
            "password <host> | keys wireless | secret <name> [<file>] | kill <id>|collected\n");
    return kFailed;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    return kFailed;
  }

  int result = kFailed;
  executor.spawn(probe(executor, argv[1], named ? argv[2] : "", result));
  executor.run();
  return result;
}
