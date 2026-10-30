/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SSH keys
 *   Desktop Key Agent
 **********************************************************/
#include "sshkey.h"

#include <algorithm>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>

namespace desktop::keys {
namespace {

// An ECDSA key's curve: the names SSH and OpenSSL give it, and the hash its signatures use.
struct Curve {
  KeyType type;
  const char *typeName;
  const char *curveName;
  const char *group;
  const EVP_MD *(*hash)();
  uint32_t bits;
};
const Curve kCurves[] = {
    {KeyType::kEcdsaP256, "ecdsa-sha2-nistp256", "nistp256", "prime256v1", EVP_sha256, 256},
    {KeyType::kEcdsaP384, "ecdsa-sha2-nistp384", "nistp384", "secp384r1", EVP_sha384, 384},
    {KeyType::kEcdsaP521, "ecdsa-sha2-nistp521", "nistp521", "secp521r1", EVP_sha512, 521},
};

const Curve *curveOf(KeyType type) {
  auto found = std::ranges::find(kCurves, type, &Curve::type);
  return (found == std::end(kCurves)) ? nullptr : &*found;
}

const Curve *curveNamed(std::string_view name) {
  auto found = std::ranges::find(kCurves, name, &Curve::typeName);
  return (found == std::end(kCurves)) ? nullptr : &*found;
}

constexpr std::string_view kEd25519 = "ssh-ed25519";
constexpr std::string_view kRsa = "ssh-rsa";
constexpr size_t kEd25519Bytes = 32;

struct FreeNumber {
  void operator()(BIGNUM *number) const { BN_clear_free(number); }
};
using Number = std::unique_ptr<BIGNUM, FreeNumber>;

struct FreeBuilder {
  void operator()(OSSL_PARAM_BLD *builder) const { OSSL_PARAM_BLD_free(builder); }
};
struct FreeParameters {
  void operator()(OSSL_PARAM *parameters) const { OSSL_PARAM_free(parameters); }
};
struct FreeContext {
  void operator()(EVP_PKEY_CTX *context) const { EVP_PKEY_CTX_free(context); }
};
struct FreeDigest {
  void operator()(EVP_MD_CTX *context) const { EVP_MD_CTX_free(context); }
};
struct FreeSignature {
  void operator()(ECDSA_SIG *signature) const { ECDSA_SIG_free(signature); }
};

Number number(std::span<const uint8_t> magnitude) {
  return Number(BN_bin2bn(magnitude.data(), static_cast<int>(magnitude.size()), nullptr));
}

Bytes magnitude(const BIGNUM *value) {
  Bytes bytes(static_cast<size_t>(BN_num_bytes(value)));
  BN_bn2bin(value, bytes.data());
  return bytes;
}

// A number parameter of `key`, such as an RSA modulus.
Number parameter(const EVP_PKEY *key, const char *name) {
  BIGNUM *value = nullptr;
  EVP_PKEY_get_bn_param(key, name, &value);
  return Number(value);
}

// A key from parameters, both halves, or null.
EVP_PKEY *fromParameters(const char *algorithm, OSSL_PARAM_BLD *builder) {
  std::unique_ptr<OSSL_PARAM, FreeParameters> parameters(OSSL_PARAM_BLD_to_param(builder));
  std::unique_ptr<EVP_PKEY_CTX, FreeContext> context(
      EVP_PKEY_CTX_new_from_name(nullptr, algorithm, nullptr));
  EVP_PKEY *key = nullptr;
  if (!parameters || !context || (EVP_PKEY_fromdata_init(context.get()) != 1) ||
      (EVP_PKEY_fromdata(context.get(), &key, EVP_PKEY_KEYPAIR, parameters.get()) != 1)) {
    return nullptr;
  }
  return key;
}

// Whether the public half of `key` is the one its private half makes.
bool consistent(EVP_PKEY *key) {
  std::unique_ptr<EVP_PKEY_CTX, FreeContext> context(
      EVP_PKEY_CTX_new_from_pkey(nullptr, key, nullptr));
  return context && (EVP_PKEY_pairwise_check(context.get()) == 1);
}

void cleanse(Bytes &bytes) {
  if (!bytes.empty()) {
    OPENSSL_cleanse(bytes.data(), bytes.size());
  }
}
} // namespace

bool Reader::byte(uint8_t &value) {
  if (data_.empty()) {
    return false;
  }
  value = data_.front();
  data_ = data_.subspan(1);
  return true;
}

bool Reader::u32(uint32_t &value) {
  if (data_.size() < 4) {
    return false;
  }
  value = (uint32_t{data_[0]} << 24) | (uint32_t{data_[1]} << 16) | (uint32_t{data_[2]} << 8) |
          uint32_t{data_[3]};
  data_ = data_.subspan(4);
  return true;
}

bool Reader::string(std::span<const uint8_t> &value) {
  uint32_t size = 0;
  if (!u32(size) || (data_.size() < size)) {
    return false;
  }
  value = data_.first(size);
  data_ = data_.subspan(size);
  return true;
}

bool Reader::text(std::string_view &value) {
  std::span<const uint8_t> bytes;
  if (!string(bytes)) {
    return false;
  }
  value = std::string_view(reinterpret_cast<const char *>(bytes.data()), bytes.size());
  return true;
}

bool Reader::mpint(std::span<const uint8_t> &value) {
  if (!string(value) || (!value.empty() && (value.front() & 0x80))) {
    return false;
  }
  while (!value.empty() && (value.front() == 0)) {
    value = value.subspan(1);
  }
  return true;
}

bool Reader::boolean(bool &value) {
  uint8_t read = 0;
  if (!byte(read)) {
    return false;
  }
  value = (read != 0);
  return true;
}

void Writer::u32(uint32_t value) {
  for (auto shift : {24, 16, 8, 0}) {
    bytes.push_back(static_cast<uint8_t>(value >> shift));
  }
}

void Writer::string(std::span<const uint8_t> value) {
  u32(static_cast<uint32_t>(value.size()));
  bytes.insert(bytes.end(), value.begin(), value.end());
}

void Writer::text(std::string_view value) {
  string(std::span(reinterpret_cast<const uint8_t *>(value.data()), value.size()));
}

void Writer::mpint(std::span<const uint8_t> magnitude) {
  while (!magnitude.empty() && (magnitude.front() == 0)) {
    magnitude = magnitude.subspan(1);
  }
  // A set top bit would make it negative, so a zero goes first.
  auto padded = !magnitude.empty() && (magnitude.front() & 0x80);
  u32(static_cast<uint32_t>(magnitude.size() + (padded ? 1 : 0)));
  if (padded) {
    bytes.push_back(0);
  }
  bytes.insert(bytes.end(), magnitude.begin(), magnitude.end());
}

std::string base64(std::span<const uint8_t> data) {
  constexpr const char *kDigits =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string text;
  for (size_t at = 0; at < data.size(); at += 3) {
    uint32_t group = uint32_t{data[at]} << 16;
    auto count = std::min<size_t>(3, data.size() - at);
    if (count > 1) {
      group |= uint32_t{data[at + 1]} << 8;
    }
    if (count > 2) {
      group |= data[at + 2];
    }
    for (size_t digit = 0; digit < 4; ++digit) {
      text += (digit <= count) ? kDigits[(group >> (18 - 6 * digit)) & 63] : '=';
    }
  }
  return text;
}

bool fromBase64(std::string_view text, Bytes &into) {
  into.clear();
  while (text.ends_with('=')) {
    text.remove_suffix(1);
  }
  uint32_t group = 0;
  size_t bits = 0;
  for (auto character : text) {
    uint32_t value = 0;
    if ((character >= 'A') && (character <= 'Z')) {
      value = static_cast<uint32_t>(character - 'A');
    } else if ((character >= 'a') && (character <= 'z')) {
      value = static_cast<uint32_t>(character - 'a' + 26);
    } else if ((character >= '0') && (character <= '9')) {
      value = static_cast<uint32_t>(character - '0' + 52);
    } else if (character == '+') {
      value = 62;
    } else if (character == '/') {
      value = 63;
    } else {
      return false;
    }
    group = (group << 6) | value;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      into.push_back(static_cast<uint8_t>(group >> bits));
    }
  }
  // A lone digit holds too few bits for a byte, which no encoder writes.
  return bits < 6;
}

