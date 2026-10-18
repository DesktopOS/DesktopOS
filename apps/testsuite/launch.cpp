/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/channel.h>
#include <base/event.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/spawn.h>
#include <base/system/object.h>
#include <cerrno>
#include <cstring>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <optional>
#include <string>
#include <sys/wait.h>
#include <vector>

// Launching with handles and with restrictions, checked through AccessProbe, whose manifest
// declares `stats` and `devices` and no `jit`.
//
// Handles: a child takes each by the identifier its launcher chose, once, and the Loader refuses a
// list it could not give whole. See library/loader.md#handles-at-launch.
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
  bounded(checks);
  noTerminal(checks);
  return checks.failures;
}

int useLaunchHandles() {
  using namespace desktop::launch_test;
  Checks checks;
  given(checks);
  refused(checks);
  return checks.failures;
}
