/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Public keys as a person gives them
 *   Desktop SSH Server
 **********************************************************/
#pragma once
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The public halves of SSH keys as files hold them, a line each, which a person pastes to let the
// key log in to this computer. See services/ssh.md#keys.
namespace desktop::ssh {

// The longest line read, which holds an RSA key of the largest size accepted.
inline constexpr size_t kLongestLine = 8192;

// The bits an RSA key must have.
inline constexpr size_t kLeastRsaBits = 2048;
inline constexpr size_t kMostRsaBits = 16384;

struct PublicKey {
  // The type as SSH names it, such as ssh-ed25519, and the key as SSH sends it, which starts with
  // that name.
  std::string type;
  std::vector<uint8_t> blob;

  // What the line says after the key, usually who made it and where.
  std::string comment;

  // The type and the key in base64, which is how a key is kept and compared.
  std::string text() const;
};

// Reads one line of a .pub file or of an authorized_keys file without options. Nothing, with
// `problem` a sentence for the person, for anything else: no key, a private key, a type no login
// takes, a certificate, options, or a key too short.
std::optional<PublicKey> readPublicKey(std::string_view line, std::string &problem);

// The same from the key as SSH sends it.
std::optional<PublicKey> readPublicKey(std::span<const uint8_t> blob, std::string &problem);

// What the types are called to a person: "Ed25519", "RSA", "ECDSA" or "security key".
std::string kindOf(std::string_view type);
} // namespace desktop::ssh