std::string_view typeName(KeyType type) {
  if (const auto *curve = curveOf(type)) {
    return curve->typeName;
  }
  return (type == KeyType::kRsa) ? kRsa : kEd25519;
}

SshKey::~SshKey() {
  EVP_PKEY_free(key_);
  cleanse(secret_);
}

std::unique_ptr<SshKey> SshKey::read(Reader &reader, std::string &error) {
  std::unique_ptr<SshKey> key(new SshKey);
  std::string_view name;
  if (!reader.text(name)) {
    error = "the key is cut short";
    return nullptr;
  }

  if (name == kEd25519) {
    // The public key, then the private key's seed followed by the public key again.
    std::span<const uint8_t> point, both;
    if (!reader.string(point) || !reader.string(both) || (point.size() != kEd25519Bytes) ||
        (both.size() != 2 * kEd25519Bytes) ||
        !std::ranges::equal(both.subspan(kEd25519Bytes), point)) {
      error = "the Ed25519 key is malformed";
      return nullptr;
    }
    key->type_ = KeyType::kEd25519;
    key->key_ = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, nullptr, both.data(), kEd25519Bytes);
    uint8_t made[kEd25519Bytes] = {};
    size_t size = sizeof(made);
    if (!key->key_ || (EVP_PKEY_get_raw_public_key(key->key_, made, &size) != 1) ||
        !std::ranges::equal(std::span(made, size), point)) {
      error = "the Ed25519 key's halves do not match";
      return nullptr;
    }
  } else if (const auto *curve = curveNamed(name)) {
    std::string_view curveName;
    std::span<const uint8_t> point, scalar;
    if (!reader.text(curveName) || !reader.string(point) || !reader.mpint(scalar) ||
        (curveName != curve->curveName)) {
      error = "the ECDSA key is malformed";
      return nullptr;
    }
    key->type_ = curve->type;
    std::unique_ptr<OSSL_PARAM_BLD, FreeBuilder> builder(OSSL_PARAM_BLD_new());
    auto secret = number(scalar);
    if (!builder || !secret ||
        !OSSL_PARAM_BLD_push_utf8_string(builder.get(), OSSL_PKEY_PARAM_GROUP_NAME, curve->group,
                                         0) ||
        !OSSL_PARAM_BLD_push_octet_string(builder.get(), OSSL_PKEY_PARAM_PUB_KEY, point.data(),
                                          point.size()) ||
        !OSSL_PARAM_BLD_push_BN(builder.get(), OSSL_PKEY_PARAM_PRIV_KEY, secret.get())) {
      error = "the ECDSA key could not be read";
      return nullptr;
    }
    key->key_ = fromParameters("EC", builder.get());
    if (!key->key_ || !consistent(key->key_)) {
      error = "the ECDSA key's halves do not match";
      return nullptr;
    }
  } else if (name == kRsa) {
    std::span<const uint8_t> parts[6];
    for (auto &part : parts) {
      if (!reader.mpint(part)) {
        error = "the RSA key is malformed";
        return nullptr;
      }
    }
    // OpenSSH's order: n, e, d, iqmp, p, q. OpenSSL wants d modulo p - 1 and q - 1 besides.
    Number n = number(parts[0]), e = number(parts[1]), d = number(parts[2]),
           iqmp = number(parts[3]), p = number(parts[4]), q = number(parts[5]);
    Number dp(BN_new()), dq(BN_new()), less(BN_new());
    std::unique_ptr<BN_CTX, decltype(&BN_CTX_free)> scratch(BN_CTX_new(), BN_CTX_free);
    std::unique_ptr<OSSL_PARAM_BLD, FreeBuilder> builder(OSSL_PARAM_BLD_new());
    if (!n || !e || !d || !iqmp || !p || !q || !dp || !dq || !less || !scratch || !builder ||
        BN_is_zero(p.get()) || BN_is_zero(q.get()) ||
        !BN_sub(less.get(), p.get(), BN_value_one()) ||
        !BN_mod(dp.get(), d.get(), less.get(), scratch.get()) ||
        !BN_sub(less.get(), q.get(), BN_value_one()) ||
        !BN_mod(dq.get(), d.get(), less.get(), scratch.get())) {
      error = "the RSA key could not be read";
      return nullptr;
    }
    auto bits = static_cast<uint32_t>(BN_num_bits(n.get()));
    if ((bits < kRsaMinimumBits) || (bits > kRsaMaximumBits)) {
      error = "an RSA key of " + std::to_string(bits) + " bits is not held";
      return nullptr;
    }
    const std::pair<const char *, const BIGNUM *> values[] = {
        {OSSL_PKEY_PARAM_RSA_N, n.get()},          {OSSL_PKEY_PARAM_RSA_E, e.get()},
        {OSSL_PKEY_PARAM_RSA_D, d.get()},          {OSSL_PKEY_PARAM_RSA_FACTOR1, p.get()},
        {OSSL_PKEY_PARAM_RSA_FACTOR2, q.get()},    {OSSL_PKEY_PARAM_RSA_EXPONENT1, dp.get()},
        {OSSL_PKEY_PARAM_RSA_EXPONENT2, dq.get()}, {OSSL_PKEY_PARAM_RSA_COEFFICIENT1, iqmp.get()},
    };
    for (const auto &[parameterName, value] : values) {
      if (!OSSL_PARAM_BLD_push_BN(builder.get(), parameterName, value)) {
        error = "the RSA key could not be read";
        return nullptr;
      }
    }
    key->type_ = KeyType::kRsa;
    key->key_ = fromParameters("RSA", builder.get());
    if (!key->key_ || !consistent(key->key_)) {
      error = "the RSA key's parts do not agree";
      return nullptr;
    }
  } else {
    error = "keys of type " + std::string(name) + " are not held";
    return nullptr;
  }

  if (!key->describe(error)) {
    return nullptr;
  }
  return key;
}

