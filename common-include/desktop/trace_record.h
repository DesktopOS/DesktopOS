/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Trace record format
 *   Desktop Shared Component
 **********************************************************/
#pragma once
#include <cstddef>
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
  // `argument` is the identity, the same on both records. A span recorded after it ended, whose
  // begin is in the past (base::traceInterval), has one value on its begin, when it was recorded,
  // and belongs to no enclosing span.
  kAsyncBegin,
  kAsyncEnd,

  // A named value at a moment. `argument` is the value.
  kCounter,

  // The two ends of one hop of a flow, an operation followed across threads and processes:
  // something sent on its behalf leaving one thread, and arriving at another. `argument` is the
  // flow, unique within a boot, which every hop of the operation shares. The values tell its hops
  // apart: an RPC's transaction, and on a call leaving, the caller's kAsyncBegin identity as well.
  // See library/trace.md#flows.
  kFlowOut,
  kFlowIn,

  // A processor started running a thread. `thread` and `argument` are the incoming thread and its
  // process; the outgoing thread is whatever the previous switch record on this processor named.
  //
  // A thread starting after a wait, or for the first time, has values saying what woke it: the
  // thread that did (zero for an interrupt handler or deferred call), the microseconds from the
  // wake to this switch, the ObjectType of what the wake signalled, and for a wake from an
  // interrupt handler or deferred call, that function's address. A thread resuming after being
  // preempted has none. See library/trace.md#critical-paths.
  kSwitch,

  // Records that were dropped, with `argument` the count, so a gap in a trace is not mistaken for a
  // quiet period.
  kDrop,

  // Names the process a block of records came from: `argument` is the process ID and the name is
  // the process name. The first record of a process's first block.
  kProcess,

  // What a busy processor was running when the kernel's sampling timer fired. `thread` and
  // `argument` are the thread and its process, as in kSwitch, and the record's values are the
  // stack: the interrupted program counter, then each return address the frame-pointer walk found,
  // innermost first. Kernel frames come before the user frames of a thread in a system call, and
  // are told apart by address.
  kSample,

  // An object placed in a process, so the host can name what a sample's addresses are in. The name
  // is the reservation's label, `argument` is the process ID, and the values are the reservation's
  // start and limit and the address its offsets count from (the object's load bias).
  kImage,

  // An RPC message written to or read from a channel, for tracing a program's messages
  // (library/trace.md#messages). `argument` is the message's flow and there is no name. Unlike
  // other kinds, the data is bytes rather than values: a TraceMessage, the message's header as it
  // is on the wire, a TraceMessageHandle for each handle described, then as much of the payload as
  // fits.
  kMessage,

  // Names a thread: `thread` is its ID, `argument` its process's, and the name what threadSetName
  // last set. Written beside kProcess when the kernel's records are drained, for each live thread
  // with a name, since samples and switch records carry only IDs.
  kThread,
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

  // Which code each busy processor is running, sampled on a timer with a stack walk, and the
  // objects the samples' addresses fall in. See library/trace.md#sampling.
  kSample,

  // RPC messages with their payloads: every message of a program traced for them, and each message
  // of a flow it marked in the services that flow reaches. Enabled alone it records nothing; it
  // permits a process to record. See library/trace.md#messages.
  kMessages,

  // The Device Manager's work on each device: starting it, and suspending and resuming it, one span
  // per device. See library/trace.md.
  kDevice,

  // The Audio service mixing, how long what it mixed takes to be heard, and what cut sound short.
  // See services/audio.md#interruptions.
  kAudio,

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
    "app", "loader", "rpc",   "sched",  "pager",    "compress", "block",
    "fs",  "ui",     "power", "sample", "messages", "device",   "audio"};

static_assert(sizeof(kTraceCategoryNames) / sizeof(kTraceCategoryNames[0]) ==
                  static_cast<size_t>(TraceCategory::kCount),
              "every category has a name");

// One record: a fixed-size part, then `nameLength` bytes of name, then `dataLength` bytes of
// values, then padding to a multiple of eight, so the next record is aligned without an explicit
// offset.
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

  // The values after the name, for the kinds that carry them (kSample, kImage, kFlowOut, kFlowIn,
  // kSwitch and a late kAsyncBegin), and zero for the rest. A kMessage record's data is bytes
  // instead (see kMessage). Each value is written as the
  // zigzag-encoded difference from the one before it (the first from zero) in unsigned LEB128. A
  // stack's return addresses mostly differ in their low bits, so this keeps a sample to about half
  // the size of whole words, which matters on a console that moves a byte per register write.
  uint16_t dataLength;
  uint16_t reserved;
};

static_assert(sizeof(TraceRecord) == 32, "the host tool decodes this layout by hand");

inline constexpr uint8_t kTraceUnknownProcessor = 0xff;

// The longest name a record can carry. The length is one byte, and names are source literals, so
// nothing should approach this.
inline constexpr unsigned kMaxTraceNameLength = 255;

// The most values a record carries, and so the deepest stack a sample keeps.
inline constexpr unsigned kMaxTraceValues = 64;

// The longest a value can be once encoded: ten groups of seven bits.
inline constexpr unsigned kMaxTraceValueBytes = 10;

