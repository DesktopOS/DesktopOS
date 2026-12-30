/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   smb: shares on other machines from the command line
 *   Desktop Application
 **********************************************************/
#include <algorithm>
#include <base/executor.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <chrono>
#include <errno.h>
#include <keys.rpc.h>
#include <memory>
#include <smb/agent.h>
#include <smb/client.h>
#include <smb/url.h>
#include <smbfs.rpc.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <string_view>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <vector>

// Lists a server's shares and a share's directories, and copies a file out of one, logging on
// with a login the key agent keeps and computes NTLMv2 with, so the password is never this
// program's; and has SmbFs mount shares under /Volumes and unmount them. See services/smb.md.
namespace {
using namespace desktop;

int usage(int status) {
  auto *output = status ? stderr : stdout;
  fprintf(output,
          "usage: smb connect [--encrypt] [--save] smb://[USER@]HOST[:PORT]/SHARE\n"
          "       smb disconnect /Volumes/NAME\n"
          "       smb logon [--remember] smb://USER@HOST[:PORT]\n"
          "       smb mounts\n"
          "       smb servers\n"
          "       smb shares smb://[USER@]HOST[:PORT]\n"
          "       smb info smb://[USER@]HOST[:PORT][/SHARE]\n"
          "       smb ls [--encrypt] smb://[USER@]HOST[:PORT]/SHARE[/PATH]\n"
          "       smb get [--encrypt] smb://[USER@]HOST[:PORT]/SHARE/PATH [FILE]\n"
          "  An SMB 3.1.1 client. Everything is signed, and encrypted where the server or\n"
          "  share requires it, or always with --encrypt.\n"
          "  connect     mount a share under /Volumes and print where; --save connects it\n"
          "              again at startup\n"
          "  disconnect  unmount a share\n"
          "  logon       log on with a password read from standard input, and keep it for\n"
          "              this session, or with --remember, for good\n"
          "  mounts      list the mounted shares\n"
          "  servers     list the servers found on the local network\n"
          "  shares      list a server's shares\n"
          "  info        show what was negotiated with the server\n"
          "  ls          list a directory\n"
          "  get         write a file to FILE, or to standard output\n"
          "  The password is the one the key agent keeps for the user and host, from logon\n"
          "  or \"keys keep-password smb://USER@HOST\". A domain's user is DOMAIN;USER.\n");
  return status;
}

void report(const char *doing, const std::string &what, smb::Status status) {
  auto *described = smb::describe(status);
  if (described) {
    fprintf(stderr, "smb: %s %s failed: %s.\n", doing, what.c_str(), described);
  } else {
    fprintf(stderr, "smb: %s %s failed (NTSTATUS 0x%08x).\n", doing, what.c_str(),
            static_cast<unsigned>(status));
  }
}

// Says why a login failed, and how to keep one when the key agent has none.
void reportLogon(const smb::Location &location, smb::Status status) {
  if (status == smb::kNoPassword) {
    auto url = "smb://" + (location.user.empty() ? std::string("USER") : location.loginUser()) +
               "@" + location.loginHost();
    fprintf(stderr,
            "smb: the key agent keeps no password for %s.\n"
            "Keep one with: keys keep-password %s\n",
            url.c_str(), url.c_str());
  } else {
    report("logging on to", location.loginHost(), status);
  }
}

struct Command {
  std::string verb;
  smb::Location location;
  std::string url;
  bool encrypt = false;
  bool remember = false;
  bool save = false;
  std::string file;
};

// Reads one line from standard input, with echo off while a terminal is reading it.
std::string readPassword(const smb::Location &location) {
  termios saved{};
  auto terminal = isatty(STDIN_FILENO) && !tcgetattr(STDIN_FILENO, &saved);
  if (terminal) {
    fprintf(stderr, "Password for %s at %s: ", location.loginUser().c_str(),
            location.loginHost().c_str());
    auto quiet = saved;
    quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet);
  }
  std::string password;
  for (int character = 0; ((character = getchar()) != EOF) && (character != '\n');) {
    password += static_cast<char>(character);
  }
  if (terminal) {
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
    fprintf(stderr, "\n");
  }
  if (!password.empty() && (password.back() == '\r')) {
    password.pop_back();
  }
  return password;
}

