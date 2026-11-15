/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SMB 3.1.1 and NTLMv2 cryptography
 *   Desktop SMB Client
 **********************************************************/
#pragma once
#include <smb/wire.h>
#include <span>
#include <stdint.h>
#include <string>
#include <string_view>

// Everything this client and the key agent compute, through OpenSSL: NTLMv2's responses
// ([MS-NLMP] 3.3.2), the pre-authentication hash and keys of SMB 3.1.1 ([MS-SMB2] 3.1.4.2 and
// 3.2.5.3.1), signing (3.1.4.1) and the transform that encrypts a message (3.1.4.3). The suite
// checks each against the specifications' examples (useSmbVectors).
namespace desktop::smb {

// Encryption ciphers, as negotiation names them ([MS-SMB2] 2.2.3.1.2).
enum class Cipher : uint16_t {
  kNone = 0,
  kAes128Ccm = 1,
  kAes128Gcm = 2,
  kAes256Ccm = 3,
  kAes256Gcm = 4,
};

// Signing algorithms ([MS-SMB2] 2.2.3.1.7).
enum class Signing : uint16_t {
  kHmacSha256 = 0,
  kAesCmac = 1,
  kAesGmac = 2,
};

const char *name(Cipher cipher);
const char *name(Signing signing);

// The bytes a cipher's key holds.
size_t keyLength(Cipher cipher);

// SHA-512 of `hash` followed by `message`, into `hash`: one step of pre-authentication integrity.
void preauthenticate(uint8_t (&hash)[64], std::span<const uint8_t> message);

// A session's keys, derived from its session key and the pre-authentication hash its setup ended
// with.
struct Keys {
  uint8_t signing[16] = {};
  // Client to server and server to client; 16 bytes for AES-128, 32 for AES-256.
  uint8_t encryption[32] = {};
  uint8_t decryption[32] = {};
  uint8_t application[16] = {};
};

// SMB 3.1.1's keys for `cipher`. False if OpenSSL failed.
bool derive(std::span<const uint8_t> sessionKey, const uint8_t (&preauth)[64], Cipher cipher,
            Keys &into);

// The signature of `message`, one SMB2 message whose signature field is ignored (treated as
// zeros), into `into`. False if OpenSSL failed.
bool sign(Signing signing, const uint8_t (&key)[16], std::span<const uint8_t> message,
          uint8_t (&into)[16]);

// `message` encrypted for the server into a transform header and what follows it. `nonce` is used
// once: 11 bytes for CCM, 12 for GCM, from the start of the 16 given.
bool encrypt(Cipher cipher, std::span<const uint8_t> key, uint64_t sessionId,
             const uint8_t (&nonce)[16], std::span<const uint8_t> message, Bytes &into);

// The session a transform header names, or zero if it is not one.
uint64_t transformSession(std::span<const uint8_t> transformed);

// The message a transform header carries, decrypted and checked. False if it is not intact.
bool decrypt(Cipher cipher, std::span<const uint8_t> key, std::span<const uint8_t> transformed,
             Bytes &into);

// NTLMv2: the hash of the password the responses are keyed with, NTOWFv2. The user name is
// uppercased in ASCII only.
bool ntowfv2(std::string_view password, std::string_view user, std::string_view domain,
             uint8_t (&into)[16]);

struct Responses {
  Bytes nt;
  Bytes lm;
  uint8_t sessionBaseKey[16] = {};
};

// NTLMv2's responses to a server challenge, over the client blob ntlm::clientBlob made.
bool respond(const uint8_t (&ntowf)[16], const uint8_t (&serverChallenge)[8],
             const uint8_t (&clientChallenge)[8], std::span<const uint8_t> blob, Responses &into);

// The whole answer to a server's challenge with a password, as the key agent computes it for
// Keys.ntlm: the user and domain to name, from a user name written USER or DOMAIN\USER, and the
// responses over a client challenge of random bytes. They are dated with the target information's
// timestamp where it has one, and the LMv2 response is then left empty, as [MS-NLMP] 3.1.5.1.2 has
// a client do. False for a server challenge not of 8 bytes.
struct Answer {
  std::string user;
  std::string domain;
  Responses responses;
};
bool answer(std::string_view password, std::string_view username,
            std::span<const uint8_t> serverChallenge, std::span<const uint8_t> targetInfo,
            Answer &into);
} // namespace desktop::smb
