/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   pw_crypto's AES over OpenSSL
 *   Desktop Drivers
 **********************************************************/
#pragma once

#include "pw_crypto/aes_backend_defs.h"

#include <memory>
#include <openssl/evp.h>

namespace pw::crypto::aes::backend {
// AES-128 encrypts single blocks for the security manager's functions, and AES-CMAC with 128-bit
// keys makes LE Secure Connections' f4, f5, f6 and g2.
template <>
inline constexpr auto supported<AesOperation::kUnsafeEncryptBlock> =
    SupportedKeySize::k128 | SupportedKeySize::k192 | SupportedKeySize::k256;

template <>
inline constexpr auto supported<AesOperation::kCmac> =
    SupportedKeySize::k128 | SupportedKeySize::k256;

struct CmacContextDeleter final {
  void operator()(EVP_MAC_CTX *context) { EVP_MAC_CTX_free(context); }
};

using NativeCmacContext = std::unique_ptr<EVP_MAC_CTX, CmacContextDeleter>;
} // namespace pw::crypto::aes::backend