// How long the local network's servers are given to answer.
constexpr auto kSeek = std::chrono::seconds(2);

base::Task closeAfter(base::Executor &executor, std::shared_ptr<base::Timer> timer,
                      base::rpc::Client &transport) {
  timer->setAfter(kSeek);
  if (co_await base::Awaitable(executor, timer->handle()) == SystemCallError::kSuccess) {
    transport.close();
  }
}

base::Async<int> listServers(base::Executor &executor, base::rpc::Client &transport,
                             rpc::Shares::Client &shares) {
  // Everything found until the connection is closed, which ends the last wait.
  auto timer = std::make_shared<base::Timer>(base::Timer::create());
  executor.spawn(closeAfter(executor, timer, transport));
  std::vector<std::pair<std::string, std::string>> servers;
  for (uint64_t seen = 0;;) {
    auto request = shares.serversRequest();
    request.setSince(seen);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      if (!seen) {
        fprintf(stderr, "smb: looking for servers failed (%ld).\n",
                static_cast<long>(answered.status()));
        co_return 1;
      }
      break;
    }
    seen = answered.results().getGeneration();
    servers.clear();
    for (auto server : answered.results().getServers()) {
      servers.emplace_back(server.getName().cStr(), server.getAddress().cStr());
    }
  }
  for (const auto &[name, address] : servers) {
    printf("%-24s %s\n", name.c_str(), address.c_str());
  }
  co_return 0;
}

// connect, disconnect, mounts and servers, which SmbFs answers.
base::Async<int> mounting(base::Executor &executor, Command command) {
  auto opened = co_await base::openService(executor, "smb");
  if (!opened.ok()) {
    fprintf(stderr, "smb: opening SmbFs failed (%ld).\n", static_cast<long>(opened.status()));
    co_return 1;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Shares::kInterfaceId);
  rpc::Shares::Client shares(transport);
  transport.start();
  int result = 0;
  if (command.verb == "connect") {
    auto request = shares.connectRequest();
    request.setUrl(command.url.c_str());
    request.setEncrypt(command.encrypt);
    request.setSave(command.save);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      fprintf(stderr, "smb: SmbFs refused to connect %s (%ld).\n", command.url.c_str(),
              static_cast<long>(answered.status()));
      result = 1;
    } else if (auto status = answered.results().getStatus()) {
      reportLogon(command.location, status);
      result = 1;
    } else {
      printf("%s\n", answered.results().getTarget().cStr());
    }
  } else if (command.verb == "logon") {
    auto password = readPassword(command.location);
    auto request = shares.logOnRequest();
    request.setUrl(command.url.c_str());
    request.setPassword(password.c_str());
    request.setRemember(command.remember);
    auto answered = co_await request.send();
    if (!answered.ok()) {
      fprintf(stderr, "smb: %s.\n",
              password.empty() ? "no password was given" : "SmbFs refused to log on");
      result = 1;
    } else if (auto status = answered.results().getStatus()) {
      report("logging on to", command.location.loginHost(), status);
      result = 1;
    }
  } else if (command.verb == "disconnect") {
    auto request = shares.disconnectRequest();
    request.setTarget(command.file.c_str());
    auto answered = co_await request.send();
    if (!answered.ok()) {
      fprintf(stderr, "smb: no share is mounted at %s.\n", command.file.c_str());
      result = 1;
    }
  } else if (command.verb == "servers") {
    result = co_await listServers(executor, transport, shares);
  } else {
    auto answered = co_await shares.connectedRequest().send();
    if (!answered.ok()) {
      fprintf(stderr, "smb: asking SmbFs failed (%ld).\n", static_cast<long>(answered.status()));
      result = 1;
    } else {
      for (auto share : answered.results().getShares()) {
        printf("%s %s%s\n", share.getTarget().cStr(), share.getSource().cStr(),
               share.getEncrypted() ? " (encrypted)" : "");
      }
    }
  }
  transport.stop();
  co_return result;
}

