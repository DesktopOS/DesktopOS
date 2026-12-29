/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Logging in from another computer
 *   Desktop Test Suite
 **********************************************************/
#include "policycall.h"
#include <base/commandline.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <keys.capnp.h>
#include <netinet/in.h>
#include <policy.capnp.h>
#include <policy.rpc.h>
#include <power.rpc.h>
#include <settings/registry.h>
#include <settings/store.h>
#include <spawn.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char **environ;

// The SSH server, which the build machine logs in to when the suite asks its HTTP fixture to: what
// tools/sshlogin.py does for each request here. The suite cannot answer the Policy service's
// sheets, so it writes what they would keep. See services/ssh.md#testing.
namespace desktop::ssh_test {
namespace {

// Remote Login as the Policy service keeps it.
constexpr const char *kFile = "/User/State/Policy/RemoteLogin.json";

// A key nobody holds the other half of, which the suite gives less access to so that the Policy
// service, whose file it wrote, has something to hear of.
constexpr const char *kOther =
    "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIAcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcH";

// What zsh prints, as JSON has it, once it reads the line typed at its prompt. A step waits for
// that, or for what the line typed does not hold itself, since a terminal echoes what is typed too
// early.
const std::string kPrompt = R"(\u001b[?2004h)";

struct Answer {
  int status = -1;
  std::string text;
};

// What a program here prints, given `input`.
Answer run(const std::vector<std::string> &command, const std::string &input = {}) {
  std::vector<char *> words;
  for (const auto &word : command) {
    words.push_back(const_cast<char *>(word.c_str()));
  }
  words.push_back(nullptr);
  int in[2];
  int out[2];
  if (pipe(in) || pipe(out)) {
    return {};
  }
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_adddup2(&actions, in[0], STDIN_FILENO);
  posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
  posix_spawn_file_actions_adddup2(&actions, out[1], STDERR_FILENO);
  pid_t child = 0;
  auto error = posix_spawnp(&child, words[0], &actions, nullptr, words.data(), environ);
  posix_spawn_file_actions_destroy(&actions);
  ::close(in[0]);
  ::close(out[1]);
  Answer answer;
  if (!error) {
    (void)!write(in[1], input.data(), input.size());
  }
  ::close(in[1]);
  char bytes[4096];
  for (ssize_t count = 0; !error && ((count = read(out[0], bytes, sizeof(bytes))) > 0);) {
    answer.text.append(bytes, static_cast<size_t>(count));
  }
  ::close(out[0]);
  int status = 0;
  if (!error && (waitpid(child, &status, 0) == child) && WIFEXITED(status)) {
    answer.status = WEXITSTATUS(status);
  }
  return answer;
}

// `text` as a JSON string.
std::string inJson(std::string_view text) {
  std::string made = "\"";
  for (auto character : text) {
    if (character == '\n') {
      made += "\\n";
    } else if ((character == '"') || (character == '\\')) {
      made += '\\';
      made += character;
    } else {
      made += character;
    }
  }
  return made + "\"";
}

class Suite {
public:
  explicit Suite(std::string fixture) : fixture_(std::move(fixture)) {}

  int failures = 0;

  void expect(bool good, const char *what, const Answer &answer) {
    if (!good) {
      base::logError("SSH server: %s came to %d: %s", what, answer.status, answer.text.c_str());
      ++failures;
    }
  }

  // Has the build machine log in as `request`, the members of a JSON object, says.
  Answer login(const std::string &request) {
    auto answered = run({"curl", "-sS", "--max-time", "90", "--data-binary", "@-", fixture_},
                        "{" + request + "}");
    auto line = answered.text.find('\n');
    if (answered.status || (line == std::string::npos)) {
      return answered;
    }
    return {atoi(answered.text.c_str()), answered.text.substr(line + 1)};
  }

  Answer command(const std::string &command, const std::string &more = {}) {
    return login(R"("kind": "command", "command": )" + inJson(command) + more);
  }

private:
  std::string fixture_;
};

bool contains(const Answer &answer, std::string_view text) { return answer.text.contains(text); }

// Answers one connection to this computer itself with what it is sent and more, on a port of its
// own.
class Echo {
public:
  Echo() : listening_(socket(AF_INET, SOCK_STREAM, 0)) {
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(at);
    if (!bind(listening_, reinterpret_cast<const sockaddr *>(&at), size) &&
        !listen(listening_, 1) &&
        !getsockname(listening_, reinterpret_cast<sockaddr *>(&at), &size)) {
      port = ntohs(at.sin_port);
    }
    thread_ = std::thread([this] {
      auto client = accept(listening_, nullptr, nullptr);
      std::string text = "heard ";
      char bytes[256];
      for (ssize_t count = 0;
           (client >= 0) && ((count = recv(client, bytes, sizeof(bytes), 0)) > 0);) {
        text.append(bytes, static_cast<size_t>(count));
      }
      (void)send(client, text.data(), text.size(), MSG_NOSIGNAL);
      ::close(client);
    });
  }
  ~Echo() {
    (void)shutdown(listening_, SHUT_RDWR);
    ::close(listening_);
    thread_.join();
  }

