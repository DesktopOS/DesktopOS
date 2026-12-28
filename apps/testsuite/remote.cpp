/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
#include "policycall.h"
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <fstream>
#include <future>
#include <iterator>
#include <keys.capnp.h>
#include <keys.rpc.h>
#include <loader.capnp.h>
#include <loader.rpc.h>
#include <policy.capnp.h>
#include <policy.rpc.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

// Who may log in from another computer, as the Policy service keeps it for Settings and the SSH
// server. The suite cannot answer its sheets, so it writes what they would keep. See
// services/policy.md#remote-login.
//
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

// The key of a line of a .pub file with no comment, as SSH sends it, from its base64, which is a
// whole number of threes for an Ed25519 key.
std::vector<uint8_t> blobOf(const std::string &line) {
  constexpr std::string_view kDigits =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::vector<uint8_t> blob;
  for (auto at = line.find(' ') + 1; at + 4 <= line.size(); at += 4) {
    uint32_t group = 0;
    for (size_t digit = 0; digit < 4; ++digit) {
      group = (group << 6) | static_cast<uint32_t>(kDigits.find(line[at + digit]));
    }
    for (auto shift : {16, 8, 0}) {
      blob.push_back(static_cast<uint8_t>(group >> shift));
    }
  }
  return blob;
}
} // namespace
} // namespace desktop::remote_test

