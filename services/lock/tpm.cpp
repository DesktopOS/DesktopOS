/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Lock
 *   Desktop Core Program
 **********************************************************/
#include "tpm.h"

#include <algorithm>
#include <base/clock.h>
#include <base/log.h>
#include <base/registry.h>
#include <base/timer.h>
#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/params.h>
#include <openssl/rand.h>
#include <string.h>
#include <string_view>

// The commands follow the TCG's TPM 2.0 Library specification, part 3, and the sessions part 1:
// section 19 for HMAC sessions, 21 for parameter encryption, and annex C for salting with ECDH.
namespace desktop::lock {
namespace {
using Bytes = std::vector<uint8_t>;
using namespace std::chrono_literals;

constexpr uint16_t kNoSessions = 0x8001;
constexpr uint16_t kSessions = 0x8002;
constexpr uint32_t kCreatePrimary = 0x131;
constexpr uint32_t kCreate = 0x153;
constexpr uint32_t kLoad = 0x157;
constexpr uint32_t kUnseal = 0x15e;
constexpr uint32_t kFlushContext = 0x165;
constexpr uint32_t kStartAuthSession = 0x176;
constexpr uint32_t kGetCapability = 0x17a;
constexpr uint32_t kOwner = 0x40000001;
constexpr uint32_t kNullHandle = 0x40000007;
constexpr uint32_t kPasswordSession = 0x40000009;

constexpr uint16_t kAes = 0x0006;
constexpr uint16_t kKeyedHash = 0x0008;
constexpr uint16_t kSha256 = 0x000b;
constexpr uint16_t kNull = 0x0010;
constexpr uint16_t kEcc = 0x0023;
constexpr uint16_t kCfb = 0x0043;
constexpr uint16_t kP256 = 0x0003;

// The storage root key's attributes, the TCG template's, and the sealed object's: one fixed to this
// TPM whose auth value its user gives, which the dictionary-attack lockout counts (no noDA).
constexpr uint32_t kFixedTpm = 0x2;
constexpr uint32_t kFixedParent = 0x10;
constexpr uint32_t kSensitiveDataOrigin = 0x20;
constexpr uint32_t kUserWithAuth = 0x40;
constexpr uint32_t kNoDa = 0x400;
constexpr uint32_t kRestricted = 0x10000;
constexpr uint32_t kDecryptKey = 0x20000;
constexpr uint32_t kStorageKey = kFixedTpm | kFixedParent | kSensitiveDataOrigin | kUserWithAuth |
                                 kNoDa | kRestricted | kDecryptKey;
constexpr uint32_t kSealedObject = kFixedTpm | kFixedParent | kUserWithAuth;

// A session's attributes: the command's first parameter encrypted, and the response's.
constexpr uint8_t kDecryptParameter = 0x20;
constexpr uint8_t kEncryptParameter = 0x40;

constexpr size_t kDigest = 32;
constexpr size_t kName = 2 + kDigest;
constexpr size_t kCoordinate = 32;
constexpr size_t kNonce = 32;
constexpr size_t kHeader = 10;

// TPM_RC_LOCKOUT, and the format-one codes, which also name the handle, session or parameter.
constexpr uint32_t kLockout = 0x921;
constexpr uint32_t kAuthFail = 0x0e;
constexpr uint32_t kBadAuth = 0x22;
constexpr uint32_t kIntegrity = 0x1f;

bool formatOne(uint32_t code, uint32_t number) {
  return (code & 0x80) && ((code & 0x3f) == number);
}

// TPM_CAP_TPM_PROPERTIES, and the properties the lockout is: TPM_PT_PERMANENT, whose bit 9 is
// inLockout, then the lockout counter, its most, and its interval.
constexpr uint32_t kCapabilityProperties = 6;
constexpr uint32_t kPermanent = 0x200;
constexpr uint32_t kLockoutCounter = 0x20e;
constexpr uint32_t kInLockout = 1u << 9;

class Writer {
public:
  void u8(uint8_t value) { bytes.push_back(value); }
  void u16(uint16_t value) {
    u8(static_cast<uint8_t>(value >> 8));
    u8(static_cast<uint8_t>(value));
  }
  void u32(uint32_t value) {
    u16(static_cast<uint16_t>(value >> 16));
    u16(static_cast<uint16_t>(value));
  }
  void raw(const uint8_t *at, size_t length) { bytes.insert(bytes.end(), at, at + length); }
  void raw(const Bytes &from) { raw(from.data(), from.size()); }
  void sized(const uint8_t *at, size_t length) {
    u16(static_cast<uint16_t>(length));
    raw(at, length);
  }
  void sized(const Bytes &from) { sized(from.data(), from.size()); }