// The bytes a record takes in a buffer, padding included.
inline constexpr size_t traceRecordSpan(size_t nameLength, size_t dataLength) {
  return (sizeof(TraceRecord) + nameLength + dataLength + 7) & ~size_t{7};
}

inline size_t traceRecordSpan(const TraceRecord &record) {
  return traceRecordSpan(record.nameLength, record.dataLength);
}

// The longest name a record with values carries, such as an image's label or a flow's method name.
// Shorter than other names so the largest record stays small enough for a block.
inline constexpr unsigned kMaxTraceValuedNameLength = 63;

// The largest record either writer produces: the longest name and no values, or the most values
// with the longest name allowed beside them. Blocks are cut at record boundaries, so a block must
// be able to hold one of these.
inline constexpr size_t kMaxTraceRecordSpan =
    (traceRecordSpan(kMaxTraceValuedNameLength, size_t{kMaxTraceValues} * kMaxTraceValueBytes) >
     traceRecordSpan(kMaxTraceNameLength, 0))
        ? traceRecordSpan(kMaxTraceValuedNameLength, size_t{kMaxTraceValues} * kMaxTraceValueBytes)
        : traceRecordSpan(kMaxTraceNameLength, 0);

// Writes `count` values in the record encoding (see dataLength) and returns the bytes written, at
// most count * kMaxTraceValueBytes. With `into` null, only returns how many it would write.
inline size_t traceEncodeValues(const uint64_t *values, size_t count, uint8_t *into) {
  size_t at = 0;
  uint64_t previous = 0;

  for (size_t index = 0; index < count; ++index) {
    auto difference = static_cast<int64_t>(values[index] - previous);
    previous = values[index];

    auto zigzag =
        (static_cast<uint64_t>(difference) << 1) ^ static_cast<uint64_t>(difference >> 63);
    do {
      auto group = static_cast<uint8_t>(zigzag & 0x7f);
      zigzag >>= 7;
      if (into) {
        into[at] = zigzag ? (group | 0x80) : group;
      }
      ++at;
    } while (zigzag);
  }

  return at;
}

// The flow bit that marks an operation a traced program started or took part in, which every
// process permitted to record messages records the messages of. Flows are minted with the process
// ID in bits 40 to 62 and a counter below, so this bit is free. See library/trace.md#messages.
inline constexpr uint64_t kTraceFlowCaptured = uint64_t{1} << 63;

// What a kMessage record's data starts with.
struct TraceMessage {
  // The object ID of the channel end the message was written to or read from, and of its far end,
  // zero once that end is gone. A message written on one end is read at the other, so the host
  // pairs the two records by these.
  uint64_t channel;
  uint64_t peer;

  // The bytes after the message's header, Cap'n Proto's framing included, of which the record holds
  // a prefix.
  uint32_t length;

  // For a message written, the write's status: zero, or why the channel refused it. Zero for one
  // read.
  int32_t status;

  // A TraceMessageDirection.
  uint8_t direction;

  // TraceMessageFlags.
  uint8_t flags;

  // The handles the message carried, and how many of them follow as a TraceMessageHandle each:
  // the first kMaxTraceMessageHandles.
  uint8_t handles;
  uint8_t described;

  uint32_t reserved;
};

static_assert(sizeof(TraceMessage) == 32, "the host tool decodes this layout by hand");

enum class TraceMessageDirection : uint8_t { kWritten, kRead };

// The payload was left out because the message was marked secret (base::rpc::MessageFlags).
inline constexpr uint8_t kTraceMessageWithheld = 1 << 0;

// Recorded by a program traced for its messages, rather than for its flow's mark, so the host knows
// whose messages to report.
inline constexpr uint8_t kTraceMessageTraced = 1 << 1;

// One handle a message carried.
struct TraceMessageHandle {
  // The object's ID, as objectInfo reports it, so a handle can be followed between processes: a
  // channel passed in a reply is the one later messages cross. Zero if it could not be read.
  uint64_t id;

  // Its ObjectType and HandleRights.
  uint32_t type;
  uint32_t rights;
};

static_assert(sizeof(TraceMessageHandle) == 16, "the host tool decodes this layout by hand");

inline constexpr unsigned kMaxTraceMessageHandles = 8;

// The RPC message header (base::rpc::MessageHeader), which a kMessage record carries after its
// TraceMessage. Repeated here, since this file is shared with the kernel, which knows nothing of
// RPC.
inline constexpr size_t kTraceMessageHeaderBytes = 32;

// The most a kMessage record's data holds: the largest record a block can carry, less its fixed
// part. The payload gets what the rest leaves.
inline constexpr size_t kMaxTraceMessageData = kMaxTraceRecordSpan - sizeof(TraceRecord);

// Debug-port line format: TRACE <processId> <threadId> <sequence> <base64>.
// Each block contains whole records and is independently decodable. Lost/truncated lines
// therefore do not corrupt later blocks. Per-thread sequence numbers identify missing lines;
// process/thread fields distinguish interleaved flushes.
inline constexpr const char *kTraceLinePrefix = "TRACE ";
} // namespace desktop
