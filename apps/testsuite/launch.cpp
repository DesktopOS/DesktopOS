/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <algorithm>
#include <base/channel.h>
#include <base/event.h>
#include <base/files.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/spawn.h>
#include <base/system/object.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <optional>
#include <spawn.h>
#include <string>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// Launching with handles and with restrictions, checked through AccessProbe, whose manifest
// declares `stats` and `devices` and no `jit`.
//
// Handles: a child takes each by the identifier its launcher chose, once, and the Loader refuses a
// list it could not give whole. posix_spawn gives a local socket placed above standard error the
// same way. See library/loader.md#handles-at-launch.
//
// Restrictions: a restricted child opens exactly what it was given, a restriction asking for more
// than the manifest declares is refused, and a restricted child cannot start anything, itself
// included, with more than it has. See library/loader.md#restricted-launch.
namespace desktop::launch_test {
namespace {

// AccessProbe's exit codes; see apps/accessprobe/accessprobe.cpp.
constexpr int kAllowed = 0;
constexpr int kRefused = 13;

constexpr const char *kProbe = "/Desktop/Apps/AccessProbe";

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool expect(bool okay, const char *what) {
    if (!okay) {
      desktop::base::logError("Launch: %s.", what);
      ++failures;
    }
    return okay;
  }
};

// A restriction as a test writes it.
struct Restriction {
  std::vector<const char *> uses;
  bool jit = false;
  std::vector<const char *> optional = {};
  uint64_t memory = 0;
};

// Starts AccessProbe with `arguments`, `handles` and `restricted` through base::spawn. Returns
// spawn's errno, and on success waits for the probe and leaves its exit code in `code`.
int run(std::vector<const char *> arguments, std::vector<base::SpawnHandle> handles, int &code,
        const std::optional<Restriction> &restricted = std::nullopt) {
  arguments.insert(arguments.begin(), kProbe);
  const char *environment[] = {nullptr};

  base::SpawnRequest request;
  request.name = kProbe;
  request.arguments = arguments.data();
  request.argumentCount = arguments.size();
  request.environment = environment;
  request.handles = handles.data();
  request.handleCount = handles.size();

  base::SpawnRestriction restriction;
  if (restricted) {
    restriction.uses = restricted->uses.data();
    restriction.useCount = restricted->uses.size();
    restriction.jit = restricted->jit;
    restriction.optional = restricted->optional.data();
    restriction.optionalCount = restricted->optional.size();
    restriction.memory = restricted->memory;
    request.restriction = &restriction;
  }

  uint64_t child = 0;
  if (auto error = base::spawn(request, &child)) {
    return error;
  }

  uint64_t ended = 0;
  int status = 0;
  if (base::waitFor(child, true, &ended, &status) || !WIFEXITED(status)) {
    code = -1;
    return 0;
  }
  code = WEXITSTATUS(status);
  return 0;
}

// A channel and an event reach the probe under the identifiers given, and what it does with them is
// seen here.
void given(Checks &checks) {
  auto channel = base::Channel::create();
  auto event = base::Event::create();

  int code = -1;
  auto error = run({"handles"}, {{1, channel.second.release()}, {2, event.second.release()}}, code);
  if (!checks.expect(!error && (code == kAllowed), "the probe did not take what it was given")) {
    return;
  }

  char message[16] = {};
  size_t size = sizeof(message);
  size_t count = 0;
  checks.expect((base::channelRead(channel.first.handle(), message, &size, nullptr, &count) ==
                 SystemCallError::kSuccess) &&
                    !strcmp(message, "taken"),
                "the probe's channel did not carry its message");
  checks.expect(event.first.signals() & userSignal(0), "the probe did not signal its event");
}

// Lists the Loader cannot give whole are refused, and the handles in them closed either way.
void refused(Checks &checks) {
  auto expectRefused = [&](std::vector<base::SpawnHandle> handles, const char *what) {
    std::vector<Handle> sent;
    for (const auto &handle : handles) {
      sent.push_back(handle.handle);
    }

    int code = -1;
    checks.expect(run({"handles"}, std::move(handles), code) == EINVAL, what);
    for (auto handle : sent) {
      if (handle.isValid() && (base::handleClose(handle) != SystemCallError::kBadFile)) {
        checks.expect(false, "a refused launch left a handle open");
      }
    }
  };

  expectRefused(
      {{1, base::Event::create().first.release()}, {1, base::Event::create().first.release()}},
      "a repeated identifier was accepted");
  expectRefused({{1, base::Event::create().first.release()}, {2, Handle()}},
                "an absent handle was accepted");
  expectRefused({{base::kSystemStartupHandles, base::Event::create().first.release()}},
                "an identifier of the system's was accepted");

  std::vector<base::SpawnHandle> many;
  for (uint32_t id = 0; id <= base::kMaxStartupHandles; ++id) {
    many.push_back({id, base::Event::create().first.release()});
  }
  expectRefused(std::move(many), "more than kMaxStartupHandles were accepted");
}
// posix_spawn with `actions` and `arguments`; spawn's error, or the probe's exit code in `code`.
int spawnProbe(posix_spawn_file_actions_t &actions, std::vector<const char *> arguments,
               int &code) {
  arguments.insert(arguments.begin(), kProbe);
  arguments.push_back(nullptr);
  char *environment[] = {nullptr};
  pid_t child = -1;
  if (auto error = posix_spawn(&child, kProbe, &actions, nullptr,
                               const_cast<char *const *>(arguments.data()), environment)) {
    return error;
  }

  int status = 0;
  code = ((waitpid(child, &status, 0) == child) && WIFEXITED(status)) ? WEXITSTATUS(status) : -1;
  return 0;
}

// A local socket placed above standard error reaches the child at that number, by itself or by way
// of another number that a later action closes, a file does sharing its position, and a descriptor
// that cannot be passed fails the spawn.
void placed(Checks &checks) {
  int sockets[2] = {-1, -1};
  if (!checks.expect(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets), "socketpair failed")) {
    return;
  }

