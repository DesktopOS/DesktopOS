/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Lock
 *   Desktop Core Program
 **********************************************************/
#include "slots.h"

#include <algorithm>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

namespace desktop::lock {
namespace {

// The payload's layout, little-endian: a version, then records, each a kind and a length and then
// that many bytes. A reader passes over kinds it does not know.
constexpr uint32_t kVersion = 1;
constexpr size_t kRecordHeader = 4;

enum Kind : uint16_t {
  // The wrapping key under a password: the salt, Argon2id's memory, passes and lanes, then the
  // nonce, the wrapped key and the tag.
  kPassword = 1,

  // The wrapping key under the recovery key: the salt, then the nonce, the wrapped key and the tag.
  kRecovery = 2,

  // A volume key under the wrapping key: its generation and two bytes of zeros, the salt, then the
  // nonce, the wrapped key and the tag.
  kVolume = 3,
};

constexpr size_t kSaltSize = 16;
constexpr size_t kNonceSize = 12;
constexpr size_t kTagSize = 16;

// Where each record's nonce starts, everything before it being authenticated with the wrapped key.
constexpr size_t kPasswordSealed = kSaltSize + 12;
constexpr size_t kRecoverySealed = kSaltSize;
constexpr size_t kVolumeSealed = 4 + kSaltSize;

constexpr size_t kPasswordSize = kPasswordSealed + kNonceSize + kWrappingKeySize + kTagSize;
constexpr size_t kRecoverySize = kRecoverySealed + kNonceSize + kWrappingKeySize + kTagSize;
constexpr size_t kVolumeSize = kVolumeSealed + kNonceSize + kVolumeKeySize + kTagSize;

// Argon2id's bounds, in the units Stretch has: up to 1 GiB, as the proposal tunes it, and at least
// what RFC 9106 allows for the lanes.
constexpr uint32_t kMostMemory = 1024 * 1024;
constexpr uint32_t kMostPasses = 16;
constexpr uint32_t kMostLanes = 16;

// HKDF's info for each key it derives, so no two are ever the same key.
constexpr std::string_view kPasswordInfo = "desktop password slot";
constexpr std::string_view kRecoveryInfo = "desktop recovery slot";
constexpr std::string_view kVolumeInfo = "desktop volume key";
constexpr std::string_view kStoreInfo = "desktop key store";

void put16(std::vector<uint8_t> &into, uint16_t value) {
  into.push_back(static_cast<uint8_t>(value));
  into.push_back(static_cast<uint8_t>(value >> 8));
}

void put32(std::vector<uint8_t> &into, uint32_t value) {
  for (unsigned shift = 0; shift < 32; shift += 8) {
    into.push_back(static_cast<uint8_t>(value >> shift));
  }
}

uint16_t get16(const uint8_t *at) { return static_cast<uint16_t>(at[0] | (at[1] << 8)); }

uint32_t get32(const uint8_t *at) {
  return static_cast<uint32_t>(at[0]) | (static_cast<uint32_t>(at[1]) << 8) |
         (static_cast<uint32_t>(at[2]) << 16) | (static_cast<uint32_t>(at[3]) << 24);
}

bool random(uint8_t *into, size_t length) {
  return RAND_bytes(into, static_cast<int>(length)) == 1;
}

bool argon2id(std::string_view password, const uint8_t salt[kSaltSize], const Stretch &stretch,
              uint8_t into[kWrappingKeySize]) {
  auto *kdf = EVP_KDF_fetch(nullptr, "ARGON2ID", nullptr);
  auto *context = kdf ? EVP_KDF_CTX_new(kdf) : nullptr;
  EVP_KDF_free(kdf);
  if (!context) {
    return false;
  }

  uint32_t passes = stretch.passes;
  uint32_t lanes = stretch.lanes;
  uint32_t memory = stretch.memory;
  uint32_t threads = 1;
  OSSL_PARAM params[] = {
      OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_PASSWORD,
                                        const_cast<char *>(password.data()), password.size()),
      OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, const_cast<uint8_t *>(salt),
                                        kSaltSize),
      OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ITER, &passes),
      OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_THREADS, &threads),
      OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_LANES, &lanes),
      OSSL_PARAM_construct_uint32(OSSL_KDF_PARAM_ARGON2_MEMCOST, &memory),
      OSSL_PARAM_construct_end(),
  };
  auto ok = EVP_KDF_derive(context, into, kWrappingKeySize, params) == 1;
  EVP_KDF_CTX_free(context);
  return ok;
}

