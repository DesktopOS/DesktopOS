/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The keys the agent holds
 *   Desktop Key Agent
 **********************************************************/
#include "keeper.h"

#include <algorithm>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cerrno>
#include <ctime>
#include <filesystem/name.h>
#include <policy.rpc.h>
#include <service_registry.rpc.h>
#include <settings/state.h>
#include <unistd.h>
#include <utility>

namespace desktop::keys {
namespace {

// Where the keys are kept, which no file view shows (kHidden in user-include/filesystem/view.h).
constexpr const char *kProgram = "KeyAgent";
constexpr const char *kStoreFile = "Keys.json";

int64_t now() { return static_cast<int64_t>(std::time(nullptr)); }

std::string storePath() { return settings::state::file(kProgram, kStoreFile); }
} // namespace

bool Caller::mayManage() const {
  return std::ranges::any_of(scopes, [](const std::string &scope) { return scope == "manage"; });
}

bool Caller::maySign(std::string_view name) const {
  // Key names match ignoring case, as the store's do, so the part naming one is compared so too.
  return std::ranges::any_of(scopes, [&](const std::string &scope) {
    std::string_view held(scope);
    return (held == "ssh") ||
           (held.starts_with("ssh/") && filesystem::sameName(held.substr(4), name));
  });
}

base::Async<bool> consent(base::Executor &executor, const Caller &caller, std::string key,
                          std::string name, bool every) {
  auto opened = co_await base::openService(executor, "policy");
  if (!opened.ok()) {
    base::logWarning("The Policy service could not be reached to ask about %s: %ld.", name.c_str(),
                     static_cast<long>(opened.status()));
    co_return false;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(), rpc::Policy::kInterfaceId);
  rpc::Policy::Client policy(transport);
  transport.start();
  auto request = policy.useKeyRequest();
  request.setSandbox(caller.sandbox.c_str());
  request.setApplication(caller.application.c_str());
  request.setKey(key.c_str());
  request.setName(name.c_str());
  request.setEvery(every);
  auto answered = co_await request.send();
  transport.stop();
  if (!answered.ok()) {
    base::logInfo("The person could not be asked about %s: %ld.", name.c_str(),
                  static_cast<long>(answered.status()));
    co_return false;
  }
  co_return answered.results().getAllowed();
}

bool Caller::mayUseWireless() const {
  return std::ranges::any_of(scopes, [](const std::string &scope) { return scope == "wireless"; });
}

bool Caller::mayUseBluetooth() const {
  return std::ranges::any_of(scopes, [](const std::string &scope) { return scope == "bluetooth"; });
}

bool Caller::mayHaveSecret(std::string_view name) const {
  return std::ranges::any_of(scopes, [&](const std::string &scope) {
    std::string_view held(scope);
    return (held == "secret") ||
           (held.starts_with("secret/") && filesystem::sameName(held.substr(7), name));
  });
}

bool Caller::mayUsePassword(std::string_view host) const {
  auto name = hostName(host);
  return std::ranges::any_of(scopes, [&](const std::string &scope) {
    std::string_view held(scope);
    return (held == "password") ||
           (held.starts_with("password/") && filesystem::sameName(held.substr(9), name));
  });
}

bool Caller::mayUseNtlm(std::string_view host) const {
  return mayUsePassword(host) || mayKeepNtlm(host);
}

bool Caller::mayKeepNtlm(std::string_view host) const {
  auto name = hostName(host);
  return std::ranges::any_of(scopes, [&](const std::string &scope) {
    std::string_view held(scope);
    return (held == "ntlm") ||
           (held.starts_with("ntlm/") && filesystem::sameName(held.substr(5), name));
  });
}

void Keeper::load() {
  held_.clear();
  others_ = Store();
  settings::Value value;
  settings::Diagnostic error;
  auto missing = false;
  if (!settings::state::read(storePath(), value, missing, error)) {
    if (!missing) {
      base::logWarning("The keys could not be read, so none are held: %s.", error.format().c_str());
      loaded_ = true;
    }
    return;
  }
  loaded_ = true;

  Store store;
  if (!store.load(value)) {
    base::logWarning("The keys could not be read, so none are held.");
    return;
  }
  others_ = store;
  auto expired = store.expire(now());
  for (const auto &record : store.keys()) {
    Bytes secret;
    std::string why;
    std::unique_ptr<SshKey> key;
    if (fromBase64(record.secret, secret)) {
      key = SshKey::fromSecret(secret, why);
    } else {
      why = "it is not base64";
    }
    std::fill(secret.begin(), secret.end(), 0);
    if (!key) {
      base::logWarning("The key %s could not be read: %s.", record.name.c_str(), why.c_str());
      continue;
    }
    held_.push_back({record, std::move(key)});
  }
  if (expired) {
    save();
  }
}

const std::vector<Keeper::Held> &Keeper::keys() {
  ensureLoaded();
  auto time = now();
  if (std::erase_if(held_, [&](const Held &held) {
        return held.record.expires && (held.record.expires <= time);
      })) {
    save();
  }
  return held_;
}

const Keeper::Held *Keeper::named(std::string_view name) {
  for (const auto &held : keys()) {
    if (filesystem::sameName(held.record.name, name)) {
      return &held;
    }
  }
  return nullptr;
}

const Keeper::Held *Keeper::withBlob(std::span<const uint8_t> blob) {
  for (const auto &held : keys()) {
    if (std::ranges::equal(held.key->publicBlob(), blob)) {
      return &held;
    }
  }
  return nullptr;
}

const Keeper::Held *Keeper::add(std::unique_ptr<SshKey> key, std::string_view comment,
                                uint32_t lifetime, bool confirm) {
  ensureLoaded();
  auto time = now();
  for (auto &held : held_) {
    if (std::ranges::equal(held.key->publicBlob(), key->publicBlob())) {
      held.record.expires = lifetime ? (time + lifetime) : 0;
      held.record.confirm = confirm;
      save();
      return &held;
    }
  }

  std::vector<std::string> names;
  for (const auto &held : keys()) {
    names.push_back(held.record.name);
  }
  auto name = nameFor(comment, names);
  KeptKey record{name, base64(key->secret()), time, lifetime ? (time + lifetime) : 0, confirm};
  held_.push_back({std::move(record), std::move(key)});
  std::ranges::sort(held_, [](const Held &first, const Held &second) {
    return filesystem::compareNames(first.record.name, second.record.name) < 0;
  });
  save();
  return named(name);
}

SystemCallError Keeper::generate(std::string_view name, KeyType type, uint32_t bits,
                                 const Held *&made) {
  made = nullptr;
  if (!checkName(name)) {
    return SystemCallError::kInvalid;
  }
  if (named(name)) {
    return SystemCallError::kExists;
  }
  std::string error;
  auto key = SshKey::generate(type, bits, error);
  if (!key) {
    base::logWarning("A key could not be made for %.*s: %s.", static_cast<int>(name.size()),
                     name.data(), error.c_str());
    return SystemCallError::kInvalid;
  }
  KeptKey record{std::string(name), base64(key->secret()), now()};
  held_.push_back({std::move(record), std::move(key)});
  std::ranges::sort(held_, [](const Held &first, const Held &second) {
    return filesystem::compareNames(first.record.name, second.record.name) < 0;
  });
  save();
  made = named(name);
  return SystemCallError::kSuccess;
}

bool Keeper::remove(std::string_view name) {
  ensureLoaded();
  if (!std::erase_if(
          held_, [&](const Held &held) { return filesystem::sameName(held.record.name, name); })) {
    return false;
  }
  save();
  return true;
}

bool Keeper::removeAll() {
  ensureLoaded();
  if (held_.empty()) {
    return false;
  }
  held_.clear();
  save();
  return true;
}

SystemCallError Keeper::rename(std::string_view name, std::string_view to) {
  ensureLoaded();
  auto found = std::ranges::find_if(
      held_, [&](const Held &held) { return filesystem::sameName(held.record.name, name); });
  if (found == held_.end()) {
    return SystemCallError::kNotFound;
  }
  if (!checkName(to)) {
    return SystemCallError::kInvalid;
  }
  const auto *other = named(to);
  if (other && (other != &*found)) {
    return SystemCallError::kExists;
  }
  found->record.name = to;
  std::ranges::sort(held_, [](const Held &first, const Held &second) {
    return filesystem::compareNames(first.record.name, second.record.name) < 0;
  });
  save();
  return SystemCallError::kSuccess;
}

bool Keeper::keepPassword(KeptPassword password, bool session) {
  ensureLoaded();
  if (session) {
    return session_.keepPassword(std::move(password));
  }
  auto login = password;
  if (!others_.keepPassword(std::move(password))) {
    return false;
  }
  session_.forgetPassword(login);
  save();
  return true;
}

bool Keeper::forgetPassword(const KeptPassword &login) {
  ensureLoaded();
  auto session = session_.forgetPassword(login);
  if (!others_.forgetPassword(login)) {
    return session;
  }
  save();
  return true;
}

bool Keeper::keepWirelessKey(KeptWirelessKey key) {
  ensureLoaded();
  if (!others_.keepWirelessKey(std::move(key))) {
    return false;
  }
  save();
  return true;
}

bool Keeper::forgetWirelessKey(const std::vector<uint8_t> &ssid) {
  ensureLoaded();
  if (!others_.forgetWirelessKey(ssid)) {
    return false;
  }
  save();
  return true;
}

bool Keeper::keepBluetoothBond(KeptBluetoothBond bond) {
  ensureLoaded();
  if (!others_.keepBluetoothBond(std::move(bond))) {
    return false;
  }
  save();
  return true;
}

bool Keeper::forgetBluetoothBond(const std::vector<uint8_t> &controller,
                                 const std::vector<uint8_t> &peer) {
  ensureLoaded();
  if (!others_.forgetBluetoothBond(controller, peer)) {
    return false;
  }
  save();
  return true;
}

SystemCallError Keeper::secret(std::string_view application, std::string_view name,
                               const KeptSecret *&found) {
  ensureLoaded();
  found = others_.findSecret(application, name);
  if (found) {
    return SystemCallError::kSuccess;
  }
  if (!checkName(name)) {
    return SystemCallError::kInvalid;
  }
  KeptSecret made{std::string(application), std::string(name), std::vector<uint8_t>(kSecretBytes),
                  now()};
  if (getentropy(made.secret.data(), made.secret.size())) {
    base::logWarning("No secret could be made for %s: %d.", made.application.c_str(), errno);
    return SystemCallError::kUnexpected;
  }
  if (!others_.keepSecret(std::move(made))) {
    return SystemCallError::kInvalid;
  }
  if (!save()) {
    others_.forgetSecret(application, name);
    return SystemCallError::kUnexpected;
  }
  base::logInfo("Made the secret %.*s for %.*s.", static_cast<int>(name.size()), name.data(),
                static_cast<int>(application.size()), application.data());
  found = others_.findSecret(application, name);
  return found ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
}

bool Keeper::forgetSecret(std::string_view application, std::string_view name) {
  ensureLoaded();
  if (!others_.forgetSecret(application, name)) {
    return false;
  }
  save();
  return true;
}

bool Keeper::save() {
  Store store;
  for (const auto &held : held_) {
    store.keep(held.record);
  }
  for (const auto &login : others_.passwords()) {
    store.keepPassword(login);
  }
  for (const auto &network : others_.wirelessKeys()) {
    store.keepWirelessKey(network);
  }
  for (const auto &bond : others_.bluetoothBonds()) {
    store.keepBluetoothBond(bond);
  }
  for (const auto &secret : others_.secrets()) {
    store.keepSecret(secret);
  }
  settings::Diagnostic error;
  if (!settings::state::write(storePath(), store.save(), error)) {
    base::logWarning("The keys could not be kept: %s.", error.format().c_str());
    return false;
  }
  loaded_ = true;
  return true;
}
} // namespace desktop::keys
