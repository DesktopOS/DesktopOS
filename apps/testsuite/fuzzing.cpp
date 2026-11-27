/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Fuzzing the services a bundle reaches
 *   Desktop Test Suite
 **********************************************************/
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <crashreporter.rpc.h>
#include <fstream>
#include <open.rpc.h>
#include <signal.h>
#include <spawn.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// The service fuzzer (apps/fuzz) as a bundle meets the system: installed under /User/Apps, opened
// through Open, declaring every use a bundle may that needs nobody's approval. The run passes if it
// ends and nothing crashed meanwhile, as the crash reporter counts crashes. Its seed, how many
// calls it makes and which services it calls come from fuzz.seed, fuzz.calls and fuzz.services on
// the command line, by default a short slice of seed 1. See fuzzing.md#service-interfaces.
namespace desktop::fuzzing_test {
namespace {

constexpr const char *kImage = "/Desktop/Apps/Fuzz";
// Installed under another name than the system's copy, since a bundle named like a program of the
// system's is not installed.
constexpr const char *kBundle = "/User/Apps/Fuzzer";
constexpr const char *kApprovals = "/User/State/Policy/Approvals.json";

std::string read(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream bytes;
  bytes << in.rdbuf();
  return bytes.str();
}

bool write(const std::string &path, const std::string &bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << bytes;
  return static_cast<bool>(out.flush());
}

// The identifier of the crash reporter's latest crash, and what each since `after` was.
uint64_t crashes(uint64_t after, std::vector<std::string> &into) {
  auto opened = base::openService("crashreporter");
  if (!opened.ok()) {
    return after;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::CrashReporter::kInterfaceId);
  rpc::CrashReporter::Client reporter(transport);
  auto recent = reporter.recentRequest().send().wait();
  uint64_t latest = after;
  if (!recent.ok()) {
    return latest;
  }
  for (auto crash : recent.results().getCrashes()) {
    latest = std::max(latest, crash.getIdentifier());
    if (crash.getIdentifier() > after) {
      into.push_back(std::string(crash.getProgram().cStr()) + ": " + crash.getDescription().cStr());
    }
  }
  return latest;
}

// Opens the installed fuzzer's launch entry and waits for it to end. Its exit code, or a negated
// status if Open refused it, or -1 if it outlived `seconds`.
long opened(const std::string &program, long seconds) {
  auto open = base::openService("open");
  if (!open.ok()) {
    return -static_cast<long>(open.status());
  }
  base::rpc::Client transport(open.handles.service.take(), rpc::Open::kInterfaceId);
  rpc::Open::Client broker(transport);
  auto request = broker.applicationRequest();
  request.setPath(program.c_str());
  request.setEntry("Fuzzer");
  // An intent the fuzzer ignores, so it runs without a Terminal.
  request.initIntent().setUrl("fuzz:none");
  auto answer = request.send().wait();
  if (!answer.ok()) {
    return -static_cast<long>(answer.status());
  }
  auto process = answer.handles.process.take();
  for (long waited = 0; waited < seconds * 100; ++waited) {
    long code = 0;
    if (process.tryExitCode(&code)) {
      return code;
    }
    usleep(10'000);
  }
  return -1;
}
} // namespace
} // namespace desktop::fuzzing_test

int fuzzServices(const std::string &seed, const std::string &calls, const std::string &services) {
  using namespace desktop::fuzzing_test;
  const std::string program = std::string(kBundle) + "/Fuzzer";
  const std::string manifest = std::string(kBundle) + "/Manifest.json";

  auto image = read(kImage);
  (void)mkdir("/User/Apps", 0755);
  (void)mkdir(kBundle, 0755);
  auto arguments = R"("--seed", ")" + seed + R"(", "--calls", ")" + calls + R"(")" +
                   (services.empty() ? "" : R"(, "--services", ")" + services + R"(")");
  if (image.empty() || !write(program, image) || chmod(program.c_str(), 0755) ||
      !write(manifest,
             R"({"program": "Fuzzer", "uses": ["windows", "audio", "network", "stats", "open",
                 "keys", "devices:gpu", "power.hold"],
                 "application": {"launch": [{"name": "Fuzzer", "arguments": [)" +
                 arguments + "]}]}}")) {
    desktop::base::logError("Fuzzing: the bundle could not be written.");
    return 1;
  }

  // Answered, so its opening shows no review sheet; whatever the file held is put back after.
  auto kept = read(kApprovals);
  (void)mkdir("/User/State/Policy", 0700);
  (void)write(kApprovals,
              R"({"applications": {")" + program + R"(": {"approved": [], "declined": []}}})");

  std::vector<std::string> crashed;
  auto before = crashes(0, crashed);
  crashed.clear();

  // A call the fuzzer gives up on costs it its deadline, a second, so this allows for every call.
  auto code = opened(program, 120 + std::stol(calls));
  (void)crashes(before, crashed);

  if (kept.empty()) {
    (void)unlink(kApprovals);
  } else {
    (void)write(kApprovals, kept);
  }
  (void)unlink(manifest.c_str());
  (void)unlink(program.c_str());
  (void)rmdir(kBundle);

  auto failures = 0;
  if (code) {
    desktop::base::logError("Fuzzing: the fuzzer, seed %s, ended with %ld.", seed.c_str(), code);
    ++failures;
  }
  for (const auto &crash : crashed) {
    desktop::base::logError("Fuzzing: seed %s: %s", seed.c_str(), crash.c_str());
    ++failures;
  }
  return failures;
}

// The system call fuzzer (fuzzing.md#system-calls): `children` processes of the fuzzer, each making
// `calls` random system calls on two threads from seed `seed` plus its number, and ended after four
// seconds if it has not ended itself. One may crash, as random calls to itself make likely; the run
// fails if one reports a call answered kUnexpected, or if the kernel panics, which tools/run.py
// sees.
int fuzzSystemCalls(const std::string &seed, const std::string &children,
                    const std::string &calls) {
  auto failures = 0;
  auto first = std::stoull(seed);
  auto count = std::stoull(children);
  for (uint64_t child = 0; child < count; ++child) {
    auto childSeed = std::to_string(first + child);
    std::vector<std::string> arguments = {"Fuzz", "calls", "--seed", childSeed, "--calls", calls};
    std::vector<char *> pointers;
    for (auto &argument : arguments) {
      pointers.push_back(argument.data());
    }
    pointers.push_back(nullptr);

    pid_t pid = 0;
    char *environment[] = {nullptr};
    if (posix_spawn(&pid, "/Desktop/Apps/Fuzz", nullptr, nullptr, pointers.data(), environment)) {
      desktop::base::logError("Fuzzing: the system call fuzzer could not be started.");
      return failures + 1;
    }

    int status = 0;
    auto ended = false;
    for (int waited = 0; waited < 400 && !ended; ++waited) {
      ended = waitpid(pid, &status, WNOHANG) == pid;
      if (!ended) {
        usleep(10'000);
      }
    }
    if (!ended) {
      (void)kill(pid, SIGKILL);
      ended = waitpid(pid, &status, 0) == pid;
    }
    if (!ended) {
      desktop::base::logError("Fuzzing: system call seed %s could not be ended.",
                              childSeed.c_str());
      ++failures;
    } else if (WIFEXITED(status) && (WEXITSTATUS(status) == 3)) {
      desktop::base::logError("Fuzzing: system call seed %s had a call answered kUnexpected.",
                              childSeed.c_str());
      ++failures;
    }
  }
  return failures;
}
