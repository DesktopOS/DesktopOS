/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   DNS messages
 *   Desktop Network Service
 **********************************************************/
#include "messages.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace desktop::network::dns {
namespace {
constexpr size_t kHeaderSize = 12;
constexpr size_t kMaxLabel = 63;
constexpr size_t kMaxName = 255;

// In a question's class, that the answer may be unicast, and in a record's, that it replaces the
// others of its set.
constexpr uint16_t kClassFlag = 0x8000;

char lower(char character) {
  return ((character >= 'A') && (character <= 'Z')) ? static_cast<char>(character - 'A' + 'a')
                                                    : character;
}

uint16_t get16(const uint8_t *at) { return static_cast<uint16_t>((at[0] << 8) | at[1]); }

uint32_t get32(const uint8_t *at) {
  return (uint32_t{at[0]} << 24) | (uint32_t{at[1]} << 16) | (uint32_t{at[2]} << 8) | at[3];
}

void put16(std::vector<uint8_t> &into, uint16_t value) {
  into.push_back(static_cast<uint8_t>(value >> 8));
  into.push_back(static_cast<uint8_t>(value));
}

void put32(std::vector<uint8_t> &into, uint32_t value) {
  put16(into, static_cast<uint16_t>(value >> 16));
  put16(into, static_cast<uint16_t>(value));
}

void putName(std::vector<uint8_t> &into, const Name &name) {
  for (const auto &label : name) {
    into.push_back(static_cast<uint8_t>(label.size()));
    into.insert(into.end(), label.begin(), label.end());
  }
  into.push_back(0);
}

// Reads a possibly compressed name at `offset`, leaving `offset` after it. False if it runs off
// the message, loops, or is too long to be a name.
bool readName(std::span<const uint8_t> message, size_t &offset, Name &name) {
  name.clear();
  auto at = offset;
  auto jumped = false;
  unsigned jumps = 0;
  size_t size = 1;
  for (;;) {
    if (at >= message.size()) {
      return false;
    }

    auto length = message[at];
    if ((length & 0xc0) == 0xc0) {
      if ((at + 1 >= message.size()) || (++jumps > 64)) {
        return false;
      }
      if (!jumped) {
        offset = at + 2;
        jumped = true;
      }
      at = static_cast<size_t>(((length & 0x3f) << 8) | message[at + 1]);
      continue;
    }

    if (length & 0xc0) {
      return false;
    }
    if (!length) {
      if (!jumped) {
        offset = at + 1;
      }
      return true;
    }

    size += 1 + length;
    if ((at + 1 + length > message.size()) || (size > kMaxName)) {
      return false;
    }
    name.emplace_back(message.begin() + static_cast<ptrdiff_t>(at + 1),
                      message.begin() + static_cast<ptrdiff_t>(at + 1 + length));
    at += 1 + length;
  }
}

// Reads one resource record at `offset`.
bool readRecord(std::span<const uint8_t> message, size_t &offset, Record &record) {
  if (!readName(message, offset, record.owner) || (offset + 10 > message.size())) {
    return false;
  }

  record.type = get16(&message[offset]);
  auto recordClass = get16(&message[offset + 2]);
  record.ttl = get32(&message[offset + 4]);
  size_t length = get16(&message[offset + 8]);
  offset += 10;
  if (offset + length > message.size()) {
    return false;
  }

  auto at = offset;
  offset += length;

  // OPT's class and TTL are not a class and a TTL.
  if (record.type == kTypeOpt) {
    record.recordClass = recordClass;
    return true;
  }
  record.recordClass = recordClass & static_cast<uint16_t>(~kClassFlag);
  record.flush = recordClass & kClassFlag;

  // RFC 2181: a TTL with its top bit set is zero.
  if (record.ttl & 0x80000000u) {
    record.ttl = 0;
  }
  if (record.recordClass != kClassInternet) {
    return true;
  }

  switch (record.type) {
  case kTypeA:
  case kTypeAaaa:
    record.address.ipv6 = record.type == kTypeAaaa;
    if (length != (record.address.ipv6 ? 16 : 4)) {
      return false;
    }
    memcpy(record.address.bytes.data(), &message[at], length);
    return true;
  case kTypeCname:
  case kTypePtr:
    return readName(message, at, record.target) && (at <= offset);
  case kTypeSrv:
    if (length < 7) {
      return false;
    }
    record.priority = get16(&message[at]);
    record.weight = get16(&message[at + 2]);
    record.port = get16(&message[at + 4]);
    at += 6;
    return readName(message, at, record.target) && (at <= offset);
  case kTypeSoa: {
    Name ignored;
    if (!readName(message, at, ignored) || !readName(message, at, ignored) || (at + 20 > offset)) {
      return false;
    }
    record.minimum = get32(&message[at + 16]);
    return true;
  }
  case kTypeNsec:
    if (!readName(message, at, record.target)) {
      return false;
    }
    while (at + 2 <= offset) {
      auto window = message[at];
      size_t bytes = message[at + 1];
      at += 2;
      if (at + bytes > offset) {
        return false;
      }
      for (size_t bit = 0; !window && (bit < 8 * bytes); ++bit) {
        if (message[at + bit / 8] & (0x80u >> (bit % 8))) {
          record.types.push_back(static_cast<uint16_t>(bit));
        }
      }
      at += bytes;
    }
    return true;
  default:
    record.data.assign(message.begin() + static_cast<ptrdiff_t>(at),
                       message.begin() + static_cast<ptrdiff_t>(offset));
    return true;
  }
}

void putRecord(std::vector<uint8_t> &into, const Record &record) {
  putName(into, record.owner);
  put16(into, record.type);
  put16(into, static_cast<uint16_t>(record.recordClass | (record.flush ? kClassFlag : 0)));
  put32(into, record.ttl);
  auto data = dataOf(record);
  put16(into, static_cast<uint16_t>(data.size()));
  into.insert(into.end(), data.begin(), data.end());
}
} // namespace

