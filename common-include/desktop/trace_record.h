/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Trace record format
 *   Desktop Shared Component
 **********************************************************/
#pragma once
#include <cstdint>

// The trace record wire format, shared by the kernel (scheduling records), the base library
// (program records) and tools/trace-report.py (which reads both). The Python side mirrors this
// layout by hand, as tools/lz4.py mirrors the compressor; each names the other.
namespace desktop {

// Record kinds.
//
// Spans are a begin and a matching end rather than one record with a duration. A duration record
// would halve the count and need no pairing, but a span that never ends is a hang, which is exactly
// what is worth seeing, and a format that only describes finished work cannot show it.
enum class TraceKind : uint8_t {
  // Span start and end. Both carry the name, so a stream starting mid-way is partly readable and a
  // mismatched pair is detectable.
  kBegin,
  kEnd,

  // A single moment.
  kInstant,

  // A span that does not nest, matched by identity rather than stack position.
  //
  // For round trips: two calls from one executor overlap without nesting (the second is sent while
  // the first is outstanding), so reading begin/end as a stack would close the wrong one.
  // `argument` is the identity, the same on both records.
  kAsyncBegin,
  kAsyncEnd,

  // A named value at a moment. `argument` is the value.
  kCounter,

  // The two ends of a causal link across threads or processes: a request sent and the same request
  // arriving. `argument` is the flow ID, unique within a boot, letting a reader follow one
  // operation through an RPC.
  kFlowOut,
  kFlowIn,

  // A processor started running a thread. `thread` and `argument` are the incoming thread and its
  // process; the outgoing thread is whatever the previous switch record on this processor named.
  kSwitch,

  // Records that were dropped, with `argument` the count, so a gap in a trace is not mistaken for a
  // quiet period.
  kDrop,

  // Names the process a block of records came from: `argument` is the process ID and the name is
  // the process name. The first record of a process's first block.
  kProcess,
};

// Record categories, which callers filter on. A bit mask rather than a level because categories are
// not ordered: someone investigating storage wants block and page fault records and nothing else.
enum class TraceCategory : uint8_t {
  // A program's own work.
  kApp,

  // Process creation: launch phases and dynamic linking.
  kLoader,

  // Round trips. Where a path walk is one call per component, this makes cross-service delays
  // visible.
  kRpc,

  // Which thread each processor runs. The only category cheap enough to leave on, since it reuses a
  // clock read the scheduler already makes.
  kSched,

  // Page faults, pager requests and pages supplied.
  kPager,

  // Memory compressed and decompressed.
  //
  // Separate from kPager because a test suite run emits fifty thousand fault spans and a few
  // hundred compressions, and the buffers fill with faults before memory is short enough to
  // compress, so compression records would be dropped.
  kCompress,

  // Block device transfers.
  kBlock,

  // Directory and file operations, and the format work beneath them.
  kFs,

  // A window's frames: rebuilding its declaration, laying it out, painting it and presenting it.
  kUi,

  // What the processors draw, from their energy counters: package and core power in milliwatts.
  // See kernel/energy.md.
  kPower,

  kCount
};

inline constexpr uint64_t traceCategoryBit(TraceCategory category) {
  return uint64_t{1} << static_cast<unsigned>(category);
}

// Every category, what an unqualified tracing request means.
inline constexpr uint64_t kTraceAllCategories =
    (uint64_t{1} << static_cast<unsigned>(TraceCategory::kCount)) - 1;

// Category names as spelled in DESKTOP_TRACE and the host tool's output, indexed by TraceCategory.
inline constexpr const char *kTraceCategoryNames[] = {
    "app", "loader", "rpc", "sched", "pager", "compress", "block", "fs", "ui", "power"};

// One record: a fixed-size part, then `nameLength` bytes of name, then padding to a multiple of
// eight, so the next record is aligned without an explicit offset.
//
// Names are copied rather than interned. Interning would shrink the wire format but needs a table
// kept in sync, a protocol to deliver it, and handling for blocks arriving before their table.
// Copying a short literal costs nanoseconds and keeps the format self-describing.
struct TraceRecord {
  // Microseconds on the monotonic clock, shared by the kernel and every process, so blocks from
  // different processes can be merged by timestamp alone.
  uint64_t timestamp;

  // The emitting thread, or for kSwitch the incoming thread. Full width: IDs come from a counter
  // shared with processes and have gaps, so the low half is not unique.
  uint64_t thread;

  // A counter value, flow ID, drop count, or a switch's incoming process. Zero where the kind has
  // none.
  uint64_t argument;

  TraceKind kind;
  TraceCategory category;

  // The processor, or kTraceUnknownProcessor. User space cannot cheaply know it and does not need
  // to: the kernel's scheduling records say which processor each thread was on.
  uint8_t processor;

  uint8_t nameLength;
  uint32_t reserved;
};

static_assert(sizeof(TraceRecord) == 32, "the host tool decodes this layout by hand");

inline constexpr uint8_t kTraceUnknownProcessor = 0xff;

// The longest name a record can carry. The length is one byte, and names are source literals, so
// nothing should approach this.
inline constexpr unsigned kMaxTraceNameLength = 255;

// Debug-port line format: TRACE <processId> <threadId> <sequence> <base64>.
// Each block contains whole records and is independently decodable. Lost/truncated lines
// therefore do not corrupt later blocks. Per-thread sequence numbers identify missing lines;
// process/thread fields distinguish interleaved flushes.
inline constexpr const char *kTraceLinePrefix = "TRACE ";
} // namespace desktop
