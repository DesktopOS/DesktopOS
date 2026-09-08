/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Trace record format
 *   Desktop Shared Component
 **********************************************************/
#pragma once
#include <cstdint>

// What a measurement looks like on the wire, shared by the three things that have to agree about
// it: the kernel, which records scheduling; the base library, which records what a program does;
// and tools/trace-report.py, which reads them both back. The Python side mirrors this layout the
// way tools/lz4.py mirrors the compressor -- a comment in each naming the other, because a format
// with two implementations needs the second one to be findable from the first.
namespace desktop {

// What kind of thing a record is.
//
// Spans are a begin and a matching end rather than one record carrying a duration. The duration
// would be half the records and would need no pairing, and it was rejected for one reason: a span
// that never ends is a hang, which is exactly the thing worth seeing, and a format that can only
// describe finished work cannot describe one.
enum class TraceKind : uint8_t {
  // A span opened and a span closed. Both carry the name, so a stream that begins in the middle is
  // still partly readable and a mismatched pair is detectable rather than silently wrong.
  kBegin,
  kEnd,

  // A moment rather than a period.
  kInstant,

  // A span that does not nest, matched by identity rather than by position on a stack.
  //
  // A round trip is the reason these exist. Two of them issued from one executor overlap without
  // containing each other -- the second is sent while the first is still outstanding -- so a
  // begin-and-end pair read as a stack would close the wrong one. `argument` is the identity, and
  // it is the same on both records.
  kAsyncBegin,
  kAsyncEnd,

  // A named number at a moment. `argument` is the value.
  kCounter,

  // The two ends of a causal link across threads or processes: a request sent and the same request
  // arriving. `argument` is the flow identity, unique within a boot. This is what lets a reader
  // follow one operation through an RPC rather than seeing two unrelated spans.
  kFlowOut,
  kFlowIn,

  // A processor began running a thread. `thread` and `argument` are the incoming thread and its
  // process; the outgoing one is whatever the previous switch record on this processor named.
  kSwitch,

  // Records that were not kept, and how many. `argument` is the count. Emitted so that a trace with
  // a gap in it says so rather than reading as a quiet period.
  kDrop,

  // Names the process a block of records came from. `argument` is the process identity and the name
  // is the process name. First record of the first block a process emits.
  kProcess,
};

// The categories a record can belong to, and what a caller filters on. A category is a bit in a
// mask rather than a level, because these are not ordered: somebody investigating storage wants
// blocks and page faults and nothing else, and no threshold expresses that.
enum class TraceCategory : uint8_t {
  // What a program says about its own work.
  kApp,

  // Building a process: the phases of a launch, and dynamic linking.
  kLoader,

  // Round trips. In a system where a path walk is one call per component, this is the category that
  // makes any cross-service delay legible.
  kRpc,

  // Which thread a processor is running. The only category cheap enough to leave on: the record
  // rides a clock read the scheduler was already doing.
  kSched,

  // Page faults, pager requests, and pages supplied.
  kPager,

  // Memory compressed and expanded again.
  //
  // Its own category rather than a part of kPager, which was tried first and does not work: a run
  // of the test suite emits fifty thousand fault spans and a few hundred compressions, and the
  // buffers are full of the first long before the machine is short enough to do the second. So
  // every compression was dropped, and the category that was meant to make them visible was what
  // hid them. Filtering is what separates a rare thing from a common one.
  kCompress,

  // Transfers to and from a block device.
  kBlock,

  // Directory and file operations, and what a format does underneath them.
  kFs,

  kCount
};

inline constexpr uint64_t traceCategoryBit(TraceCategory category) {
  return uint64_t{1} << static_cast<unsigned>(category);
}

// Every category, which is what an unqualified request for tracing means.
inline constexpr uint64_t kTraceAllCategories =
    (uint64_t{1} << static_cast<unsigned>(TraceCategory::kCount)) - 1;

// The names a category is spelled with in DESKTOP_TRACE and in the host tool's output. Indexed by
// TraceCategory, so the order here is the order above.
inline constexpr const char *kTraceCategoryNames[] = {"app",   "loader",   "rpc",   "sched",
                                                      "pager", "compress", "block", "fs"};

// One record. Fixed size, followed by `nameLength` bytes of name and then padding to the next
// multiple of eight, so that the record after it is aligned without anything having to say where it
// starts.
//
// The name is copied in rather than interned. An interning table would be smaller on the wire and
// would cost a second thing to keep right, a protocol for handing it over, and a failure mode where
// a block arrives before the table that explains it. Copying a short string literal is a few
// nanoseconds and the format stays self-describing.
struct TraceRecord {
  // Microseconds on the monotonic clock. The same clock in the kernel and in every process, which
  // is what lets blocks from different processes be merged by nothing but their timestamps.
  uint64_t timestamp;

  // Which thread emitted this, or for kSwitch the thread being switched to. Full width rather than
  // truncated: identities are drawn from one counter shared with processes and have gaps in them,
  // so the low half is not a safe name for one.
  uint64_t thread;

  // A counter's value, a flow's identity, a drop count, or a switch's incoming process. Zero where
  // the kind has nothing to say.
  uint64_t argument;

  TraceKind kind;
  TraceCategory category;

  // Which processor, or kTraceUnknownProcessor. User space does not cheaply know, and does not need
  // to: the kernel's scheduling records already say which processor a thread was on.
  uint8_t processor;

  uint8_t nameLength;
  uint32_t reserved;
};

static_assert(sizeof(TraceRecord) == 32, "the host tool decodes this layout by hand");

inline constexpr uint8_t kTraceUnknownProcessor = 0xff;

// The longest name a record can carry. One byte holds the length, and a name is a source literal
// rather than data, so this is not a limit anything should reach.
inline constexpr unsigned kMaxTraceNameLength = 255;

// How a block of records reaches the host: one line on the debug port per block, base64 so that it
// survives a stream that is otherwise text.
//
//     TRACE <processId> <threadId> <sequence> <base64>
//
// **A block is independently decodable: a record never straddles two of them.** A flush cuts at
// record boundaries rather than at a fixed length, which costs a few unused bytes at the end of
// each line and buys the only property that matters on this transport -- a line that is lost or
// truncated loses its own records and nothing else. Joining a thread's lines into one stream and
// walking that was tried first, and one dropped line in the middle of it turned every record after
// it into garbage.
//
// The thread is in the line as well as in the records because two threads flushing at once
// interleave their lines, and a reader has to know which stream a line belongs to. The sequence is
// per thread and counts blocks, so a gap says a line was lost.
//
inline constexpr const char *kTraceLinePrefix = "TRACE ";
} // namespace desktop
