/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Applications' keys
 *   Desktop Key Agent
 **********************************************************/
#include "applicationkey.h"

#include <memory>
#include <openssl/crypto.h>
#include <openssl/evp.h>

namespace desktop::keys {
namespace {
struct FreeKey {
  void operator()(EVP_PKEY *key) const { EVP_PKEY_free(key); }
};
using Key = std::unique_ptr<EVP_PKEY, FreeKey>;

constexpr size_t kSignatureBytes = 64;
} // namespace

bool makeApplicationKey(ApplicationKeyType type, std::vector<uint8_t> &key,
                        std::vector<uint8_t> &secret) {
  Key made(EVP_PKEY_Q_keygen(nullptr, nullptr,
                             (type == ApplicationKeyType::kEd25519) ? "ED25519" : "X25519"));
  key.assign(kApplicationKeyBytes, 0);
  secret.assign(kApplicationKeyBytes, 0);
  auto size = key.size();
  auto secretSize = secret.size();
  return made && (EVP_PKEY_get_raw_public_key(made.get(), key.data(), &size) == 1) &&
         (size == key.size()) &&
         (EVP_PKEY_get_raw_private_key(made.get(), secret.data(), &secretSize) == 1) &&
         (secretSize == secret.size());
}

bool signWith(std::span<const uint8_t> secret, std::span<const uint8_t> data,
              std::vector<uint8_t> &signature) {
  struct FreeContext {
    void operator()(EVP_MD_CTX *context) const { EVP_MD_CTX_free(context); }
  };
  Key key(EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, secret.data(), secret.size()));
  std::unique_ptr<EVP_MD_CTX, FreeContext> context(EVP_MD_CTX_new());
  signature.assign(kSignatureBytes, 0);
  auto size = signature.size();
  return key && context &&
         (EVP_DigestSignInit(context.get(), nullptr, nullptr, nullptr, key.get()) == 1) &&
         (EVP_DigestSign(context.get(), signature.data(), &size, data.data(), data.size()) == 1) &&
         (size == signature.size());
}

bool agreeWith(std::span<const uint8_t> secret, std::span<const uint8_t> peer,
               std::vector<uint8_t> &shared) {
  struct FreeContext {
    void operator()(EVP_PKEY_CTX *context) const { EVP_PKEY_CTX_free(context); }
  };
  Key key(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, secret.data(), secret.size()));
  Key other(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, peer.data(), peer.size()));
  if (!key || !other) {
    return false;
  }
  std::unique_ptr<EVP_PKEY_CTX, FreeContext> context(EVP_PKEY_CTX_new(key.get(), nullptr));
  shared.assign(kApplicationKeyBytes, 0);
  auto size = shared.size();
  // OpenSSL fails the derivation when the answer is zero (RFC 7748 section 6.1).
  if (!context || (EVP_PKEY_derive_init(context.get()) != 1) ||
      (EVP_PKEY_derive_set_peer(context.get(), other.get()) != 1) ||
      (EVP_PKEY_derive(context.get(), shared.data(), &size) != 1) || (size != shared.size())) {
    OPENSSL_cleanse(shared.data(), shared.size());
    return false;
  }
  return true;
}
} // namespace desktop::keys
