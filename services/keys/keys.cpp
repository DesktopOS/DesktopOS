/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The key agent
 *   Desktop Key Agent
 **********************************************************/
#include "agent.h"
#include "keeper.h"

#include <algorithm>
#include <applications/identity.h>
#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/rpc/server.h>
#include <base/system/channel.h>
#include <base/system/object.h>
#include <ctime>
#include <keys.rpc.h>
#include <memory>
#include <optional>
#include <service_registry.rpc.h>
#include <smb/crypto.h>
#include <smb/ntlm.h>
#include <string>
#include <unistd.h>
#include <vector>

// Keeps the person's keys and uses them for programs, which never hold the keys themselves: the
// ssh-agent protocol on /dev/ssh-agent, and the Keys interface for the rest. See services/keys.md.
namespace desktop::keys {
namespace {

// The facet a connection asks for to speak the ssh-agent protocol (ServiceRegistry.open), as the C
// library does for /dev/ssh-agent.
constexpr std::string_view kAgentFacet = "ssh-agent";

// The most a channel message holds, and so the most read or written at once.
constexpr size_t kLongestPiece = 64 * 1024;
constexpr size_t kMostHandles = 64;

uint32_t lengthAt(const Bytes &bytes) {
  return (uint32_t{bytes[0]} << 24) | (uint32_t{bytes[1]} << 16) | (uint32_t{bytes[2]} << 8) |
         uint32_t{bytes[3]};
}

// Writes `answer` after its length, waiting for room as the caller reads. False once the caller is
// gone.
base::Async<bool> send(base::Executor &executor, const base::Channel &channel,
                       const Bytes &answer) {
  Writer frame;
  frame.string(answer);
  size_t at = 0;
  while (at < frame.bytes.size()) {
    auto piece = std::min(kLongestPiece, frame.bytes.size() - at);
    auto status = base::channelWrite(channel.handle(), frame.bytes.data() + at, piece, nullptr, 0);
    if (status == SystemCallError::kNotReady) {
      base::Awaitable room(executor, channel.handle(), kSignalWritable | kSignalPeerClosed);
      if (co_await room != SystemCallError::kSuccess) {
        co_return false;
      }
      continue;
    }
    if (status != SystemCallError::kSuccess) {
      co_return false;
    }
    at += piece;
  }
  co_return true;
}

// One program's connection to /dev/ssh-agent: the bytes of a stream socket, which hold messages
// each after its length, answered in turn until the program closes its end, shuts it down for
// writing or sends something too long to be a message.
base::Task serveAgent(base::Executor &executor, Agent &agent, base::Channel channel,
                      Caller caller) {
  base::Watch watch(executor, channel.handle());
  Bytes pending;
  Bytes buffer(kLongestPiece);
  for (auto ended = false; !ended;) {
    for (;;) {
      size_t size = buffer.size();
      HandleInfo handles[kMostHandles] = {};
      size_t count = kMostHandles;
      auto status = base::channelRead(channel.handle(), buffer.data(), &size, handles, &count);
      if (status == SystemCallError::kNotReady) {
        break;
      }
      if (status != SystemCallError::kSuccess) {
        ended = true;
        break;
      }
      // Descriptors passed to the agent are of no use to it.
      for (size_t index = 0; index < count; ++index) {
        base::handleClose(handles[index].handle);
      }
      // A message with nothing in it is a shutdown's mark: nothing more will be asked.
      if ((size == 0) && (count == 0)) {
        ended = true;
        break;
      }
      pending.insert(pending.end(), buffer.begin(), buffer.begin() + static_cast<ptrdiff_t>(size));
    }

    while (pending.size() >= 4) {
      auto length = lengthAt(pending);
      if ((length == 0) || (length > kLongestMessage)) {
        base::logInfo("%s sent the agent something that is not a message.",
                      caller.application.c_str());
        ended = true;
        break;
      }
      if (pending.size() < 4 + size_t{length}) {
        break;
      }
      auto end = pending.begin() + 4 + static_cast<ptrdiff_t>(length);
      Bytes message(pending.begin() + 4, end);
      pending.erase(pending.begin(), end);
      auto answer = co_await agent.answer(caller, message);
      std::fill(message.begin(), message.end(), 0);
      auto sent = co_await send(executor, channel, answer);
      std::fill(answer.begin(), answer.end(), 0);
      if (!sent) {
        ended = true;
        break;
      }
    }

    if (!ended && (co_await watch != SystemCallError::kSuccess)) {
      ended = true;
    }
  }
  std::fill(pending.begin(), pending.end(), 0);
  std::fill(buffer.begin(), buffer.end(), 0);
}

::KeyType typeOf(KeyType type) {
  switch (type) {
  case KeyType::kEd25519:
    return ::KeyType::ED25519;
  case KeyType::kEcdsaP256:
    return ::KeyType::ECDSA_P256;
  case KeyType::kEcdsaP384:
    return ::KeyType::ECDSA_P384;
  case KeyType::kEcdsaP521:
    return ::KeyType::ECDSA_P521;
  case KeyType::kRsa:
    break;
  }
  return ::KeyType::RSA;
}

std::optional<KeyType> typeOf(::KeyType type) {
  switch (type) {
  case ::KeyType::ED25519:
    return KeyType::kEd25519;
  case ::KeyType::ECDSA_P256:
    return KeyType::kEcdsaP256;
  case ::KeyType::ECDSA_P384:
    return KeyType::kEcdsaP384;
  case ::KeyType::ECDSA_P521:
    return KeyType::kEcdsaP521;
  case ::KeyType::RSA:
    return KeyType::kRsa;
  }
  return std::nullopt;
}

void describe(::PublicKey::Builder out, const Keeper::Held &held) {
  out.setName(held.record.name.c_str());
  out.setType(typeOf(held.key->type()));
  out.setBits(held.key->bits());
  out.setLine(held.key->publicLine(held.record.name).c_str());
  out.setFingerprint(held.key->fingerprint().c_str());
  out.setAdded(held.record.added);
  out.setExpires(held.record.expires);
  out.setConfirm(held.record.confirm);
}

// A login as a request names it.
template <typename Params> KeptPassword loginOf(Params params) {
  return {params.getProtocol().cStr(), params.getHost().cStr(), params.getPath().cStr(),
          params.getUsername().cStr()};
}

// How a login is named to the Policy service: by its URL, which identifies it, and by its user name
// and host, which the person knows it by.
std::string loginKey(const KeptPassword &login) {
  return "password:" + login.protocol + "://" + login.username + "@" + login.host +
         (login.path.empty() ? "" : "/" + login.path);
}
std::string loginName(const KeptPassword &login) { return login.username + " at " + login.host; }

// NTLMv2's answer to a challenge with `password`, for Keys.ntlm. The response is dated with the
// challenge's timestamp when it has one, and the LMv2 response is then left as zeros, as
// [MS-NLMP] 3.1.5.1.2 has a client do.
struct NtlmAnswer {
  std::string user;
  std::string domain;
  smb::Responses responses;
};
bool answerChallenge(const KeptPassword &login, std::span<const uint8_t> serverChallenge,
                     std::span<const uint8_t> targetInfo, NtlmAnswer &into) {
  into.user = login.username;
  into.domain.clear();
  auto backslash = into.user.find('\\');
  if (backslash != std::string::npos) {
    into.domain = into.user.substr(0, backslash);
    into.user.erase(0, backslash + 1);
  }

  uint8_t challenge[8];
  uint8_t client[8];
  uint8_t ntowf[16];
  if ((serverChallenge.size() != sizeof(challenge)) || getentropy(client, sizeof(client)) ||
      !smb::ntowfv2(login.password, into.user, into.domain, ntowf)) {
    return false;
  }
  std::ranges::copy(serverChallenge, challenge);
  std::span<const uint8_t> stamp;
  auto dated = smb::ntlm::find(targetInfo, smb::ntlm::Av::kTimestamp, stamp) && (stamp.size() == 8);
  auto time = dated ? smb::load64(stamp.data())
                    : smb::ntlm::fileTime(static_cast<uint64_t>(std::time(nullptr)));
  auto blob = smb::ntlm::clientBlob(time, client, targetInfo);
  if (!smb::respond(ntowf, challenge, client, blob, into.responses)) {
    return false;
  }
  if (dated) {
    std::ranges::fill(into.responses.lm, uint8_t{0});
  }
  return true;
}

// One caller's connection to the Keys interface.
class Connection final : public rpc::Keys::Service {
public:
  Connection(base::Executor &executor, Keeper &keeper, Caller caller)
      : executor_(executor), keeper_(keeper), caller_(std::move(caller)) {}