  auto expectMessage = [&](const char *what) {
    char message[16] = {};
    checks.expect(
        (read(sockets[0], message, sizeof(message)) > 0) && !strcmp(message, "descriptor"), what);
  };

  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, sockets[1], 5);
  int code = -1;
  if (checks.expect(!spawnProbe(actions, {"descriptor", "5", "6"}, code) && (code == kAllowed),
                    "a socket placed at 5 did not reach the child there")) {
    expectMessage("the child's descriptor 5 was not the socket");
  }
  posix_spawn_file_actions_destroy(&actions);

  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, sockets[1], 7);
  posix_spawn_file_actions_adddup2(&actions, 7, 5);
  posix_spawn_file_actions_addclose(&actions, 7);
  if (checks.expect(!spawnProbe(actions, {"descriptor", "5", "7"}, code) && (code == kAllowed),
                    "a socket placed by way of a closed number did not reach the child")) {
    expectMessage("the child's descriptor 5 was not the socket placed through 7");
  }
  posix_spawn_file_actions_destroy(&actions);

  // A file arrives at the position this process had it at, which the child writes from, and the
  // child's write moves this process's position too.
  constexpr const char *kPlacedFile = "/tmp/launch-placed";
  auto file = open(kPlacedFile, O_RDWR | O_CREAT | O_TRUNC, 0644);
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, file, 5);
  char written[16] = {};
  checks.expect((write(file, "ab", 2) == 2) &&
                    !spawnProbe(actions, {"descriptor", "5", "6"}, code) && (code == kAllowed) &&
                    (pread(file, written, sizeof(written), 0) == 13) &&
                    !memcmp(written, "abdescriptor", 13),
                "a file placed at 5 did not reach the child at this process's position");
  checks.expect(lseek(file, 0, SEEK_CUR) == 13,
                "a file placed at 5 did not share its position with the child");
  posix_spawn_file_actions_destroy(&actions);
  close(file);
  (void)unlink(kPlacedFile);

  // A pipe's end is not passed as a descriptor.
  int ends[2] = {-1, -1};
  posix_spawn_file_actions_init(&actions);
  checks.expect(!pipe(ends), "pipe failed");
  posix_spawn_file_actions_adddup2(&actions, ends[0], 5);
  checks.expect(spawnProbe(actions, {"descriptor", "5", "6"}, code) == EOPNOTSUPP,
                "a pipe placed above standard error was accepted");
  posix_spawn_file_actions_destroy(&actions);

  close(ends[0]);
  close(ends[1]);
  close(sockets[0]);
  close(sockets[1]);
}

// Starts AccessProbe with `arguments` and the standard streams given, and waits for it. Its exit
// code, or -1 if it could not be started.
int withStreams(std::vector<const char *> arguments, int input, int output) {
  arguments.insert(arguments.begin(), kProbe);
  const char *environment[] = {nullptr};
  base::SpawnRequest request;
  request.name = kProbe;
  request.arguments = arguments.data();
  request.argumentCount = arguments.size();
  request.environment = environment;
  request.input = input;
  request.output = output;

  uint64_t child = 0;
  uint64_t ended = 0;
  int status = 0;
  if (base::spawn(request, &child) || base::waitFor(child, true, &ended, &status) ||
      !WIFEXITED(status)) {
    return -1;
  }
  return WEXITSTATUS(status);
}