bool hkdf(const uint8_t *key, size_t length, const uint8_t *salt, size_t saltLength,
          std::string_view info, uint8_t into[kWrappingKeySize]) {
  auto *kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
  auto *context = kdf ? EVP_KDF_CTX_new(kdf) : nullptr;
  EVP_KDF_free(kdf);
  if (!context) {
    return false;
  }

  char digest[] = "SHA256";
  OSSL_PARAM params[5];
  size_t count = 0;
  params[count++] = OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest, 0);
  params[count++] =
      OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, const_cast<uint8_t *>(key), length);
  if (saltLength) {
    params[count++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT,
                                                        const_cast<uint8_t *>(salt), saltLength);
  }
  params[count++] = OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO,
                                                      const_cast<char *>(info.data()), info.size());
  params[count] = OSSL_PARAM_construct_end();
  auto ok = EVP_KDF_derive(context, into, kWrappingKeySize, params) == 1;
  EVP_KDF_CTX_free(context);
  return ok;
}

// AES-256-GCM over `length` bytes, authenticating `aad` with them. Opening fails on a tag that
// does not match.
bool seal(const uint8_t key[kWrappingKeySize], const uint8_t nonce[kNonceSize],
          const std::vector<uint8_t> &aad, const uint8_t *plain, size_t length, uint8_t *into,
          uint8_t tag[kTagSize]) {
  auto *cipher = EVP_CIPHER_fetch(nullptr, "AES-256-GCM", nullptr);
  auto *context = EVP_CIPHER_CTX_new();
  int moved = 0;
  auto ok = cipher && context && (EVP_EncryptInit_ex2(context, cipher, key, nonce, nullptr) == 1) &&
            (EVP_EncryptUpdate(context, nullptr, &moved, aad.data(),
                               static_cast<int>(aad.size())) == 1) &&
            (EVP_EncryptUpdate(context, into, &moved, plain, static_cast<int>(length)) == 1) &&
            (EVP_EncryptFinal_ex(context, into + moved, &moved) == 1);
  if (ok) {
    OSSL_PARAM params[] = {
        OSSL_PARAM_construct_octet_string(OSSL_CIPHER_PARAM_AEAD_TAG, tag, kTagSize),
        OSSL_PARAM_construct_end(),
    };
    ok = EVP_CIPHER_CTX_get_params(context, params) == 1;
  }
  EVP_CIPHER_CTX_free(context);
  EVP_CIPHER_free(cipher);
  return ok;
}

bool unseal(const uint8_t key[kWrappingKeySize], const uint8_t nonce[kNonceSize],
            const std::vector<uint8_t> &aad, const uint8_t *sealed, size_t length,
            const uint8_t tag[kTagSize], uint8_t *into) {
  auto *cipher = EVP_CIPHER_fetch(nullptr, "AES-256-GCM", nullptr);
  auto *context = EVP_CIPHER_CTX_new();
  int moved = 0;
  uint8_t expected[kTagSize];
  memcpy(expected, tag, kTagSize);
  OSSL_PARAM params[] = {
      OSSL_PARAM_construct_octet_string(OSSL_CIPHER_PARAM_AEAD_TAG, expected, kTagSize),
      OSSL_PARAM_construct_end(),
  };
  auto ok = cipher && context && (EVP_DecryptInit_ex2(context, cipher, key, nonce, nullptr) == 1) &&
            (EVP_DecryptUpdate(context, nullptr, &moved, aad.data(),
                               static_cast<int>(aad.size())) == 1) &&
            (EVP_DecryptUpdate(context, into, &moved, sealed, static_cast<int>(length)) == 1) &&
            (EVP_CIPHER_CTX_set_params(context, params) == 1) &&
            (EVP_DecryptFinal_ex(context, into + moved, &moved) == 1);
  EVP_CIPHER_CTX_free(context);
  EVP_CIPHER_free(cipher);
  if (!ok) {
    OPENSSL_cleanse(into, length);
  }
  return ok;
}

// What a record's wrapped key is authenticated with: its kind and length, and its bytes before the
// nonce.
std::vector<uint8_t> associated(uint16_t kind, uint16_t length, const uint8_t *record,
                                size_t before) {
  std::vector<uint8_t> aad;
  put16(aad, kind);
  put16(aad, length);
  aad.insert(aad.end(), record, record + before);
  return aad;
}

