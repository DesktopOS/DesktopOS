/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 **********************************************************/
// The SMB client's cryptography against the specifications' examples: NTLMv2 from [MS-NLMP] 4.2.4,
// and SMB 3.1.1's pre-authentication hash, keys, signing and encryption from Microsoft's
// Open Specifications blog (smbvectors.h). AES-128-GMAC signing has no published example; useSmb
// signs with it against Samba.
#include "smbvectors.h"

#include <base/log.h>
#include <smb/crypto.h>
#include <smb/ntlm.h>
#include <string.h>
#include <string>
#include <string_view>

namespace {
using namespace desktop::smb;

Bytes hex(std::string_view text) {
  Bytes bytes;
  auto digit = [](char character) {
    return (character <= '9') ? character - '0' : (character | 0x20) - 'a' + 10;
  };
  for (size_t at = 0; at + 1 < text.size(); at += 2) {
    bytes.push_back(static_cast<uint8_t>((digit(text[at]) << 4) | digit(text[at + 1])));
  }
  return bytes;
}

template <size_t Length> Bytes bytes(const uint8_t (&array)[Length], size_t length = Length) {
  return Bytes(array, array + length);
}

uint64_t number(std::string_view text) {
  uint64_t value = 0;
  for (auto character : text) {
    value =
        (value << 4) |
        static_cast<uint64_t>((character <= '9') ? character - '0' : (character | 0x20) - 'a' + 10);
  }
  return value;
}

// One of the encryption post's sessions: its keys from its session key and pre-authentication hash,
// the final session setup response signed with the signing key, a WRITE encrypted and a READ's
// response decrypted.
struct Encrypted {
  const char *name;
  Cipher cipher;
  std::string_view setupResponse, preauth, sessionKey, signingKey, encryptionKey, decryptionKey,
      applicationKey, sessionId, writeNonce, writePlain, writeTransformed, replyTransformed,
      replyPlain;
};
} // namespace