// A file or device given as a child's standard stream is the child's own descriptor, not a stream
// this process relays: a file shares its position with this process, so children given it one
// after another write one after another, as a shell's `{ a; b } > file` needs.
void givenItself(Checks &checks) {
  constexpr const char *kGivenFile = "/tmp/launch-given";
  auto file = open(kGivenFile, O_RDWR | O_CREAT | O_TRUNC, 0644);
  if (!checks.expect((file >= 0) && (write(file, "ab", 2) == 2), "the given file was not made")) {
    return;
  }

  // The probe's message and its terminating zero.
  constexpr off_t kMessage = 11;
  checks.expect(withStreams({"given", "1", "file", "2"}, -1, file) == kAllowed,
                "a file given as standard output was not a file at this process's position");
  checks.expect(withStreams({"given", "1", "file", "13"}, -1, file) == kAllowed,
                "a second child's standard output did not start where the first child's ended");
  char written[32] = {};
  checks.expect((lseek(file, 0, SEEK_CUR) == 2 + 2 * kMessage) &&
                    (pread(file, written, sizeof(written), 0) == 2 + 2 * kMessage) &&
                    !memcmp(written, "abdescriptor", 12) &&
                    !memcmp(written + 2 + kMessage, "descriptor", 10),
                "the children's output did not follow this process's in the file");

  // Read as input too: the child reads on from where this process stopped.
  checks.expect((lseek(file, 2, SEEK_SET) == 2) &&
                    (withStreams({"given", "0", "file", "2"}, file, -1) == kAllowed),
                "a file given as standard input was not a file at this process's position");
  close(file);
  (void)unlink(kGivenFile);

  auto null = open("/dev/null", O_WRONLY);
  checks.expect((null >= 0) && (withStreams({"given", "1", "device"}, -1, null) == kAllowed),
                "/dev/null given as standard output was not a device");
  if (null >= 0) {
    close(null);
  }
}

// A descriptor that cannot be given as itself, such as a here-document's bytes, is relayed by a
// thread of this process holding its own duplicate, which takes no number this process could
// reuse: the lowest free one stays free, and putting something else there, as a shell's
// `exec 3>&1` might, leaves the child reading what it was given.
void relayed(Checks &checks) {
  // More than a pipe holds, so cat is still reading its input when the numbers are looked at.
  std::string bytes(128 * 1024, 'r');
  for (size_t index = 0; index < bytes.size(); index += 4096) {
    bytes[index] = static_cast<char>('a' + (index / 4096) % 26);
  }
  const auto *files = base::fileOperations();
  int input = -1;
  int ends[2] = {-1, -1};
  if (!checks.expect(files && files->openMemory &&
                         !files->openMemory(bytes.data(), bytes.size(), &input) && !pipe(ends),
                     "the relayed bytes or the pipe for them was not made")) {
    return;
  }

  auto lowest = dup(0);
  close(lowest);

  const char *arguments[] = {"cat"};
  const char *environment[] = {nullptr};
  base::SpawnRequest request;
  request.name = "/Desktop/Tools/cat";
  request.arguments = arguments;
  request.argumentCount = 1;
  request.environment = environment;
  request.input = input;
  request.output = ends[1];
  uint64_t child = 0;
  if (!checks.expect(!base::spawn(request, &child), "cat could not be started")) {
    return;
  }
  auto after = dup(0);
  close(input);
  close(ends[1]);
  checks.expect(after == lowest, "serving a child's input took a descriptor number");
  checks.expect(dup2(1, lowest) == lowest, "dup2 onto the lowest free number failed");
  close(lowest);
  if (after != lowest) {
    close(after);
  }

  std::string read;
  char buffer[4096];
  for (ssize_t got = 0; (got = ::read(ends[0], buffer, sizeof(buffer))) > 0;) {
    read.append(buffer, static_cast<size_t>(got));
  }
  close(ends[0]);
  uint64_t ended = 0;
  int status = 0;
  checks.expect(!base::waitFor(child, true, &ended, &status) && WIFEXITED(status) &&
                    !WEXITSTATUS(status),
                "cat did not exit cleanly");
  checks.expect(read == bytes,
                "the child did not read what it was given once its number was reused");
}