// Appends a record wrapping `key` under `wrapping`, `prefix` being its bytes before the nonce.
bool addRecord(std::vector<uint8_t> &area, uint16_t kind, std::vector<uint8_t> prefix,
               const uint8_t wrapping[kWrappingKeySize], const uint8_t *key, size_t length) {
  auto size = static_cast<uint16_t>(prefix.size() + kNonceSize + length + kTagSize);
  uint8_t nonce[kNonceSize];
  if (!random(nonce, sizeof(nonce))) {
    return false;
  }

  std::vector<uint8_t> wrapped(length);
  uint8_t tag[kTagSize];
  if (!seal(wrapping, nonce, associated(kind, size, prefix.data(), prefix.size()), key, length,
            wrapped.data(), tag)) {
    return false;
  }

  put16(area, kind);
  put16(area, size);
  area.insert(area.end(), prefix.begin(), prefix.end());
  area.insert(area.end(), nonce, nonce + kNonceSize);
  area.insert(area.end(), wrapped.begin(), wrapped.end());
  area.insert(area.end(), tag, tag + kTagSize);
  return true;
}

// Unwraps a record's key, `before` being where its nonce is.
bool openRecord(uint16_t kind, const uint8_t *record, uint16_t length, size_t before,
                const uint8_t wrapping[kWrappingKeySize], uint8_t *into, size_t size) {
  if (length != before + kNonceSize + size + kTagSize) {
    return false;
  }
  const auto *nonce = record + before;
  return unseal(wrapping, nonce, associated(kind, length, record, before), nonce + kNonceSize, size,
                nonce + kNonceSize + size, into);
}

struct Record {
  uint16_t kind = 0;
  uint16_t length = 0;
  const uint8_t *bytes = nullptr;
};

// The records of a key area, false if it is not one this reads.
bool records(const std::vector<uint8_t> &area, std::vector<Record> &into) {
  if ((area.size() < 4) || (get32(area.data()) != kVersion)) {
    return false;
  }

  for (size_t at = 4; at < area.size();) {
    if (at + kRecordHeader > area.size()) {
      return false;
    }
    Record record{get16(area.data() + at), get16(area.data() + at + 2),
                  area.data() + at + kRecordHeader};
    at += kRecordHeader;
    if (at + record.length > area.size()) {
      return false;
    }
    into.push_back(record);
    at += record.length;
  }
  return true;
}

// The volume keys under a wrapping key, oldest generation first. kFailed for one that does not
// unwrap, and for none.
Opened openVolumes(const std::vector<Record> &found, const uint8_t wrapping[kWrappingKeySize],
                   std::vector<VolumeKey> &into) {
  into.clear();
  for (const auto &record : found) {
    if (record.kind != kVolume) {
      continue;
    }
    if (record.length != kVolumeSize) {
      return Opened::kFailed;
    }

    uint8_t key[kWrappingKeySize];
    VolumeKey volume{get16(record.bytes), Secret(kVolumeKeySize)};
    auto ok = volume.generation &&
              hkdf(wrapping, kWrappingKeySize, record.bytes + 4, kSaltSize, kVolumeInfo, key) &&
              openRecord(kVolume, record.bytes, record.length, kVolumeSealed, key,
                         volume.key.data(), kVolumeKeySize);
    OPENSSL_cleanse(key, sizeof(key));
    if (!ok) {
      return Opened::kFailed;
    }
    into.push_back(std::move(volume));
  }

  std::sort(into.begin(), into.end(), [](const VolumeKey &first, const VolumeKey &second) {
    return first.generation < second.generation;
  });
  return into.empty() ? Opened::kFailed : Opened::kOpened;
}
// A password slot wrapping `wrapping` under `password`, appended to `area`.
bool addPassword(std::vector<uint8_t> &area, std::string_view password, const Stretch &stretch,
                 const uint8_t wrapping[kWrappingKeySize]) {
  uint8_t salt[kSaltSize];
  Secret stretched(kWrappingKeySize);
  Secret key(kWrappingKeySize);
  if (password.empty() || !random(salt, sizeof(salt)) ||
      !argon2id(password, salt, stretch, stretched.data()) ||
      !hkdf(stretched.data(), stretched.size(), nullptr, 0, kPasswordInfo, key.data())) {
    return false;
  }
  std::vector<uint8_t> prefix(salt, salt + kSaltSize);
  put32(prefix, stretch.memory);
  put32(prefix, stretch.passes);
  put32(prefix, stretch.lanes);
  return addRecord(area, kPassword, prefix, key.data(), wrapping, kWrappingKeySize);
}