int useSmbVectors() {
  int failures = 0;
  auto check = [&](const char *what, bool passed) {
    if (!passed) {
      desktop::base::logError("SMB vectors: %s does not match.", what);
      ++failures;
    }
  };

  // NTLMv2 ([MS-NLMP] 4.2.4): user "User", domain "Domain", password "Password", time zero and a
  // client challenge of 0xaa.
  uint8_t ntowf[16];
  check("NTOWFv2", ntowfv2("Password", "User", "Domain", ntowf) &&
                       (bytes(ntowf) == hex("0c868a403bfd7a93a3001ef22ef02e3f")));
  const uint8_t server[8] = {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef};
  const uint8_t client[8] = {0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa};
  auto blob =
      ntlm::clientBlob(0, client,
                       hex("02000c0044006f006d00610069006e0001000c00530065007200760065007200"
                           "00000000"));
  Responses responses;
  check("NTLMv2's responses", respond(ntowf, server, client, blob, responses));
  check("NTProofStr", Bytes(responses.nt.begin(), responses.nt.begin() + 16) ==
                          hex("68cd0ab851e51c96aabc927bebef6a1c"));
  check("the response's blob", Bytes(responses.nt.begin() + 16, responses.nt.end()) == blob);
  check("the session base key",
        bytes(responses.sessionBaseKey) == hex("8de40ccadbc14a82f15cb0ad0de95ca3"));
  check("LMv2", responses.lm == hex("86c35097ac9cec102554764a57cccc19aaaaaaaaaaaaaaaa"));

  // A session's pre-authentication hash, through negotiation and both setup requests.
  using namespace smbvectors;
  uint8_t hash[64] = {};
  preauthenticate(hash, hex(kNegotiateRequest));
  check("the hash after NEGOTIATE", bytes(hash) == hex(kAfterNegotiateRequest));
  preauthenticate(hash, hex(kNegotiateResponse));
  check("the hash after its response", bytes(hash) == hex(kAfterNegotiateResponse));
  preauthenticate(hash, hex(kSetupRequest1));
  check("the hash after SESSION_SETUP", bytes(hash) == hex(kAfterSetupRequest1));
  preauthenticate(hash, hex(kSetupResponse1));
  check("the hash after its challenge", bytes(hash) == hex(kAfterSetupResponse1));
  preauthenticate(hash, hex(kSetupRequest2));
  check("the hash after authenticating", bytes(hash) == hex(kAfterSetupRequest2));

  Keys keys;
  check("deriving keys", derive(hex(kSessionKey), hash, Cipher::kAes128Gcm, keys));
  check("the signing key", bytes(keys.signing) == hex(kSigningKey));
  check("the encryption key", bytes(keys.encryption, 16) == hex(kEncryptionKey));
  check("the decryption key", bytes(keys.decryption, 16) == hex(kDecryptionKey));
  check("the application key", bytes(keys.application) == hex(kApplicationKey));
  uint8_t signature[16];
  auto signedResponse = hex(kSetupResponse2);
  check("the final response's CMAC signature",
        sign(Signing::kAesCmac, keys.signing, signedResponse, signature) &&
            !memcmp(signature, signedResponse.data() + kSignatureOffset, 16));

  const Encrypted sessions[] = {
      {"AES-128-GCM", Cipher::kAes128Gcm, kGcmSetupResponse, kGcmPreauth, kGcmSessionKey,
       kGcmSigningKey, kGcmEncryptionKey, kGcmDecryptionKey, kGcmApplicationKey, kGcmSessionId,
       kGcmWriteNonce, kGcmWritePlain, kGcmWriteTransformed, kGcmReplyTransformed, kGcmReplyPlain},
      {"AES-128-CCM", Cipher::kAes128Ccm, kCcmSetupResponse, kCcmPreauth, kCcmSessionKey,
       kCcmSigningKey, kCcmEncryptionKey, kCcmDecryptionKey, kCcmApplicationKey, kCcmSessionId,
       kCcmWriteNonce, kCcmWritePlain, kCcmWriteTransformed, kCcmReplyTransformed, kCcmReplyPlain},
  };
  for (const auto &session : sessions) {
    auto preauth = hex(session.preauth);
    uint8_t context[64];
    memcpy(context, preauth.data(), sizeof(context));
    Keys derived;
    auto ok = derive(hex(session.sessionKey), context, session.cipher, derived) &&
              (bytes(derived.signing) == hex(session.signingKey)) &&
              (bytes(derived.encryption, 16) == hex(session.encryptionKey)) &&
              (bytes(derived.decryption, 16) == hex(session.decryptionKey)) &&
              (bytes(derived.application) == hex(session.applicationKey));
    auto response = hex(session.setupResponse);
    ok = ok && sign(Signing::kAesCmac, derived.signing, response, signature) &&
         !memcmp(signature, response.data() + kSignatureOffset, 16);
    if (!ok) {
      desktop::base::logError("SMB vectors: the %s session's keys or signature do not match.",
                              session.name);
      ++failures;
      continue;
    }

    uint8_t nonce[16] = {};
    auto given = hex(session.writeNonce);
    memcpy(nonce, given.data(), given.size());
    Bytes transformed;
    if (!encrypt(session.cipher, {derived.encryption, 16}, number(session.sessionId), nonce,
                 hex(session.writePlain), transformed) ||
        (transformed != hex(session.writeTransformed))) {
      desktop::base::logError("SMB vectors: %s encrypts the WRITE differently.", session.name);
      ++failures;
    }
    auto reply = hex(session.replyTransformed);
    Bytes plain;
    if (!decrypt(session.cipher, {derived.decryption, 16}, reply, plain) ||
        (plain != hex(session.replyPlain))) {
      desktop::base::logError("SMB vectors: %s decrypts the READ's response differently.",
                              session.name);
      ++failures;
    }
    if (transformSession(reply) != number(session.sessionId)) {
      desktop::base::logError("SMB vectors: %s's transform header names another session.",
                              session.name);
      ++failures;
    }
    reply.back() ^= 1;
    if (decrypt(session.cipher, {derived.decryption, 16}, reply, plain)) {
      desktop::base::logError("SMB vectors: %s decrypted a changed message.", session.name);
      ++failures;
    }
  }

  // GMAC has no published example, so this only checks that a response and a request with one
  // identifier are signed differently, as its nonce says which each is.
  Bytes message = hex(kSetupResponse2);
  uint8_t asResponse[16];
  uint8_t asRequest[16];
  auto ok = sign(Signing::kAesGmac, keys.signing, message, asResponse);
  message[16] &= ~kFlagResponse;
  ok = ok && sign(Signing::kAesGmac, keys.signing, message, asRequest);
  check("GMAC's nonce", ok && memcmp(asResponse, asRequest, 16));
  return failures;
}
