/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   pw_crypto's P-256 Diffie-Hellman over OpenSSL
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include <memory>
#include <openssl/evp.h>

namespace pw::crypto::ecdh::backend {
struct KeyDeleter final {
  void operator()(EVP_PKEY *key) { EVP_PKEY_free(key); }
};

// A key pair and a public key are both an EVP_PKEY, the second without its private half.
#define DUPLICATE_NATIVE_P256 1

using NativeP256Keypair = std::unique_ptr<EVP_PKEY, KeyDeleter>;
using NativeP256PublicKey = std::unique_ptr<EVP_PKEY, KeyDeleter>;
} // namespace pw::crypto::ecdh::backend