// A recovery slot wrapping `wrapping` under a new recovery key, appended to `area`, and the key as
// it is written down.
bool addRecovery(std::vector<uint8_t> &area, const uint8_t wrapping[kWrappingKeySize],
                 std::string &recovery) {
  uint8_t salt[kSaltSize];
  Secret recoveryKey(kRecoveryKeySize);
  Secret key(kWrappingKeySize);
  if (!random(recoveryKey.data(), recoveryKey.size()) || !random(salt, sizeof(salt)) ||
      !hkdf(recoveryKey.data(), recoveryKey.size(), salt, kSaltSize, kRecoveryInfo, key.data())) {
    return false;
  }
  std::vector<uint8_t> prefix(salt, salt + kSaltSize);
  if (!addRecord(area, kRecovery, prefix, key.data(), wrapping, kWrappingKeySize)) {
    return false;
  }
  recovery = recoveryText(recoveryKey.data());
  return true;
}

// The wrapping key under the password slot.
Opened unwrapPassword(const std::vector<Record> &found, std::string_view password,
                      Secret &wrapping) {
  auto slot = std::find_if(found.begin(), found.end(),
                           [](const Record &record) { return record.kind == kPassword; });
  if ((slot == found.end()) || (slot->length != kPasswordSize)) {
    return Opened::kNoSlot;
  }

  // Bounds first, since the parameters come from the disk.
  Stretch stretch{get32(slot->bytes + kSaltSize), get32(slot->bytes + kSaltSize + 4),
                  get32(slot->bytes + kSaltSize + 8)};
  if (!stretch.passes || (stretch.passes > kMostPasses) || !stretch.lanes ||
      (stretch.lanes > kMostLanes) || (stretch.memory < 8 * stretch.lanes) ||
      (stretch.memory > kMostMemory)) {
    return Opened::kNoSlot;
  }

  Secret stretched(kWrappingKeySize);
  Secret key(kWrappingKeySize);
  wrapping = Secret(kWrappingKeySize);
  if (!argon2id(password, slot->bytes, stretch, stretched.data()) ||
      !hkdf(stretched.data(), stretched.size(), nullptr, 0, kPasswordInfo, key.data())) {
    return Opened::kFailed;
  }
  if (!openRecord(kPassword, slot->bytes, slot->length, kPasswordSealed, key.data(),
                  wrapping.data(), wrapping.size())) {
    wrapping.clear();
    return Opened::kRefused;
  }
  return Opened::kOpened;
}

// The wrapping key under the recovery slot.
Opened unwrapRecovery(const std::vector<Record> &found, std::string_view recovery,
                      Secret &wrapping) {
  auto slot = std::find_if(found.begin(), found.end(),
                           [](const Record &record) { return record.kind == kRecovery; });
  if ((slot == found.end()) || (slot->length != kRecoverySize)) {
    return Opened::kNoSlot;
  }

  Secret recoveryKey(kRecoveryKeySize);
  if (!parseRecovery(recovery, recoveryKey.data())) {
    return Opened::kRefused;
  }

  Secret key(kWrappingKeySize);
  wrapping = Secret(kWrappingKeySize);
  if (!hkdf(recoveryKey.data(), recoveryKey.size(), slot->bytes, kSaltSize, kRecoveryInfo,
            key.data())) {
    return Opened::kFailed;
  }
  if (!openRecord(kRecovery, slot->bytes, slot->length, kRecoverySealed, key.data(),
                  wrapping.data(), wrapping.size())) {
    wrapping.clear();
    return Opened::kRefused;
  }
  return Opened::kOpened;
}
} // namespace

Secret &Secret::operator=(Secret &&other) noexcept {
  if (this != &other) {
    clear();
    bytes_ = std::move(other.bytes_);
  }
  return *this;
}

void Secret::clear() {
  if (!bytes_.empty()) {
    OPENSSL_cleanse(bytes_.data(), bytes_.size());
  }
  bytes_.clear();
}