int useRemoteLogin() {
  using namespace desktop;
  using namespace desktop::remote_test;
  Checks checks;
  auto expect = [&](SystemCallError got, SystemCallError wanted, const char *what) {
    checks.expect(static_cast<int>(got), static_cast<int>(wanted), what);
  };
  constexpr auto kSuccess = SystemCallError::kSuccess;

  // A key of 32 bytes of 7, which nobody holds the other half of.
  const std::string key =
      "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIAcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcH";
  const auto blob = blobOf(key);
  const std::string file = "/User/State/Policy/RemoteLogin.json";
  (void)mkdir("/User/State", 0700);
  (void)mkdir("/User/State/Policy", 0700);
  auto kept = [&](bool enabled, const std::string &who) {
    return write(file, std::string(R"({"enabled": )") + (enabled ? "true" : "false") +
                           R"(, "tunnels": false, "keys": [{"key": ")" + who +
                           R"(", "name": "Suite", "profile": "Full access", "run": false}]})");
  };

  auto opened = base::openService("policy");
  auto agent = base::openService("keys");
  if (!opened.ok() || !agent.ok()) {
    base::logError("Remote login: the Policy service or the key agent could not be opened.");
    return 1;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Policy::kInterfaceId);
  rpc::Policy::Client policy(transport);
  base::rpc::Client agentTransport(agent.handles.service.take(), rpc::Keys::kInterfaceId);
  rpc::Keys::Client keys(agentTransport);

  auto admit = [&](const std::vector<uint8_t> &offered) {
    auto request = policy.admitRemoteKeyRequest();
    request.setKey(capnp::Data::Reader(offered.data(), offered.size()));
    return request.send().wait().status();
  };
  auto keep = [&](const std::string &line, const char *profile, std::string &problem) {
    auto request = policy.keepRemoteKeyRequest();
    request.setLine(line.c_str());
    request.setName("Suite");
    request.setProfile(profile);
    auto answer = request.send().wait();
    problem = answer.ok() ? answer.results().getProblem().cStr() : "";
    return answer.status();
  };

  // Off, a key that is kept may not log in, and neither may another once it is on.
  checks.expect(kept(false, key), true, "keeping a key");
  expect(admit(blob), SystemCallError::kNotFound, "a key while Remote Login is off");
  checks.expect(kept(true, key), true, "turning Remote Login on");
  expect(admit(blob), kSuccess, "a key that is kept");
  auto other = blob;
  other.back() = 8;
  expect(admit(other), SystemCallError::kNotFound, "a key that is not kept");

  // What gives a key less is kept without asking, and those waiting hear of it.
  uint32_t generation = 0;
  auto first = policy.remoteLoginRequest().send().wait();
  if (first.ok()) {
    generation = first.results().getGeneration();
    auto login = first.results().getLogin();
    checks.expect(
        login.getEnabled() && !login.getTunnels() && (login.getKeys().size() == 1) &&
            (std::string(login.getKeys()[0].getKey().cStr()) == key) &&
            std::string(login.getKeys()[0].getFingerprint().cStr()).starts_with("SHA256:"),
        true, "what the Remote Login page lists");
  }
  std::string problem;
  expect(keep(key + " suite@computer", "Agent", problem), kSuccess, "giving a key less");
  checks.expect(problem.empty(), true, "giving a key less without a problem");
  auto waiting = policy.remoteLoginRequest();
  waiting.setSeen(generation);
  auto second = waiting.send().wait();
  checks.expect(
      second.ok() && (second.results().getGeneration() != generation) &&
          (second.results().getLogin().getKeys().size() == 1) &&
          (std::string(second.results().getLogin().getKeys()[0].getProfile().cStr()) == "Agent"),
      true, "a change heard by whoever waits for one");

  // A session is listed until it is ended, which whoever began it hears.
  auto session = std::async(std::launch::async, [&] {
    auto begin = policy.remoteSessionRequest();
    begin.setKey(key.c_str());
    begin.setAddress("10.0.2.2");
    return begin.send().wait().status();
  });
  uint64_t listed = 0;
  while (!listed &&
         (session.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout)) {
    auto answer = policy.remoteLoginRequest().send().wait();
    if (!answer.ok()) {
      break;
    }
    for (auto each : answer.results().getLogin().getSessions()) {
      if ((std::string(each.getName().cStr()) == "Suite") &&
          (std::string(each.getAddress().cStr()) == "10.0.2.2")) {
        listed = each.getSession();
      }
    }
  }
  auto finish = policy.endRemoteSessionRequest();
  finish.setSession(listed);
  expect(finish.send().wait().status(), kSuccess, "ending a session");
  expect(session.get(), kSuccess, "a session that was ended");
  auto twice = policy.endRemoteSessionRequest();
  twice.setSession(listed);
  expect(twice.send().wait().status(), SystemCallError::kNotFound, "ending a session again");

  // What cannot be kept says why, without asking either.
  expect(keep("not a key", "Agent", problem), kSuccess, "a key that is none");
  checks.expect(problem.empty(), false, "a key that is none, without a problem");
  expect(keep(key, "No such profile", problem), kSuccess, "a profile there is not");
  checks.expect(problem.empty(), false, "a profile there is not, without a problem");

  // A key this computer's own agent holds may not log in to it, kept or not.
  auto generate = keys.generateRequest();
  generate.setName("suite-remote");
  generate.setType(::KeyType::ED25519);
  auto generated = generate.send().wait();
  expect(generated.status(), kSuccess, "a key in the key agent");
  if (generated.ok()) {
    std::string line = generated.results().getKey().getLine().cStr();
    auto held = line.substr(0, line.find(' ', line.find(' ') + 1));
    expect(keep(line, "Agent", problem), kSuccess, "a key the key agent holds");
    checks.expect(problem.empty(), false, "a key the key agent holds, without a problem");
    checks.expect(kept(true, held), true, "keeping a key the key agent holds");
    expect(admit(blobOf(held)), SystemCallError::kAccessDenied, "logging in with a key held here");
    auto remove = keys.removeRequest();
    remove.setName("suite-remote");
    (void)remove.send().wait();
  }

  // While a computer is being added, the person is asked about the first key offered that is not
  // kept, for as long as the client that offered it is there.
  auto add = [&](const char *profile) {
    auto request = policy.addRemoteComputerRequest();
    request.setProfile(profile);
    auto answer = request.send().wait();
    problem = answer.ok() ? answer.results().getProblem().cStr() : "";
    return answer.status();
  };
  expect(add("No such profile"), kSuccess, "adding a computer under a profile there is not");
  checks.expect(problem.empty(), false, "adding one under a profile there is not, no problem");
  auto offer = policy.offerRemoteKeyRequest();
  offer.setKey(capnp::Data::Reader(other.data(), other.size()));
  offer.setAddress("10.0.2.2");
  expect(offer.send().wait().status(), SystemCallError::kNotFound, "a key nothing waits for");
  {
    policy_test::PolicyCall adding(policy_test::addComputer);
    checks.expect(policy_test::comesToAsk(policy, true), true, "waiting for a computer");
    expect(add("Agent"), SystemCallError::kBusy, "waiting for another");
    policy_test::PolicyCall offering(
        [&](rpc::Policy::Client &server) -> base::Async<SystemCallError> {
          auto request = server.offerRemoteKeyRequest();
          request.setKey(capnp::Data::Reader(other.data(), other.size()));
          request.setAddress("10.0.2.2");
          co_return (co_await request.send()).status();
        });
    checks.expect(policy_test::comesToAsk(policy, false), true, "asking about a key");
    offering.withdraw();
    checks.expect(policy_test::comesToAsk(policy, true), true, "waiting once a client has gone");
  }
  checks.expect(policy_test::comesToAsk(policy, false), true, "no longer waiting");
  expect(admit(other), SystemCallError::kNotFound, "a key nobody agreed to");

  // Turning it off, narrowing it and removing a key ask nothing.
  auto enable = policy.enableRemoteLoginRequest();
  enable.setEnabled(false);
  expect(enable.send().wait().status(), kSuccess, "turning Remote Login off");
  expect(add("Agent"), kSuccess, "adding a computer with Remote Login off");
  checks.expect(problem.empty(), false, "adding one with Remote Login off, no problem");
  auto limit = policy.limitRemoteLoginRequest();
  limit.setTunnels(true);
  expect(limit.send().wait().status(), kSuccess, "allowing VPNs only");
  checks.expect(kept(false, key), true, "keeping a key again");
  auto remove = policy.removeRemoteKeyRequest();
  remove.setKey(key.c_str());
  expect(remove.send().wait().status(), kSuccess, "removing a key");
  auto again = policy.removeRemoteKeyRequest();
  again.setKey(key.c_str());
  expect(again.send().wait().status(), SystemCallError::kNotFound, "removing a key again");
  (void)unlink(file.c_str());
  return checks.failures;
}

int useRemoteSessions() {
  using namespace desktop::remote_test;
  constexpr uint64_t kSession = 0x7e57;
  Checks checks;

  // A copy with no manifest, so with all the suite has.
  const std::string loose = "/User/remote-probe";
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