std::unique_ptr<SshKey> SshKey::fromSecret(std::span<const uint8_t> secret, std::string &error) {
  Reader reader(secret);
  auto key = read(reader, error);
  if (key && !reader.done()) {
    error = "the key is followed by more";
    return nullptr;
  }
  return key;
}

std::unique_ptr<SshKey> SshKey::generate(KeyType type, uint32_t bits, std::string &error) {
  std::unique_ptr<SshKey> key(new SshKey);
  key->type_ = type;
  if (type == KeyType::kEd25519) {
    key->key_ = EVP_PKEY_Q_keygen(nullptr, nullptr, "ED25519");
  } else if (const auto *curve = curveOf(type)) {
    key->key_ = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", curve->group);
  } else {
    if ((bits < kRsaMinimumBits) || (bits > kRsaMaximumBits)) {
      error = "an RSA key of " + std::to_string(bits) + " bits is not held";
      return nullptr;
    }
    key->key_ = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", static_cast<size_t>(bits));
  }
  if (!key->key_) {
    error = "the key could not be made";
    return nullptr;
  }
  if (!key->describe(error)) {
    return nullptr;
  }
  return key;
}

bool SshKey::describe(std::string &error) {
  Writer publicHalf, both;
  publicHalf.text(typeName());
  both.text(typeName());
  if (type_ == KeyType::kEd25519) {
    uint8_t point[kEd25519Bytes] = {}, seed[2 * kEd25519Bytes] = {};
    size_t pointSize = sizeof(point), seedSize = kEd25519Bytes;
    if ((EVP_PKEY_get_raw_public_key(key_, point, &pointSize) != 1) ||
        (EVP_PKEY_get_raw_private_key(key_, seed, &seedSize) != 1) ||
        (pointSize != kEd25519Bytes) || (seedSize != kEd25519Bytes)) {
      error = "the Ed25519 key could not be described";
      return false;
    }
    std::copy(point, point + kEd25519Bytes, seed + kEd25519Bytes);
    publicHalf.string(point);
    both.string(point);
    both.string(seed);
    OPENSSL_cleanse(seed, sizeof(seed));
    bits_ = 256;
  } else if (const auto *curve = curveOf(type_)) {
    uint8_t point[256] = {};
    size_t pointSize = 0;
    auto secret = parameter(key_, OSSL_PKEY_PARAM_PRIV_KEY);
    if ((EVP_PKEY_get_octet_string_param(key_, OSSL_PKEY_PARAM_PUB_KEY, point, sizeof(point),
                                         &pointSize) != 1) ||
        (pointSize == 0) || (point[0] != 4) || !secret) {
      error = "the ECDSA key could not be described";
      return false;
    }
    publicHalf.text(curve->curveName);
    publicHalf.string(std::span(point, pointSize));
    both.text(curve->curveName);
    both.string(std::span(point, pointSize));
    auto scalar = magnitude(secret.get());
    both.mpint(scalar);
    cleanse(scalar);
    bits_ = curve->bits;
  } else {
    // n, e, d, iqmp, p, q, as OpenSSH writes them.
    const char *names[] = {OSSL_PKEY_PARAM_RSA_N,       OSSL_PKEY_PARAM_RSA_E,
                           OSSL_PKEY_PARAM_RSA_D,       OSSL_PKEY_PARAM_RSA_COEFFICIENT1,
                           OSSL_PKEY_PARAM_RSA_FACTOR1, OSSL_PKEY_PARAM_RSA_FACTOR2};
    Bytes parts[6];
    for (size_t index = 0; index < 6; ++index) {
      auto value = parameter(key_, names[index]);
      if (!value) {
        error = "the RSA key could not be described";
        return false;
      }
      parts[index] = magnitude(value.get());
    }
    publicHalf.mpint(parts[1]);
    publicHalf.mpint(parts[0]);
    for (auto &part : parts) {
      both.mpint(part);
      cleanse(part);
    }
    bits_ = static_cast<uint32_t>(EVP_PKEY_get_bits(key_));
  }
  public_ = std::move(publicHalf.bytes);
  cleanse(secret_);
  secret_ = std::move(both.bytes);
  return true;
}