// A stream a child was given goes to its own children as a channel of each one's own: AccessProbe,
// given its input as a stream this process relays, finds its child's is another channel to it.
//
// So a child and its child reading it at once each get what they asked for. Shared, one could take
// the other's replies, since each process numbers its calls itself. Here zsh's input is relayed by
// this process, and two cats read it together, each through a clone the relay serves.
void sharedByChildren(Checks &checks) {
  std::string bytes(128 * 1024, 's');
  for (size_t index = 0; index < bytes.size(); index += 512) {
    bytes[index] = static_cast<char>('a' + (index / 512) % 26);
  }
  const auto *files = base::fileOperations();
  int input = -1;
  int ends[2] = {-1, -1};
  if (!checks.expect(files && files->openMemory &&
                         !files->openMemory(bytes.data(), bytes.size(), &input) && !pipe(ends),
                     "the shared bytes or the pipe for them was not made")) {
    return;
  }

  int probed = -1;
  if (checks.expect(!files->openMemory("probe", 5, &probed), "the probe's input was not made")) {
    checks.expect(withStreams({"stream"}, probed, -1) == kAllowed,
                  "a child's child was not given a channel of its own to the child's input");
    close(probed);
  }

  // <&0 keeps the background cat's input, which a shell without job control would make /dev/null.
  const char *arguments[] = {"zsh", "-f", "-c",
                             "/Desktop/Tools/cat <&0 & /Desktop/Tools/cat; wait"};
  const char *environment[] = {nullptr};
  base::SpawnRequest request;
  request.name = "/Desktop/Tools/zsh";
  request.arguments = arguments;
  request.argumentCount = 4;
  request.environment = environment;
  request.input = input;
  request.output = ends[1];
  uint64_t child = 0;
  auto started = !base::spawn(request, &child);
  close(input);
  close(ends[1]);
  if (!checks.expect(started, "zsh could not be started")) {
    close(ends[0]);
    return;
  }

  std::string read;
  char buffer[4096];
  for (ssize_t got = 0; (got = ::read(ends[0], buffer, sizeof(buffer))) > 0;) {
    read.append(buffer, static_cast<size_t>(got));
  }
  close(ends[0]);
  uint64_t ended = 0;
  int status = 0;
  checks.expect(!base::waitFor(child, true, &ended, &status) && WIFEXITED(status) &&
                    !WEXITSTATUS(status),
                "zsh did not exit cleanly");

  // Each cat reads a part, so the parts arrive in either order, but every byte arrives once.
  auto sorted = bytes;
  std::sort(sorted.begin(), sorted.end());
  std::sort(read.begin(), read.end());
  checks.expect(read == sorted,
                "two children reading one stream did not read it once between them");
}

// The probe's exit code under `restriction`, or a negated errno if spawn refused it.
int restricted(Restriction restriction, std::vector<const char *> arguments) {
  int code = -1;
  auto error = run(std::move(arguments), {}, code, restriction);
  return error ? -error : code;
}

// A restricted child opens exactly what it was given: a declared service it was given, a baseline
// service it was given by name, and nothing else, a baseline service included. One given nothing
// still runs.
void exactly(Checks &checks) {
  const Restriction some = {{"logger", "stats"}};
  checks.expect(restricted(some, {"service", "stats"}) == kAllowed,
                "a restricted child could not open what it was given");
  checks.expect(restricted(some, {"service", "logger"}) == kAllowed,
                "a restricted child could not open a baseline service it was given");
  checks.expect(restricted(some, {"service", "devices"}) == kRefused,
                "a restricted child opened a declared service it was not given");
  checks.expect(restricted(some, {"service", "vfs"}) == kRefused,
                "a restricted child opened a baseline service it was not given");
  checks.expect(restricted({}, {"service", "stats"}) == kRefused,
                "a child given nothing opened a declared service");
  checks.expect(restricted({}, {"execute"}) == kRefused,
                "a child given nothing made executable memory");
}

// What the manifest does not declare cannot be asked for, and a malformed request is refused as
// such.
void beyond(Checks &checks) {
  checks.expect(restricted({{"windows"}}, {"service", "logger"}) == -EACCES,
                "a restriction naming an undeclared service was accepted");
  checks.expect(restricted({{"devices:block"}}, {"service", "logger"}) == -EACCES,
                "a restriction naming an undeclared scope was accepted");
  checks.expect(restricted({{"logger"}, true}, {"service", "logger"}) == -EACCES,
                "a restriction asking for jit the manifest does not declare was accepted");
  checks.expect(restricted({{"stats", "stats"}}, {"service", "logger"}) == -EINVAL,
                "a restriction repeating an entry was accepted");
}

