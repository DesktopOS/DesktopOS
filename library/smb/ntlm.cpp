/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   NTLM messages
 *   Desktop SMB Client
 **********************************************************/
#include <smb/ntlm.h>
#include <string.h>

namespace desktop::smb::ntlm {
namespace {

constexpr uint8_t kSignature[8] = {'N', 'T', 'L', 'M', 'S', 'S', 'P', 0};
constexpr uint32_t kNegotiateMessage = 1;
constexpr uint32_t kChallengeMessage = 2;
constexpr uint32_t kAuthenticateMessage = 3;

// A length, a maximum length and an offset naming a variable field, written as zeros and filled in
// once the field's place is known.
void field(Writer &writer) { writer.zeros(8); }

void fill(Bytes &message, size_t fieldAt, size_t offset, size_t length) {
  store16(message.data() + fieldAt, static_cast<uint16_t>(length));
  store16(message.data() + fieldAt + 2, static_cast<uint16_t>(length));
  store32(message.data() + fieldAt + 4, static_cast<uint32_t>(offset));
}
} // namespace

Bytes negotiate() {
  Bytes message;
  Writer writer(message);
  writer.bytes(kSignature);
  writer.u32(kNegotiateMessage);
  writer.u32(kClientFlags);
  // No domain or workstation is supplied, so both fields are empty.
  field(writer);
  field(writer);
  return message;
}

bool parse(std::span<const uint8_t> message, Challenge &into) {
  Reader reader(message);
  auto signature = reader.bytes(sizeof(kSignature));
  if (!reader.ok() || memcmp(signature.data(), kSignature, sizeof(kSignature)) ||
      (reader.u32() != kChallengeMessage)) {
    return false;
  }
  reader.skip(8); // the target name
  into.flags = reader.u32();
  auto challenge = reader.bytes(sizeof(into.serverChallenge));
  reader.skip(8); // reserved
  auto infoLength = reader.u16();
  reader.skip(2);
  auto infoOffset = reader.u32();
  auto info = reader.at(infoOffset, infoLength);
  if (!reader.ok() || !(into.flags & kNegotiateExtendedSessionSecurity) ||
      !(into.flags & kNegotiateTargetInfo) || info.empty()) {
    return false;
  }
  memcpy(into.serverChallenge, challenge.data(), sizeof(into.serverChallenge));
  into.targetInfo.assign(info.begin(), info.end());
  return true;
}

bool find(std::span<const uint8_t> targetInfo, Av id, std::span<const uint8_t> &value) {
  Reader reader(targetInfo);
  while (reader.ok() && reader.left()) {
    auto type = static_cast<Av>(reader.u16());
    auto length = reader.u16();
    auto data = reader.bytes(length);
    if (!reader.ok() || (type == Av::kEnd)) {
      return false;
    }
    if (type == id) {
      value = data;
      return true;
    }
  }
  return false;
}

Bytes withTargetName(std::span<const uint8_t> targetInfo, std::string_view spn) {
  Bytes pairs;
  Writer writer(pairs);
  Reader reader(targetInfo);
  while (reader.ok() && reader.left()) {
    auto type = static_cast<Av>(reader.u16());
    auto length = reader.u16();
    auto data = reader.bytes(length);
    if (!reader.ok() || (type == Av::kEnd)) {
      break;
    }
    if (type == Av::kTargetName) {
      continue;
    }
    writer.u16(static_cast<uint16_t>(type));
    writer.u16(length);
    writer.bytes(data);
  }
  Bytes name;
  if (toUtf16(spn, name) && (name.size() <= UINT16_MAX)) {
    writer.u16(static_cast<uint16_t>(Av::kTargetName));
    writer.u16(static_cast<uint16_t>(name.size()));
    writer.bytes(name);
  }
  writer.u16(static_cast<uint16_t>(Av::kEnd));
  writer.u16(0);
  return pairs;
}

Bytes clientBlob(uint64_t time, const uint8_t (&clientChallenge)[8],
                 std::span<const uint8_t> targetInfo) {
  Bytes blob;
  Writer writer(blob);
  writer.u8(1); // Responserversion
  writer.u8(1); // HiResponserversion
  writer.zeros(6);
  writer.u64(time);
  writer.bytes(clientChallenge);
  writer.zeros(4);
  writer.bytes(targetInfo);
  writer.zeros(4);
  return blob;
}

bool authenticate(const Authenticate &message, Bytes &into) {
  Bytes domain;
  Bytes user;
  Bytes workstation;
  if (!toUtf16(message.domain, domain) || !toUtf16(message.user, user) ||
      !toUtf16(message.workstation, workstation)) {
    return false;
  }

  into.clear();
  Writer writer(into);
  writer.bytes(kSignature);
  writer.u32(kAuthenticateMessage);
  constexpr size_t kLm = 12;
  constexpr size_t kNt = 20;
  constexpr size_t kDomain = 28;
  constexpr size_t kUser = 36;
  constexpr size_t kWorkstation = 44;
  constexpr size_t kSessionKey = 52;
  for (int fields = 0; fields < 6; ++fields) {
    field(writer);
  }
  writer.u32(message.flags);

  // The payload in the order Windows writes it: names, then the responses.
  auto place = [&](size_t fieldAt, std::span<const uint8_t> data) {
    fill(into, fieldAt, into.size(), data.size());
    writer.bytes(data);
  };
  place(kDomain, domain);
  place(kUser, user);
  place(kWorkstation, workstation);
  place(kLm, message.lmResponse);
  place(kNt, message.ntResponse);
  place(kSessionKey, {});
  return true;
}
} // namespace desktop::smb::ntlm
