/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Descriptor readiness
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <base/system/event.h>
#include <base/system/handle.h>
#include <stdint.h>

// What poll() and epoll wait on. Every descriptor that can be not ready reports through an event
// end (see <base/system/event.h>) carrying these user signals, set by whatever owns the state: the
// service behind a stream, or the holders of a ring in shared pages. The holder of the watched end
// of a stream never changes them. A socket's rings are shared with the network service and a pipe's
// with whoever holds its other end, so either side sets their bits (see <network/socket.h> and
// <base/pipe.h>).
//
// The two other sources are an epoll descriptor's port, which raises kSignalReady while packets
// are queued on it and so reads as readable, and a local socket's channel, whose kSignalReady and
// kSignalWritable say a read or a write would not wait, and whose holders set these user bits on
// it when the socket is shut down (services/local-sockets.md). readinessOf and readinessSignals
// cover all three, since an event end never raises kSignalReady or kSignalWritable and a port
// never raises the user bits.
//
// The owner changes the bits before it answers a request that changed the state, so a caller that
// polls after a read returns never sees the state from before that read. A service with several
// watchers of one state uses ReadinessPublisher from <base/publisher.h>.
namespace desktop::base {

// A read would complete without waiting: data is buffered, or the read would report end of input.
inline constexpr uint32_t kReadinessReadable = userSignal(0);

// A write would complete without waiting, including one that would fail at once because nothing
// reads the other end.
inline constexpr uint32_t kReadinessWritable = userSignal(1);

// The other end is gone, as a stream's service reports it. kSignalPeerClosed on the watched end,
// set when the owner itself is gone, means the same, and is how a pipe end learns that every holder
// of the other end has closed it.
inline constexpr uint32_t kReadinessHangup = userSignal(2);

inline constexpr uint32_t kReadinessBits =
    kReadinessReadable | kReadinessWritable | kReadinessHangup;

// The readiness bits a source's signals amount to. An owner that has gone (kSignalPeerClosed) is
// readable, writable and hung up at once, since the read reporting it and the failing write both
// complete without waiting.
constexpr uint32_t readinessOf(uint32_t signals) {
  if (signals & kSignalPeerClosed) {
    return kReadinessBits;
  }

  auto bits = signals & kReadinessBits;
  if (signals & kSignalReady) {
    bits |= kReadinessReadable;
  }
  if (signals & kSignalWritable) {
    bits |= kReadinessWritable;
  }
  return bits;
}

// The signals to bind on a source to hear of the readiness bits in `wanted`: those bits, and the
// two that say the other side has gone, which end every wait.
constexpr uint32_t readinessSignals(uint32_t wanted) {
  auto signals = (wanted & kReadinessBits) | kReadinessHangup | kSignalPeerClosed;
  if (wanted & kReadinessReadable) {
    signals |= kSignalReady;
  }
  if (wanted & kReadinessWritable) {
    signals |= kSignalWritable;
  }
  return signals;
}

// The rights a watched end is handed out with: enough to watch, read and pass on, not to change the
// bits the owner sets.
inline constexpr EventRights kReadinessWatchRights =
    EventRights::kDuplicate | EventRights::kTransfer | EventRights::kObserve;
} // namespace desktop::base