  base::rpc::Handled list(ListContext context) override {
    std::vector<const Keeper::Held *> shown;
    for (const auto &held : keeper_.keys()) {
      if (caller_.mayManage() || caller_.maySign(held.record.name)) {
        shown.push_back(&held);
      }
    }
    auto list = context.results().initKeys(static_cast<unsigned>(shown.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      describe(list[index], *shown[index]);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled generate(GenerateContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    auto params = context.params();
    auto type = typeOf(params.getType());
    if (!type) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    auto bits = params.getBits() ? params.getBits() : 3072;
    const Keeper::Held *made = nullptr;
    auto status = keeper_.generate(params.getName().cStr(), *type, bits, made);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    base::logInfo("%s made the key %s.", caller_.application.c_str(), made->record.name.c_str());
    describe(context.results().initKey(), *made);
    context.reply();
    co_return;
  }

  base::rpc::Handled remove(RemoveContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    if (!keeper_.remove(context.params().getName().cStr())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    base::logInfo("%s removed the key %s.", caller_.application.c_str(),
                  context.params().getName().cStr());
    context.reply();
    co_return;
  }

  base::rpc::Handled rename(RenameContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    auto status =
        keeper_.rename(context.params().getName().cStr(), context.params().getTo().cStr());
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled password(PasswordContext context) override {
    auto request = loginOf(context.params());
    if (!caller_.mayUsePassword(request.host)) {
      base::logInfo("%s asked for a password for %s, which it may not have.",
                    caller_.application.c_str(), request.host.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    const auto *login = keeper_.password(request);
    if (!login) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    // A confined caller's first use of a login asks the person; the passwords may change meanwhile,
    // so the login is found again after.
    if (!caller_.sandbox.empty()) {
      auto asked = *login;
      if (!co_await consent(executor_, caller_, loginKey(asked), loginName(asked), false)) {
        base::logInfo("%s was not allowed the password for %s.", caller_.application.c_str(),
                      loginName(asked).c_str());
        context.fail(SystemCallError::kAccessDenied);
        co_return;
      }
      login = keeper_.password(request);
      if (!login || !login->same(asked)) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    }
    base::logDebug("%s was given the password for %s.", caller_.application.c_str(),
                   loginName(*login).c_str());
    context.results().setUsername(login->username.c_str());
    context.results().setPassword(login->password.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled ntlm(NtlmContext context) override {
    auto params = context.params();
    KeptPassword request{"smb", params.getHost().cStr(), "", params.getUsername().cStr()};
    if (!caller_.mayUseNtlm(request.host)) {
      base::logInfo("%s asked to log on to %s, which it may not.", caller_.application.c_str(),
                    request.host.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    const auto *login = keeper_.password(request);
    if (!login) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    // A confined caller is asked about as for being given the password, since what it logs on
    // with is the same login.
    if (!caller_.sandbox.empty()) {
      auto asked = *login;
      if (!co_await consent(executor_, caller_, loginKey(asked), loginName(asked), false)) {
        context.fail(SystemCallError::kAccessDenied);
        co_return;
      }
      login = keeper_.password(request);
      if (!login || !login->same(asked)) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    }
    NtlmAnswer answer;
    auto challenge = params.getServerChallenge();
    auto info = params.getTargetInfo();
    if (!answerChallenge(*login, {challenge.begin(), challenge.size()}, {info.begin(), info.size()},
                         answer)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    base::logDebug("%s logged on as %s.", caller_.application.c_str(), loginName(*login).c_str());
    auto results = context.results();
    results.setUsername(answer.user.c_str());
    results.setDomain(answer.domain.c_str());
    auto &responses = answer.responses;
    results.setNtResponse(capnp::Data::Reader(responses.nt.data(), responses.nt.size()));
    results.setLmResponse(capnp::Data::Reader(responses.lm.data(), responses.lm.size()));
    results.setSessionKey(
        capnp::Data::Reader(responses.sessionBaseKey, sizeof(responses.sessionBaseKey)));
    context.reply();
    co_return;
  }

  base::rpc::Handled keepPassword(KeepPasswordContext context) override {
    auto login = loginOf(context.params());
    login.password = context.params().getPassword().cStr();
    login.added = static_cast<int64_t>(std::time(nullptr));
    if (login.password.empty() || !checkLogin(login)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    // Without keys:manage, only a login not kept yet, as Git's helper keeps what a person typed:
    // replacing one would let a program change what others are given.
    auto kept = std::ranges::any_of(keeper_.passwords(),
                                    [&](const KeptPassword &held) { return held.same(login); });
    if (!caller_.mayManage() && (kept || !caller_.mayUsePassword(login.host))) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto name = loginName(login);
    if (!keeper_.keepPassword(std::move(login))) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    base::logInfo("%s kept the password for %s.", caller_.application.c_str(), name.c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetPassword(ForgetPasswordContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    auto login = loginOf(context.params());
    if (!keeper_.forgetPassword(login)) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    base::logInfo("%s forgot the password for %s.", caller_.application.c_str(),
                  loginName(login).c_str());
    context.reply();
    co_return;
  }

  base::rpc::Handled logins(LoginsContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    const auto &passwords = keeper_.passwords();
    auto list = context.results().initLogins(static_cast<unsigned>(passwords.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list[index].setProtocol(passwords[index].protocol.c_str());
      list[index].setHost(passwords[index].host.c_str());
      list[index].setPath(passwords[index].path.c_str());
      list[index].setUsername(passwords[index].username.c_str());
      list[index].setAdded(passwords[index].added);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled wirelessKeys(WirelessKeysContext context) override {
    if (!mayUseWireless(context)) {
      co_return;
    }
    const auto &networks = keeper_.wirelessKeys();
    auto list = context.results().initKeys(static_cast<unsigned>(networks.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list[index].setSsid(
          capnp::Data::Reader(networks[index].ssid.data(), networks[index].ssid.size()));
      list[index].setKey(
          capnp::Data::Reader(networks[index].key.data(), networks[index].key.size()));
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled keepWirelessKey(KeepWirelessKeyContext context) override {
    if (!mayUseWireless(context)) {
      co_return;
    }
    auto ssid = context.params().getSsid();
    auto key = context.params().getKey();
    KeptWirelessKey network{{ssid.begin(), ssid.end()},
                            {key.begin(), key.end()},
                            static_cast<int64_t>(std::time(nullptr))};
    if (!keeper_.keepWirelessKey(std::move(network))) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetWirelessKey(ForgetWirelessKeyContext context) override {
    if (!mayUseWireless(context)) {
      co_return;
    }
    auto ssid = context.params().getSsid();
    if (!keeper_.forgetWirelessKey({ssid.begin(), ssid.end()})) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled bluetoothBonds(BluetoothBondsContext context) override {
    if (!mayUseBluetooth(context)) {
      co_return;
    }
    const auto &bonds = keeper_.bluetoothBonds();
    auto list = context.results().initBonds(static_cast<unsigned>(bonds.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      const auto &bond = bonds[index];
      list[index].setController(
          capnp::Data::Reader(bond.controller.data(), bond.controller.size()));
      list[index].setPeer(capnp::Data::Reader(bond.peer.data(), bond.peer.size()));
      list[index].setBond(capnp::Data::Reader(bond.bond.data(), bond.bond.size()));
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled keepBluetoothBond(KeepBluetoothBondContext context) override {
    if (!mayUseBluetooth(context)) {
      co_return;
    }
    auto params = context.params();
    KeptBluetoothBond bond{{params.getController().begin(), params.getController().end()},
                           {params.getPeer().begin(), params.getPeer().end()},
                           {params.getBond().begin(), params.getBond().end()},
                           static_cast<int64_t>(std::time(nullptr))};
    if (!keeper_.keepBluetoothBond(std::move(bond))) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetBluetoothBond(ForgetBluetoothBondContext context) override {
    if (!mayUseBluetooth(context)) {
      co_return;
    }
    auto params = context.params();
    if (!keeper_.forgetBluetoothBond({params.getController().begin(), params.getController().end()},
                                     {params.getPeer().begin(), params.getPeer().end()})) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled secret(SecretContext context) override {
    std::string name = context.params().getName().cStr();
    if (!caller_.mayHaveSecret(name)) {
      base::logInfo("%s asked for its secret %s, which it may not have.",
                    caller_.application.c_str(), name.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    // Only what has an identity of its own keeps one: a program anywhere else is whatever was last
    // written at its path.
    if (!applications::keptFor(caller_.application)) {
      base::logInfo("%s asked for a secret, but none is kept for a program that is not installed.",
                    caller_.application.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    const KeptSecret *found = nullptr;
    auto status = keeper_.secret(caller_.application, name, found);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    context.results().setSecret(capnp::Data::Reader(found->secret.data(), found->secret.size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled secrets(SecretsContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    const auto &kept = keeper_.secrets();
    auto list = context.results().initSecrets(static_cast<unsigned>(kept.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      list[index].setApplication(kept[index].application.c_str());
      list[index].setName(kept[index].name.c_str());
      list[index].setAdded(kept[index].added);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetSecret(ForgetSecretContext context) override {
    if (!mayManage(context)) {
      co_return;
    }
    auto params = context.params();
    if (!keeper_.forgetSecret(params.getApplication().cStr(), params.getName().cStr())) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    base::logInfo("%s forgot the secret %s of %s.", caller_.application.c_str(),
                  params.getName().cStr(), params.getApplication().cStr());
    context.reply();
    co_return;
  }

private:
  // Whether the caller was given keys:wireless, failing the call if not.
  template <typename Context> bool mayUseWireless(Context &context) {
    if (!caller_.mayUseWireless()) {
      base::logWarning("%s asked for the Wi-Fi networks' keys without keys:wireless.",
                       caller_.application.c_str());
      context.fail(SystemCallError::kAccessDenied);
      return false;
    }
    return true;
  }

  // Whether the caller was given keys:bluetooth, failing the call if not.
  template <typename Context> bool mayUseBluetooth(Context &context) {
    if (!caller_.mayUseBluetooth()) {
      base::logWarning("%s asked for the Bluetooth bonds without keys:bluetooth.",
                       caller_.application.c_str());
      context.fail(SystemCallError::kAccessDenied);
      return false;
    }
    return true;
  }

  // Whether the caller was given keys:manage, failing the call if not.
  template <typename Context> bool mayManage(Context &context) {
    if (!caller_.mayManage()) {
      base::logInfo("%s asked to change the keys without keys:manage.",
                    caller_.application.c_str());
      context.fail(SystemCallError::kAccessDenied);
      return false;
    }
    return true;
  }

  base::Executor &executor_;
  Keeper &keeper_;
  const Caller caller_;
};

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Keeper &keeper, Agent &agent)
      : executor_(executor), keeper_(keeper), agent_(agent) {}

  base::rpc::Handled connect(ConnectContext context) override {
    std::erase_if(callers_, [](const Served &served) {
      return served.server->finished() && served.server->idle();
    });

    auto params = context.params();
    Caller caller{params.getApplication().cStr(), params.getSandbox().cStr(), {}};
    for (auto scope : params.getScopes()) {
      caller.scopes.emplace_back(scope.cStr());
    }

    std::string_view facet = params.getFacet().cStr();
    if (facet == kAgentFacet) {
      executor_.spawn(
          serveAgent(executor_, agent_, context.paramHandles.client.take(), std::move(caller)));
      context.reply();
      co_return;
    }
    if (!facet.empty()) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }

    Served served;
    served.connection = std::make_unique<Connection>(executor_, keeper_, std::move(caller));
    served.server = std::make_unique<rpc::Keys::Server>(
        executor_, context.paramHandles.client.take(), *served.connection);
    served.server->start();
    callers_.push_back(std::move(served));
    context.reply();
    co_return;
  }

private:
  // The server is declared after what it answers through, so it is destroyed first.
  struct Served {
    std::unique_ptr<Connection> connection;
    std::unique_ptr<rpc::Keys::Server> server;
  };

  base::Executor &executor_;
  Keeper &keeper_;
  Agent &agent_;
  std::vector<Served> callers_;
};
} // namespace
} // namespace desktop::keys

int main(int, char *[], char *[]) {
  auto provider = desktop::base::providerChannel();
  auto bootstrap = desktop::base::bootstrapChannel();

  if (!provider.isValid() || !bootstrap.isValid()) {
    desktop::base::logWarning("Not started as a service.");
    return 1;
  }

  desktop::base::Executor executor;
  if (!executor.valid()) {
    desktop::base::logWarning("Could not create an executor.");
    return 1;
  }

  try {
    desktop::keys::Keeper keeper;
    keeper.load();
    desktop::keys::Agent agent(executor, keeper);
    desktop::keys::ProviderImplementation provided(executor, keeper, agent);
    desktop::rpc::Provider::Server server(executor, desktop::base::Channel(provider), provided);
    server.start();

    executor.run();
  } catch (const std::exception &thrown) {
    desktop::base::logError("The key agent stopped: %s.", thrown.what());
    return 1;
  }

  desktop::base::logError("Executor returned unexpectedly.");
  return 1;
}
