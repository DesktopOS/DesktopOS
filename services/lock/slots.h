/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Lock
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <string_view>
#include <vector>

// What an encrypted volume's key area holds, and the keys it wraps: a password slot and a recovery
// slot, each wrapping a key of 256 bits, and under that key, the volume's key for each key
// generation it is under. See services/encryption-proposal.md#keys and #the-key-area.
//
// Over OpenSSL's libcrypto: Argon2id stretches the password, HKDF-SHA256 derives each wrapping key,
// and AES-256-GCM wraps, so a wrong password or recovery key, or a changed slot, fails to unwrap
// rather than giving a wrong key. mkdesktopfs --encrypt makes a key area; the `lock` command opens
// one and adds and drops volume slots as a volume is converted; the Lock service keeps the
// person's record in the user volume's.
namespace desktop::lock {

// The key the slots wrap: the person's on the user volume, the volume's own otherwise.
constexpr size_t kWrappingKeySize = 32;

// A volume's key, for AES-256-XTS.
constexpr size_t kVolumeKeySize = 64;

// A recovery key's random bits, written as eight groups of four hexadecimal digits.
constexpr size_t kRecoveryKeySize = 16;

// Argon2id's parameters, which a password slot records: memory in KiB, passes and lanes. Each is
// checked against bounds when read, since whoever holds a disk can write its key area.
struct Stretch {
  uint32_t memory = 256 * 1024;
  uint32_t passes = 3;
  uint32_t lanes = 4;
};

// Bytes that are overwritten when they go.
class Secret {
public:
  Secret() = default;
  explicit Secret(size_t size) : bytes_(size) {}
  ~Secret() { clear(); }
  Secret(Secret &&other) noexcept : bytes_(std::move(other.bytes_)) {}
  Secret &operator=(Secret &&other) noexcept;
  Secret(const Secret &) = delete;
  Secret &operator=(const Secret &) = delete;

  uint8_t *data() { return bytes_.data(); }
  const uint8_t *data() const { return bytes_.data(); }
  size_t size() const { return bytes_.size(); }
  void clear();

private:
  std::vector<uint8_t> bytes_;
};

// One volume key a key area gives, and the generation it is for.
struct VolumeKey {
  uint16_t generation = 0;
  Secret key;
};

// Makes a key area for a volume newly encrypted under `volumeKey`, kVolumeKeySize random bytes it
// also makes, as key generation `generation`: a new wrapping key under `password` and a new
// recovery key, which it returns as it is written down. False if libcrypto failed.
bool makeKeyArea(std::string_view password, const Stretch &stretch, uint16_t generation,
                 std::vector<uint8_t> &area, Secret &volumeKey, std::string &recovery);

enum class Opened {
  kOpened,

  // The password or recovery key is not the one the slot was made with, or the slot was changed.
  kRefused,

  // The area holds no slot of that kind, or one this cannot read.
  kNoSlot,
  kFailed,
};

// The volume keys a key area holds, opened with its password or its recovery key, oldest
// generation first, which is the order a volume is given them in.
Opened openWithPassword(const std::vector<uint8_t> &area, std::string_view password,
                        std::vector<VolumeKey> &into);
Opened openWithRecovery(const std::vector<uint8_t> &area, std::string_view recovery,
                        std::vector<VolumeKey> &into);

// The wrapping key alone, under the password or the recovery key: on the user volume, the person's
// key, which a key area holds whether or not the volume is encrypted. kOpened with no volume key.
Opened openPassword(const std::vector<uint8_t> &area, std::string_view password, Secret &wrapping);
Opened openRecovery(const std::vector<uint8_t> &area, std::string_view recovery, Secret &wrapping);

// The volume keys under a wrapping key, oldest generation first; none for a volume in the clear.
Opened volumeKeys(const std::vector<uint8_t> &area, const Secret &wrapping,
                  std::vector<VolumeKey> &into);

// Whether a key area has a password slot, which is whether a password is set.
bool hasPassword(const std::vector<uint8_t> &area);

// The key generations a key area holds volume slots for, oldest first, which are in the clear
// beside each slot. Empty for an area this does not read.
std::vector<uint16_t> volumeGenerations(const std::vector<uint8_t> &area);

// `area` with a volume slot for key generation `generation` added, wrapping a new random volume
// key under `wrapping`, which `volumeKey` gets: what a volume converted to that generation is
// under. False for an area this does not read, one with a slot of that generation, or if libcrypto
// failed.
bool addVolumeKey(const std::vector<uint8_t> &area, const Secret &wrapping, uint16_t generation,
                  std::vector<uint8_t> &into, Secret &volumeKey);

// `area` without the volume slots of generations below `below`, every other record kept: what a
// volume no part of which is under one of them any longer has no need of. It needs no secret. False
// for an area this does not read.
bool dropVolumeKeys(const std::vector<uint8_t> &area, uint16_t below, std::vector<uint8_t> &into);

// The key the key store is encrypted under, from the person's key: HKDF-SHA256 with info of its
// own, so it is no other key. False if libcrypto failed. See services/keys.md#the-store.
constexpr size_t kStoreKeySize = 32;
bool storeKey(const Secret &wrapping, Secret &into);

// The generation below which a volume needs no slot, as Vfs.encryption describes it: the lowest it
// is under, the one it converts from included. Zero, which drops nothing, for one in the clear and
// not converting from a key, since a conversion just starting may be under a newer generation than
// the volume yet says, and its slot is in the area already. See services/storage.md#the-key-area.
uint16_t neededFrom(uint16_t key, bool converting, uint16_t from);

// A key area holding a new wrapping key, under `password` and a new recovery key, which it
// returns as it is written down, and no volume key: the person's record on a user volume in the
// clear. False if libcrypto failed.
bool makeRecord(std::string_view password, const Stretch &stretch, std::vector<uint8_t> &area,
                Secret &wrapping, std::string &recovery);

// `area` with its password slot replaced by one wrapping `wrapping` under `password`, every other
// record kept. False for an area this does not read, or if libcrypto failed.
bool setPassword(const std::vector<uint8_t> &area, std::string_view password,
                 const Stretch &stretch, const Secret &wrapping, std::vector<uint8_t> &into);

// A recovery key as written, eight groups of four hexadecimal digits, and as typed, which may have
// any case and any dashes and spaces. False for text that is not one.
std::string recoveryText(const uint8_t key[kRecoveryKeySize]);
bool parseRecovery(std::string_view text, uint8_t into[kRecoveryKeySize]);

// One line of a secret from standard input, without its line ending, with echo turned off when
// that is a terminal, which is asked with `prompt`. False at end of input with nothing read.
bool readSecret(const char *prompt, std::string &into);
} // namespace desktop::lock