  uint16_t port = 0;

private:
  int listening_;
  std::thread thread_;
};

// Whether the SSH server comes to hold the machine awake for `reason`, or for nothing where that is
// empty.
bool holds(std::string_view reason) {
  using namespace std::chrono_literals;
  auto opened = base::openService("power.status");
  if (!opened.ok()) {
    return false;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::PowerStatus::kInterfaceId);
  rpc::PowerStatus::Client power(transport);
  auto until = std::chrono::steady_clock::now() + 10s;
  while (std::chrono::steady_clock::now() < until) {
    auto answer = power.holdersRequest().send().wait();
    if (!answer.ok()) {
      return false;
    }
    std::string held;
    for (auto holder : answer.results().getHolders()) {
      if (std::string_view(holder.getApplication().cStr()) == "SshServer") {
        held = holder.getReason().cStr();
      }
    }
    if (held == reason) {
      return true;
    }
    std::this_thread::sleep_for(50ms);
  }
  return false;
}

bool stayAwake(bool awake) {
  settings::Diagnostic error;
  auto store = settings::domain::open(settings::Roots{}, "system.power", error);
  return store && store->set("awakeForRemoteLogin", settings::Value(awake), error) &&
         store->save(error);
}

bool keep(const std::string &key, bool enabled, bool tunnels, const char *profile,
          bool run = false) {
  std::ofstream out(kFile, std::ios::trunc);
  out << R"({"enabled": )" << (enabled ? "true" : "false") << R"(, "tunnels": )"
      << (tunnels ? "true" : "false") << R"(, "keys": [{"key": ")" << key
      << R"(", "name": "Build machine", "profile": ")" << profile << R"(", "run": )"
      << (run ? "true" : "false") << R"(}, {"key": ")" << kOther
      << R"(", "name": "Other", "profile": "Full access", "run": false}]})";
  return out.good();
}
} // namespace
} // namespace desktop::ssh_test

