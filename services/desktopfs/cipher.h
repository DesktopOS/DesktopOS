/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   desktopfs
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <stddef.h>
#include <stdint.h>

// The cipher an encrypted desktopfs volume's blocks are under: AES-256-XTS (IEEE 1619), each
// 4096-byte block a data unit and its number in the volume the tweak, run on the processor's AES
// instructions. See services/encryption-proposal.md#the-cipher.
//
// Nothing here reads a disk or allocates. DesktopFs encrypts and decrypts blocks with it as they
// pass between the page cache and the block driver, and mkdesktopfs writes an encrypted empty
// volume with it; the keys that unlock a volume are derived elsewhere, by the Lock service.
namespace desktop::filesystem::desktopfs {

constexpr size_t kCipherBlock = 4096;

// XTS's two AES-256 keys, the data key then the tweak key.
constexpr size_t kCipherKeySize = 64;

class Cipher {
public:
  Cipher() = default;
  ~Cipher() { clear(); }
  Cipher(const Cipher &) = delete;
  Cipher &operator=(const Cipher &) = delete;

  // Whether this processor has AES instructions. Without them nothing is encrypted: AES in software
  // is slow, and in tables it leaks through the cache.
  static bool available();

  // Takes a key, expanding it into round keys. False, keeping no key, if the processor has no AES
  // instructions.
  bool setKey(const uint8_t key[kCipherKeySize]);

  bool keyed() const { return keyed_; }

  // Encrypts or decrypts one block in place, `block` being its number in the volume.
  void encrypt(uint64_t block, uint8_t *data) const;
  void decrypt(uint64_t block, uint8_t *data) const;

  // Forgets the key, overwriting the round keys.
  void clear();

private:
  // AES-256's fifteen round keys for encrypting with the data key and the tweak key, and for
  // decrypting with the data key, in the order each architecture's instructions use them.
  alignas(16) uint8_t encrypting_[15][16] = {};
  alignas(16) uint8_t decrypting_[15][16] = {};
  alignas(16) uint8_t tweaking_[15][16] = {};
  bool keyed_ = false;
};
} // namespace desktop::filesystem::desktopfs
