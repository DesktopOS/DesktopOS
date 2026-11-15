/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   NTLM messages
 *   Desktop SMB Client
 **********************************************************/
#pragma once
#include <smb/wire.h>
#include <span>
#include <stdint.h>
#include <string>

// The three NTLM messages a session setup carries ([MS-NLMP] 2.2.1), sent bare rather than wrapped
// in SPNEGO, as Samba and Windows both accept, and the NTLMv2 client blob the key agent's response
// is computed over (3.3.2). Free of OpenSSL: the hashing is in <smb/crypto.h>. See
// library/smb.md#logging-on.
namespace desktop::smb::ntlm {

inline constexpr uint32_t kNegotiateUnicode = 0x00000001;
inline constexpr uint32_t kRequestTarget = 0x00000004;
inline constexpr uint32_t kNegotiateSign = 0x00000010;
inline constexpr uint32_t kNegotiateNtlm = 0x00000200;
inline constexpr uint32_t kNegotiateAlwaysSign = 0x00008000;
inline constexpr uint32_t kNegotiateExtendedSessionSecurity = 0x00080000;
inline constexpr uint32_t kNegotiateTargetInfo = 0x00800000;
inline constexpr uint32_t kNegotiate128 = 0x20000000;
inline constexpr uint32_t kNegotiateKeyExchange = 0x40000000;
inline constexpr uint32_t kNegotiate56 = 0x80000000;

// What this client asks for: Unicode, NTLMv2's extended session security, signing and 128-bit
// keys. Not key exchange, so the session key is NTLMv2's session base key, which is already
// particular to the session's challenges; SMB 3.1.1's pre-authentication integrity, not an NTLM
// MIC, is what protects the exchange from tampering.
inline constexpr uint32_t kClientFlags =
    kNegotiateUnicode | kRequestTarget | kNegotiateSign | kNegotiateNtlm | kNegotiateAlwaysSign |
    kNegotiateExtendedSessionSecurity | kNegotiate128 | kNegotiate56;

// AV pair identifiers in a challenge's target information ([MS-NLMP] 2.2.2.1).
enum class Av : uint16_t {
  kEnd = 0,
  kNetbiosComputer = 1,
  kNetbiosDomain = 2,
  kDnsComputer = 3,
  kDnsDomain = 4,
  kDnsTree = 5,
  kFlags = 6,
  kTimestamp = 7,
  kSingleHost = 8,
  kTargetName = 9,
  kChannelBindings = 10,
};

// The NEGOTIATE_MESSAGE that opens an exchange.
Bytes negotiate();

// What a CHALLENGE_MESSAGE says.
struct Challenge {
  uint32_t flags = 0;
  uint8_t serverChallenge[8] = {};
  Bytes targetInfo;
};

// False if `message` is not a CHALLENGE_MESSAGE this client can answer: one asking for NTLMv2's
// extended session security, with target information.
bool parse(std::span<const uint8_t> message, Challenge &into);

// The value of the first pair with identifier `id`, or false if there is none.
bool find(std::span<const uint8_t> targetInfo, Av id, std::span<const uint8_t> &value);

// `targetInfo` with a target name pair, `spn` in UTF-16, added before its end, as Windows clients
// add "cifs/<server>" so a server checking the name it was asked by can.
Bytes withTargetName(std::span<const uint8_t> targetInfo, std::string_view spn);

// The client blob NTLMv2's response hashes after the server challenge, the part of the response
// after NTProofStr: [MS-NLMP] 3.3.2's "temp". `time` is in Windows file time, 100 ns since 1601.
Bytes clientBlob(uint64_t time, const uint8_t (&clientChallenge)[8],
                 std::span<const uint8_t> targetInfo);

// What an AUTHENTICATE_MESSAGE carries.
struct Authenticate {
  std::string domain;
  std::string user;
  std::string workstation;
  Bytes lmResponse;
  Bytes ntResponse;
  uint32_t flags = kClientFlags;
};

// The AUTHENTICATE_MESSAGE, with no MIC or version. False if a name is not UTF-8.
bool authenticate(const Authenticate &message, Bytes &into);

// Seconds since 1970 as Windows file time.
inline constexpr uint64_t fileTime(uint64_t seconds) {
  return (seconds + 11644473600ull) * 10000000ull;
}
} // namespace desktop::smb::ntlm
