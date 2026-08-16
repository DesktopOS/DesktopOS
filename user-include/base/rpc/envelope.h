/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   RPC message envelope
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <stddef.h>
#include <stdint.h>

// The frame around every RPC message, and the one thing a receiver reads before it trusts anything.
//
// Not in common-include, which is the kernel's boundary: the kernel never looks inside a channel
// message and has no part in any of this. Both sides of an RPC are user mode, and this is what they
// agree on with each other.
//
// A message is the header below followed by a Cap'n Proto message, with the handles it carries in
// the channel's own handle array rather than in the payload. Keeping them out of the payload is
// what lets the encoding stay an ordinary serialization format that has never heard of a handle,
// and what makes a second language a shim over channelRead rather than a patched schema compiler.
namespace desktop::base::rpc {

// What a message is for. Distinct values rather than flags because a message is exactly one of
// these, and a field that can hold two of them is a field a sender can make no sense with.
enum class MessageKind : uint8_t {
  // Expects a reply carrying the same transaction.
  kCall = 0,

  // Answers a call. Carries results, or a status when kError is set.
  kReply = 1,

  // Expects nothing back. The transaction is zero, there being nothing to correlate.
  kOneWay = 2,

  // Sent by the holder of the far end without having been asked, which is how a service reports
  // something that happened rather than something that was requested. Also has no transaction.
  kEvent = 3
};

enum class MessageFlags : uint8_t {
  kNone = 0,

  // The reply carries `status` instead of results. For failures the interface does not describe --
  // an ordinal nobody implements, a payload that would not decode -- which by definition cannot be
  // reported in the shape the method's results were declared in.
  kError = 1 << 0
};

// Whether every flag in `wanted` is set. Spelled out here rather than taken from the bitmask
// operators in desktop/types.h, for the reason handle.h gives: this is an interface declaration and
// the operators cost a program <type_traits> and <exception> to reach.
constexpr bool has(MessageFlags held, MessageFlags wanted) {
  return (static_cast<uint8_t>(held) & static_cast<uint8_t>(wanted)) ==
         static_cast<uint8_t>(wanted);
}

// The header every message begins with.
//
// Fixed size and eight byte aligned, so that the Cap'n Proto message follows it already word
// aligned and needs no padding between the two. A receive buffer must itself be eight byte aligned
// for that to hold, which is the one thing a caller has to remember.
struct MessageHeader {
  // Identifies the wire and its revision together, so that a revision is a magic a reader does not
  // recognise rather than a version field it has to know to look at. 'D', 'R', 'P' and the
  // revision.
  uint32_t magic;

  // Correlates a reply with the call it answers. Zero for kOneWay and kEvent, which correlate with
  // nothing, and never zero for a call.
  uint32_t txid;

  // Cap'n Proto's type identifier for the interface being spoken. The channel already names the
  // object, so this is not how the message is routed -- it is how a channel handed to something
  // expecting a different interface is refused at the door rather than misread as a method of the
  // one it was expecting.
  uint64_t interfaceId;

  // The method's index within that interface, which is its @n in the schema.
  uint16_t ordinal;

  MessageKind kind;
  MessageFlags flags;

  // Why a kError reply failed. Meaningless otherwise, and written as zero there so that nothing
  // reads a stale value out of a sender's stack.
  int32_t status;
};

static_assert(sizeof(MessageHeader) == 24);
static_assert(alignof(MessageHeader) == 8);

// 'D', 'R', 'P', revision 1.
inline constexpr uint32_t kMagic = 0x44525001;

// What a handle field holds in the payload. The handle itself is in the channel's handle array;
// this only says whether one is there, and handles are taken from the array in the order the
// schema declares them.
//
// An index would say the same thing and say more than it should: two fields could name one array
// entry, or name an entry that is not there, and a receiver would have to prove neither happened. A
// marker cannot express either. It also costs nothing that an index does -- absent is zero, which
// is what an unset scalar already reads as, so a field nobody wrote is a handle nobody sent.
inline constexpr uint32_t kHandleAbsent = 0;
inline constexpr uint32_t kHandlePresent = 0xffffffff;

// Why the handles a message carried did not match what it said about them.
//
// Every one of these is something the far end can produce, deliberately or by being an older build,
// so each is an answer a receiver acts on rather than a state it can rule out.
enum class HandleError {
  kValid,

  // A field held neither marker. Nothing else can be assumed about a payload that says this.
  kMarker,

  // More fields claimed a handle than the channel delivered.
  kMissing,

  // The channel delivered handles no field claimed. Refused rather than ignored: the sender and
  // the receiver disagree about the method, and leaking them is a handle nobody closes.
  kSurplus,

  // A handle named a kind other than the one the schema declared.
  kWrongType
};

// Why a message was refused before anything in it was believed.
//
// Separate answers rather than a bool because each is a different mistake by whoever sent it, and
// the one that gets logged is the one worth having: a truncated message and a message for another
// interface are not the same problem.
enum class HeaderError {
  kValid,

  // Fewer bytes arrived than a header occupies.
  kTruncated,

  // Not this wire, or not this revision of it.
  kMagic,

  // A kind outside the four that exist.
  kKind,

  // A transaction where the kind does not have one, or none where it must.
  kTransaction,

  // For an interface other than the one this end speaks.
  kInterface
};

// Reads the header out of a received buffer and says whether it may be believed.
//
// Everything checked here is checked against the message alone or against `interfaceId`, and none
// of it touches the payload -- which is the point of doing it first. What the ordinal means, how
// many handles it should carry and whether the payload decodes are the dispatcher's, and are asked
// only of a message that got past this.
//
// `size` is the whole received message, header included. The header is copied out rather than read
// through a pointer into the buffer, because the buffer's alignment is the caller's promise and a
// misaligned read of it would be this function's fault rather than theirs.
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
  case MessageKind::kEvent:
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