// A volume slot for `generation`, wrapping a new random volume key under `wrapping`, appended to
// `area`, and the key.
static bool addVolume(std::vector<uint8_t> &area, const uint8_t wrapping[kWrappingKeySize],
                      uint16_t generation, Secret &volumeKey) {
  volumeKey = Secret(kVolumeKeySize);
  uint8_t salt[kSaltSize];
  Secret key(kWrappingKeySize);
  if (!generation || !random(volumeKey.data(), volumeKey.size()) || !random(salt, sizeof(salt)) ||
      !hkdf(wrapping, kWrappingKeySize, salt, kSaltSize, kVolumeInfo, key.data())) {
    return false;
  }
  std::vector<uint8_t> prefix;
  put16(prefix, generation);
  put16(prefix, 0);
  prefix.insert(prefix.end(), salt, salt + kSaltSize);
  return addRecord(area, kVolume, prefix, key.data(), volumeKey.data(), volumeKey.size());
}

bool makeKeyArea(std::string_view password, const Stretch &stretch, uint16_t generation,
                 std::vector<uint8_t> &area, Secret &volumeKey, std::string &recovery) {
  Secret wrapping;
  return generation && makeRecord(password, stretch, area, wrapping, recovery) &&
         addVolume(area, wrapping.data(), generation, volumeKey);
}

std::vector<uint16_t> volumeGenerations(const std::vector<uint8_t> &area) {
  std::vector<Record> found;
  std::vector<uint16_t> generations;
  if (records(area, found)) {
    for (const auto &record : found) {
      if ((record.kind == kVolume) && (record.length >= 2)) {
        generations.push_back(get16(record.bytes));
      }
    }
  }
  std::sort(generations.begin(), generations.end());
  return generations;
}

bool addVolumeKey(const std::vector<uint8_t> &area, const Secret &wrapping, uint16_t generation,
                  std::vector<uint8_t> &into, Secret &volumeKey) {
  std::vector<Record> found;
  if ((wrapping.size() != kWrappingKeySize) || !records(area, found)) {
    return false;
  }
  auto generations = volumeGenerations(area);
  if (std::find(generations.begin(), generations.end(), generation) != generations.end()) {
    return false;
  }
  into = area;
  return addVolume(into, wrapping.data(), generation, volumeKey);
}

bool storeKey(const Secret &wrapping, Secret &into) {
  into = Secret(kStoreKeySize);
  return (wrapping.size() == kWrappingKeySize) &&
         hkdf(wrapping.data(), wrapping.size(), nullptr, 0, kStoreInfo, into.data());
}

uint16_t neededFrom(uint16_t key, bool converting, uint16_t from) {
  if (converting && from && (!key || (from < key))) {
    return from;
  }
  return key;
}

bool dropVolumeKeys(const std::vector<uint8_t> &area, uint16_t below, std::vector<uint8_t> &into) {
  std::vector<Record> found;
  if (!records(area, found)) {
    return false;
  }
  into.clear();
  put32(into, kVersion);
  for (const auto &record : found) {
    if ((record.kind == kVolume) && (record.length >= 2) && (get16(record.bytes) < below)) {
      continue;
    }
    put16(into, record.kind);
    put16(into, record.length);
    into.insert(into.end(), record.bytes, record.bytes + record.length);
  }
  return true;
}

bool makeRecord(std::string_view password, const Stretch &stretch, std::vector<uint8_t> &area,
                Secret &wrapping, std::string &recovery) {
  wrapping = Secret(kWrappingKeySize);
  if (password.empty() || !random(wrapping.data(), wrapping.size())) {
    return false;
  }
  area.clear();
  put32(area, kVersion);
  return addPassword(area, password, stretch, wrapping.data()) &&
         addRecovery(area, wrapping.data(), recovery);
}

bool setPassword(const std::vector<uint8_t> &area, std::string_view password,
                 const Stretch &stretch, const Secret &wrapping, std::vector<uint8_t> &into) {
  std::vector<Record> found;
  if ((wrapping.size() != kWrappingKeySize) || !records(area, found)) {
    return false;
  }

  // The new slot first, as makeRecord puts it, then everything else as it was.
  into.clear();
  put32(into, kVersion);
  if (!addPassword(into, password, stretch, wrapping.data())) {
    return false;
  }
  for (const auto &record : found) {
    if (record.kind == kPassword) {
      continue;
    }
    put16(into, record.kind);
    put16(into, record.length);
    into.insert(into.end(), record.bytes, record.bytes + record.length);
  }
  return true;
}

