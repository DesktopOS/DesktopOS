/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Listing a server's shares
 *   Desktop SMB Client
 **********************************************************/
#include <smb/srvsvc.h>

namespace desktop::smb::srvsvc {
namespace {

constexpr uint8_t kRequest = 0;
constexpr uint8_t kResponse = 2;
constexpr uint8_t kFault = 3;
constexpr uint8_t kBind = 11;
constexpr uint8_t kBindAck = 12;
constexpr uint8_t kFirstFragment = 0x01;
constexpr uint8_t kLastFragment = 0x02;
constexpr uint16_t kNetrShareEnum = 15;
constexpr size_t kCommonHeader = 16;

// srvsvc 4b324fc8-1670-01d3-1278-5a47bf6ee188 version 3.0, and NDR 8a885d04-1ceb-11c9-9fe8-
// 08002b104860 version 2, with the first three fields of each little-endian.
constexpr uint8_t kSrvsvc[16] = {0xc8, 0x4f, 0x32, 0x4b, 0x70, 0x16, 0xd3, 0x01,
                                 0x12, 0x78, 0x5a, 0x47, 0xbf, 0x6e, 0xe1, 0x88};
constexpr uint8_t kNdr[16] = {0x04, 0x5d, 0x88, 0x8a, 0xeb, 0x1c, 0xc9, 0x11,
                              0x9f, 0xe8, 0x08, 0x00, 0x2b, 0x10, 0x48, 0x60};

void header(Writer &writer, uint8_t type, uint32_t callId) {
  writer.u8(5); // version 5.0
  writer.u8(0);
  writer.u8(type);
  writer.u8(kFirstFragment | kLastFragment);
  writer.u8(0x10); // little-endian integers, ASCII characters, IEEE floating point
  writer.zeros(3);
  writer.u16(0); // frag_length, filled in once known
  writer.u16(0); // auth_length
  writer.u32(callId);
}

void finish(Bytes &pdu) { store16(pdu.data() + 8, static_cast<uint16_t>(pdu.size())); }

// A conformant varying string, as NDR has [string] wchar_t*: counts, then the characters with
// their terminating zero, then padding to four bytes.
bool string(Writer &writer, std::string_view text) {
  Bytes characters;
  if (!toUtf16(text, characters)) {
    return false;
  }
  characters.push_back(0);
  characters.push_back(0);
  auto count = static_cast<uint32_t>(characters.size() / 2);
  writer.u32(count);
  writer.u32(0);
  writer.u32(count);
  writer.bytes(characters);
  writer.align(4);
  return true;
}

std::string readString(Reader &reader) {
  reader.skip(4); // maximum count
  reader.skip(4); // offset
  auto count = reader.u32();
  if (count > reader.left() / 2) {
    reader.fail();
    return {};
  }
  auto characters = reader.bytes(size_t{count} * 2);
  reader.seek((reader.offset() + 3) & ~size_t{3});
  auto text = fromUtf16(characters);
  while (!text.empty() && !text.back()) {
    text.pop_back();
  }
  return text;
}
} // namespace

Bytes bind(uint32_t callId) {
  Bytes pdu;
  Writer writer(pdu);
  header(writer, kBind, callId);
  writer.u16(kFragment); // max_xmit_frag
  writer.u16(kFragment); // max_recv_frag
  writer.u32(0);         // assoc_group_id
  writer.u8(1);          // one presentation context
  writer.zeros(3);
  writer.u16(0); // its identifier
  writer.u8(1);  // one transfer syntax
  writer.u8(0);
  writer.bytes(kSrvsvc);
  writer.u16(3);
  writer.u16(0);
  writer.bytes(kNdr);
  writer.u32(2);
  finish(pdu);
  return pdu;
}

bool bound(std::span<const uint8_t> pdu) {
  Reader reader(pdu);
  reader.skip(2);
  if (reader.u8() != kBindAck) {
    return false;
  }
  reader.seek(kCommonHeader + 8); // max_xmit_frag, max_recv_frag, assoc_group_id
  auto address = reader.u16();    // the secondary address, a port name
  reader.skip(address);
  reader.seek((reader.offset() + 3) & ~size_t{3});
  auto results = reader.u8();
  reader.skip(3);
  auto result = reader.u16();
  return reader.ok() && results && !result;
}

bool enumerate(uint32_t callId, std::string_view server, Bytes &into) {
  Bytes stub;
  Writer arguments(stub);
  // ServerName, a unique pointer, so a referent identifier precedes the string.
  arguments.u32(0x00020000);
  if (!string(arguments, std::string("\\\\") + std::string(server))) {
    return false;
  }
  // InfoStruct: level 1, the union's discriminant, then a pointer to an empty container.
  arguments.u32(1);
  arguments.u32(1);
  arguments.u32(0x00020004);
  arguments.u32(0);          // EntriesRead
  arguments.u32(0);          // Buffer: null
  arguments.u32(0xffffffff); // PreferedMaximumLength: everything
  arguments.u32(0x00020008); // ResumeHandle, a unique pointer to zero
  arguments.u32(0);

  into.clear();
  Writer writer(into);
  header(writer, kRequest, callId);
  writer.u32(static_cast<uint32_t>(stub.size())); // alloc_hint
  writer.u16(0);                                  // the presentation context
  writer.u16(kNetrShareEnum);
  writer.bytes(stub);
  finish(into);
  return true;
}

size_t complete(std::span<const uint8_t> pdus) {
  for (size_t at = 0; at + kCommonHeader <= pdus.size();) {
    auto length = load16(pdus.data() + at + 8);
    if ((length < kCommonHeader) || (at + length > pdus.size())) {
      return 0;
    }
    at += length;
    if (pdus[at - length + 3] & kLastFragment) {
      return at;
    }
  }
  return 0;
}

bool shares(std::span<const uint8_t> pdus, std::vector<Listed> &into, uint32_t &error) {
  // The stub data of each fragment, joined.
  Bytes stub;
  for (size_t at = 0; at < pdus.size();) {
    Reader fragment(pdus.subspan(at));
    fragment.skip(2);
    auto type = fragment.u8();
    auto flags = fragment.u8();
    fragment.skip(4);
    auto length = fragment.u16();
    if (!fragment.ok() || (length < kCommonHeader + 8) || (length > pdus.size() - at)) {
      return false;
    }
    if (type == kFault) {
      fragment.seek(kCommonHeader + 8);
      error = fragment.u32();
      into.clear();
      return fragment.ok();
    }
    if (type != kResponse) {
      return false;
    }
    auto body = pdus.subspan(at + kCommonHeader + 8, length - kCommonHeader - 8);
    stub.insert(stub.end(), body.begin(), body.end());
    at += length;
    if (flags & kLastFragment) {
      break;
    }
  }

  Reader reader(stub);
  reader.skip(4); // Level
  reader.skip(4); // the union's discriminant
  std::vector<Listed> listed;
  if (reader.u32()) { // the container
    auto entries = reader.u32();
    if (reader.u32()) { // its array
      auto count = reader.u32();
      if ((count != entries) || (count > reader.left() / 12)) {
        return false;
      }
      std::vector<std::pair<bool, bool>> named(count);
      listed.resize(count);
      for (uint32_t index = 0; index < count; ++index) {
        named[index].first = reader.u32();
        listed[index].type = reader.u32();
        named[index].second = reader.u32();
      }
      // The strings follow the array, in its order: each one's name, then its remark.
      for (uint32_t index = 0; index < count; ++index) {
        if (named[index].first) {
          listed[index].name = readString(reader);
        }
        if (named[index].second) {
          listed[index].remark = readString(reader);
        }
      }
    }
  }
  reader.skip(4); // TotalEntries
  if (reader.u32()) {
    reader.skip(4); // the resume handle
  }
  error = reader.u32();
  if (!reader.ok()) {
    return false;
  }
  into = std::move(listed);
  return true;
}
} // namespace desktop::smb::srvsvc
