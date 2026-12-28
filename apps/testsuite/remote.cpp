/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <fstream>
#include <iterator>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

// Programs in a remote session, which the suite starts as the SSH server does, through
// Loader.launch's `remote`: without the cameras and the microphones, with whatever they start and
// open in the session too, and refused at once where a person would be asked. See
// library/loader.md#remote-sessions.
namespace desktop::remote_test {
namespace {

// AccessProbe's exit codes; see apps/accessprobe/accessprobe.cpp.
constexpr int kAllowed = 0;
constexpr int kRefused = 13;
constexpr int kAtComputer = 66;

// What a launch that did not start gives, distinct from any exit code.
constexpr int kNotStarted = -1;

constexpr const char *kProbe = "/Desktop/Apps/AccessProbe";

struct Checks {
  int failures = 0;

  // Logged rather than printed, so a headless run's console says which check failed.
  void expect(int got, int wanted, const char *what) {
    if (got != wanted) {
      base::logError("Remote sessions: %s gave %d, wanted %d.", what, got, wanted);
      ++failures;
    }
  }
};

// Starts `arguments` in the remote session `remote`, or in none for zero, and returns its exit
// code.
int run(uint64_t remote, const std::vector<std::string> &arguments) {
  auto opened = base::openService("loader");
  if (!opened.ok()) {
    return kNotStarted;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Loader::kInterfaceId);
  rpc::Loader::Client loader(transport);
  auto request = loader.launchRequest();
  request.setName(arguments.front().c_str());
  auto list = request.initArguments(static_cast<unsigned>(arguments.size()));
  for (unsigned index = 0; index < list.size(); ++index) {
    list.set(index, arguments[index].c_str());
  }
  request.setRemote(remote);
  auto answer = request.send().wait();
  if (!answer.ok()) {
    return kNotStarted;
  }
  auto process = answer.handles.process.take();
  long code = 0;
  for (int waited = 0; waited < 1000; ++waited) {
    if (process.tryExitCode(&code)) {
      return static_cast<int>(code);
    }
    usleep(10'000);
  }
  return kNotStarted;
}

bool copy(const char *from, const std::string &to) {
  std::ifstream in(from, std::ios::binary);
  std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  std::ofstream out(to, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  out.close();
  return out.good() && !chmod(to.c_str(), 0755);
}

bool write(const std::string &path, const std::string &bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << bytes;
  return bool(out.flush());
}
} // namespace
} // namespace desktop::remote_test

int useRemoteSessions(const std::string &root) {
  using namespace desktop::remote_test;
  constexpr uint64_t kSession = 0x7e57;
  Checks checks;

  // A copy with no manifest, so with all the suite has.
  const auto loose = root + "/remote-probe";
  if (!copy(kProbe, loose)) {
    desktop::base::logError("Remote sessions: %s could not be written.", loose.c_str());
    return 1;
  }
  checks.expect(run(0, {loose, "service", "microphone"}), kAllowed, "a microphone at the computer");
  for (const char *service : {"camera", "microphone", "microphone.control"}) {
    checks.expect(run(kSession, {loose, "service", service}), kRefused, service);
  }
  checks.expect(run(kSession, {loose, "service", "stats"}), kAllowed, "another service");

  // What it starts, and what it opens, is in the session too.
  checks.expect(run(kSession, {loose, "run", loose, "service", "microphone"}), kRefused,
                "a microphone for what a remote program started");
  checks.expect(run(0, {loose, "command", loose, "service", "microphone"}), kAllowed,
                "a microphone for what a program at the computer opened");
  checks.expect(run(kSession, {loose, "command", loose, "service", "microphone"}), kRefused,
                "a microphone for what a remote program opened");

  // Only a program with the scope starts another in a remote session.
  checks.expect(run(0, {kProbe, "remote", kProbe, "service", "stats"}), kRefused,
                "a remote launch without loader:remote");

  // An installed bundle nobody has reviewed: opening it would show its sheet.
  const std::string bundle = "/User/Apps/RemoteProbe";
  const auto program = bundle + "/RemoteProbe";
  const auto manifest = bundle + "/Manifest.json";
  (void)mkdir("/User/Apps", 0755);
  (void)mkdir(bundle.c_str(), 0755);
  if (!copy(kProbe, program) ||
      !write(manifest, R"({"program": "RemoteProbe", "uses": ["network:local"]})")) {
    desktop::base::logError("Remote sessions: %s could not be written.", bundle.c_str());
    ++checks.failures;
  } else {
    checks.expect(run(kSession, {loose, "command", program, "service", "stats"}), kAtComputer,
                  "opening what has not been reviewed");
  }
  (void)unlink(program.c_str());
  (void)unlink(manifest.c_str());
  (void)rmdir(bundle.c_str());

  // Settings proposed from a remote session, which its command reports as not having been asked.
  constexpr int kNotAsked = 2;
  checks.expect(run(kSession, {"/Desktop/Apps/Settings", "propose", "system.display.scale=1"}),
                kNotAsked, "proposing a setting");

  (void)unlink(loose.c_str());
  return checks.failures;
}
