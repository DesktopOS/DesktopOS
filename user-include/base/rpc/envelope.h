/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   RPC message envelope
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

// The frame around every RPC message, the first thing a receiver validates.
//
// Not in common-include, which is the kernel boundary: the kernel never reads channel message
// contents. Both sides of an RPC are user mode, and this is their shared format.
//
// A message is the header below followed by a Cap'n Proto message, with handles in the channel's
// handle array rather than the payload. That keeps the encoding an ordinary serialization format
// that knows nothing of handles, so another language needs only a shim over channelRead, not a
// patched schema compiler.
namespace desktop::base::rpc {

// The message's purpose. Distinct values rather than flags, since a message is exactly one of
// these.
enum class MessageKind : uint8_t {
  // Expects a reply carrying the same transaction.
  kCall = 0,

  // Answers a call. Carries results, or a status when kError is set.
  kReply = 1,

  // Expects no reply. The transaction is zero, since there is nothing to correlate.
  //
  // A service with something to report answers a call the client left waiting, as the
  // compositor's calls that wait for a change of generation do, so every message is a call, a
  // one-way call, or a reply.
  kOneWay = 2,
};

enum class MessageFlags : uint8_t {
  kNone = 0,

  // The reply carries `status` instead of results, for failures the interface cannot describe (an
  // unimplemented ordinal, an undecodable payload), which cannot be expressed in the method's
  // result shape.
  kError = 1 << 0,

  // The payload holds something secret, such as a password or a key, and is never recorded when the
  // message is traced (library/trace.md#messages). Set by generated code for a $secret method's
  // calls and replies, and a reply takes it from its call.
  kSecret = 1 << 1
};

constexpr MessageFlags operator|(MessageFlags left, MessageFlags right) {
  return static_cast<MessageFlags>(static_cast<uint8_t>(left) | static_cast<uint8_t>(right));
}

constexpr MessageFlags operator&(MessageFlags left, MessageFlags right) {
  return static_cast<MessageFlags>(static_cast<uint8_t>(left) & static_cast<uint8_t>(right));
}

// Whether every flag in `wanted` is set. Defined here rather than using desktop/types.h's bitmask
// operators, as in handle.h, to avoid pulling in <type_traits> and <exception>.
constexpr bool has(MessageFlags held, MessageFlags wanted) {
  return (static_cast<uint8_t>(held) & static_cast<uint8_t>(wanted)) ==
         static_cast<uint8_t>(wanted);
}

// The header every message starts with.
//
// Fixed size and eight-byte aligned, so the following Cap'n Proto message is word aligned without
// padding, provided the receive buffer is itself eight-byte aligned.
struct MessageHeader {
  // Matches a reply to its call. Zero for kOneWay, never zero for a call.
  //
  // First, since channelCall matches a reply by a message's first four bytes; see
  // <base/system/channel.h>.
  uint32_t txid;

  // Identifies both the wire format and its revision, so a new revision is an unrecognized magic
  // rather than a version field readers must know to check. 'D', 'R', 'P' and the revision.
  uint32_t magic;

  // Cap'n Proto's type ID for the interface. Not used for routing (the channel identifies the
  // object); it lets a channel given to code expecting a different interface be refused instead of
  // misread.
  uint64_t interfaceId;

  // The operation this message is part of (see base::traceFlow), or zero. A call carries its
  // caller's, a reply the call's, and a service handling a call makes it its own, so the calls it
  // makes to answer carry it on. A trace follows one operation through every service it reaches by
  // this, and its top bit marks an operation whose messages are recorded
  // (library/trace.md#messages); nothing else reads it. See library/trace.md#flows.
  uint64_t flow;

  // The method's index within the interface: its @n in the schema.
  uint16_t ordinal;

  MessageKind kind;
  MessageFlags flags;

  // Why a kError reply failed. Zero otherwise, so no stale sender stack value is read.
  int32_t status;
};

static_assert(sizeof(MessageHeader) == 32);
static_assert(alignof(MessageHeader) == 8);
static_assert(offsetof(MessageHeader, txid) == 0);

// 'D', 'R', 'P', revision 3.
inline constexpr uint32_t kMagic = 0x44525003;

// What a handle field holds in the payload. The handle itself is in the channel's handle array,
// taken in schema declaration order; this only marks whether one is present.
//
// An index would allow two fields to name one entry or a missing entry, which receivers would have
// to check; a marker cannot express either. Absent is zero, what an unset scalar reads as, so a
// field nobody wrote means no handle was sent.
inline constexpr uint32_t kHandleAbsent = 0;
inline constexpr uint32_t kHandlePresent = 0xffffffff;

// Why a message's handles did not match its fields.
//
// The far end can produce each of these, deliberately or by being an older build, so receivers must
// handle them.
enum class HandleError {
  kValid,

  // A field held neither marker; nothing else in the payload can be trusted.
  kMarker,

  // More fields claimed a handle than the channel delivered.
  kMissing,

  // The channel delivered handles no field claimed. Refused rather than ignored: sender and
  // receiver disagree about the method, and the extra handles would leak.
  kSurplus,

  // A handle's type differs from the schema's.
  kWrongType
};

// Why a message was refused before anything in it was trusted.
//
// Separate values rather than a bool, since each is a different sender mistake and the logged one
// should say which: a truncated message and one for another interface are different problems.
enum class HeaderError {
  kValid,

  // Fewer bytes than a header.
  kTruncated,

  // Not this wire format or revision.
  kMagic,

  // A kind other than the four defined.
  kKind,

  // A transaction on a kind that has none, or none where one is required.
  kTransaction,

  // For an interface other than the one this end speaks.
  kInterface
};

// Reads the header from a received buffer and validates it.
//
// Checks only the header and `interfaceId`, not the payload, which is why it runs first. The
// ordinal, handle count and payload decoding are checked by the dispatcher afterwards.
//
// `size` is the whole message, header included. The header is copied out rather than read in place,
// since the buffer's alignment is the caller's responsibility and a misaligned read would be
// undefined.
inline HeaderError readHeader(const void *buffer, size_t size, uint64_t interfaceId,
                              MessageHeader &header) {
  if (size < sizeof(MessageHeader)) {
    return HeaderError::kTruncated;
  }

  __builtin_memcpy(&header, buffer, sizeof(header));

  if (header.magic != kMagic) {
    return HeaderError::kMagic;
  }

  switch (header.kind) {
  case MessageKind::kCall:
  case MessageKind::kReply:
    if (header.txid == 0) {
      return HeaderError::kTransaction;
    }
    break;

  case MessageKind::kOneWay:
    if (header.txid != 0) {
      return HeaderError::kTransaction;
    }
    break;

  default:
    return HeaderError::kKind;
  }

  if (header.interfaceId != interfaceId) {
    return HeaderError::kInterface;
  }

  return HeaderError::kValid;
}
} // namespace desktop::base::rpc
