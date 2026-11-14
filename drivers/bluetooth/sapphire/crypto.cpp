/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   pw_crypto over OpenSSL
 *   Desktop Drivers
 **********************************************************/
#include "pw_crypto/aes.h"
#include "pw_crypto/ecdh.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>
#include <openssl/params.h>

// The two facades Sapphire's security manager uses, written against OpenSSL's EVP interfaces,
// which are the same in OpenSSL 3 and 4. Pigweed's own backends are for BoringSSL and Mbed TLS,
// whose lower-level interfaces OpenSSL deprecates. Checked by pw_crypto's tests on the build
// machine; see drivers/bluetooth/sapphire/meson.build.
namespace pw::crypto::aes::backend {
namespace {
const char *cbcCipher(size_t keySize) {
  switch (keySize) {
  case kKey128SizeBytes:
    return "AES-128-CBC";
  case kKey256SizeBytes:
    return "AES-256-CBC";
  default:
    return nullptr;
  }
}

const EVP_CIPHER *ecbCipher(size_t keySize) {
  switch (keySize) {
  case kKey128SizeBytes:
    return EVP_aes_128_ecb();
  case kKey192SizeBytes:
    return EVP_aes_192_ecb();
  case kKey256SizeBytes:
    return EVP_aes_256_ecb();
  default:
    return nullptr;
  }
}

struct MacDeleter final {
  void operator()(EVP_MAC *mac) { EVP_MAC_free(mac); }
};

struct CipherContextDeleter final {
  void operator()(EVP_CIPHER_CTX *context) { EVP_CIPHER_CTX_free(context); }
};
} // namespace

Status DoInit(NativeCmacContext &context, ConstByteSpan key) {
  auto *cipher = cbcCipher(key.size());
  if (!cipher) {
    return Status::InvalidArgument();
  }

  std::unique_ptr<EVP_MAC, MacDeleter> mac(EVP_MAC_fetch(nullptr, "CMAC", nullptr));
  if (!mac) {
    return Status::Internal();
  }
  context = NativeCmacContext(EVP_MAC_CTX_new(mac.get()));
  if (!context) {
    return Status::Internal();
  }

  OSSL_PARAM parameters[] = {
      OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_CIPHER, const_cast<char *>(cipher), 0),
      OSSL_PARAM_construct_end(),
  };
  if (!EVP_MAC_init(context.get(), reinterpret_cast<const unsigned char *>(key.data()), key.size(),
                    parameters)) {
    return Status::Internal();
  }
  return OkStatus();
}

Status DoUpdate(NativeCmacContext &context, ConstByteSpan data) {
  if (!EVP_MAC_update(context.get(), reinterpret_cast<const unsigned char *>(data.data()),
                      data.size())) {
    return Status::Internal();
  }
  return OkStatus();
}

Status DoFinal(NativeCmacContext &context, BlockSpan mac) {
  size_t written = 0;
  if (!EVP_MAC_final(context.get(), reinterpret_cast<unsigned char *>(mac.data()), &written,
                     mac.size()) ||
      (written != mac.size())) {
    return Status::Internal();
  }
  return OkStatus();
}

Status DoEncryptBlock(ConstByteSpan key, ConstBlockSpan plaintext, BlockSpan ciphertext) {
  const auto *cipher = ecbCipher(key.size());
  if (!cipher) {
    return Status::InvalidArgument();
  }

  std::unique_ptr<EVP_CIPHER_CTX, CipherContextDeleter> context(EVP_CIPHER_CTX_new());
  int written = 0;
  if (!context ||
      !EVP_EncryptInit_ex(context.get(), cipher, nullptr,
                          reinterpret_cast<const unsigned char *>(key.data()), nullptr) ||
      !EVP_CIPHER_CTX_set_padding(context.get(), 0) ||
      !EVP_EncryptUpdate(context.get(), reinterpret_cast<unsigned char *>(ciphertext.data()),
                         &written, reinterpret_cast<const unsigned char *>(plaintext.data()),
                         static_cast<int>(plaintext.size())) ||
      (written != static_cast<int>(ciphertext.size()))) {
    return Status::Internal();
  }
  return OkStatus();
}
} // namespace pw::crypto::aes::backend

