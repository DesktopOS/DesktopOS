/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Public keys as a person gives them
 *   Desktop SSH Server
 **********************************************************/
#include "publickey.h"

#include "../keys/wire.h"

#include <algorithm>
#include <bit>

namespace desktop::ssh {
namespace {

constexpr std::string_view kEd25519 = "ssh-ed25519";
constexpr std::string_view kRsa = "ssh-rsa";
constexpr std::string_view kSecurityEd25519 = "sk-ssh-ed25519@openssh.com";
constexpr std::string_view kSecurityEcdsa = "sk-ecdsa-sha2-nistp256@openssh.com";
constexpr size_t kEd25519Bytes = 32;

// An ECDSA type, the curve its key names, and the bytes of its point.
struct Curve {
  std::string_view type, name;
  size_t point;
};
constexpr Curve kCurves[] = {{"ecdsa-sha2-nistp256", "nistp256", 65},
                             {"ecdsa-sha2-nistp384", "nistp384", 97},
                             {"ecdsa-sha2-nistp521", "nistp521", 133},
                             {kSecurityEcdsa, "nistp256", 65}};

bool known(std::string_view type) {
  return (type == kEd25519) || (type == kRsa) || (type == kSecurityEd25519) ||
         std::ranges::contains(kCurves, type, &Curve::type);
}

bool blank(char character) { return (character == ' ') || (character == '\t'); }

std::string_view trimmed(std::string_view text) {
  while (!text.empty() &&
         (blank(text.front()) || (text.front() == '\r') || (text.front() == '\n'))) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (blank(text.back()) || (text.back() == '\r') || (text.back() == '\n'))) {
    text.remove_suffix(1);
  }
  return text;
}

// The next word of `line`, which it is taken from, with the blanks after it.
std::string_view word(std::string_view &line) {
  auto end = std::ranges::find_if(line, blank);
  std::string_view taken = line.substr(0, static_cast<size_t>(end - line.begin()));
  line = trimmed(line.substr(taken.size()));
  return taken;
}
} // namespace

std::string PublicKey::text() const { return type + " " + keys::base64(blob); }

std::string kindOf(std::string_view type) {
  if (type.starts_with("sk-")) {
    return "security key";
  }
  return (type == kEd25519) ? "Ed25519" : (type == kRsa) ? "RSA" : "ECDSA";
}

std::optional<PublicKey> readPublicKey(std::span<const uint8_t> blob, std::string &problem) {
  PublicKey key;
  keys::Reader reader(blob);
  std::string_view type;
  if (!reader.text(type)) {
    problem = "This is not a public key.";
    return std::nullopt;
  }
  if (type.find("-cert-v0") != std::string_view::npos) {
    problem = "This is a certificate. Use the public key.";
    return std::nullopt;
  }
  if (!known(type)) {
    problem = "Keys of this type cannot log in. Use an Ed25519 key.";
    return std::nullopt;
  }
  key.type = type;

  auto whole = false;
  if (type == kRsa) {
    std::span<const uint8_t> exponent, modulus;
    whole = reader.mpint(exponent) && reader.mpint(modulus) && !exponent.empty() &&
            !modulus.empty() && reader.done();
    auto bits =
        whole ? (8 * modulus.size()) - static_cast<size_t>(std::countl_zero(modulus.front())) : 0;
    if (whole && ((bits < kLeastRsaBits) || (bits > kMostRsaBits))) {
      problem = "This RSA key has " + std::to_string(bits) + " bits. Use one of " +
                std::to_string(kLeastRsaBits) + " to " + std::to_string(kMostRsaBits) + ".";
      return std::nullopt;
    }
  } else {
    std::span<const uint8_t> point;
    std::string_view application;
    if (auto curve = std::ranges::find(kCurves, type, &Curve::type); curve != std::end(kCurves)) {
      std::string_view name;
      whole = reader.text(name) && (name == curve->name) && reader.string(point) &&
              (point.size() == curve->point);
    } else {
      whole = reader.string(point) && (point.size() == kEd25519Bytes);
    }
    whole = whole && (!type.starts_with("sk-") || reader.text(application)) && reader.done();
  }
  if (!whole) {
    problem = "This public key is damaged.";
    return std::nullopt;
  }
  key.blob.assign(blob.begin(), blob.end());
  return key;
}

std::optional<PublicKey> readPublicKey(std::string_view line, std::string &problem) {
  line = trimmed(line);
  if (line.empty()) {
    problem = "There is no key here.";
    return std::nullopt;
  }
  if (line.starts_with("-----BEGIN") || line.starts_with("PuTTY-User-Key-File")) {
    problem = "This is a private key. Use the public key, which is in the file ending in .pub.";
    return std::nullopt;
  }
  if ((line.size() > kLongestLine) || (line.find('\n') != std::string_view::npos)) {
    problem = "Give one key, on one line.";
    return std::nullopt;
  }

  auto type = word(line);
  if (!known(type) && (type.find("-cert-v0") == std::string_view::npos)) {
    // An authorized_keys line may start with options, which are what this computer keeps for a key
    // instead.
    problem = (type.find('=') != std::string_view::npos || type.find(',') != std::string_view::npos)
                  ? "Leave out the options before the key."
                  : "This is not a public key.";
    return std::nullopt;
  }
  std::vector<uint8_t> blob;
  if (!keys::fromBase64(word(line), blob)) {
    problem = "This public key is damaged.";
    return std::nullopt;
  }
  auto key = readPublicKey(std::span<const uint8_t>(blob), problem);
  if (key && (key->type != type)) {
    problem = "This public key is damaged.";
    return std::nullopt;
  }
  if (key) {
    key->comment = line;
  }
  return key;
}
} // namespace desktop::ssh