Name nameOf(std::string_view dotted) {
  if (dotted.ends_with('.')) {
    dotted.remove_suffix(1);
  }
  Name name;
  while (!dotted.empty()) {
    auto end = std::min(dotted.find('.'), dotted.size());
    name.emplace_back(dotted.substr(0, std::min(end, kMaxLabel)));
    dotted.remove_prefix(std::min(end + 1, dotted.size()));
  }
  return name;
}

std::string text(const Name &name) {
  std::string joined;
  for (const auto &label : name) {
    if (!joined.empty()) {
      joined += '.';
    }
    for (auto character : label) {
      joined += lower(character);
    }
  }
  return joined;
}

bool same(const Name &a, const Name &b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto &one, const auto &other) {
    return std::equal(one.begin(), one.end(), other.begin(), other.end(),
                      [](char left, char right) { return lower(left) == lower(right); });
  });
}

bool Record::says(const Record &other) const {
  return (type == other.type) && (recordClass == other.recordClass) && same(owner, other.owner) &&
         (address == other.address) && same(target, other.target) && (priority == other.priority) &&
         (weight == other.weight) && (port == other.port) && (types == other.types) &&
         (data == other.data);
}

bool read(std::span<const uint8_t> bytes, Message &into) {
  into = {};
  if (bytes.size() < kHeaderSize) {
    return false;
  }
  into.identifier = get16(&bytes[0]);
  into.flags = get16(&bytes[2]);

  size_t offset = kHeaderSize;
  for (unsigned index = 0; index < get16(&bytes[4]); ++index) {
    Question question;
    if (!readName(bytes, offset, question.name) || (offset + 4 > bytes.size())) {
      return false;
    }
    question.type = get16(&bytes[offset]);
    auto recordClass = get16(&bytes[offset + 2]);
    question.recordClass = recordClass & static_cast<uint16_t>(~kClassFlag);
    question.unicast = recordClass & kClassFlag;
    offset += 4;
    into.questions.push_back(std::move(question));
  }

  const std::pair<size_t, std::vector<Record> *> sections[] = {
      {6, &into.answers}, {8, &into.authorities}, {10, &into.additionals}};
  for (const auto &[count, records] : sections) {
    for (unsigned index = 0; index < get16(&bytes[count]); ++index) {
      Record record;
      if (!readRecord(bytes, offset, record)) {
        return false;
      }
      records->push_back(std::move(record));
    }
  }
  return true;
}

std::vector<uint8_t> write(const Message &message) {
  std::vector<uint8_t> bytes;
  put16(bytes, message.identifier);
  put16(bytes, message.flags);
  put16(bytes, static_cast<uint16_t>(message.questions.size()));
  put16(bytes, static_cast<uint16_t>(message.answers.size()));
  put16(bytes, static_cast<uint16_t>(message.authorities.size()));
  put16(bytes, static_cast<uint16_t>(message.additionals.size()));
  for (const auto &question : message.questions) {
    putName(bytes, question.name);
    put16(bytes, question.type);
    put16(bytes, static_cast<uint16_t>(question.recordClass | (question.unicast ? kClassFlag : 0)));
  }
  for (const auto *records : {&message.answers, &message.authorities, &message.additionals}) {
    for (const auto &record : *records) {
      putRecord(bytes, record);
    }
  }
  return bytes;
}

std::vector<uint8_t> dataOf(const Record &record) {
  std::vector<uint8_t> data;
  switch (record.type) {
  case kTypeA:
  case kTypeAaaa:
    data.assign(record.address.bytes.begin(),
                record.address.bytes.begin() + (record.address.ipv6 ? 16 : 4));
    break;
  case kTypeCname:
  case kTypePtr:
    putName(data, record.target);
    break;
  case kTypeSrv:
    put16(data, record.priority);
    put16(data, record.weight);
    put16(data, record.port);
    putName(data, record.target);
    break;
  case kTypeNsec: {
    putName(data, record.target);
    uint8_t bits[32] = {};
    size_t used = 0;
    for (auto type : record.types) {
      if (type < 256) {
        bits[type / 8] |= static_cast<uint8_t>(0x80u >> (type % 8));
        used = std::max<size_t>(used, type / 8 + 1);
      }
    }
    if (used) {
      data.push_back(0);
      data.push_back(static_cast<uint8_t>(used));
      data.insert(data.end(), bits, bits + used);
    }
    break;
  }
  default:
    data = record.data;
    break;
  }
  return data;
}

Name reverseOf(const Address &address) {
  Name name;
  char label[8];
  if (address.ipv6) {
    for (size_t index = 16; index-- > 0;) {
      for (auto nibble : {address.bytes[index] & 0xf, address.bytes[index] >> 4}) {
        snprintf(label, sizeof(label), "%x", nibble);
        name.emplace_back(label);
      }
    }
    name.insert(name.end(), {"ip6", "arpa"});
    return name;
  }
  for (size_t index = 4; index-- > 0;) {
    snprintf(label, sizeof(label), "%u", address.bytes[index]);
    name.emplace_back(label);
  }
  name.insert(name.end(), {"in-addr", "arpa"});
  return name;
}
} // namespace desktop::network::dns
