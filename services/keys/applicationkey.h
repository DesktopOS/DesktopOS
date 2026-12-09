/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Applications' keys
 *   Desktop Key Agent
 **********************************************************/
#pragma once
#include "store.h"
#include <cstdint>
#include <span>
#include <vector>

// Making and using the key pairs the agent holds for applications, through OpenSSL. Every half,
// signature and shared secret is the raw bytes RFC 8032 and RFC 7748 give it. See
// services/keys.md#application-keys.
namespace desktop::keys {

// A new pair, its public half in `key` and its private half in `secret`.
bool makeApplicationKey(ApplicationKeyType type, std::vector<uint8_t> &key,
                        std::vector<uint8_t> &secret);

// The Ed25519 signature of `data` with the private half `secret`.
bool signWith(std::span<const uint8_t> secret, std::span<const uint8_t> data,
              std::vector<uint8_t> &signature);

// What the private half `secret` and the public half `peer` agree on by X25519. False for a peer
// of small order, with which every key agrees on zero.
bool agreeWith(std::span<const uint8_t> secret, std::span<const uint8_t> peer,
               std::vector<uint8_t> &shared);
} // namespace desktop::keys