  Bytes bytes;
};

// Reads what a TPM or a disk gave. A read past the end leaves it failed and reads zeros.
class Reader {
public:
  Reader(const uint8_t *at, size_t length) : at_(at), end_(at + length) {}
  explicit Reader(const Bytes &from) : Reader(from.data(), from.size()) {}

  bool ok() const { return ok_; }
  bool finished() const { return ok_ && (at_ == end_); }
  size_t left() const { return static_cast<size_t>(end_ - at_); }

  const uint8_t *raw(size_t length) {
    if (!ok_ || (left() < length)) {
      ok_ = false;
      return nullptr;
    }
    auto at = at_;
    at_ += length;
    return at;
  }
  uint8_t u8() {
    auto at = raw(1);
    return at ? at[0] : 0;
  }
  uint16_t u16() {
    auto at = raw(2);
    return at ? static_cast<uint16_t>((at[0] << 8) | at[1]) : 0;
  }
  uint32_t u32() {
    auto at = raw(4);
    return at ? (static_cast<uint32_t>(at[0]) << 24) | (static_cast<uint32_t>(at[1]) << 16) |
                    (static_cast<uint32_t>(at[2]) << 8) | at[3]
              : 0;
  }
  Bytes sized() {
    auto length = u16();
    auto at = raw(length);
    return at ? Bytes(at, at + length) : Bytes();
  }

private:
  const uint8_t *at_;
  const uint8_t *end_;
  bool ok_ = true;
};

// A command: its tag, size, code and handles, its authorization area if it has sessions, then its
// parameters.
Bytes frame(uint32_t code, const std::vector<uint32_t> &handles, const Bytes *authorization,
            const Bytes &parameters) {
  Writer writer;
  writer.u16(authorization ? kSessions : kNoSessions);
  writer.u32(0);
  writer.u32(code);
  for (auto handle : handles) {
    writer.u32(handle);
  }
  if (authorization) {
    writer.u32(static_cast<uint32_t>(authorization->size()));
    writer.raw(*authorization);
  }
  writer.raw(parameters);
  auto size = static_cast<uint32_t>(writer.bytes.size());
  for (int at = 0; at < 4; ++at) {
    writer.bytes[2 + at] = static_cast<uint8_t>(size >> (24 - 8 * at));
  }
  return writer.bytes;
}

// The empty password session, for an entity whose auth value is empty and which no secret
// crosses: the owner hierarchy, and the storage root key loading what it sealed.
Bytes passwordAuthorization() {
  Writer writer;
  writer.u32(kPasswordSession);
  writer.u16(0);
  writer.u8(0);
  writer.u16(0);
  return writer.bytes;
}

uint32_t responseCode(const Bytes &response) {
  Reader reader(response);
  reader.u16();
  reader.u32();
  auto code = reader.u32();
  return reader.ok() ? code : ~0u;
}

bool random(uint8_t *into, size_t length) {
  return RAND_bytes(into, static_cast<int>(length)) == 1;
}

void put32(uint8_t into[4], uint32_t value) {
  for (int at = 0; at < 4; ++at) {
    into[at] = static_cast<uint8_t>(value >> (24 - 8 * at));
  }
}

class Hash {
public:
  Hash() : context_(EVP_MD_CTX_new()) {
    ok_ = context_ && (EVP_DigestInit_ex(context_, EVP_sha256(), nullptr) == 1);
  }
  ~Hash() { EVP_MD_CTX_free(context_); }
  Hash(const Hash &) = delete;
  Hash &operator=(const Hash &) = delete;