std::string_view SshKey::typeName() const { return keys::typeName(type_); }

std::string SshKey::fingerprint() const {
  uint8_t digest[EVP_MAX_MD_SIZE] = {};
  unsigned size = 0;
  if (EVP_Digest(public_.data(), public_.size(), digest, &size, EVP_sha256(), nullptr) != 1) {
    return {};
  }
  auto text = base64(std::span(digest, size));
  while (text.ends_with('=')) {
    text.pop_back();
  }
  return "SHA256:" + text;
}

std::string SshKey::publicLine(std::string_view comment) const {
  auto line = std::string(typeName()) + " " + base64(public_);
  if (!comment.empty()) {
    line += " ";
    line += comment;
  }
  return line;
}

Bytes SshKey::sign(std::span<const uint8_t> data, uint32_t flags) const {
  const EVP_MD *hash = nullptr;
  std::string_view algorithm = typeName();
  const auto *curve = curveOf(type_);
  if (curve) {
    hash = curve->hash();
  } else if (type_ == KeyType::kRsa) {
    // SHA-512 if asked for, then SHA-256, then the SHA-1 of the original ssh-rsa.
    if (flags & kRsaSha512) {
      hash = EVP_sha512();
      algorithm = "rsa-sha2-512";
    } else if (flags & kRsaSha256) {
      hash = EVP_sha256();
      algorithm = "rsa-sha2-256";
    } else {
      hash = EVP_sha1();
    }
  }

  std::unique_ptr<EVP_MD_CTX, FreeDigest> context(EVP_MD_CTX_new());
  size_t size = 0;
  if (!context || (EVP_DigestSignInit(context.get(), nullptr, hash, nullptr, key_) != 1) ||
      (EVP_DigestSign(context.get(), nullptr, &size, data.data(), data.size()) != 1)) {
    return {};
  }
  Bytes signature(size);
  if (EVP_DigestSign(context.get(), signature.data(), &size, data.data(), data.size()) != 1) {
    return {};
  }
  signature.resize(size);

  Writer out;
  out.text(algorithm);
  if (curve) {
    // OpenSSL writes DER; SSH wants r and s as mpints.
    const auto *at = signature.data();
    std::unique_ptr<ECDSA_SIG, FreeSignature> parsed(
        d2i_ECDSA_SIG(nullptr, &at, static_cast<long>(signature.size())));
    if (!parsed) {
      return {};
    }
    const BIGNUM *r = nullptr, *s = nullptr;
    ECDSA_SIG_get0(parsed.get(), &r, &s);
    Writer pair;
    pair.mpint(magnitude(r));
    pair.mpint(magnitude(s));
    out.string(pair.bytes);
  } else {
    out.string(signature);
  }
  return std::move(out.bytes);
}
} // namespace desktop::keys
