/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SSH keys
 *   Desktop Key Agent
 **********************************************************/
#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

typedef struct evp_pkey_st EVP_PKEY;

// The SSH keys the agent holds: their wire format (RFC 4251 section 5), and signing with them
// through OpenSSL, as OpenSSH's sshkey.c does for the key types it is given. See
// services/keys.md#the-ssh-agent-protocol.
namespace desktop::keys {

using Bytes = std::vector<uint8_t>;

// Reads the SSH wire format's pieces from a buffer, each failing at the end of it.
class Reader {
public:
  explicit Reader(std::span<const uint8_t> data) : data_(data) {}

  bool byte(uint8_t &value);
  bool u32(uint32_t &value);
  bool string(std::span<const uint8_t> &value);
  bool text(std::string_view &value);

  // An mpint that must not be negative, as its magnitude: big-endian with no leading zero.
  bool mpint(std::span<const uint8_t> &value);

  bool boolean(bool &value);
  bool done() const { return data_.empty(); }

private:
  std::span<const uint8_t> data_;
};

// Writes the same pieces.
class Writer {
public:
  void byte(uint8_t value) { bytes.push_back(value); }
  void u32(uint32_t value);
  void string(std::span<const uint8_t> value);
  void text(std::string_view value);

  // A non-negative integer from its big-endian magnitude, leading zeros allowed.
  void mpint(std::span<const uint8_t> magnitude);

  Bytes bytes;
};

std::string base64(std::span<const uint8_t> data);

// Decodes base64 with or without its padding; false for anything else.
bool fromBase64(std::string_view text, Bytes &into);

// The key types the agent holds. OpenSSH's others, DSA, certificates and security keys, are
// refused.
enum class KeyType : uint8_t { kEd25519, kEcdsaP256, kEcdsaP384, kEcdsaP521, kRsa };

// Signature flags of SSH_AGENTC_SIGN_REQUEST, which choose an RSA key's hash.
inline constexpr uint32_t kRsaSha256 = 2;
inline constexpr uint32_t kRsaSha512 = 4;

// RSA keys are refused below this many bits, as OpenSSH refuses them.
inline constexpr uint32_t kRsaMinimumBits = 1024;
inline constexpr uint32_t kRsaMaximumBits = 16384;

// A private key, ready to sign. The agent never gives its private parts to anyone; secret() is
// what it keeps in its store.
class SshKey {
public:
  ~SshKey();
  SshKey(const SshKey &) = delete;
  SshKey &operator=(const SshKey &) = delete;

  // Reads what SSH_AGENTC_ADD_IDENTITY carries after its message type and before the comment: the
  // key type's name and its private parts, as OpenSSH's sshkey_private_serialize writes them. Null,
  // with `error` set, for a type this does not hold, a malformed key or one whose public half does
  // not match its private half.
  static std::unique_ptr<SshKey> read(Reader &reader, std::string &error);

  // The same, from a whole buffer such as secret() made, with nothing after the key.
  static std::unique_ptr<SshKey> fromSecret(std::span<const uint8_t> secret, std::string &error);

  // A new key: `bits` is the modulus for RSA and ignored for the others.
  static std::unique_ptr<SshKey> generate(KeyType type, uint32_t bits, std::string &error);

  KeyType type() const { return type_; }
  uint32_t bits() const { return bits_; }

  // The type as SSH names it, such as ssh-ed25519.
  std::string_view typeName() const;

  // The public key as SSH sends it, which a sign request names the key by.
  const Bytes &publicBlob() const { return public_; }

  // The private key in the form read() takes.
  const Bytes &secret() const { return secret_; }

  // SHA256:<base64 without padding> of the public blob, as ssh-keygen -l prints it.
  std::string fingerprint() const;

  // The public key as a line of authorized_keys: its type, the blob in base64 and `comment`.
  std::string publicLine(std::string_view comment) const;

  // `data` signed as a sign request with `flags` asks, as the signature blob the protocol answers
  // with: the signature type's name, then the signature. Empty if it could not be made.
  Bytes sign(std::span<const uint8_t> data, uint32_t flags) const;

private:
  SshKey() = default;

  // Fills public_ and bits_ from key_, and secret_ from the private parts.
  bool describe(std::string &error);

  KeyType type_ = KeyType::kEd25519;
  uint32_t bits_ = 0;
  EVP_PKEY *key_ = nullptr;
  Bytes public_;
  Bytes secret_;
};

std::string_view typeName(KeyType type);
} // namespace desktop::keys