  Hash &add(const uint8_t *at, size_t length) {
    ok_ = ok_ && (EVP_DigestUpdate(context_, at, length) == 1);
    return *this;
  }
  Hash &add(const Bytes &from) { return add(from.data(), from.size()); }
  Hash &add(std::string_view text) {
    return add(reinterpret_cast<const uint8_t *>(text.data()), text.size());
  }
  Hash &add32(uint32_t value) {
    uint8_t bytes[4];
    put32(bytes, value);
    return add(bytes, sizeof(bytes));
  }
  bool finish(uint8_t into[kDigest]) {
    unsigned length = 0;
    return ok_ && (EVP_DigestFinal_ex(context_, into, &length) == 1) && (length == kDigest);
  }

private:
  EVP_MD_CTX *context_;
  bool ok_ = false;
};

class Hmac {
public:
  Hmac(const uint8_t *key, size_t length) {
    auto *mac = EVP_MAC_fetch(nullptr, "HMAC", nullptr);
    context_ = mac ? EVP_MAC_CTX_new(mac) : nullptr;
    EVP_MAC_free(mac);
    char digest[] = "SHA256";
    OSSL_PARAM params[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_MAC_PARAM_DIGEST, digest, 0),
        OSSL_PARAM_construct_end(),
    };
    ok_ = context_ && length && (EVP_MAC_init(context_, key, length, params) == 1);
  }
  explicit Hmac(const Bytes &key) : Hmac(key.data(), key.size()) {}
  ~Hmac() { EVP_MAC_CTX_free(context_); }
  Hmac(const Hmac &) = delete;
  Hmac &operator=(const Hmac &) = delete;