bool hasPassword(const std::vector<uint8_t> &area) {
  std::vector<Record> found;
  return records(area, found) && std::any_of(found.begin(), found.end(), [](const Record &record) {
           return record.kind == kPassword;
         });
}

Opened openPassword(const std::vector<uint8_t> &area, std::string_view password, Secret &wrapping) {
  std::vector<Record> found;
  return records(area, found) ? unwrapPassword(found, password, wrapping) : Opened::kNoSlot;
}

Opened openRecovery(const std::vector<uint8_t> &area, std::string_view recovery, Secret &wrapping) {
  std::vector<Record> found;
  return records(area, found) ? unwrapRecovery(found, recovery, wrapping) : Opened::kNoSlot;
}

Opened volumeKeys(const std::vector<uint8_t> &area, const Secret &wrapping,
                  std::vector<VolumeKey> &into) {
  std::vector<Record> found;
  if (!records(area, found) || (wrapping.size() != kWrappingKeySize)) {
    return Opened::kNoSlot;
  }
  auto any = std::any_of(found.begin(), found.end(),
                         [](const Record &record) { return record.kind == kVolume; });
  into.clear();
  return any ? openVolumes(found, wrapping.data(), into) : Opened::kOpened;
}

Opened openWithPassword(const std::vector<uint8_t> &area, std::string_view password,
                        std::vector<VolumeKey> &into) {
  std::vector<Record> found;
  if (!records(area, found)) {
    return Opened::kNoSlot;
  }
  Secret wrapping;
  auto opened = unwrapPassword(found, password, wrapping);
  return (opened == Opened::kOpened) ? openVolumes(found, wrapping.data(), into) : opened;
}

Opened openWithRecovery(const std::vector<uint8_t> &area, std::string_view recovery,
                        std::vector<VolumeKey> &into) {
  std::vector<Record> found;
  if (!records(area, found)) {
    return Opened::kNoSlot;
  }
  Secret wrapping;
  auto opened = unwrapRecovery(found, recovery, wrapping);
  return (opened == Opened::kOpened) ? openVolumes(found, wrapping.data(), into) : opened;
}

std::string recoveryText(const uint8_t key[kRecoveryKeySize]) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string text;
  for (size_t at = 0; at < kRecoveryKeySize; ++at) {
    if (at && !(at % 2)) {
      text += '-';
    }
    text += kDigits[key[at] >> 4];
    text += kDigits[key[at] & 15];
  }
  return text;
}

bool parseRecovery(std::string_view text, uint8_t into[kRecoveryKeySize]) {
  size_t digits = 0;
  for (auto character : text) {
    if ((character == '-') || (character == ' ')) {
      continue;
    }

    int value = -1;
    if ((character >= '0') && (character <= '9')) {
      value = character - '0';
    } else if ((character >= 'a') && (character <= 'f')) {
      value = character - 'a' + 10;
    } else if ((character >= 'A') && (character <= 'F')) {
      value = character - 'A' + 10;
    }
    if ((value < 0) || (digits >= 2 * kRecoveryKeySize)) {
      return false;
    }

    auto &byte = into[digits / 2];
    byte = (digits % 2) ? static_cast<uint8_t>(byte | value) : static_cast<uint8_t>(value << 4);
    ++digits;
  }
  return digits == 2 * kRecoveryKeySize;
}

bool readSecret(const char *prompt, std::string &into) {
  into.clear();
  termios saved{};
  auto terminal = isatty(STDIN_FILENO) && !tcgetattr(STDIN_FILENO, &saved);
  if (terminal) {
    fputs(prompt, stderr);
    fflush(stderr);
    auto quiet = saved;
    quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet);
  }

  // A byte at a time, so nothing of the secret is left in a buffer of stdin's.
  auto any = false;
  for (;;) {
    char character = 0;
    if (read(STDIN_FILENO, &character, 1) != 1) {
      break;
    }
    any = true;
    if (character == '\n') {
      break;
    }
    into += character;
  }
  if (!into.empty() && (into.back() == '\r')) {
    into.pop_back();
  }

  if (terminal) {
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved);
    fputs("\n", stderr);
  }
  return any;
}
} // namespace desktop::lock
