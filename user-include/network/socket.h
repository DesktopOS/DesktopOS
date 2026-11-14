/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A socket's shared pages
 *   Desktop Network Service
 **********************************************************/
#pragma once
#include <atomic>
#include <base/readiness.h>
#include <base/ring.h>
#include <stddef.h>
#include <stdint.h>

// What the network service and the C library share for one socket: a header and two rings in the
// pages Network.socket returns, and the event pair both sides signal. Data moves through the rings
// with one copy each way and no message; the Socket channel only carries control calls. See
// services/network.md#sockets.
//
// Each ring has one producer and one consumer, and is copied with <base/ring.h>, whose indices run
// freely and wrap at 2^32. The producer writes the bytes, then stores its index with release order;
// the consumer loads it with acquire order before reading them, and stores its own index the same
// way once it has finished with them.
namespace desktop::network {

// What the client signals on the service's end: it put bytes in the transmit ring, or took bytes
// from the receive ring, which may let a stream's window open again.
inline constexpr uint32_t kSocketTransmitted = userSignal(0);
inline constexpr uint32_t kSocketConsumed = userSignal(1);

// What the service signals on the client's end besides the readiness bits: it put bytes in the
// receive ring, or took bytes from the transmit ring. It sets both whenever the state changes. A
// blocked send or receive waits for one of these rather than a readiness bit, clearing it first, so
// a ring that is ready but too full for this caller does not wake it over and over.
inline constexpr uint32_t kSocketReceived = userSignal(8);
inline constexpr uint32_t kSocketSent = userSignal(9);

// The state flags, set by the service.
inline constexpr uint32_t kSocketConnecting = 1u << 0;
inline constexpr uint32_t kSocketConnected = 1u << 1;
// No more bytes will arrive: the peer ended its stream, or receiving was shut down. What is already
// in the ring can still be read.
inline constexpr uint32_t kSocketReceiveEnded = 1u << 2;
// Sending was shut down. What was already in the ring is still sent.
inline constexpr uint32_t kSocketSendClosed = 1u << 3;
// The connection failed or was reset; `error` says why until it is taken.
inline constexpr uint32_t kSocketFailed = 1u << 4;
inline constexpr uint32_t kSocketListening = 1u << 5;
// A listening socket has a connection to accept.
inline constexpr uint32_t kSocketAcceptPending = 1u << 6;

struct SocketHeader {
  // Fixed before the pages are handed over. Offsets are from the start of the pages. For the
  // client: the service keeps its own copies, since the client can write these.
  uint32_t receiveOffset = 0;
  uint32_t receiveSize = 0;
  uint32_t transmitOffset = 0;
  uint32_t transmitSize = 0;
  // Nonzero when the rings hold datagram records rather than bytes.
  uint32_t datagram = 0;

  // Written by the service. It keeps its own copies of the two indices and never reads them back.
  alignas(64) std::atomic<uint32_t> receiveHead{0};
  std::atomic<uint32_t> transmitTail{0};
  std::atomic<uint32_t> state{0};
  // An errno the service recorded: why the connection failed, or why a datagram could not be sent.
  // The client takes it (exchanging zero) when an operation or SO_ERROR reports it.
  std::atomic<int32_t> error{0};
  // Odd while the service, which notifies from one thread, is computing readiness and setting it,
  // which is not one step; it counts up by two each time. A futex word. See socketReadiness.
  std::atomic<uint32_t> notifying{0};