  Hmac &add(const uint8_t *at, size_t length) {
    ok_ = ok_ && (EVP_MAC_update(context_, at, length) == 1);
    return *this;
  }
  Hmac &add(const Bytes &from) { return add(from.data(), from.size()); }
  Hmac &add(std::string_view text) {
    return add(reinterpret_cast<const uint8_t *>(text.data()), text.size());
  }
  Hmac &add32(uint32_t value) {
    uint8_t bytes[4];
    put32(bytes, value);
    return add(bytes, sizeof(bytes));
  }
  bool finish(uint8_t into[kDigest]) {
    size_t length = 0;
    return ok_ && (EVP_MAC_final(context_, into, &length, kDigest) == 1) && (length == kDigest);
  }

private:
  EVP_MAC_CTX *context_ = nullptr;
  bool ok_ = false;
};

// KDFa (part 1, 11.4.10.2): SP 800-108's counter mode over HMAC-SHA256, the label with its
// terminating zero.
bool kdfa(const Bytes &key, std::string_view label, const Bytes &contextU, const Bytes &contextV,
          uint8_t *into, size_t length) {
  const uint8_t zero = 0;
  for (uint32_t counter = 1, done = 0; done < length; ++counter) {
    uint8_t block[kDigest];
    if (!Hmac(key)
             .add32(counter)
             .add(label)
             .add(&zero, 1)
             .add(contextU)
             .add(contextV)
             .add32(static_cast<uint32_t>(8 * length))
             .finish(block)) {
      return false;
    }
    auto taken = std::min(kDigest, length - done);
    memcpy(into + done, block, taken);
    OPENSSL_cleanse(block, sizeof(block));
    done += static_cast<uint32_t>(taken);
  }
  return true;
}

// KDFe (part 1, 11.4.10.3) for one digest's worth: SP 800-56A's concatenation KDF over SHA-256.
bool kdfe(const Secret &z, std::string_view use, const Bytes &partyU, const Bytes &partyV,
          uint8_t into[kDigest]) {
  const uint8_t zero = 0;
  return Hash()
      .add32(1)
      .add(z.data(), z.size())
      .add(use)
      .add(&zero, 1)
      .add(partyU)
      .add(partyV)
      .finish(into);
}

// AES-128-CFB in place, the key and IV from KDFa as part 1, 21.3 has them.
bool cfb(bool encrypting, const uint8_t keyAndIv[32], uint8_t *data, size_t length) {
  auto *cipher = EVP_CIPHER_fetch(nullptr, "AES-128-CFB", nullptr);
  auto *context = EVP_CIPHER_CTX_new();
  int moved = 0;
  int last = 0;
  auto ok = cipher && context &&
            (EVP_CipherInit_ex2(context, cipher, keyAndIv, keyAndIv + 16, encrypting ? 1 : 0,
                                nullptr) == 1) &&
            (EVP_CipherUpdate(context, data, &moved, data, static_cast<int>(length)) == 1) &&
            (EVP_CipherFinal_ex(context, data + moved, &last) == 1);
  EVP_CIPHER_CTX_free(context);
  EVP_CIPHER_free(cipher);
  return ok;
}

// The first parameter, a TPM2B, encrypted or decrypted in place: its bytes, not its size.
bool cryptFirst(bool encrypting, const Bytes &key, const Bytes &newer, const Bytes &older,
                Bytes &parameters) {
  Reader reader(parameters);
  auto length = reader.u16();
  if (!reader.ok() || (reader.left() < length)) {
    return false;
  }
  uint8_t keyAndIv[32];
  auto ok = kdfa(key, "CFB", newer, older, keyAndIv, sizeof(keyAndIv)) &&
            cfb(encrypting, keyAndIv, parameters.data() + 2, length);
  OPENSSL_cleanse(keyAndIv, sizeof(keyAndIv));
  return ok;
}

// An object's name: its name algorithm, then the digest of its public area under that algorithm.
Bytes nameOf(const Bytes &publicArea) {
  Bytes name(kName);
  name[0] = static_cast<uint8_t>(kSha256 >> 8);
  name[1] = static_cast<uint8_t>(kSha256);
  if (!Hash().add(publicArea).finish(name.data() + 2)) {
    return Bytes();
  }
  return name;
}

// The TCG's template for an ECC P-256 storage root key (TCG TPM v2.0 Provisioning Guidance), with
// an empty unique field, which other software using the template gets the same key from.
Bytes storageKeyTemplate() {
  Writer writer;
  writer.u16(kEcc);
  writer.u16(kSha256);
  writer.u32(kStorageKey);
  writer.u16(0);
  writer.u16(kAes);
  writer.u16(128);
  writer.u16(kCfb);
  writer.u16(kNull);
  writer.u16(kP256);
  writer.u16(kNull);
  writer.u16(0);
  writer.u16(0);
  return writer.bytes;
}

// A keyed hash object that only holds data, for sealing.
Bytes sealedTemplate() {
  Writer writer;
  writer.u16(kKeyedHash);
  writer.u16(kSha256);
  writer.u32(kSealedObject);
  writer.u16(0);
  writer.u16(kNull);
  writer.u16(0);
  return writer.bytes;
}

// An auth value as the TPM keeps it, with trailing zeros removed (part 1, 19.6.4), which the key
// of every HMAC it checks uses.
Bytes trimmed(const Secret &auth) {
  Bytes value(auth.data(), auth.data() + auth.size());
  while (!value.empty() && !value.back()) {
    value.pop_back();
  }
  return value;
}

// An ephemeral P-256 key, its coordinates, and the x coordinate of its product with the point
// (`peerX`, `peerY`), which libcrypto checks is on the curve: ECDH, as a salt for a session needs.
bool ecdh(const uint8_t peerX[kCoordinate], const uint8_t peerY[kCoordinate], Bytes &ownX,
          Bytes &ownY, Secret &shared) {
  EVP_PKEY *own = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256");
  EVP_PKEY *peer = nullptr;
  EVP_PKEY_CTX *building = EVP_PKEY_CTX_new_from_name(nullptr, "EC", nullptr);
  EVP_PKEY_CTX *deriving = nullptr;
  BIGNUM *x = nullptr;
  BIGNUM *y = nullptr;

  uint8_t point[1 + 2 * kCoordinate];
  point[0] = 4;
  memcpy(point + 1, peerX, kCoordinate);
  memcpy(point + 1 + kCoordinate, peerY, kCoordinate);
  char group[] = "prime256v1";
  OSSL_PARAM params[] = {
      OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME, group, 0),
      OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_PUB_KEY, point, sizeof(point)),
      OSSL_PARAM_construct_end(),
  };

  ownX.assign(kCoordinate, 0);
  ownY.assign(kCoordinate, 0);
  shared = Secret(kCoordinate);
  size_t length = 0;
  auto ok = own && building && (EVP_PKEY_fromdata_init(building) == 1) &&
            (EVP_PKEY_fromdata(building, &peer, EVP_PKEY_PUBLIC_KEY, params) == 1) &&
            (EVP_PKEY_get_bn_param(own, OSSL_PKEY_PARAM_EC_PUB_X, &x) == 1) &&
            (EVP_PKEY_get_bn_param(own, OSSL_PKEY_PARAM_EC_PUB_Y, &y) == 1) &&
            (BN_bn2binpad(x, ownX.data(), kCoordinate) == static_cast<int>(kCoordinate)) &&
            (BN_bn2binpad(y, ownY.data(), kCoordinate) == static_cast<int>(kCoordinate)) &&
            (deriving = EVP_PKEY_CTX_new_from_pkey(nullptr, own, nullptr)) &&
            (EVP_PKEY_derive_init(deriving) == 1) &&
            (EVP_PKEY_derive_set_peer(deriving, peer) == 1) &&
            (EVP_PKEY_derive(deriving, nullptr, &length) == 1) && (length == kCoordinate) &&
            (EVP_PKEY_derive(deriving, shared.data(), &length) == 1) && (length == kCoordinate);
  BN_free(x);
  BN_free(y);
  EVP_PKEY_CTX_free(deriving);
  EVP_PKEY_CTX_free(building);
  EVP_PKEY_free(peer);
  EVP_PKEY_free(own);
  return ok;
}

