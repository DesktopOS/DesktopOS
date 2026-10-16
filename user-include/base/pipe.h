/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A pipe's shared pages
 *   Desktop Base Library
 **********************************************************/
#pragma once
#include <atomic>
#include <base/readiness.h>
#include <stdint.h>

// What every holder of a pipe shares: a pageset holding this header and a ring, and an event pair.
// Holders of the read end hold one end of the pair and holders of the write end the other, in any
// number of processes. Bytes move through the ring with one copy on each side and no message, so
// nothing serves a pipe, and a pipe given to a child is these two handles (see Loader.launch in
// services/loader/loader.capnp). See services/files.md#pipes.
//
// The ring is copied with <base/ring.h>. Writers take `writerLock` to add bytes at `head`, readers
// take `readerLock` to take them at `tail`, so a reader and a writer never wait for each other, and
// each publishes its index with release order once it has finished with the bytes.
//
// The kernel says when one side is gone: an end raises kSignalPeerClosed once every handle to the
// other end is closed, by whoever held it or by its process ending. With no writer left that is
// end of file, and with no reader left a write fails with EPIPE.
namespace desktop::base {

// What a writer sets on the read end after adding bytes, with kReadinessReadable: a blocked reader
// waits for it, having cleared it before looking at the ring a last time. A reader that leaves
// bytes behind while another is waiting sets it again, since that one's clear may have taken the
// writer's.
inline constexpr uint32_t kPipeWritten = userSignal(8);

// What a reader sets on the write end after taking bytes, with kReadinessWritable once there is
// room for kPipeAtomicWrite bytes. A blocked writer waits for it the same way, so a writer waiting
// for more room than one read made wakes for each read rather than spinning on a readiness bit
// that is already set. A writer leaving room behind while another waits sets it again.
inline constexpr uint32_t kPipeRead = userSignal(9);

struct PipeHeader {
  // Fixed by the creator before the pages are shared. Offsets are from the start of the pages.
  uint32_t ringOffset = 0;
  uint32_t ringSize = 0;

  // The object IDs (ObjectInfo::id) of the two event ends, which is how a holder given an end
  // learns which one it holds.
  uint64_t readerEvent = 0;
  uint64_t writerEvent = 0;

  // Written by writers, under their lock: the futex word below, zero when free, one when held and
  // two when held with others waiting. `writersWaiting` counts writers between clearing kPipeRead
  // and waking, and is changed without the lock.
  alignas(64) std::atomic<uint32_t> head{0};
  std::atomic<int> writerLock{0};
  std::atomic<uint32_t> writersWaiting{0};

  // Written by readers, the same way.
  alignas(64) std::atomic<uint32_t> tail{0};
  std::atomic<int> readerLock{0};
  std::atomic<uint32_t> readersWaiting{0};
};

// The pages begin with the header, and the ring starts on the page after it.
inline constexpr uint32_t kPipeHeaderSize = 4096;
inline constexpr uint32_t kPipeRingSize = 64 * 1024;

// POSIX's PIPE_BUF: a write no larger than this goes into the ring whole, never split around
// another writer's bytes, and a write end is writable only while one would fit.
inline constexpr uint32_t kPipeAtomicWrite = 4096;

static_assert(sizeof(PipeHeader) <= kPipeHeaderSize);
} // namespace desktop::base
