/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SMB 3.1.1 and NTLMv2 cryptography
 *   Desktop SMB Client
 **********************************************************/
#include <algorithm>
#include <ctime>
#include <memory>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <smb/crypto.h>
#include <smb/ntlm.h>
#include <string.h>
#include <unistd.h>

namespace desktop::smb {
namespace {

struct FreeCipherContext {
  void operator()(EVP_CIPHER_CTX *context) const { EVP_CIPHER_CTX_free(context); }
};
struct FreeCipher {
  void operator()(EVP_CIPHER *cipher) const { EVP_CIPHER_free(cipher); }
};
struct FreeDigestContext {
  void operator()(EVP_MD_CTX *context) const { EVP_MD_CTX_free(context); }
};

// One-shot MACs through OpenSSL's provider names. `subalgorithm` is HMAC's digest or CMAC's cipher.
bool mac(const char *algorithm, const char *subalgorithm, std::span<const uint8_t> key,
         std::span<const uint8_t> data, uint8_t *into, size_t length) {
  uint8_t out[EVP_MAX_MD_SIZE];
  size_t produced = 0;
  if (!EVP_Q_mac(nullptr, algorithm, nullptr, subalgorithm, nullptr, key.data(), key.size(),
                 data.data(), data.size(), out, sizeof(out), &produced) ||
      (produced < length)) {
    return false;
  }
  memcpy(into, out, length);
  return true;
}

bool hmacMd5(std::span<const uint8_t> key, std::span<const uint8_t> data, uint8_t (&into)[16]) {
  return mac("HMAC", "MD5", key, data, into, sizeof(into));
}

// MD4 ([RFC 1320]), which NTLM hashes the password with. Written here because OpenSSL keeps it in
// its legacy provider, which would have to be loaded alongside the default one in every process
// that hashes a password.
void md4(std::span<const uint8_t> data, uint8_t (&into)[16]) {
  uint32_t state[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
  auto rotate = [](uint32_t value, int bits) { return (value << bits) | (value >> (32 - bits)); };
  auto block = [&](const uint8_t *bytes) {
    uint32_t x[16];
    for (int index = 0; index < 16; ++index) {
      x[index] = load32(bytes + 4 * index);
    }
    auto a = state[0], b = state[1], c = state[2], d = state[3];
    auto f = [](uint32_t x1, uint32_t y, uint32_t z) { return (x1 & y) | (~x1 & z); };
    auto g = [](uint32_t x1, uint32_t y, uint32_t z) { return (x1 & y) | (x1 & z) | (y & z); };
    auto h = [](uint32_t x1, uint32_t y, uint32_t z) { return x1 ^ y ^ z; };
    static constexpr int kRound1[4] = {3, 7, 11, 19};
    static constexpr int kRound2[4] = {3, 5, 9, 13};
    static constexpr int kRound3[4] = {3, 9, 11, 15};
    static constexpr int kOrder2[16] = {0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15};
    static constexpr int kOrder3[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
    uint32_t *words[4] = {&a, &d, &c, &b};
    for (int step = 0; step < 16; ++step) {
      auto &target = *words[step % 4];
      auto &p = *words[(step + 3) % 4], &q = *words[(step + 2) % 4], &r = *words[(step + 1) % 4];
      target = rotate(target + f(p, q, r) + x[step], kRound1[step % 4]);
    }
    for (int step = 0; step < 16; ++step) {
      auto &target = *words[step % 4];
      auto &p = *words[(step + 3) % 4], &q = *words[(step + 2) % 4], &r = *words[(step + 1) % 4];
      target = rotate(target + g(p, q, r) + x[kOrder2[step]] + 0x5a827999, kRound2[step % 4]);
    }
    for (int step = 0; step < 16; ++step) {
      auto &target = *words[step % 4];
      auto &p = *words[(step + 3) % 4], &q = *words[(step + 2) % 4], &r = *words[(step + 1) % 4];
      target = rotate(target + h(p, q, r) + x[kOrder3[step]] + 0x6ed9eba1, kRound3[step % 4]);
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
  };

  size_t whole = data.size() & ~size_t{63};
  for (size_t at = 0; at < whole; at += 64) {
    block(data.data() + at);
  }
  uint8_t tail[128] = {};
  auto left = data.size() - whole;
  memcpy(tail, data.data() + whole, left);
  tail[left] = 0x80;
  auto padded = (left < 56) ? 64 : 128;
  store64(tail + padded - 8, static_cast<uint64_t>(data.size()) * 8);
  for (int at = 0; at < padded; at += 64) {
    block(tail + at);
  }
  for (int index = 0; index < 4; ++index) {
    store32(into + 4 * index, state[index]);
  }
}

// [SP800-108]'s counter-mode KDF with HMAC-SHA256, as [MS-SMB2] 3.1.4.2 uses it: one block, since
// no key here is longer than SHA-256's output. `label` includes its terminating zero, and the KDF
// adds the zero byte that separates it from the context, so two follow the name.
bool kdf(std::span<const uint8_t> key, std::string_view label, std::span<const uint8_t> context,
         size_t bits, uint8_t *into) {
  Bytes input;
  Writer writer(input);
  uint8_t counter[4] = {0, 0, 0, 1};
  writer.bytes(counter);
  writer.bytes({reinterpret_cast<const uint8_t *>(label.data()), label.size()});
  writer.u8(0);
  writer.bytes(context);
  uint8_t length[4] = {0, 0, static_cast<uint8_t>(bits >> 8), static_cast<uint8_t>(bits)};
  writer.bytes(length);
  return mac("HMAC", "SHA256", key, input, into, bits / 8);
}

const char *cipherName(Cipher cipher) {
  switch (cipher) {
  case Cipher::kAes128Ccm:
    return "AES-128-CCM";
  case Cipher::kAes128Gcm:
    return "AES-128-GCM";
  case Cipher::kAes256Ccm:
    return "AES-256-CCM";
  case Cipher::kAes256Gcm:
    return "AES-256-GCM";
  default:
    return nullptr;
  }
}

bool ccm(Cipher cipher) { return (cipher == Cipher::kAes128Ccm) || (cipher == Cipher::kAes256Ccm); }

size_t nonceLength(Cipher cipher) { return ccm(cipher) ? 11 : 12; }

// The authenticated encryption both directions use: CCM, which must be told the length first and
// the tag up front to decrypt, or GCM. `tag` is written when encrypting and checked when not.
bool seal(Cipher cipher, std::span<const uint8_t> key, std::span<const uint8_t> nonce,
          std::span<const uint8_t> additional, std::span<const uint8_t> input, uint8_t *output,
          uint8_t (&tag)[16], bool encrypting) {
  auto *name = cipherName(cipher);
  if (!name || (key.size() < keyLength(cipher))) {
    return false;
  }
  std::unique_ptr<EVP_CIPHER, FreeCipher> fetched(EVP_CIPHER_fetch(nullptr, name, nullptr));
  std::unique_ptr<EVP_CIPHER_CTX, FreeCipherContext> context(EVP_CIPHER_CTX_new());
  if (!fetched || !context) {
    return false;
  }
  auto *raw = context.get();
  auto init = encrypting ? EVP_EncryptInit_ex2 : EVP_DecryptInit_ex2;
  auto update = encrypting ? EVP_EncryptUpdate : EVP_DecryptUpdate;
  if (!init(raw, fetched.get(), nullptr, nullptr, nullptr) ||
      (EVP_CIPHER_CTX_ctrl(raw, EVP_CTRL_AEAD_SET_IVLEN, static_cast<int>(nonce.size()), nullptr) <=
       0)) {
    return false;
  }
  if (ccm(cipher) && (EVP_CIPHER_CTX_ctrl(raw, EVP_CTRL_AEAD_SET_TAG, sizeof(tag),
                                          encrypting ? nullptr : tag) <= 0)) {
    return false;
  }
  int moved = 0;
  if (!init(raw, nullptr, key.data(), nonce.data(), nullptr) ||
      (ccm(cipher) && !update(raw, nullptr, &moved, nullptr, static_cast<int>(input.size()))) ||
      !update(raw, nullptr, &moved, additional.data(), static_cast<int>(additional.size()))) {
    return false;
  }
  // An empty input is still passed to CCM, whose decryption checks the tag here.
  if ((!input.empty() || ccm(cipher)) &&
      (update(raw, output, &moved, input.data(), static_cast<int>(input.size())) <= 0)) {
    return false;
  }
  if (!ccm(cipher) && !encrypting &&
      (EVP_CIPHER_CTX_ctrl(raw, EVP_CTRL_AEAD_SET_TAG, sizeof(tag), tag) <= 0)) {
    return false;
  }
  // AEAD ciphers produce nothing at the end, but OpenSSL is still given somewhere to put it.
  int final = 0;
  uint8_t nothing[16];
  if (!ccm(cipher) || encrypting) {
    auto finish = encrypting ? EVP_EncryptFinal_ex : EVP_DecryptFinal_ex;
    if (finish(raw, output ? output + moved : nothing, &final) <= 0) {
      return false;
    }
  }
  if (encrypting && (EVP_CIPHER_CTX_ctrl(raw, EVP_CTRL_AEAD_GET_TAG, sizeof(tag), tag) <= 0)) {
    return false;
  }
  return true;
}
} // namespace

const char *name(Cipher cipher) {
  auto *named = cipherName(cipher);
  return named ? named : "none";
}

const char *name(Signing signing) {
  switch (signing) {
  case Signing::kHmacSha256:
    return "HMAC-SHA256";
  case Signing::kAesCmac:
    return "AES-128-CMAC";
  case Signing::kAesGmac:
    return "AES-128-GMAC";
  }
  return "unknown";
}

size_t keyLength(Cipher cipher) {
  return ((cipher == Cipher::kAes256Ccm) || (cipher == Cipher::kAes256Gcm)) ? 32 : 16;
}

void preauthenticate(uint8_t (&hash)[64], std::span<const uint8_t> message) {
  std::unique_ptr<EVP_MD_CTX, FreeDigestContext> context(EVP_MD_CTX_new());
  unsigned int length = 0;
  if (!context || !EVP_DigestInit_ex(context.get(), EVP_sha512(), nullptr) ||
      !EVP_DigestUpdate(context.get(), hash, sizeof(hash)) ||
      !EVP_DigestUpdate(context.get(), message.data(), message.size()) ||
      !EVP_DigestFinal_ex(context.get(), hash, &length)) {
    // A hash that cannot be computed leaves one no server shares, so the session fails to verify.
    memset(hash, 0, sizeof(hash));
  }
}

bool derive(std::span<const uint8_t> sessionKey, const uint8_t (&preauth)[64], Cipher cipher,
            Keys &into) {
  using namespace std::string_view_literals;
  auto bits = keyLength(cipher) * 8;
  return kdf(sessionKey, "SMBSigningKey\0"sv, preauth, 128, into.signing) &&
         kdf(sessionKey, "SMBC2SCipherKey\0"sv, preauth, bits, into.encryption) &&
         kdf(sessionKey, "SMBS2CCipherKey\0"sv, preauth, bits, into.decryption) &&
         kdf(sessionKey, "SMBAppKey\0"sv, preauth, 128, into.application);
}

bool sign(Signing signing, const uint8_t (&key)[16], std::span<const uint8_t> message,
          uint8_t (&into)[16]) {
  if (message.size() < kHeaderSize) {
    return false;
  }
  Bytes zeroed(message.begin(), message.end());
  memset(zeroed.data() + kSignatureOffset, 0, 16);

  switch (signing) {
  case Signing::kAesCmac:
    return mac("CMAC", "AES-128-CBC", key, zeroed, into, sizeof(into));
  case Signing::kHmacSha256:
    return mac("HMAC", "SHA256", key, zeroed, into, sizeof(into));
  case Signing::kAesGmac: {
    // The nonce is the message identifier, then whether it is a response and whether it is a
    // cancel, as [MS-SMB2] 3.1.4.1 lays them out.
    Header header;
    if (!decode(message, header)) {
      return false;
    }
    uint8_t nonce[12] = {};
    store64(nonce, header.messageId);
    store32(nonce + 8,
            (header.response() ? 1u : 0u) | ((header.command == Command::kCancel) ? 2u : 0u));
    return seal(Cipher::kAes128Gcm, key, nonce, zeroed, {}, nullptr, into, true);
  }
  }
  return false;
}

bool encrypt(Cipher cipher, std::span<const uint8_t> key, uint64_t sessionId,
             const uint8_t (&nonce)[16], std::span<const uint8_t> message, Bytes &into) {
  into.clear();
  Writer writer(into);
  writer.u32(kTransformProtocolId);
  writer.zeros(16);
  auto used = nonceLength(cipher);
  writer.bytes({nonce, used});
  writer.zeros(16 - used);
  writer.u32(static_cast<uint32_t>(message.size()));
  writer.u16(0);
  writer.u16(1); // encrypted
  writer.u64(sessionId);
  into.resize(kTransformHeaderSize + message.size());
  uint8_t tag[16];
  if (!seal(cipher, key, {into.data() + 20, used}, {into.data() + 20, 32}, message,
            into.data() + kTransformHeaderSize, tag, true)) {
    return false;
  }
  memcpy(into.data() + 4, tag, sizeof(tag));
  return true;
}

uint64_t transformSession(std::span<const uint8_t> transformed) {
  if ((transformed.size() < kTransformHeaderSize) ||
      (load32(transformed.data()) != kTransformProtocolId)) {
    return 0;
  }
  return load64(transformed.data() + 44);
}

bool decrypt(Cipher cipher, std::span<const uint8_t> key, std::span<const uint8_t> transformed,
             Bytes &into) {
  if (!transformSession(transformed) || (load16(transformed.data() + 42) != 1) ||
      (load32(transformed.data() + 36) != transformed.size() - kTransformHeaderSize)) {
    return false;
  }
  uint8_t tag[16];
  memcpy(tag, transformed.data() + 4, sizeof(tag));
  auto body = transformed.subspan(kTransformHeaderSize);
  into.resize(body.size());
  return seal(cipher, key, transformed.subspan(20, nonceLength(cipher)),
              transformed.subspan(20, 32), body, into.data(), tag, false);
}

bool ntowfv2(std::string_view password, std::string_view user, std::string_view domain,
             uint8_t (&into)[16]) {
  Bytes secret;
  if (!toUtf16(password, secret)) {
    return false;
  }
  uint8_t hash[16];
  md4(secret, hash);

  std::string upper(user);
  for (auto &character : upper) {
    if ((character >= 'a') && (character <= 'z')) {
      character = static_cast<char>(character - 'a' + 'A');
    }
  }
  Bytes identity;
  if (!toUtf16(upper, identity) || !toUtf16(domain, identity)) {
    return false;
  }
  return hmacMd5(hash, identity, into);
}

bool respond(const uint8_t (&ntowf)[16], const uint8_t (&serverChallenge)[8],
             const uint8_t (&clientChallenge)[8], std::span<const uint8_t> blob, Responses &into) {
  Bytes proved(serverChallenge, serverChallenge + 8);
  proved.insert(proved.end(), blob.begin(), blob.end());
  uint8_t proof[16];
  if (!hmacMd5(ntowf, proved, proof) || !hmacMd5(ntowf, proof, into.sessionBaseKey)) {
    return false;
  }
  into.nt.assign(proof, proof + sizeof(proof));
  into.nt.insert(into.nt.end(), blob.begin(), blob.end());

  // LMv2, keyed with LMOWFv2, which NTLMv2 makes the same as NTOWFv2.
  Bytes challenges(serverChallenge, serverChallenge + 8);
  challenges.insert(challenges.end(), clientChallenge, clientChallenge + 8);
  uint8_t lm[16];
  if (!hmacMd5(ntowf, challenges, lm)) {
    return false;
  }
  into.lm.assign(lm, lm + sizeof(lm));
  into.lm.insert(into.lm.end(), clientChallenge, clientChallenge + 8);
  return true;
}
bool answer(std::string_view password, std::string_view username,
            std::span<const uint8_t> serverChallenge, std::span<const uint8_t> targetInfo,
            Answer &into) {
  into.user = username;
  into.domain.clear();
  auto backslash = into.user.find('\\');
  if (backslash != std::string::npos) {
    into.domain = into.user.substr(0, backslash);
    into.user.erase(0, backslash + 1);
  }

  uint8_t challenge[8];
  uint8_t client[8];
  uint8_t ntowf[16];
  if ((serverChallenge.size() != sizeof(challenge)) || getentropy(client, sizeof(client)) ||
      !ntowfv2(password, into.user, into.domain, ntowf)) {
    return false;
  }
  std::ranges::copy(serverChallenge, challenge);
  std::span<const uint8_t> stamp;
  auto dated = ntlm::find(targetInfo, ntlm::Av::kTimestamp, stamp) && (stamp.size() == 8);
  auto time =
      dated ? load64(stamp.data()) : ntlm::fileTime(static_cast<uint64_t>(std::time(nullptr)));
  auto blob = ntlm::clientBlob(time, client, targetInfo);
  if (!respond(ntowf, challenge, client, blob, into.responses)) {
    return false;
  }
  if (dated) {
    std::ranges::fill(into.responses.lm, uint8_t{0});
  }
  return true;
}
} // namespace desktop::smb