// What a sealed secret keeps: the storage root key's name, then the object's public and private
// areas, each with its size.
struct Kept {
  Bytes parent;
  Bytes publicArea;
  Bytes privateArea;
};

bool readKept(const Bytes &sealed, Kept &into) {
  if (sealed.size() > kMostSealed) {
    return false;
  }
  Reader reader(sealed);
  into.parent = reader.sized();
  into.publicArea = reader.sized();
  into.privateArea = reader.sized();
  return reader.finished() && (into.parent.size() == kName) && !into.publicArea.empty() &&
         !into.privateArea.empty();
}
} // namespace

// The storage root key, loaded: its handle, its name, and its point.
struct Tpm::Primary {
  uint32_t handle = 0;
  Bytes name;
  uint8_t x[kCoordinate] = {};
  uint8_t y[kCoordinate] = {};
};

// An HMAC session salted with the storage root key and bound to nothing: its handle, its key, and
// the TPM's last nonce.
struct Tpm::Session {
  uint32_t handle = 0;
  Secret key;
  Bytes nonce;

  // A command through this session for an entity whose trimmed auth value is `auth`, named by
  // `names`: its authorization area, with the first parameter encrypted when `attributes` asks.
  bool authorize(const Bytes &auth, uint32_t code, const std::vector<Bytes> &names,
                 uint8_t attributes, Bytes &parameters, Bytes &caller, Bytes &into) const {
    Bytes value(key.data(), key.data() + key.size());
    value.insert(value.end(), auth.begin(), auth.end());
    caller.assign(kNonce, 0);
    if (!random(caller.data(), caller.size()) ||
        ((attributes & kDecryptParameter) && !cryptFirst(true, value, caller, nonce, parameters))) {
      OPENSSL_cleanse(value.data(), value.size());
      return false;
    }

    uint8_t command[kDigest];
    uint8_t hmac[kDigest];
    Hash hash;
    hash.add32(code);
    for (const auto &name : names) {
      hash.add(name);
    }
    auto ok =
        hash.add(parameters).finish(command) &&
        Hmac(value).add(command, kDigest).add(caller).add(nonce).add(&attributes, 1).finish(hmac);
    OPENSSL_cleanse(value.data(), value.size());
    if (!ok) {
      return false;
    }
    Writer writer;
    writer.u32(handle);
    writer.sized(caller);
    writer.u8(attributes);
    writer.sized(hmac, kDigest);
    into = writer.bytes;
    return true;
  }

  // The parameters of a response to a command `authorize` made, once its HMAC checks, with the
  // first decrypted when `attributes` asked; `handles` is how many come before them.
  bool verify(const Bytes &auth, uint32_t code, const Bytes &caller, uint8_t attributes,
              const Bytes &response, size_t handles, Bytes &parameters) {
    Reader reader(response);
    reader.raw(kHeader);
    for (size_t at = 0; at < handles; ++at) {
      reader.u32();
    }
    auto length = reader.u32();
    auto at = reader.raw(length);
    auto newer = reader.sized();
    auto answered = reader.u8();
    auto hmac = reader.sized();
    if (!at || !reader.finished() || (hmac.size() != kDigest)) {
      return false;
    }
    parameters.assign(at, at + length);

    Bytes value(key.data(), key.data() + key.size());
    value.insert(value.end(), auth.begin(), auth.end());
    uint8_t result[kDigest];
    uint8_t expected[kDigest];
    auto ok = Hash().add32(0).add32(code).add(parameters).finish(result) &&
              Hmac(value)
                  .add(result, kDigest)
                  .add(newer)
                  .add(caller)
                  .add(&answered, 1)
                  .finish(expected) &&
              !CRYPTO_memcmp(expected, hmac.data(), kDigest);
    nonce = newer;
    ok = ok &&
         (!(attributes & kEncryptParameter) || cryptFirst(false, value, newer, caller, parameters));
    OPENSSL_cleanse(value.data(), value.size());
    return ok;
  }
};

Tpm::~Tpm() = default;