std::string date(uint64_t fileTime) {
  auto seconds = static_cast<time_t>(smb::unixSeconds(fileTime));
  struct tm parts{};
  char text[32] = "";
  if (seconds && localtime_r(&seconds, &parts)) {
    strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &parts);
  }
  return text;
}

base::Async<int> listShares(smb::Session &session, const smb::Location &location) {
  std::vector<smb::Share> shares;
  if (auto status = co_await session.shares(shares)) {
    report("listing the shares of", location.host, status);
    co_return 1;
  }
  std::sort(shares.begin(), shares.end(),
            [](const smb::Share &a, const smb::Share &b) { return a.name < b.name; });
  for (const auto &share : shares) {
    if (share.disk() && !share.special()) {
      printf("%-24s %s\n", share.name.c_str(), share.remark.c_str());
    }
  }
  co_return 0;
}

base::Async<int> listDirectory(smb::Tree &tree, const smb::Location &location) {
  smb::Open open;
  open.path = location.path;
  open.access = smb::kReadData | smb::kReadAttributes | smb::kSynchronize;
  open.options = smb::kDirectoryFile;
  smb::Opened opened;
  if (auto status = co_await tree.create(open, opened)) {
    report("opening", "/" + location.share + "/" + location.path, status);
    co_return 1;
  }
  std::vector<smb::Entry> entries;
  auto status = co_await tree.list(opened.id, entries);
  (void)co_await tree.close(opened.id);
  if (status) {
    report("listing", "/" + location.share + "/" + location.path, status);
    co_return 1;
  }
  std::sort(entries.begin(), entries.end(),
            [](const smb::Entry &a, const smb::Entry &b) { return a.name < b.name; });
  for (const auto &entry : entries) {
    printf("%c%c %12llu %16s %s\n", entry.attributes.directory() ? 'd' : '-',
           (entry.attributes.attributes & smb::kAttributeReadOnly) ? 'r' : 'w',
           static_cast<unsigned long long>(entry.attributes.size),
           date(entry.attributes.written).c_str(), entry.name.c_str());
  }
  co_return 0;
}

base::Async<int> copyOut(smb::Tree &tree, const Command &command) {
  const auto &location = command.location;
  smb::Open open;
  open.path = location.path;
  open.options = smb::kNonDirectoryFile;
  smb::Opened opened;
  if (auto status = co_await tree.create(open, opened)) {
    report("opening", "/" + location.share + "/" + location.path, status);
    co_return 1;
  }
  auto *output = command.file.empty() ? stdout : fopen(command.file.c_str(), "wb");
  if (!output) {
    fprintf(stderr, "smb: cannot write %s: %s.\n", command.file.c_str(), strerror(errno));
    (void)co_await tree.close(opened.id);
    co_return 1;
  }
  auto chunk = std::min<uint32_t>(tree.session()->connection()->maxRead(), 1024 * 1024);
  smb::Status status = smb::kSuccess;
  uint64_t offset = 0;
  for (smb::Bytes data; offset < opened.attributes.size; offset += data.size()) {
    status = co_await tree.read(opened.id, offset, chunk, data);
    if (status || data.empty()) {
      break;
    }
    if (fwrite(data.data(), 1, data.size(), output) != data.size()) {
      fprintf(stderr, "smb: writing %s failed: %s.\n",
              command.file.empty() ? "standard output" : command.file.c_str(), strerror(errno));
      status = smb::kDiskFull;
      break;
    }
  }
  (void)co_await tree.close(opened.id);
  auto closed = command.file.empty() ? fflush(output) : fclose(output);
  if (status == smb::kEndOfFile) {
    status = smb::kSuccess;
  }
  if (status && (status != smb::kDiskFull)) {
    report("reading", "/" + location.share + "/" + location.path, status);
  }
  co_return (status || closed) ? 1 : 0;
}

