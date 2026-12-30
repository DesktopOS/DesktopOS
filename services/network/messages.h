/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   DNS messages
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <cstdint>
#include <network/address.h>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// DNS messages (RFC 1035), which the resolver exchanges with servers and the local names
// (localnames.h) with every machine on a link. Kept free of lwIP so the host test can check them.
namespace desktop::network::dns {

constexpr uint16_t kTypeA = 1;
constexpr uint16_t kTypeCname = 5;
constexpr uint16_t kTypeSoa = 6;
constexpr uint16_t kTypePtr = 12;
constexpr uint16_t kTypeTxt = 16;
constexpr uint16_t kTypeAaaa = 28;
constexpr uint16_t kTypeSrv = 33;
constexpr uint16_t kTypeOpt = 41;
constexpr uint16_t kTypeNsec = 47;
constexpr uint16_t kTypeAny = 255;

constexpr uint16_t kClassInternet = 1;
constexpr uint16_t kClassAny = 255;

constexpr uint16_t kFlagResponse = 0x8000;
constexpr uint16_t kFlagAuthoritative = 0x0400;
constexpr uint16_t kFlagTruncated = 0x0200;
constexpr uint16_t kFlagRecursionDesired = 0x0100;
constexpr uint16_t kFlagsOpcode = 0x7800;
constexpr uint16_t kFlagsCode = 0x000f;

constexpr uint8_t kNoError = 0;
constexpr uint8_t kFormatError = 1;
constexpr uint8_t kNameError = 3;

// A name as its labels, in the case it was given. A label may hold any byte, dots and spaces
// included, as the name a person gives a service does.
using Name = std::vector<std::string>;

// The labels of a name written with dots, without its trailing one.
Name nameOf(std::string_view dotted);

// The labels in lower case, with dots between them.
std::string text(const Name &name);

// As DNS compares names: without regard to the case of ASCII letters.
bool same(const Name &a, const Name &b);

struct Question {
  Name name;
  uint16_t type = 0;
  uint16_t recordClass = kClassInternet;
  // Multicast DNS: the answer may come straight back rather than to the group (RFC 6762, 5.4).
  bool unicast = false;
};

struct Record {
  Name owner;
  uint16_t type = 0;
  uint16_t recordClass = kClassInternet;
  // Multicast DNS: the record replaces the others of its name and type (RFC 6762, 10.2).
  bool flush = false;
  uint32_t ttl = 0;

  // A and AAAA.
  Address address;
  // CNAME, PTR and SRV, and the next name of an NSEC.
  Name target;
  // SRV.
  uint16_t priority = 0;
  uint16_t weight = 0;
  uint16_t port = 0;
  // NSEC: the types the name has records of, under 256.
  std::vector<uint16_t> types;
  // SOA's MINIMUM, which bounds how long a negative answer is kept.
  uint32_t minimum = 0;
  // Any other type's data, as it is.
  std::vector<uint8_t> data;

  // Whether two records say the same, whatever their TTLs.
  bool says(const Record &other) const;
};

struct Message {
  uint16_t identifier = 0;
  uint16_t flags = 0;
  std::vector<Question> questions;
  std::vector<Record> answers;
  std::vector<Record> authorities;
  std::vector<Record> additionals;

  bool response() const { return flags & kFlagResponse; }
  bool truncated() const { return flags & kFlagTruncated; }
  uint8_t code() const { return static_cast<uint8_t>(flags & kFlagsCode); }
};

// Reads a message. False if it does not hold all it says it does, or a record of a type above does
// not read, with `into` holding what came before that.
bool read(std::span<const uint8_t> bytes, Message &into);

// A message's bytes, with no name compressed.
std::vector<uint8_t> write(const Message &message);

// The data of a record as write() puts it, by which RFC 6762 orders two machines' records (8.2).
std::vector<uint8_t> dataOf(const Record &record);

// "d.c.b.a.in-addr.arpa" or the IPv6 nibbles under "ip6.arpa".
Name reverseOf(const Address &address);
} // namespace desktop::network::dns
