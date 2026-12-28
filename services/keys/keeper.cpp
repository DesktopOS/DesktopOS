/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The keys the agent holds
 *   Desktop Key Agent
 **********************************************************/
#include "keeper.h"
#include "applicationkey.h"

#include <algorithm>
#include <base/log.h>
#include <base/registry.h>
#include <base/rpc/client.h>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <filesystem/name.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <policy.rpc.h>
#include <service_registry.rpc.h>
#include <settings/json.h>
#include <settings/state.h>
#include <unistd.h>
#include <utility>

namespace desktop::keys {
namespace {

// Where the keys are kept, which no file view shows (kHidden in user-include/filesystem/view.h).
constexpr const char *kProgram = "KeyAgent";
constexpr const char *kStoreFile = "Keys.json";

// An encrypted store is an object of one member, `sealed`: `key`, the store's own random key
// wrapped under the Lock service's, and `store`, the store's JSON under its own key, each the
// nonce, the ciphertext and the tag of AES-256-GCM, in base64. The associated data tells the two
// apart.
constexpr const char *kSealed = "sealed";
constexpr size_t kKeyBytes = 32;
constexpr size_t kNonceBytes = 12;
constexpr size_t kTagBytes = 16;
constexpr std::string_view kKeyData = "desktop key store: key";
constexpr std::string_view kStoreData = "desktop key store: store";

bool gcm(bool encrypt, const Bytes &key, std::string_view aad, const uint8_t *input, size_t length,
         uint8_t *output, uint8_t *nonce, uint8_t *tag) {
  auto *context = EVP_CIPHER_CTX_new();
  if (!context) {
    return false;
  }
  int written = 0;
  auto ok =
      (key.size() == kKeyBytes) &&
      EVP_CipherInit_ex(context, EVP_aes_256_gcm(), nullptr, key.data(), nonce, encrypt ? 1 : 0) ==
          1 &&
      EVP_CipherUpdate(context, nullptr, &written, reinterpret_cast<const uint8_t *>(aad.data()),
                       static_cast<int>(aad.size())) == 1 &&
      (!length ||
       EVP_CipherUpdate(context, output, &written, input, static_cast<int>(length)) == 1);
  if (ok && !encrypt) {
    ok = EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_GCM_SET_TAG, kTagBytes, tag) == 1;
  }
  ok = ok && (EVP_CipherFinal_ex(context, output + written, &written) == 1);
  if (ok && encrypt) {
    ok = EVP_CIPHER_CTX_ctrl(context, EVP_CTRL_GCM_GET_TAG, kTagBytes, tag) == 1;
  }
  EVP_CIPHER_CTX_free(context);
  return ok;
}

// `plain` under `key`: a new nonce, the ciphertext and the tag.
bool seal(const Bytes &key, std::string_view aad, std::span<const uint8_t> plain, Bytes &into) {
  into.assign(kNonceBytes + plain.size() + kTagBytes, 0);
  return (RAND_bytes(into.data(), kNonceBytes) == 1) &&
         gcm(true, key, aad, plain.data(), plain.size(), into.data() + kNonceBytes, into.data(),
             into.data() + kNonceBytes + plain.size());
}

// What seal made, opened; false for one changed, or under another key.
bool unseal(const Bytes &key, std::string_view aad, Bytes sealed, Bytes &into) {
  if (sealed.size() < kNonceBytes + kTagBytes) {
    return false;
  }
  auto length = sealed.size() - kNonceBytes - kTagBytes;
  into.assign(length, 0);
  return gcm(false, key, aad, sealed.data() + kNonceBytes, length, into.data(), sealed.data(),
             sealed.data() + kNonceBytes + length);
}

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

bool Caller::mayHaveKeys() const {
  return std::ranges::any_of(scopes, [](const std::string &scope) { return scope == "own"; });
}

base::Async<SystemCallError> consent(base::Executor &executor, const Caller &caller,
                                     std::string key, std::string name, bool every) {
  auto opened = co_await base::openService(executor, "policy");
  if (!opened.ok()) {
    base::logWarning("The Policy service could not be reached to ask about %s: %ld.", name.c_str(),
                     static_cast<long>(opened.status()));
    co_return SystemCallError::kAccessDenied;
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
  request.setRemote(caller.remote);
  auto answered = co_await request.send();
  transport.stop();
  if (!answered.ok()) {
    base::logInfo("The person could not be asked about %s: %ld.", name.c_str(),
                  static_cast<long>(answered.status()));
    co_return (answered.status() == SystemCallError::kRemote) ? SystemCallError::kRemote
                                                              : SystemCallError::kAccessDenied;
  }
  co_return answered.results().getAllowed() ? SystemCallError::kSuccess
                                            : SystemCallError::kAccessDenied;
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

  // Encrypted: held back until the Lock service gives its key, and then opened with it. One that
  // does not open is moved aside rather than written over, and none are held.
  if (const auto *sealed = value.isObject() ? value.find(kSealed) : nullptr) {
    if (storeKey_.empty()) {
      locked_ = true;
      return;
    }
    const auto *wrapped = sealed->isObject() ? sealed->find("key") : nullptr;
    const auto *stored = sealed->isObject() ? sealed->find("store") : nullptr;
    Bytes key;
    Bytes bytes;
    Bytes plain;
    if (!wrapped || !stored || !wrapped->isString() || !stored->isString() ||
        !fromBase64(wrapped->asString(), key) || !fromBase64(stored->asString(), bytes) ||
        !unseal(storeKey_, kKeyData, key, ownKey_) || !unseal(ownKey_, kStoreData, bytes, plain) ||
        !settings::parseJson(
            std::string_view(reinterpret_cast<const char *>(plain.data()), plain.size()), value,
            error)) {
      OPENSSL_cleanse(plain.data(), plain.size());
      ownKey_.clear();
      auto aside = storePath() + ".unread";
      base::logError("The keys are encrypted under another key than the person's, so none are "
                     "held; they are kept aside as %s.",
                     aside.c_str());
      (void)::rename(storePath().c_str(), aside.c_str());
      locked_ = false;
      return;
    }
    OPENSSL_cleanse(plain.data(), plain.size());
  }
  locked_ = false;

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

SystemCallError Keeper::makeApplicationKey(std::string_view application, ApplicationKeyType type,
                                           std::string_view label,
                                           const KeptApplicationKey *&made) {
  ensureLoaded();
  made = nullptr;
  if (!checkName(label)) {
    return SystemCallError::kInvalid;
  }
  auto has = std::ranges::count_if(others_.applicationKeys(), [&](const KeptApplicationKey &held) {
    return sameApplication(held.application, application);
  });
  if (static_cast<size_t>(has) >= kMostApplicationKeys) {
    return SystemCallError::kOutOfBounds;
  }
  KeptApplicationKey key{std::string(application), type, std::string(label), {}, {}, now()};
  if (!keys::makeApplicationKey(type, key.key, key.secret)) {
    base::logWarning("No key could be made for %s.", key.application.c_str());
    return SystemCallError::kUnexpected;
  }
  auto name = key.key;
  if (!others_.keepApplicationKey(std::move(key))) {
    return SystemCallError::kInvalid;
  }
  if (!save()) {
    others_.forgetApplicationKey(application, name);
    return SystemCallError::kUnexpected;
  }
  made = others_.findApplicationKey(application, name);
  return made ? SystemCallError::kSuccess : SystemCallError::kUnexpected;
}

bool Keeper::forgetApplicationKey(std::string_view application, std::span<const uint8_t> key) {
  ensureLoaded();
  if (!others_.forgetApplicationKey(application, key)) {
    return false;
  }
  save();
  return true;
}

bool Keeper::save() {
  // A store not yet opened would be written over with nothing.
  if (locked_) {
    base::logWarning("The keys are encrypted and not yet opened, so a change was not kept.");
    return false;
  }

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
  for (const auto &key : others_.applicationKeys()) {
    store.keepApplicationKey(key);
  }
  settings::Diagnostic error;
  auto value = store.save();

  // Encrypted once there is a key: under the store's own, made the first time and wrapped under
  // the Lock service's.
  if (!storeKey_.empty()) {
    std::string json;
    Bytes wrapped;
    Bytes bytes;
    if (ownKey_.empty()) {
      ownKey_.assign(kKeyBytes, 0);
      if (RAND_bytes(ownKey_.data(), kKeyBytes) != 1) {
        ownKey_.clear();
      }
    }
    auto sealed =
        !ownKey_.empty() && settings::formatJson(value, json, error) &&
        seal(storeKey_, kKeyData, ownKey_, wrapped) &&
        seal(ownKey_, kStoreData,
             std::span(reinterpret_cast<const uint8_t *>(json.data()), json.size()), bytes);
    OPENSSL_cleanse(json.data(), json.size());
    if (!sealed) {
      base::logWarning("The keys could not be encrypted, so a change was not kept.");
      return false;
    }
    settings::Value::Object inner{{"key", settings::Value(base64(wrapped))},
                                  {"store", settings::Value(base64(bytes))}};
    value = settings::Value(settings::Value::Object{{kSealed, settings::Value(std::move(inner))}});
  }
  if (!settings::state::write(storePath(), value, error)) {
    base::logWarning("The keys could not be kept: %s.", error.format().c_str());
    return false;
  }
  loaded_ = true;
  return true;
}

void Keeper::unlock(Bytes key) {
  if (key.size() != kKeyBytes) {
    return;
  }
  storeKey_ = std::move(key);

  // A store read encrypted is read again with the key; one in the clear, or none yet, is written
  // encrypted from now on, at once if there is one.
  auto wasLocked = locked_;
  if (wasLocked || !loaded_) {
    load();
  }
  if (loaded_ && !locked_ && !wasLocked) {
    settings::Value value;
    settings::Diagnostic error;
    auto missing = false;
    if (settings::state::read(storePath(), value, missing, error) &&
        !(value.isObject() && value.find(kSealed)) && save()) {
      base::logInfo("The keys are now encrypted.");
    }
  }
  unlocked_.notify();
}
} // namespace desktop::keys