int useSshServer() {
  using namespace desktop;
  using namespace desktop::ssh_test;
  using namespace std::chrono_literals;

  auto port = base::commandLineOption("nethttp");
  const auto fixture = "http://10.0.2.2:" + port.value_or("") + "/login";
  auto offered = port && !port->empty() ? run({"curl", "-sSf", fixture + "/key"}) : Answer{};
  if (offered.status) {
    base::logInfo("Nothing here can log in; skipping the SSH server's checks.");
    return 0;
  }
  auto key = offered.text.substr(0, offered.text.find(' ', offered.text.find(' ') + 1));
  Suite suite(fixture);

  auto opened = base::openService("policy");
  if (!opened.ok()) {
    base::logError("SSH server: the Policy service could not be opened.");
    return 1;
  }
  base::rpc::Client transport(opened.handles.service.take(), rpc::Policy::kInterfaceId);
  rpc::Policy::Client policy(transport);

  // Has the Policy service hear of what was written, by giving the key nobody uses less access.
  auto heard = [&] {
    auto request = policy.keepRemoteKeyRequest();
    request.setLine(kOther);
    request.setName("Other");
    request.setProfile("Agent");
    return request.send().wait().ok();
  };

  // Follows Remote Login until `done` with it, for at most a while.
  auto follow = [&](auto done) {
    auto until = std::chrono::steady_clock::now() + 20s;
    while (std::chrono::steady_clock::now() < until) {
      auto answer = policy.remoteLoginRequest().send().wait();
      if (!answer.ok()) {
        return false;
      }
      if (done(answer.results().getLogin())) {
        return true;
      }
      std::this_thread::sleep_for(50ms);
    }
    return false;
  };

  (void)mkdir("/User/State", 0700);
  (void)mkdir("/User/State/Policy", 0700);
  std::string fingerprint;
  if (!keep(key, true, false, "Full access", true) || !heard() || !follow([&](auto login) {
        fingerprint = login.getFingerprint().cStr();
        return !fingerprint.empty();
      })) {
    base::logError("SSH server: it did not start.");
    (void)unlink(kFile);
    return 1;
  }

  // Commands: their streams, their status, and the environment they start in.
  auto said = suite.command("cat; print -u2 aside; exit 3", R"(, "input": "over there\n")");
  suite.expect((said.status == 3) && contains(said, "over there") && contains(said, "aside"),
               "a command", said);
  said =
      suite.command("print $HOME $SHELL; print ${SSH_CONNECTION%% *}; print ${TERM:-no terminal}");
  suite.expect(!said.status && contains(said, "/Home /Desktop/Tools/zsh") &&
                   contains(said, "10.0.2.2") && contains(said, "no terminal"),
               "a command's environment", said);
  said = suite.login(R"("kind": "fingerprint")");
  suite.expect(!said.status && contains(said, fingerprint),
               "the key the other computer learned this one by", said);
  said = suite.command("head -c 3000000 /dev/zero | wc -c; cat | wc -c",
                       R"(, "input": ")" + std::string(200000, 'x') + R"(")");
  suite.expect(!said.status && contains(said, "3000000") && contains(said, "200000"),
               "a command with much to read", said);

  // Copying a folder there and back: with rsync and with scp's older protocol, which run the other
  // half of themselves here, and with SFTP.
  const std::string folder = "/User/ssh-suite";
  for (const std::string with : {"rsync", "scp -O", "scp"}) {
    (void)mkdir(folder.c_str(), 0755);
    std::ofstream(folder + "/text", std::ios::trunc) << "copied by " << with;
    said = suite.login(R"("kind": "copy", "path": "/User/ssh-suite", "file": "text", "with": ")" +
                       with + R"(")");
    std::ifstream back(folder + ".back/text");
    const std::string returned(std::istreambuf_iterator<char>(back), {});
    suite.expect((said.status == 127) ||
                     (contains(said, "copied by " + with) && (returned == "copied by " + with)),
                 with.c_str(), said);
    for (const auto &each : {folder, folder + ".back"}) {
      (void)unlink((each + "/text").c_str());
      (void)rmdir(each.c_str());
    }
  }

  // A port forwarded each way: to one only this computer reaches, and from one here to the HTTP
  // fixture there.
  {
    Echo echo;
    said = suite.login(R"("kind": "reach", "input": "over there", "port": )" +
                       std::to_string(echo.port));
    suite.expect(!said.status && contains(said, "heard over there"), "a port here", said);
  }
  said = suite.command("curl -sS http://127.0.0.1:4022/hello", R"(, "back": 4022)");
  suite.expect(!said.status && contains(said, "hello"), "a port there", said);

  // A login shell on a terminal of the other computer's size, which Ctrl-C reaches.
  said = suite.login(
      R"("kind": "terminal", "rows": 31, "columns": 97, "steps": [[")" + kPrompt +
      R"(", "stty size; print $TERM; [[ -o login ]] && print login $((6 * 7))\n"], [")" + kPrompt +
      R"(", "print waiting $((6 * 7)); sleep 100\n"], ["waiting 42", "\u0003"], [")" + kPrompt +
      R"(", "print interrupted $?\n"], [")" + kPrompt + R"(", "exit 5\n"]])");
  suite.expect((said.status == 5) && contains(said, "31 97") && contains(said, "xterm-256color") &&
                   contains(said, "login 42") && contains(said, "interrupted 130"),
               "a shell on a terminal", said);
  said = suite.login(R"("kind": "terminal", "command": "tty; print on a terminal", "steps": [])");
  suite.expect(!said.status && contains(said, "on a terminal"), "a command on a terminal", said);

  // Text UI on a second terminal, since the shell cannot start it with the windows: what the shell
  // had the terminal answer is dropped, as is what was typed as it opened, and the shell goes on
  // when it ends. A slow machine draws the list after typing is no longer dropped, so the word
  // typed has no letter that Text UI acts on.
  said = suite.login(
      R"("kind": "terminal", "steps": [[")" + kPrompt +
      R"(", "print -n '\\e[5;5H\\e[6n'; tui; print back $?\n"], ["Application", "early"], ["", "\u0003", 2], ["back 0", ""], [")" +
      kPrompt + R"(", "exit 4\n"]])");
  suite.expect((said.status == 4) && !contains(said, "early"), "Text UI in a session", said);

  // The same as the command of the login, before anything is typed.
  said = suite.login(
      R"("kind": "terminal", "command": "tui", "steps": [["Application", "\u0003", 1]])");
  suite.expect(!said.status && contains(said, "Application"), "Text UI as a command", said);

  // `run`: a program as itself on the session's terminal, told of its size and of Ctrl-C, whose
  // status is the login's.
  said = suite.login(
      R"("kind": "terminal", "command": "run tui", "steps": [["Application", "\u0003"]])");
  suite.expect(!said.status && contains(said, "Application"), "run", said);
  said = suite.login(
      R"("kind": "terminal", "rows": 31, "columns": 97, "command": "run zsh -c \"stty size; print $TERM; exit 7\"")");
  suite.expect((said.status == 7) && contains(said, "31 97") && contains(said, "xterm-256color"),
               "a command line that run splits", said);
  said = suite.login(
      R"("kind": "terminal", "command": "run zsh -c \"print there; sleep 100\"", "steps": [["there", "\u0003", 1]])");
  suite.expect((said.status == 255) && contains(said, "there\r\n^C"), "interrupting run", said);
  said = suite.login(R"("kind": "terminal", "command": "run nothing-of-the-kind")");
  suite.expect((said.status == 127) && contains(said, "not found"), "running nothing", said);
  said = suite.command("run tui");
  suite.expect((said.status == 1) && contains(said, "needs a terminal"), "run on no terminal",
               said);
  auto less = policy.keepRemoteKeyRequest();
  less.setLine(key);
  less.setName("Build machine");
  less.setProfile("Full access");
  auto taken = less.send().wait().ok();
  said = suite.login(R"("kind": "terminal", "command": "run tui")");
  suite.expect(taken && (said.status == 126) && contains(said, "cannot start system programs"),
               "run by a key that may not", said);

  // A session is listed while it lasts, and ends when it is ended.
  auto none = [](auto login) { return login.getSessions().size() == 0; };
  suite.expect(follow(none), "the sessions so far", said);
  std::thread waiting([&] { said = suite.command("print here; sleep 60"); });
  uint64_t session = 0;
  auto listed = follow([&](auto login) {
    for (auto each : login.getSessions()) {
      session = each.getSession();
      return (std::string_view(each.getName().cStr()) == "Build machine") &&
             (std::string_view(each.getAddress().cStr()) == "10.0.2.2");
    }
    return false;
  });
  auto finish = policy.endRemoteSessionRequest();
  finish.setSession(session);
  auto ended = finish.send().wait().ok();
  waiting.join();
  suite.expect(listed && ended && (said.status == 255), "ending a session", said);
  suite.expect(follow(none), "a session that ended", said);

  // The machine stays awake for others to log in to while it is plugged in, as one without a
  // battery is, or where the person does not want that, for as long as a session is used.
  suite.expect(holds("other computers can log in"), "staying awake", {});
  suite.expect(stayAwake(false) && holds(""), "not staying awake", {});
  std::thread using_([&] { said = suite.command("sleep 3"); });
  suite.expect(holds("used from another computer"), "staying awake for a session", {});
  using_.join();
  suite.expect(holds(""), "not staying awake after a session", said);
  (void)stayAwake(true);

  // Under a narrower profile, which may not write in the home folder.
  (void)keep(key, true, false, "Agent");
  said = suite.command("print confined; print no > /Home/confined || print refused");
  suite.expect(contains(said, "confined") && contains(said, "refused") &&
                   access("/Home/confined", F_OK),
               "a session under a profile", said);

  // This computer may not log in to itself, by any address.
  for (const char *address : {"127.0.0.1", "10.0.2.15"}) {
    said = run({"ssh", "-n", "-F", "none", "-o", "BatchMode=yes", "-o", "StrictHostKeyChecking=no",
                "-o", "UserKnownHostsFile=/dev/null", address, "print in"});
    suite.expect((said.status == 255) && !contains(said, "Permission denied"), address, said);
  }

  // Another key waits for the person while a computer is being added, and is refused when that is
  // called off.
  {
    policy_test::PolicyCall adding(policy_test::addComputer);
    suite.expect(policy_test::comesToAsk(policy, true), "adding a computer", {});
    std::thread offering([&] { said = suite.command("print in", R"(, "key": "stranger")"); });
    auto asked = policy_test::comesToAsk(policy, false);
    adding.withdraw();
    offering.join();
    suite.expect(asked && (said.status == 255) && contains(said, "Permission denied") &&
                     contains(said, "Allow this login"),
                 "a stranger while a computer is added", said);
  }

  // Another key is refused, as is this one where only VPNs may log in, once the server hears so,
  // and then once Remote Login is off.
  said = suite.command("print in", R"(, "key": "stranger")");
  suite.expect((said.status == 255) && contains(said, "Permission denied"), "a stranger", said);
  auto refused = [&](const char *what) {
    auto until = std::chrono::steady_clock::now() + 20s;
    do {
      said = suite.command("print in");
    } while (!said.status && (std::chrono::steady_clock::now() < until));
    suite.expect(said.status == 255, what, said);
  };
  auto limit = policy.limitRemoteLoginRequest();
  limit.setTunnels(true);
  (void)limit.send().wait();
  refused("logging in where only VPNs may");
  auto enable = policy.enableRemoteLoginRequest();
  enable.setEnabled(false);
  (void)enable.send().wait();
  refused("logging in with Remote Login off");
  (void)unlink(kFile);
  return suite.failures;
}