base::Async<std::unique_ptr<Tpm>> Tpm::open(base::Executor &executor,
                                            std::chrono::nanoseconds wait) {
  auto opened = co_await base::openService(executor, "devices");
  if (!opened.ok()) {
    base::logError("The device registry could not be reached (%ld).",
                   static_cast<long>(opened.status()));
    co_return nullptr;
  }
  base::rpc::Client transport(executor, opened.handles.service.take(),
                              rpc::DeviceRegistry::kInterfaceId);
  rpc::DeviceRegistry::Client registry(transport);
  transport.start();

  auto until = base::deadlineAfter(wait);
  for (;;) {
    auto listing = registry.listRequest();
    listing.setClass("tpm");
    auto listed = co_await listing.send();
    if (listed.ok() && listed.results().getDevices().size()) {
      auto request = registry.openRequest();
      request.setName(listed.results().getDevices()[0]);
      auto reached = co_await request.send();
      if (!reached.ok()) {
        base::logError("The TPM could not be opened (%ld).", static_cast<long>(reached.status()));
        co_return nullptr;
      }
      auto device = std::make_unique<base::rpc::Client>(executor, reached.handles.device.take(),
                                                        rpc::Tpm::kInterfaceId);
      device->start();
      co_return std::make_unique<Tpm>(std::move(device));
    }
    if (base::MonotonicClock::now() >= until) {
      co_return nullptr;
    }
    auto timer = base::Timer::create();
    timer.setAfter(250ms);
    if (co_await base::Awaitable(executor, timer.handle()) != SystemCallError::kSuccess) {
      co_return nullptr;
    }
  }
}

base::Async<SystemCallError> Tpm::submit(const std::vector<uint8_t> &command,
                                         std::vector<uint8_t> &response) {
  auto request = client_->submitRequest();
  request.setCommand(capnp::Data::Reader(command.data(), command.size()));
  auto answered = co_await request.send();
  response.clear();
  if (answered.ok()) {
    auto given = answered.results().getResponse();
    response.assign(given.begin(), given.end());
  }
  co_return answered.status();
}

base::Async<bool> Tpm::flush(uint32_t handle) {
  Writer parameters;
  parameters.u32(handle);
  Bytes response;
  auto sent = co_await submit(frame(kFlushContext, {}, nullptr, parameters.bytes), response);
  co_return (sent == SystemCallError::kSuccess) && !responseCode(response);
}

base::Async<Unsealed> Tpm::createPrimary(Primary &into) {
  Writer parameters;
  parameters.u16(4);
  parameters.u16(0);
  parameters.u16(0);
  parameters.sized(storageKeyTemplate());
  parameters.u16(0);
  parameters.u32(0);
  auto authorization = passwordAuthorization();
  Bytes response;
  auto sent =
      co_await submit(frame(kCreatePrimary, {kOwner}, &authorization, parameters.bytes), response);
  auto code = responseCode(response);
  if ((sent != SystemCallError::kSuccess) || code) {
    if (formatOne(code, kBadAuth) || formatOne(code, kAuthFail)) {
      co_return Unsealed::kOwnerPassword;
    }
    base::logError("The TPM's storage root key could not be made (%ld, %#x).",
                   static_cast<long>(sent), code);
    co_return Unsealed::kFailed;
  }

  // Its handle, then outPublic, creationData, creationHash, creationTicket and name.
  Reader reader(response);
  reader.raw(kHeader);
  into.handle = reader.u32();
  reader.u32();
  auto publicArea = reader.sized();
  reader.sized();
  reader.sized();
  reader.u16();
  reader.u32();
  reader.sized();
  into.name = reader.sized();
  if (!reader.ok()) {
    co_return Unsealed::kFailed;
  }

  // The template given, with the point in place of its empty unique field.
  Reader area(publicArea);
  auto expected = storageKeyTemplate();
  auto fixed = area.raw(expected.size() - 4);
  auto x = area.sized();
  auto y = area.sized();
  if (!fixed || !area.finished() || memcmp(fixed, expected.data(), expected.size() - 4) ||
      (x.size() != kCoordinate) || (y.size() != kCoordinate) || (nameOf(publicArea) != into.name)) {
    base::logError("The TPM's storage root key is not the one its template makes.");
    (void)co_await flush(into.handle);
    co_return Unsealed::kFailed;
  }
  memcpy(into.x, x.data(), kCoordinate);
  memcpy(into.y, y.data(), kCoordinate);
  co_return Unsealed::kUnsealed;
}