// An optional entry is given where the manifest declares it and left out where it does not, without
// failing the launch, and is checked as `uses` are.
void optionalEntries(Checks &checks) {
  const Restriction some = {{"logger"}, false, {"stats", "windows"}};
  checks.expect(restricted(some, {"service", "stats"}) == kAllowed,
                "a restricted child could not open a declared optional entry");
  checks.expect(restricted(some, {"service", "windows"}) == kRefused,
                "a restricted child opened an optional entry its manifest does not declare");
  checks.expect(restricted({{"logger"}, false, {"st*ts"}}, {"service", "logger"}) == -EINVAL,
                "a malformed optional entry was accepted");
  checks.expect(restricted({{"stats"}, false, {"stats"}}, {"service", "stats"}) == -EINVAL,
                "an entry both required and optional was accepted");
}

// A restricted child bounds what it starts: an unrestricted launch of itself gets no more than it
// has, nor does one from that, and a restriction of its own may not ask for more. Without `loader`
// it starts nothing.
void bounded(Checks &checks) {
  const Restriction launcher = {{"logger", "loader", "stats"}};
  checks.expect(restricted(launcher, {"launch", "service", "stats"}) == kAllowed,
                "a restricted child's child could not open what both have");
  checks.expect(restricted(launcher, {"launch", "service", "devices"}) == kRefused,
                "a restricted child's child opened what its launcher was not given");
  checks.expect(restricted(launcher, {"launch", "launch", "service", "devices"}) == kRefused,
                "a restricted child's grandchild opened what its launcher was not given");
  checks.expect(restricted(launcher, {"launch", "--uses", "logger,stats", "service", "stats"}) ==
                    kAllowed,
                "a restricted child could not restrict its own child further");
  checks.expect(restricted(launcher, {"launch", "--uses", "logger,devices", "service",
                                      "devices"}) == kRefused,
                "a restricted child gave its child what it was not given");
  checks.expect(restricted({{"logger", "stats"}}, {"launch", "service", "stats"}) == kRefused,
                "a restricted child without loader started a program");
}

// A restricted launch's memory ceiling is the child's page limit from its start, and bounds what
// the child starts: a child of its own has the same, and one it restricts to more has only its own.
void memoryCeiling(Checks &checks) {
  const Restriction ceilinged = {{"logger", "loader"}, false, {}, 64ull << 20};
  checks.expect(restricted(ceilinged, {"limit", "67108864"}) == kAllowed,
                "a restricted child did not have the memory ceiling its launch asked for");
  checks.expect(restricted(ceilinged, {"launch", "limit", "67108864"}) == kAllowed,
                "a restricted child's child did not have its launcher's memory ceiling");
  checks.expect(restricted(ceilinged, {"launch", "--uses", "logger", "--memory", "134217728",
                                       "limit", "67108864"}) == kAllowed,
                "a restricted child gave its child more memory than it has");
  checks.expect(restricted(ceilinged, {"launch", "--uses", "logger", "--memory", "33554432",
                                       "limit", "33554432"}) == kAllowed,
                "a restricted child could not lower its child's memory ceiling");
  checks.expect(restricted({{"logger"}}, {"limit", "0"}) == kAllowed,
                "a restricted child without a memory ceiling had a page limit");
}

// A Terminal would run under the same bounds as the program in it, so a restricted launch cannot
// ask for one.
void noTerminal(Checks &checks) {
  auto opened = base::openService("loader");
  if (!checks.expect(opened.ok(), "the loader could not be opened")) {
    return;
  }

  base::rpc::Client transport(opened.handles.service.take(), rpc::Loader::kInterfaceId);
  rpc::Loader::Client loader(transport);
  auto request = loader.launchRequest();
  request.setName(kProbe);
  request.setTerminal(true);
  request.initRestriction().initUses(0);
  auto response = request.send().wait();
  checks.expect(response.status() == SystemCallError::kInvalid,
                "a restricted launch in a Terminal was not refused");
}
} // namespace
} // namespace desktop::launch_test

int useRestrictedLaunch() {
  using namespace desktop::launch_test;
  Checks checks;
  exactly(checks);
  beyond(checks);
  optionalEntries(checks);
  bounded(checks);
  memoryCeiling(checks);
  noTerminal(checks);
  return checks.failures;
}

int useLaunchHandles() {
  using namespace desktop::launch_test;
  Checks checks;
  given(checks);
  refused(checks);
  placed(checks);
  givenItself(checks);
  relayed(checks);
  sharedByChildren(checks);
  return checks.failures;
}