base::Async<int> run(base::Executor &executor, Command command) {
  const auto &location = command.location;
  auto opened = co_await base::openService(executor, "keys");
  if (!opened.ok()) {
    fprintf(stderr, "smb: opening the key agent failed (%ld).\n",
            static_cast<long>(opened.status()));
    co_return 1;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Keys::kInterfaceId);
  rpc::Keys::Client keys(transport);
  transport.start();

  std::shared_ptr<smb::Connection> connection;
  if (auto status =
          co_await smb::Connection::open(executor, location.host, location.port, connection)) {
    report("connecting to", location.loginHost(), status);
    co_return 1;
  }
  smb::AgentLogin login(keys, location.loginHost(), location.loginUser());
  std::shared_ptr<smb::Session> session;
  if (auto status = co_await connection->logon(login, session)) {
    reportLogon(location, status);
    co_return 1;
  }

  int result = 0;
  if (command.verb == "shares") {
    result = co_await listShares(*session, location);
  } else {
    std::shared_ptr<smb::Tree> tree;
    if (!location.share.empty()) {
      if (auto status = co_await session->connect(location.share, command.encrypt, tree)) {
        report("connecting to the share", location.share, status);
        co_return 1;
      }
    }
    if (command.verb == "info") {
      printf("Server:     %s\n", location.loginHost().c_str());
      printf("Dialect:    3.1.1\n");
      printf("Signing:    %s\n", smb::name(connection->signing()));
      printf("Cipher:     %s\n", smb::name(connection->cipher()));
      printf("Session:    %s\n", session->encrypted() ? "encrypted" : "signed");
      printf("Leases:     %s\n", connection->directoryLeasing() ? "files and directories"
                                 : connection->leasing()        ? "files"
                                                                : "none");
      printf("Largest:    %u read, %u write, %u transaction\n", connection->maxRead(),
             connection->maxWrite(), connection->maxTransact());
      if (tree) {
        printf("Share:      %s, %s, access 0x%08x\n", tree->share().c_str(),
               tree->encrypted() ? "encrypted" : "signed", tree->maximalAccess());
      }
    } else if (command.verb == "ls") {
      result = co_await listDirectory(*tree, location);
    } else {
      result = co_await copyOut(*tree, command);
    }
    if (tree) {
      (void)co_await tree->disconnect();
    }
  }
  (void)co_await session->logoff();
  connection->close();
  transport.stop();
  co_return result;
}
} // namespace

int main(int argc, char *argv[], char *[]) {
  if ((argc < 2) || !strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")) {
    return usage(argc < 2);
  }
  Command command;
  command.verb = argv[1];
  std::vector<std::string_view> operands;
  for (int index = 2; index < argc; ++index) {
    std::string_view argument = argv[index];
    if ((argument == "--encrypt") && (command.verb != "shares") && (command.verb != "logon")) {
      command.encrypt = true;
    } else if ((argument == "--remember") && (command.verb == "logon")) {
      command.remember = true;
    } else if ((argument == "--save") && (command.verb == "connect")) {
      command.save = true;
    } else {
      operands.push_back(argument);
    }
  }

  auto mounts = (command.verb == "connect") || (command.verb == "disconnect") ||
                (command.verb == "mounts") || (command.verb == "servers") ||
                (command.verb == "logon");
  if ((command.verb == "mounts") || (command.verb == "servers")) {
    if (!operands.empty()) {
      return usage(1);
    }
  } else if (command.verb == "disconnect") {
    if (operands.size() != 1) {
      return usage(1);
    }
    command.file = operands[0];
  } else {
    auto files = (command.verb == "get") ? 2u : 1u;
    if (operands.empty() || (operands.size() > files) ||
        !smb::parse(operands[0], command.location)) {
      return usage(1);
    }
    command.url = operands[0];
  }
  auto needsShare =
      (command.verb == "ls") || (command.verb == "get") || (command.verb == "connect");
  if ((command.verb != "shares") && (command.verb != "info") && !needsShare && !mounts) {
    return usage(1);
  }
  if ((needsShare && command.location.share.empty()) ||
      ((command.verb == "get") && command.location.path.empty()) ||
      ((command.verb == "logon") && command.location.user.empty())) {
    return usage(1);
  }
  if (operands.size() == 2) {
    command.file = operands[1];
  }

  desktop::base::Executor executor;
  int result = 1;
  auto task = [&]() -> desktop::base::Task {
    result = mounts ? co_await mounting(executor, std::move(command))
                    : co_await run(executor, std::move(command));
    executor.stop();
  };
  executor.spawn(task());
  executor.run();
  executor.drain();
  return result;
}