  // Written by the client.
  alignas(64) std::atomic<uint32_t> receiveTail{0};
  std::atomic<uint32_t> transmitHead{0};
  // Client threads waiting on `notifying`, which the service wakes when there are any.
  std::atomic<uint32_t> notifyWaiters{0};
};

// The pages begin with the header, and each ring starts on a page of its own.
inline constexpr uint32_t kSocketHeaderSize = 4096;

// Ring sizes. A stream's receive ring is larger than TCP_WND in services/network/lwipopts.h, since
// the window is only reopened as the client consumes, so everything the peer may send fits. A
// datagram ring holds two of the largest records, so one always fits once the ring has drained.
inline constexpr uint32_t kStreamRingSize = 1024 * 1024;
inline constexpr uint32_t kDatagramRingSize = 128 * 1024;

// One datagram in a ring: this header, then `length` bytes, padded to kDatagramAlignment. A record
// never wraps. A producer that reaches the end of the ring with too little room left writes a
// length of kDatagramWrap there, and the consumer skips to the start. As little as 8 bytes may be
// left, so a consumer reads the length alone before the rest of the record.
struct DatagramRecord {
  uint32_t length;
  // 4 or 6, or 0 for none: a datagram sent with no address goes to the connected peer.
  uint8_t family;
  uint8_t reserved;
  // Host byte order.
  uint16_t port;
  uint8_t address[16];
};

inline constexpr uint32_t kDatagramWrap = 0xffffffffu;
inline constexpr uint32_t kDatagramAlignment = 8;

// The largest UDP payload over IPv4, and what both rings accept.
inline constexpr uint32_t kMaxDatagram = 65507;

inline constexpr uint32_t datagramSpace(uint32_t length) {
  return (static_cast<uint32_t>(sizeof(DatagramRecord)) + length + kDatagramAlignment - 1) &
         ~(kDatagramAlignment - 1);
}

static_assert(sizeof(DatagramRecord) == 24);
static_assert(2 * datagramSpace(kMaxDatagram) <= kDatagramRingSize);

// The room a datagram of `length` bytes needs at `head`: its record, plus whatever is skipped to
// keep it from wrapping.
inline uint32_t datagramNeed(uint32_t head, uint32_t size, uint32_t length) {
  auto offset = head & (size - 1);
  auto space = datagramSpace(length);
  return (size - offset < space) ? (size - offset) + space : space;
}

// The readiness bits the state and rings imply, as poll() reports them (<base/readiness.h>).
//
// Either side may compute and set these. The service sets them after changing what they describe;
// the client clears one it has found stale and then computes them again, setting any that came
// true in between, so a change is never lost.
//
// Only the service makes readable or writable come true, and apart from the shutdown and accept
// calls the client makes to it, only the client's own receives and sends make them false. So a bit
// the service computes can be stale only when the client drained or filled a ring between the
// service computing it and setting it. The service holds `notifying` odd across those two steps,
// and a client clearing a bit it found false makes sure no such set overlapped its clear, waiting
// out one in progress and clearing again. Once a receive or send returns, its socket's bits are
// what the rings say, so poll() reporting readable means a read finds data, the end of the stream
// or an error, unless another thread took them first.
inline uint32_t socketReadiness(const SocketHeader &header) {
  auto state = header.state.load(std::memory_order_acquire);
  auto received = header.receiveHead.load(std::memory_order_acquire) -
                  header.receiveTail.load(std::memory_order_relaxed);
  auto queued = header.transmitHead.load(std::memory_order_relaxed) -
                header.transmitTail.load(std::memory_order_acquire);

  uint32_t bits = 0;
  if (received || (state & (kSocketReceiveEnded | kSocketFailed | kSocketAcceptPending))) {
    bits |= base::kReadinessReadable;
  }

  // A datagram socket is writable while its ring is at most half full, so a large datagram has a
  // chance of fitting; a stream socket while it has any room and is connected.
  auto room = header.transmitSize - queued;
  bool open =
      header.datagram ? (room >= header.transmitSize / 2) : (room && (state & kSocketConnected));
  if ((open && !(state & kSocketSendClosed)) || (state & kSocketFailed)) {
    bits |= base::kReadinessWritable;
  }

  // Hang-up only ever comes true, so nobody has to clear it.
  if ((state & kSocketFailed) || ((state & kSocketReceiveEnded) && (state & kSocketSendClosed))) {
    bits |= base::kReadinessHangup;
  }
  return bits;
}
} // namespace desktop::network
