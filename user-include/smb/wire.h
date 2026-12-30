/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   SMB2 messages on the wire
 *   Desktop SMB Client
 **********************************************************/
#pragma once
#include <span>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <string_view>
#include <vector>

// The little-endian encoding every SMB2 message, NTLM message and DCE/RPC call here is made of, and
// the 64-byte header that starts each SMB2 message. Free of the executor and of OpenSSL, so the
// build machine tests it. See [MS-SMB2] 2.2.
namespace desktop::smb {

using Bytes = std::vector<uint8_t>;

// Appends fields to a buffer. A message's offsets are from the start of its SMB2 header, which
// need not be the start of the buffer; `base` in align() says where it is.
class Writer {
public:
  explicit Writer(Bytes &into) : into_(into) {}

  void u8(uint8_t value) { into_.push_back(value); }
  void u16(uint16_t value);
  void u32(uint32_t value);
  void u64(uint64_t value);
  void bytes(std::span<const uint8_t> value) {
    into_.insert(into_.end(), value.begin(), value.end());
  }
  void zeros(size_t count) { into_.resize(into_.size() + count); }

  // UTF-16LE, as SMB and NTLM carry names. False, writing nothing, if `text` is not UTF-8.
  bool utf16(std::string_view text);

  // Pads with zeros until the size less `base` is a multiple of `boundary`.
  void align(size_t boundary, size_t base = 0);

  // Overwrites a field written earlier, as a length or offset known only once what follows is.
  void put16(size_t at, uint16_t value);
  void put32(size_t at, uint32_t value);

  size_t size() const { return into_.size(); }

private:
  Bytes &into_;
};

// Reads fields with a sticky failure: reading past the end gives zeros and makes ok() false, so a
// parser reads every field and checks once.
class Reader {
public:
  explicit Reader(std::span<const uint8_t> data) : data_(data) {}

  uint8_t u8();
  uint16_t u16();
  uint32_t u32();
  uint64_t u64();
  std::span<const uint8_t> bytes(size_t count);
  void skip(size_t count) { (void)bytes(count); }

  // Moves to `offset` from the start, which may be behind.
  void seek(size_t offset);

  size_t offset() const { return offset_; }
  size_t left() const { return failed_ ? 0 : data_.size() - offset_; }
  bool ok() const { return !failed_; }
  void fail() { failed_ = true; }

  // `length` bytes at `offset` from the start, as a message's offset and length fields name its
  // variable parts. Empty, and failing, if they do not lie within the data.
  std::span<const uint8_t> at(size_t offset, size_t length);

private:
  std::span<const uint8_t> data_;
  size_t offset_ = 0;
  bool failed_ = false;
};

// UTF-8 from UTF-16LE. An unpaired surrogate becomes U+FFFD.
std::string fromUtf16(std::span<const uint8_t> text);

// UTF-16LE from UTF-8. False if `text` is not UTF-8.
bool toUtf16(std::string_view text, Bytes &into);

// A path on a share as the wire has it, and a name there as this system has it: '/' between names
// is '\\', and the characters SMB gives a meaning of its own or refuses in a name, which this
// system's names may hold, are the private-use ones macOS and Linux store in their place. False if
// `path` is not UTF-8. See library/smb.md#names.
bool toWirePath(std::string_view path, Bytes &into);
std::string fromWireName(std::span<const uint8_t> name);

inline uint16_t load16(const uint8_t *at) { return static_cast<uint16_t>(at[0] | (at[1] << 8)); }
inline uint32_t load32(const uint8_t *at) {
  return static_cast<uint32_t>(at[0]) | (static_cast<uint32_t>(at[1]) << 8) |
         (static_cast<uint32_t>(at[2]) << 16) | (static_cast<uint32_t>(at[3]) << 24);
}
inline uint64_t load64(const uint8_t *at) {
  return static_cast<uint64_t>(load32(at)) | (static_cast<uint64_t>(load32(at + 4)) << 32);
}
inline void store16(uint8_t *at, uint16_t value) {
  at[0] = static_cast<uint8_t>(value);
  at[1] = static_cast<uint8_t>(value >> 8);
}
inline void store32(uint8_t *at, uint32_t value) {
  for (int index = 0; index < 4; ++index) {
    at[index] = static_cast<uint8_t>(value >> (8 * index));
  }
}
inline void store64(uint8_t *at, uint64_t value) {
  store32(at, static_cast<uint32_t>(value));
  store32(at + 4, static_cast<uint32_t>(value >> 32));
}

// Commands ([MS-SMB2] 2.2.1.2).
enum class Command : uint16_t {
  kNegotiate = 0x00,
  kSessionSetup = 0x01,
  kLogoff = 0x02,
  kTreeConnect = 0x03,
  kTreeDisconnect = 0x04,
  kCreate = 0x05,
  kClose = 0x06,
  kFlush = 0x07,
  kRead = 0x08,
  kWrite = 0x09,
  kLock = 0x0a,
  kIoctl = 0x0b,
  kCancel = 0x0c,
  kEcho = 0x0d,
  kQueryDirectory = 0x0e,
  kChangeNotify = 0x0f,
  kQueryInfo = 0x10,
  kSetInfo = 0x11,
  kOplockBreak = 0x12,
};

inline constexpr uint32_t kProtocolId = 0x424d53fe;          // "\xfeSMB"
inline constexpr uint32_t kTransformProtocolId = 0x424d53fd; // "\xfdSMB"
inline constexpr size_t kHeaderSize = 64;
inline constexpr size_t kTransformHeaderSize = 52;
inline constexpr size_t kSignatureOffset = 48;

// Header flags.
inline constexpr uint32_t kFlagResponse = 0x00000001;
inline constexpr uint32_t kFlagAsync = 0x00000002;
inline constexpr uint32_t kFlagRelated = 0x00000004;
inline constexpr uint32_t kFlagSigned = 0x00000008;

// The message identifier of an oplock or lease break the server sends unasked.
inline constexpr uint64_t kUnsolicitedMessage = UINT64_MAX;

struct Header {
  uint16_t creditCharge = 0;
  // A response's NTSTATUS; zero in a request.
  uint32_t status = 0;
  Command command = Command::kNegotiate;
  // CreditRequest in a request, CreditResponse in a response.
  uint16_t credits = 0;
  uint32_t flags = 0;
  uint32_t nextCommand = 0;
  uint64_t messageId = 0;
  // With kFlagAsync, which only responses here carry.
  uint64_t asyncId = 0;
  uint32_t treeId = 0;
  uint64_t sessionId = 0;
  uint8_t signature[16] = {};

  bool response() const { return flags & kFlagResponse; }
  bool async() const { return flags & kFlagAsync; }
};

void encode(const Header &header, Writer &into);

// False if `message` does not start with an SMB2 header.
bool decode(std::span<const uint8_t> message, Header &into);
} // namespace desktop::smb
