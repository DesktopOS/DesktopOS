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
// The ring is copied with <base/ring.h>. Writers take the RingHeader's `writerLock` to add bytes at
// `head`, readers take `readerLock` to take them at `tail`, so a reader and a writer never wait for
// each other's copy, and each publishes its index with release order once it has finished with the
// bytes.
//
// The kernel says when one side is gone: an end raises kSignalPeerClosed once every handle to the
// other end is closed, by whoever held it or by its process ending. With no writer left that is
// end of file, and with no reader left a write fails with EPIPE.
//
// Every holder can write every byte of the pages, so where a ring lies and how large it is are
// these constants, never something read from the pages, and each copy is bounded by the ring
// (<base/ring.h>). A holder that scribbles on the pages can garble the bytes and readiness or leave
// a lock held, but cannot make another holder copy outside them. See services/files.md#pipes.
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

// How a readiness bit stays true to the ring, one for each end's bit (see services/files.md#pipes).
//
// Setting a bit from the ring is two steps, a change or a look and then a system call, so a set
// can land after the other side has emptied or filled the ring again and cleared the bit. Whoever
// sets the bit therefore counts itself in `word` from before it stores the index or looks at the
// ring until the set has returned: a writer adding bytes for readable, a reader taking them for
// writable, and a holder of the end setting the bit again after clearing it. A holder of the end
// clearing a bit it found false waits until nobody is counted, clears, looks again, and clears
// again if anyone began meanwhile, so no set from a ring it had already changed lands after it.
struct PipeSetting {
  // In the low 16 bits, how many are between beginning and finishing a set; in the high 16, how
  // many have finished, wrapping, so the word changes whenever anyone begins or finishes. A futex
  // word.
  std::atomic<uint32_t> word{0};
  // Holders waiting on `word` for a set to finish, which whoever finishes one wakes.
  std::atomic<uint32_t> waiters{0};
};

// One direction of bytes through a ring in shared pages: the indices, the locks and the two
// readiness settings. A pipe has one; a pseudoterminal two (<base/pseudoterminal.h>).
struct RingHeader {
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

  // The reading end's readable bit, which writers set, and the writing end's writable bit, which
  // readers set. Changed by both sides without a lock.
  alignas(64) PipeSetting readable;
  alignas(64) PipeSetting writable;
};

// What shared pages holding a stream begin with, so a process given pages and an event as a
// standard stream (see Loader.launch) can tell a pipe from a pseudoterminal.
enum class SharedStreamKind : uint32_t {
  kPipe = 0x65706970,     // "pipe"
  kTerminal = 0x79747470, // "ptty"
};

struct PipeHeader {
  SharedStreamKind kind = SharedStreamKind::kPipe;

  // The object IDs (ObjectInfo::id) of the two event ends, which is how a holder given an end
  // learns which one it holds.
  uint64_t readerEvent = 0;
  uint64_t writerEvent = 0;

  RingHeader ring;
};

// The pages begin with the header, and the ring starts on the page after it.
inline constexpr uint32_t kPipeHeaderSize = 4096;
inline constexpr uint32_t kPipeRingSize = 64 * 1024;

// POSIX's PIPE_BUF: a write no larger than this goes into the ring whole, never split around
// another writer's bytes, and a write end is writable only while one would fit.
inline constexpr uint32_t kPipeAtomicWrite = 4096;

static_assert(sizeof(PipeHeader) <= kPipeHeaderSize);
} // namespace desktop::base
