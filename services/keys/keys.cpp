/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The key agent
 *   Desktop Key Agent
 **********************************************************/
#include "agent.h"
#include "applicationkey.h"
#include "keeper.h"

#include <algorithm>
#include <applications/identity.h>
#include <base/channel.h>
#include <base/error.h>
#include <base/executor.h>
#include <base/log.h>
#include <base/process.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <base/rpc/server.h>
#include <base/system/channel.h>
#include <base/system/object.h>
#include <base/timer.h>
#include <chrono>
#include <ctime>
#include <filesystem/name.h>
#include <keys.rpc.h>
#include <lock.rpc.h>
#include <memory>
#include <optional>
#include <service_registry.rpc.h>
#include <smb/crypto.h>
#include <string>
#include <unistd.h>
#include <utility>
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

::ApplicationKeyType applicationTypeOf(ApplicationKeyType type) {
  return (type == ApplicationKeyType::kEd25519) ? ::ApplicationKeyType::ED25519
                                                : ::ApplicationKeyType::X25519;
}

std::optional<ApplicationKeyType> applicationTypeOf(::ApplicationKeyType type) {
  switch (type) {
  case ::ApplicationKeyType::ED25519:
    return ApplicationKeyType::kEd25519;
  case ::ApplicationKeyType::X25519:
    return ApplicationKeyType::kX25519;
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

// One caller's connection to the Keys interface.
class Connection final : public rpc::Keys::Service {
public:
  Connection(base::Executor &executor, Keeper &keeper, Caller caller)
      : executor_(executor), keeper_(keeper), caller_(std::move(caller)) {}

  base::rpc::Handled list(ListContext context) override {
    (void)co_await keeper_.opened();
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
    (void)co_await keeper_.opened();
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
    (void)co_await keeper_.opened();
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
    (void)co_await keeper_.opened();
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
    (void)co_await keeper_.opened();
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
      if (auto status =
              co_await consent(executor_, caller_, loginKey(asked), loginName(asked), false);
          status != SystemCallError::kSuccess) {
        base::logInfo("%s was not allowed the password for %s.", caller_.application.c_str(),
                      loginName(asked).c_str());
        context.fail(status);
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
    (void)co_await keeper_.opened();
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
      if (auto status =
              co_await consent(executor_, caller_, loginKey(asked), loginName(asked), false);
          status != SystemCallError::kSuccess) {
        context.fail(status);
        co_return;
      }
      login = keeper_.password(request);
      if (!login || !login->same(asked)) {
        context.fail(SystemCallError::kNotFound);
        co_return;
      }
    }
    smb::Answer answer;
    auto challenge = params.getServerChallenge();
    auto info = params.getTargetInfo();
    if (!smb::answer(login->password, login->username, {challenge.begin(), challenge.size()},
                     {info.begin(), info.size()}, answer)) {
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
    (void)co_await keeper_.opened();
    auto login = loginOf(context.params());
    login.password = context.params().getPassword().cStr();
    login.added = static_cast<int64_t>(std::time(nullptr));
    if (login.password.empty() || !checkLogin(login)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    // Without keys:manage, only a login not kept yet, as Git's helper keeps what a person typed:
    // replacing one would let a program change what others are given. An SMB login's password is
    // never given to whoever logs on with it, so keys:ntlm may replace one, as SmbFs does with
    // what a person typed once the server accepted it.
    auto session = context.params().getSession();
    const auto &held = session ? keeper_.sessionPasswords() : keeper_.passwords();
    auto kept =
        std::ranges::any_of(held, [&](const KeptPassword &other) { return other.same(login); });
    auto smb = filesystem::sameName(login.protocol, "smb") && caller_.mayKeepNtlm(login.host);
    if (!caller_.mayManage() && !smb && (kept || !caller_.mayUsePassword(login.host))) {
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    auto name = loginName(login);
    if (!keeper_.keepPassword(std::move(login), session)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    base::logInfo("%s kept the password for %s%s.", caller_.application.c_str(), name.c_str(),
                  session ? " for the session" : "");
    context.reply();
    co_return;
  }

  base::rpc::Handled forgetPassword(ForgetPasswordContext context) override {
    (void)co_await keeper_.opened();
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
    (void)co_await keeper_.opened();
    if (!mayManage(context)) {
      co_return;
    }
    const auto &passwords = keeper_.passwords();
    const auto &session = keeper_.sessionPasswords();
    auto list =
        context.results().initLogins(static_cast<unsigned>(passwords.size() + session.size()));
    unsigned index = 0;
    for (const auto *logins : {&passwords, &session}) {
      for (const auto &login : *logins) {
        list[index].setProtocol(login.protocol.c_str());
        list[index].setHost(login.host.c_str());
        list[index].setPath(login.path.c_str());
        list[index].setUsername(login.username.c_str());
        list[index].setAdded(login.added);
        list[index].setSession(logins == &session);
        ++index;
      }
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled wirelessKeys(WirelessKeysContext context) override {
    (void)co_await keeper_.opened();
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
    (void)co_await keeper_.opened();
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
    (void)co_await keeper_.opened();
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
    (void)co_await keeper_.opened();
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
    (void)co_await keeper_.opened();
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
    (void)co_await keeper_.opened();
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
    (void)co_await keeper_.opened();
    std::string name = context.params().getName().cStr();
    if (!caller_.mayHaveSecret(name)) {
      base::logInfo("%s asked for its secret %s, which it may not have.",
                    caller_.application.c_str(), name.c_str());
      context.fail(SystemCallError::kAccessDenied);
      co_return;
    }
    // Only what has an identity of its own keeps one: a program anywhere else is whatever was last
    // written at its path, and the Loader says which is which.
    if (!caller_.kept || !applications::keptFor(caller_.application)) {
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
    (void)co_await keeper_.opened();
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
    (void)co_await keeper_.opened();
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

  base::rpc::Handled makeApplicationKey(MakeApplicationKeyContext context) override {
    (void)co_await keeper_.opened();
    if (!mayHaveKeys(context)) {
      co_return;
    }
    auto params = context.params();
    auto type = applicationTypeOf(params.getType());
    if (!type) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    const KeptApplicationKey *made = nullptr;
    auto status =
        keeper_.makeApplicationKey(caller_.application, *type, params.getLabel().cStr(), made);
    if (status != SystemCallError::kSuccess) {
      context.fail(status);
      co_return;
    }
    base::logInfo("Made the key %s for %s.", made->label.c_str(), made->application.c_str());
    context.results().setKey(capnp::Data::Reader(made->key.data(), made->key.size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled sign(SignContext context) override {
    (void)co_await keeper_.opened();
    if (!mayHaveKeys(context)) {
      co_return;
    }
    auto data = context.params().getData();
    const auto *key = ownKey(context, ApplicationKeyType::kEd25519);
    if (!key) {
      co_return;
    }
    Bytes signature;
    if (!signWith(key->secret, {data.begin(), data.size()}, signature)) {
      context.fail(SystemCallError::kUnexpected);
      co_return;
    }
    context.results().setSignature(capnp::Data::Reader(signature.data(), signature.size()));
    context.reply();
    co_return;
  }

  base::rpc::Handled agree(AgreeContext context) override {
    (void)co_await keeper_.opened();
    if (!mayHaveKeys(context)) {
      co_return;
    }
    auto peer = context.params().getPeer();
    const auto *key = ownKey(context, ApplicationKeyType::kX25519);
    if (!key) {
      co_return;
    }
    Bytes shared;
    if (!agreeWith(key->secret, {peer.begin(), peer.size()}, shared)) {
      context.fail(SystemCallError::kInvalid);
      co_return;
    }
    context.results().setShared(capnp::Data::Reader(shared.data(), shared.size()));
    std::fill(shared.begin(), shared.end(), 0);
    context.reply();
    co_return;
  }

  base::rpc::Handled applicationKeys(ApplicationKeysContext context) override {
    (void)co_await keeper_.opened();
    auto every = caller_.mayManage();
    if (!every && !mayHaveKeys(context)) {
      co_return;
    }
    std::vector<const KeptApplicationKey *> shown;
    for (const auto &key : keeper_.applicationKeys()) {
      if (every || sameApplication(key.application, caller_.application)) {
        shown.push_back(&key);
      }
    }
    auto list = context.results().initKeys(static_cast<unsigned>(shown.size()));
    for (unsigned index = 0; index < list.size(); ++index) {
      const auto &key = *shown[index];
      list[index].setApplication(key.application.c_str());
      list[index].setType(applicationTypeOf(key.type));
      list[index].setLabel(key.label.c_str());
      list[index].setKey(capnp::Data::Reader(key.key.data(), key.key.size()));
      list[index].setAdded(key.added);
    }
    context.reply();
    co_return;
  }

  base::rpc::Handled removeApplicationKey(RemoveApplicationKeyContext context) override {
    (void)co_await keeper_.opened();
    auto params = context.params();
    std::string application = params.getApplication().cStr();
    if (application.empty() ? !mayHaveKeys(context) : !mayManage(context)) {
      co_return;
    }
    if (application.empty()) {
      application = caller_.application;
    }
    if (!keeper_.forgetApplicationKey(application,
                                      {params.getKey().begin(), params.getKey().size()})) {
      context.fail(SystemCallError::kNotFound);
      co_return;
    }
    base::logInfo("%s removed a key of %s.", caller_.application.c_str(), application.c_str());
    context.reply();
    co_return;
  }

private:
  // Whether the caller may have keys of its own, failing the call if not: it was given keys:own,
  // and has an identity of its own, as for a secret.
  template <typename Context> bool mayHaveKeys(Context &context) {
    if (!caller_.mayHaveKeys() || !caller_.kept || !applications::keptFor(caller_.application)) {
      base::logInfo("%s asked for a key of its own, which it may not have.",
                    caller_.application.c_str());
      context.fail(SystemCallError::kAccessDenied);
      return false;
    }
    return true;
  }

  // The caller's application's key the call names, failing the call if it has none or it is of
  // another type than `type`.
  template <typename Context>
  const KeptApplicationKey *ownKey(Context &context, ApplicationKeyType type) {
    auto name = context.params().getKey();
    const auto *key = keeper_.applicationKey(caller_.application, {name.begin(), name.size()});
    if (!key || (key->type != type)) {
      context.fail(key ? SystemCallError::kInvalid : SystemCallError::kNotFound);
      return nullptr;
    }
    return key;
  }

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

// Asks the Lock service for the key the store is encrypted under, which it answers once the person
// has typed the password, and gives it to the keeper. Asked again a little later if the Lock
// service could not be reached or ended, and for a while if there is no user volume yet, since one
// is attached as its disk is found. See services/keys.md#the-store.
base::Task followStoreKey(base::Executor &executor, Keeper &keeper) {
  base::Timer timer;
  try {
    timer = base::Timer::create();
  } catch (const std::exception &thrown) {
    base::logWarning("Could not make a timer (%s); the keys are not encrypted.", thrown.what());
    co_return;
  }

  for (unsigned missing = 0;;) {
    auto opened = co_await base::openService(executor, "lock");
    if (opened.ok()) {
      base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Lock::kInterfaceId);
      rpc::Lock::Client lock(transport);
      transport.start();
      auto answered = co_await lock.storeKeyRequest().send();
      transport.close();
      if (answered.ok()) {
        auto key = answered.results().getKey();
        keeper.unlock(Bytes(key.begin(), key.end()));
        co_return;
      }
      if (answered.status() == SystemCallError::kAccessDenied) {
        base::logWarning("The Lock service refused the keys' key.");
        co_return;
      }
      if ((answered.status() == SystemCallError::kNotFound) && (++missing >= 12)) {
        base::logInfo("There is no user volume, so the keys are not encrypted.");
        co_return;
      }
    }
    timer.setAfter(std::chrono::seconds(5), std::chrono::seconds(1));
    if (co_await base::Awaitable(executor, timer.handle()) != SystemCallError::kSuccess) {
      co_return;
    }
  }
}

class ProviderImplementation : public rpc::Provider::Service {
public:
  ProviderImplementation(base::Executor &executor, Keeper &keeper, Agent &agent)
      : executor_(executor), keeper_(keeper), agent_(agent) {}

  base::rpc::Handled connect(ConnectContext context) override {
    // Only once a connection is accepted: a service that opens another while the Loader waits in
    // connect for it deadlocks with the Loader (services/power.md, Batteries and the AC adapter).
    auto first = !std::exchange(asked_, true);
    auto ask = [&] {
      if (first) {
        executor_.spawn(followStoreKey(executor_, keeper_));
      }
    };

    std::erase_if(callers_, [](const Served &served) {
      return served.server->finished() && served.server->idle();
    });

    auto params = context.params();
    Caller caller{params.getApplication().cStr(),
                  params.getSandbox().cStr(),
                  {},
                  params.getKept(),
                  params.getRemote() != 0};
    for (auto scope : params.getScopes()) {
      caller.scopes.emplace_back(scope.cStr());
    }

    std::string_view facet = params.getFacet().cStr();
    if (facet == kAgentFacet) {
      executor_.spawn(
          serveAgent(executor_, agent_, context.paramHandles.client.take(), std::move(caller)));
      context.reply();
      ask();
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
    ask();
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
  bool asked_ = false;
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
    desktop::keys::Keeper keeper(executor);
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
