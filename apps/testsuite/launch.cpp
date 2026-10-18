/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/channel.h>
#include <base/event.h>
#include <base/log.h>
#include <base/process.h>
#include <base/spawn.h>
#include <base/system/object.h>
#include <cerrno>
#include <cstring>
#include <string>
#include <sys/wait.h>
#include <vector>

// Handles given at launch: a child takes each by the identifier its launcher chose, once, and the
// Loader refuses a list it could not give whole. Checked through AccessProbe's `handles` action;
// see library/loader.md#handles-at-launch.
namespace desktop::launch_test {
namespace {

// AccessProbe's exit codes; see apps/accessprobe/accessprobe.cpp.
constexpr int kAllowed = 0;

constexpr const char *kProbe = "/Desktop/Apps/AccessProbe";

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  bool expect(bool okay, const char *what) {
    if (!okay) {
      desktop::base::logError("Launch handles: %s.", what);
      ++failures;
    }
    return okay;
  }
};

// Starts AccessProbe with `arguments` and `handles` through base::spawn. Returns spawn's errno, and
// on success waits for the probe and leaves its exit code in `code`.
int run(std::vector<const char *> arguments, std::vector<base::SpawnHandle> handles, int &code) {
  arguments.insert(arguments.begin(), kProbe);
  const char *environment[] = {nullptr};

  base::SpawnRequest request;
  request.name = kProbe;
  request.arguments = arguments.data();
  request.argumentCount = arguments.size();
  request.environment = environment;
  request.handles = handles.data();
  request.handleCount = handles.size();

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
} // namespace
} // namespace desktop::launch_test

int useLaunchHandles() {
  using namespace desktop::launch_test;
  Checks checks;
  given(checks);
  refused(checks);
  return checks.failures;
}