base::Async<Unsealed> Tpm::startSession(const Primary &primary, Session &into) {
  Bytes ownX;
  Bytes ownY;
  Secret shared;
  Bytes caller(kNonce);
  if (!ecdh(primary.x, primary.y, ownX, ownY, shared) || !random(caller.data(), caller.size())) {
    co_return Unsealed::kFailed;
  }

  Writer salt;
  salt.sized(ownX);
  salt.sized(ownY);
  Writer parameters;
  parameters.sized(caller);
  parameters.sized(salt.bytes);
  parameters.u8(0);
  parameters.u16(kAes);
  parameters.u16(128);
  parameters.u16(kCfb);
  parameters.u16(kSha256);
  Bytes response;
  auto sent = co_await submit(
      frame(kStartAuthSession, {primary.handle, kNullHandle}, nullptr, parameters.bytes), response);
  auto code = responseCode(response);
  if ((sent != SystemCallError::kSuccess) || code) {
    base::logError("The TPM did not start a session (%ld, %#x).", static_cast<long>(sent), code);
    co_return Unsealed::kFailed;
  }
  Reader reader(response);
  reader.raw(kHeader);
  into.handle = reader.u32();
  into.nonce = reader.sized();
  if (!reader.finished() || (into.nonce.size() < 16)) {
    co_return Unsealed::kFailed;
  }

  // The salt from ECDH with the storage root key, and the session's key from the salt and both
  // nonces.
  Bytes tpmX(primary.x, primary.x + kCoordinate);
  Secret saltKey(kDigest);
  into.key = Secret(kDigest);
  auto ok = kdfe(shared, "SECRET", ownX, tpmX, saltKey.data());
  Bytes saltBytes(saltKey.data(), saltKey.data() + saltKey.size());
  ok = ok && kdfa(saltBytes, "ATH", into.nonce, caller, into.key.data(), into.key.size());
  OPENSSL_cleanse(saltBytes.data(), saltBytes.size());
  if (!ok) {
    (void)co_await flush(into.handle);
    co_return Unsealed::kFailed;
  }
  co_return Unsealed::kUnsealed;
}

base::Async<Unsealed> Tpm::seal(const Secret &auth, const Secret &secret,
                                std::vector<uint8_t> &sealed) {
  sealed.clear();
  if ((auth.size() != kTpmAuthSize) || (secret.size() != kTpmSecretSize)) {
    co_return Unsealed::kFailed;
  }
  Primary primary;
  if (auto made = co_await createPrimary(primary); made != Unsealed::kUnsealed) {
    co_return made;
  }
  Session session;
  if (auto started = co_await startSession(primary, session); started != Unsealed::kUnsealed) {
    (void)co_await flush(primary.handle);
    co_return started;
  }

  // inSensitive, whose bytes the session encrypts: the auth value and the secret.
  auto value = trimmed(auth);
  Writer sensitive;
  sensitive.sized(value);
  sensitive.sized(secret.data(), secret.size());
  Writer parameters;
  parameters.sized(sensitive.bytes);
  parameters.sized(sealedTemplate());
  parameters.u16(0);
  parameters.u32(0);
  OPENSSL_cleanse(sensitive.bytes.data(), sensitive.bytes.size());
  OPENSSL_cleanse(value.data(), value.size());

  Bytes caller;
  Bytes authorization;
  Bytes response;
  auto result = Unsealed::kFailed;
  if (session.authorize({}, kCreate, {primary.name}, kDecryptParameter, parameters.bytes, caller,
                        authorization)) {
    auto sent = co_await submit(frame(kCreate, {primary.handle}, &authorization, parameters.bytes),
                                response);
    auto code = responseCode(response);
    Bytes answered;
    if ((sent == SystemCallError::kSuccess) && !code &&
        session.verify({}, kCreate, caller, kDecryptParameter, response, 0, answered)) {
      Reader reader(answered);
      auto privateArea = reader.sized();
      auto publicArea = reader.sized();
      if (reader.ok() && !privateArea.empty() && !publicArea.empty()) {
        Writer kept;
        kept.sized(primary.name);
        kept.sized(publicArea);
        kept.sized(privateArea);
        if (kept.bytes.size() <= kMostSealed) {
          sealed = std::move(kept.bytes);
          result = Unsealed::kUnsealed;
        }
      }
    } else {
      base::logError("The TPM did not seal (%ld, %#x).", static_cast<long>(sent), code);
    }
  }
  OPENSSL_cleanse(parameters.bytes.data(), parameters.bytes.size());
  (void)co_await flush(session.handle);
  (void)co_await flush(primary.handle);
  co_return result;
}