namespace pw::crypto::ecdh::backend {
namespace {
constexpr size_t kCoordinateSize = 32;

struct BignumDeleter final {
  void operator()(BIGNUM *number) { BN_free(number); }
};
using Bignum = std::unique_ptr<BIGNUM, BignumDeleter>;

struct ContextDeleter final {
  void operator()(EVP_PKEY_CTX *context) { EVP_PKEY_CTX_free(context); }
};
using KeyContext = std::unique_ptr<EVP_PKEY_CTX, ContextDeleter>;

struct ParameterBuilderDeleter final {
  void operator()(OSSL_PARAM_BLD *builder) { OSSL_PARAM_BLD_free(builder); }
};

struct ParametersDeleter final {
  void operator()(OSSL_PARAM *parameters) { OSSL_PARAM_free(parameters); }
};

// A coordinate in big-endian order, which is how OpenSSL encodes points and numbers.
std::array<unsigned char, kCoordinateSize> bigEndian(span<const std::byte, kCoordinateSize> value,
                                                     endian endianness) {
  std::array<unsigned char, kCoordinateSize> bytes;
  std::transform(value.begin(), value.end(), bytes.begin(),
                 [](std::byte b) { return static_cast<unsigned char>(b); });
  if (endianness == endian::little) {
    std::reverse(bytes.begin(), bytes.end());
  }
  return bytes;
}

Status coordinate(const EVP_PKEY *key, const char *name, P256Coordinate out, endian endianness) {
  if (!key) {
    return Status::InvalidArgument();
  }

  BIGNUM *raw = nullptr;
  if (!EVP_PKEY_get_bn_param(key, name, &raw)) {
    return Status::Internal();
  }
  Bignum value(raw);
  auto *bytes = reinterpret_cast<unsigned char *>(out.data());
  auto written = (endianness == endian::little)
                     ? BN_bn2lebinpad(value.get(), bytes, static_cast<int>(out.size()))
                     : BN_bn2binpad(value.get(), bytes, static_cast<int>(out.size()));
  return (written == static_cast<int>(out.size())) ? OkStatus() : Status::OutOfRange();
}

// A P-256 key from its public point and, for a key pair, its private scalar.
Status import(std::unique_ptr<EVP_PKEY, KeyDeleter> &key, const BIGNUM *secret,
              P256ConstCoordinate x, P256ConstCoordinate y, endian endianness) {
  // An uncompressed point: 0x04, then X and Y.
  std::array<unsigned char, 1 + 2 * kCoordinateSize> point;
  point[0] = 0x04;
  auto bigX = bigEndian(x, endianness);
  auto bigY = bigEndian(y, endianness);
  std::copy(bigX.begin(), bigX.end(), point.begin() + 1);
  std::copy(bigY.begin(), bigY.end(), point.begin() + 1 + kCoordinateSize);

  std::unique_ptr<OSSL_PARAM_BLD, ParameterBuilderDeleter> builder(OSSL_PARAM_BLD_new());
  if (!builder ||
      !OSSL_PARAM_BLD_push_utf8_string(builder.get(), OSSL_PKEY_PARAM_GROUP_NAME, "P-256", 0) ||
      !OSSL_PARAM_BLD_push_octet_string(builder.get(), OSSL_PKEY_PARAM_PUB_KEY, point.data(),
                                        point.size()) ||
      (secret && !OSSL_PARAM_BLD_push_BN(builder.get(), OSSL_PKEY_PARAM_PRIV_KEY, secret))) {
    return Status::Internal();
  }
  std::unique_ptr<OSSL_PARAM, ParametersDeleter> parameters(OSSL_PARAM_BLD_to_param(builder.get()));
  KeyContext context(EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr));
  if (!parameters || !context || (EVP_PKEY_fromdata_init(context.get()) <= 0)) {
    return Status::Internal();
  }

  EVP_PKEY *made = nullptr;
  auto selection = secret ? EVP_PKEY_KEYPAIR : EVP_PKEY_PUBLIC_KEY;
  if (EVP_PKEY_fromdata(context.get(), &made, selection, parameters.get()) <= 0) {
    return Status::InvalidArgument();
  }
  std::unique_ptr<EVP_PKEY, KeyDeleter> imported(made);

  // A point not on the curve, which a peer may send and Sapphire then fails the pairing over, or a
  // private half out of range or not matching the point. Building the key checks none of these.
  KeyContext check(EVP_PKEY_CTX_new_from_pkey(nullptr, imported.get(), nullptr));
  if (!check ||
      ((secret ? EVP_PKEY_check(check.get()) : EVP_PKEY_public_check(check.get())) <= 0)) {
    return Status::InvalidArgument();
  }
  key = std::move(imported);
  return OkStatus();
}
} // namespace

Status DoGetX(const NativeP256Keypair &key, P256Coordinate out, endian endianness) {
  return coordinate(key.get(), OSSL_PKEY_PARAM_EC_PUB_X, out, endianness);
}

Status DoGetY(const NativeP256Keypair &key, P256Coordinate out, endian endianness) {
  return coordinate(key.get(), OSSL_PKEY_PARAM_EC_PUB_Y, out, endianness);
}

Status DoGenerate(NativeP256Keypair &key) {
  key.reset(EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256"));
  return key ? OkStatus() : Status::Internal();
}

Status DoImport(NativeP256Keypair &key, P256ConstPrivateKey privateKey, P256ConstCoordinate x,
                P256ConstCoordinate y, endian endianness) {
  auto bytes = bigEndian(privateKey, endianness);
  Bignum secret(BN_bin2bn(bytes.data(), static_cast<int>(bytes.size()), nullptr));
  if (!secret) {
    return Status::ResourceExhausted();
  }
  return import(key, secret.get(), x, y, endianness);
}

Status DoImport(NativeP256PublicKey &key, P256ConstCoordinate x, P256ConstCoordinate y,
                endian endianness) {
  return import(key, nullptr, x, y, endianness);
}

Status ComputeDiffieHellman(const NativeP256Keypair &key, const NativeP256PublicKey &other,
                            P256DhKey out) {
  if (!key || !other) {
    return Status::InvalidArgument();
  }

  KeyContext context(EVP_PKEY_CTX_new_from_pkey(nullptr, key.get(), nullptr));
  size_t length = out.size();
  if (!context || (EVP_PKEY_derive_init(context.get()) <= 0) ||
      (EVP_PKEY_derive_set_peer(context.get(), other.get()) <= 0) ||
      (EVP_PKEY_derive(context.get(), reinterpret_cast<unsigned char *>(out.data()), &length) <=
       0) ||
      (length != out.size())) {
    return Status::Internal();
  }
  return OkStatus();
}

void SetUpForTesting() {}
} // namespace pw::crypto::ecdh::backend
