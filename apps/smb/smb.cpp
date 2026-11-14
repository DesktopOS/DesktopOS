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
#include <errno.h>
#include <keys.rpc.h>
#include <smb/client.h>
#include <smb/url.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <string_view>
#include <time.h>
#include <vector>

// Lists a server's shares and a share's directories, and copies a file out of one, logging on
// with a login the key agent keeps and computes NTLMv2 with, so the password is never this
// program's. See services/smb-proposal.md.
namespace {
using namespace desktop;

int usage(int status) {
  auto *output = status ? stderr : stdout;
  fprintf(output,
          "usage: smb shares smb://[USER@]HOST[:PORT]\n"
          "       smb ls [--encrypt] smb://[USER@]HOST[:PORT]/SHARE[/PATH]\n"
          "       smb get [--encrypt] smb://[USER@]HOST[:PORT]/SHARE/PATH [FILE]\n"
          "       smb info [--encrypt] smb://[USER@]HOST[:PORT][/SHARE]\n"
          "  Speaks SMB 3.1.1 to a server, signing everything and encrypting where the\n"
          "  server or share asks, or with --encrypt, always. The login is the one the key\n"
          "  agent keeps for the host and user: keys keep-password smb://USER@HOST. A user\n"
          "  of a domain is DOMAIN;USER in the URL. get writes to standard output without a\n"
          "  FILE.\n");
  return status;
}

// Logs on with the key agent's answer to the server's challenge.
class AgentLogin final : public smb::Authenticator {
public:
  AgentLogin(rpc::Keys::Client &keys, std::string host, std::string user)
      : keys_(keys), host_(std::move(host)), user_(std::move(user)) {}

  base::Async<smb::Status> answer(const smb::ntlm::Challenge &challenge,
                                  smb::Login &into) override {
    auto request = keys_.ntlmRequest();
    request.setHost(host_.c_str());
    request.setUsername(user_.c_str());
    request.setServerChallenge(capnp::Data::Reader(challenge.serverChallenge, 8));
    request.setTargetInfo(
        capnp::Data::Reader(challenge.targetInfo.data(), challenge.targetInfo.size()));
    auto answered = co_await request.send();
    if (!answered.ok()) {
      switch (answered.status()) {
      case SystemCallError::kNotFound:
        co_return smb::kNoPassword;
      case SystemCallError::kAccessDenied:
        co_return smb::kAccessDenied;
      default:
        co_return smb::kLogonFailure;
      }
    }
    auto results = answered.results();
    into.user = results.getUsername().cStr();
    into.domain = results.getDomain().cStr();
    auto bytes = [](capnp::Data::Reader data) { return smb::Bytes(data.begin(), data.end()); };
    into.ntResponse = bytes(results.getNtResponse());
    into.lmResponse = bytes(results.getLmResponse());
    into.sessionKey = bytes(results.getSessionKey());
    co_return smb::kSuccess;
  }

private:
  rpc::Keys::Client &keys_;
  std::string host_;
  std::string user_;
};

void report(const char *doing, const std::string &what, smb::Status status) {
  auto *described = smb::describe(status);
  if (described) {
    fprintf(stderr, "smb: %s %s failed: %s.\n", doing, what.c_str(), described);
  } else {
    fprintf(stderr, "smb: %s %s failed (NTSTATUS 0x%08x).\n", doing, what.c_str(),
            static_cast<unsigned>(status));
  }
}

struct Command {
  std::string verb;
  smb::Location location;
  bool encrypt = false;
  std::string file;
};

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
  AgentLogin login(keys, location.loginHost(), location.loginUser());
  std::shared_ptr<smb::Session> session;
  if (auto status = co_await connection->logon(login, session)) {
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
    if ((argument == "--encrypt") && (command.verb != "shares")) {
      command.encrypt = true;
    } else {
      operands.push_back(argument);
    }
  }
  auto files = (command.verb == "get") ? 2u : 1u;
  if (operands.empty() || (operands.size() > files) || !smb::parse(operands[0], command.location)) {
    return usage(1);
  }
  auto needsShare = (command.verb == "ls") || (command.verb == "get");
  if ((command.verb != "shares") && (command.verb != "info") && !needsShare) {
    return usage(1);
  }
  if ((needsShare && command.location.share.empty()) ||
      ((command.verb == "get") && command.location.path.empty())) {
    return usage(1);
  }
  if (operands.size() == 2) {
    command.file = operands[1];
  }

  desktop::base::Executor executor;
  int result = 1;
  auto task = [&]() -> desktop::base::Task {
    result = co_await run(executor, std::move(command));
    executor.stop();
  };
  executor.spawn(task());
  executor.run();
  executor.drain();
  return result;
}