base::Async<Unsealed> Tpm::unseal(const std::vector<uint8_t> &sealed, const Secret &auth,
                                  Secret &secret) {
  secret.clear();
  Kept kept;
  if (!readKept(sealed, kept) || (auth.size() != kTpmAuthSize)) {
    co_return Unsealed::kFailed;
  }
  Primary primary;
  if (auto made = co_await createPrimary(primary); made != Unsealed::kUnsealed) {
    co_return made;
  }
  if (primary.name != kept.parent) {
    (void)co_await flush(primary.handle);
    co_return Unsealed::kOtherTpm;
  }

  // The object, loaded under the storage root key, which takes the empty password.
  Writer loading;
  loading.sized(kept.privateArea);
  loading.sized(kept.publicArea);
  auto password = passwordAuthorization();
  Bytes response;
  auto sent = co_await submit(frame(kLoad, {primary.handle}, &password, loading.bytes), response);
  auto code = responseCode(response);
  if ((sent != SystemCallError::kSuccess) || code) {
    (void)co_await flush(primary.handle);
    if (formatOne(code, kIntegrity)) {
      co_return Unsealed::kOtherTpm;
    }
    base::logError("The TPM did not load what it sealed (%ld, %#x).", static_cast<long>(sent),
                   code);
    co_return Unsealed::kFailed;
  }
  Reader loaded(response);
  loaded.raw(kHeader);
  auto object = loaded.u32();
  auto name = nameOf(kept.publicArea);
  if (!loaded.ok() || name.empty()) {
    (void)co_await flush(primary.handle);
    co_return Unsealed::kFailed;
  }

  auto result = Unsealed::kFailed;
  Session session;
  if (co_await startSession(primary, session) == Unsealed::kUnsealed) {
    auto value = trimmed(auth);
    Bytes parameters;
    Bytes caller;
    Bytes authorization;
    if (session.authorize(value, kUnseal, {name}, kEncryptParameter, parameters, caller,
                          authorization)) {
      sent = co_await submit(frame(kUnseal, {object}, &authorization, parameters), response);
      code = responseCode(response);
      Bytes answered;
      if (sent != SystemCallError::kSuccess) {
        base::logError("The TPM did not answer an unseal (%ld).", static_cast<long>(sent));
      } else if (formatOne(code, kAuthFail) || formatOne(code, kBadAuth)) {
        result = Unsealed::kRefused;
      } else if (code == kLockout) {
        result = Unsealed::kLockedOut;
      } else if (code) {
        base::logError("The TPM did not unseal (%#x).", code);
      } else if (session.verify(value, kUnseal, caller, kEncryptParameter, response, 0, answered)) {
        Reader reader(answered);
        auto data = reader.sized();
        if (reader.finished() && (data.size() == kTpmSecretSize)) {
          secret = Secret(data.size());
          memcpy(secret.data(), data.data(), data.size());
          result = Unsealed::kUnsealed;
        }
        OPENSSL_cleanse(data.data(), data.size());
        OPENSSL_cleanse(answered.data(), answered.size());
      } else {
        base::logError("The TPM's answer to an unseal did not check.");
      }
      OPENSSL_cleanse(response.data(), response.size());
    }
    OPENSSL_cleanse(value.data(), value.size());
    (void)co_await flush(session.handle);
  }
  (void)co_await flush(object);
  (void)co_await flush(primary.handle);
  co_return result;
}

base::Async<bool> Tpm::lockout(Lockout &into) {
  auto ask = [this](uint32_t first, uint32_t count,
                    std::vector<uint32_t> &values) -> base::Async<bool> {
    Writer parameters;
    parameters.u32(kCapabilityProperties);
    parameters.u32(first);
    parameters.u32(count);
    Bytes response;
    auto sent = co_await submit(frame(kGetCapability, {}, nullptr, parameters.bytes), response);
    if ((sent != SystemCallError::kSuccess) || responseCode(response)) {
      co_return false;
    }
    Reader reader(response);
    reader.raw(kHeader);
    reader.u8();
    reader.u32();
    auto listed = reader.u32();
    values.clear();
    for (uint32_t at = 0; reader.ok() && (at < listed); ++at) {
      auto property = reader.u32();
      auto value = reader.u32();
      if (property == first + at) {
        values.push_back(value);
      }
    }
    co_return reader.ok() && (values.size() == count);
  };

  std::vector<uint32_t> permanent;
  std::vector<uint32_t> counters;
  if (!co_await ask(kPermanent, 1, permanent) || !co_await ask(kLockoutCounter, 3, counters)) {
    co_return false;
  }
  into.locked = permanent[0] & kInLockout;
  into.failures = counters[0];
  into.most = counters[1];
  into.interval = counters[2];
  co_return true;
}
} // namespace desktop::lock
