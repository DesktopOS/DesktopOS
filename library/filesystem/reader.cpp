/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Reading a volume
 *   Desktop File System Library
 **********************************************************/
#include <algorithm>
#include <base/channel.h>
#include <base/clock.h>
#include <base/handle.h>
#include <base/rpc/client.h>
#include <base/timer.h>
#include <base/trace.h>
#include <base/vmar.h>
#include <base/waiters.h>
#include <block.capnp.h>
#include <block.rpc.h>
#include <coroutine>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem/format.h>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace desktop::filesystem {
namespace {

constexpr size_t kPageSize = 0x1000;

// Buffer sizes, per pool. A read pool buffer holds what a format reads at once, and as much as one
// ordinary page fault requests from the pager. A claimed buffer is larger: as much as one writeback
// collects at once, which is 64 pages, one bit each in the mask the kernel returns, so a file is
// written back in a quarter of the requests, and as much as a fault in a program's code asks for
// (services/files.md#reading-ahead). A background buffer is larger again, the largest a driver
// lends (drivers/block/buffers.h): a prefetch reads everything in its range, and what a piece
// costs in requests, lookups and supplying its pages hardly depends on its size.
constexpr size_t kReadBufferSize = 16 * kPageSize;
constexpr size_t kClaimBufferSize = 64 * kPageSize;
constexpr size_t kBackgroundBufferSize = 256 * kPageSize;

// How much one request to the block device asks for, unless the device moves less in one
// (Block.info's maximumTransfer): a larger transfer is sent as pieces of that size, all at once;
// see transfer(). As much as the largest buffer, so a driver that takes a whole one in a request
// is sent one. The block driver may still move less per request and reports how much, so the loops
// here work from `transferred`.
constexpr size_t kPieceSize = kBackgroundBufferSize;

// Buffers per pool. Several, since the driver runs several transfers at once and the callers are
// page faults. Each is lent by the block driver and mapped here while the volume is mounted, so
// this is also what a mounted volume costs in address space, and what it holds of the driver's
// limits (drivers/block.capnp). A pool borrows them as it needs them, so a volume probed and not
// mounted borrows one.
constexpr size_t kBuffers = 4;

// How many buffers spare() has, which with the claim() writeback starts from makes 2 MB on its way
// to a server at once: what a link of 100 MB/s carries in 20 ms.
constexpr size_t kSpareBuffers = 7;

// The pools. Format reads use the first; a cache fill holds one from the second while the format
// reads that fill it run, so a single pool could leave a fill waiting for a buffer it holds. The
// third is for background reads, a prefetch's, and is borrowed through the background connection,
// so its transfers go there. Without one it is not used: four of its buffers would take what is
// left of a connection's 4 MB (drivers/block/buffers.h), and a fill could then find none.
constexpr unsigned kReadPool = 0;
constexpr unsigned kFillPool = 1;
constexpr unsigned kBackgroundPool = 2;
constexpr unsigned kSparePool = 3;
constexpr unsigned kPools = 4;
constexpr size_t kPoolBufferSize[kPools] = {kReadBufferSize, kClaimBufferSize,
                                            kBackgroundBufferSize, kClaimBufferSize};

// How long quiet() waits after the last transfer something waits for. Background work that holds
// the device up is held back until then: a discard keeps a solid-state device from answering reads
// on any queue until it finishes. A quarter of a second outlasts the gaps between a program's page
// faults while it starts, which the work would otherwise fall into.
constexpr std::chrono::milliseconds kQuietInterval{250};

// A cache of completed reads, since formats read the same blocks repeatedly. Both formats walk from
// a root on every operation (desktopfs its object table, FAT its allocation table), so blocks near
// the root are read once per path component per call. One test run read 2,217 distinct blocks
// 180,817 times, each a round trip to the block driver and the device.
//
// 32 entries capture 98% of the repeats and 4096 capture 98.8%, since repeats cluster at the top of
// the tree. So this size buys a hit rate; it is not meant to hold a working set, and growing it
// would not help much.
constexpr size_t kCacheEntries = 32;

// The largest cacheable read. Metadata is read a filesystem block at a time, and stream reads are a
// whole buffer, so this sits between them: caching stream data would evict metadata with bytes
// nobody reads twice.
constexpr size_t kCacheableBytes = 8192;

struct CacheEntry {
  uint64_t block = 0;

  // Zero for an empty entry, as an overlapping write leaves it.
  uint32_t count = 0;
  uint64_t stamp = 0;
  std::vector<uint8_t> bytes;
};

// Where a read lands before it is examined: memory the block driver lends, since a transfer names
// one of its buffers rather than any pageset. Borrowed when a pool first needs it rather than per
// operation, since each costs a round trip, a reservation and a mapping.
struct Buffer {
  uint32_t id;
  base::Pageset pages;
  base::Vmar reservation;
  uint8_t *at = nullptr;

  size_t size;

  Buffer(uint32_t lent, base::Pageset lentPages, size_t bytes)
      : id(lent), pages(std::move(lentPages)),
        reservation(base::Vmar::reserve(kCurrentAddressSpace, bytes)), size(bytes) {
    at = reinterpret_cast<uint8_t *>(reservation.map(pages, bytes, MemoryPermissions::kReadWrite,
                                                     MemoryCache::kWriteBack, 0,
                                                     reservation.start()));
  }
};

class BufferAwaiter;

// One pool: its buffers, the free ones, and the waiters.
struct Pool {
  // Grows to kBuffers, or kSpareBuffers for spare()'s, as they are needed, and never shrinks while
  // mounted.
  std::vector<std::unique_ptr<Buffer>> buffers;

  // A fixed free list, since buffers are returned in ~Held, possibly while a read is failing.
  size_t free[std::max(kBuffers, kSpareBuffers)] = {};
  size_t freeCount = 0;

  // Buffers being borrowed from the driver, which count against kBuffers already.
  size_t borrowing = 0;

  // Reads waiting for a buffer, in arrival order. A released buffer goes straight to the first
  // waiter rather than being marked free, so a newly arriving read cannot take the buffer someone
  // was woken for.
  std::deque<BufferAwaiter *> waiting;

  Pool() { buffers.reserve(std::size(free)); }
};
} // namespace

// Per-reader state, out of line so the header costs includers only the base library.
struct Reader::State {
  base::Executor &executor;

  // The block device, absent for a reader with none, whose buffers are its own.
  std::optional<base::rpc::Client> transport;
  std::optional<rpc::Block::Client> block;
  Pool pools[kPools];
  bool active = true;

  // What describe() learned, which opening the background connection needs.
  uint64_t blocks = 0;
  bool readOnly = false;

  // A second connection to the device, for background transfers: a window the reader opens within
  // its own (Block.openWindow), which a driver with several queues serves on another, so a
  // prefetch's reads and the discards do not wait behind the transfers faults wait for. A discard
  // can still hold those up in the device, which is what quiet() is for. Opened when first needed.
  // Absent if the connection opens no windows, as one Volumes forwards does not, and then
  // background transfers go through `block`.
  std::optional<base::rpc::Client> backgroundTransport;
  std::optional<rpc::Block::Client> background;
  enum class Opening { kNotTried, kOpening, kDone };
  Opening backgroundOpening = Opening::kNotTried;
  base::Waiters backgroundOpened;

  // Opens the background connection if it has not been tried, or waits for the attempt under way.
  base::Async<bool> openBackground();

  // The connection a pool's buffers were borrowed through, which its transfers must name them on.
  rpc::Block::Client &clientFor(unsigned pool) {
    return ((pool == kBackgroundPool) && background) ? *background : *block;
  }

  // Transfers in flight that something waits for: those through the reader's own connection, and
  // its flushes, but not a background buffer's. And when the last of them ended, for quiet().
  size_t foreground = 0;
  base::Deadline foregroundEnded{};

  CacheEntry cache[kCacheEntries];
  uint64_t stamp = 0;

  // Incremented by every write. A read in flight across a write is not cached, since the device's
  // answer may not match what the volume now holds.
  uint64_t writes = 0;

  CacheEntry *cached(uint64_t block, uint32_t count);
  void cacheStore(uint64_t block, uint32_t count, const uint8_t *from, size_t length);
  void cacheDrop(uint64_t block, uint64_t count);

  State(base::Executor &running, ChannelHandle volume)
      : executor(running), backgroundOpened(running) {
    transport.emplace(running, base::Channel(volume), rpc::Block::kInterfaceId);
    block.emplace(*transport);
    transport->start();
  }

  explicit State(base::Executor &running) : executor(running), backgroundOpened(running) {}

  static constexpr size_t kNone = ~size_t{0};

  size_t take(unsigned pool) {
    auto &taken = pools[pool];
    return taken.freeCount ? taken.free[--taken.freeCount] : kNone;
  }

  // A buffer from one pool: a free one, a new one if the pool has not borrowed all it may, or the
  // next one released. kNone if the volume is gone or the pool has none and could borrow none.
  base::Async<size_t> acquire(unsigned pool);

  // Adds a buffer of this process's own memory to a pool, for a reader with no device, and takes
  // it. kNone if there is no memory for it.
  size_t make(unsigned pool);

  void release(unsigned pool, size_t index) noexcept;
};

// Matches only the exact read made, not any read covering it. Formats request a given block the
// same way every time, so matching the length too costs nothing and avoids handling subranges.
CacheEntry *Reader::State::cached(uint64_t block, uint32_t count) {
  for (auto &entry : cache) {
    if (entry.count && (entry.block == block) && (entry.count == count)) {
      entry.stamp = ++stamp;
      return &entry;
    }
  }

  return nullptr;
}

// Replaces the least recently used entry, preferring an empty one. A linear pass over 32 entries is
// cheaper than keeping them ordered.
void Reader::State::cacheStore(uint64_t block, uint32_t count, const uint8_t *from, size_t length) {
  auto *victim = &cache[0];
  for (auto &entry : cache) {
    if (!entry.count) {
      victim = &entry;
      break;
    }

    if (entry.stamp < victim->stamp) {
      victim = &entry;
    }
  }

  // The cache is optional. Under memory pressure the pager needs this allocation more, and dropping
  // the entry is all the recovery needed.
  try {
    victim->bytes.assign(from, from + length);
  } catch (const std::bad_alloc &) {
    victim->count = 0;
    return;
  }

  victim->block = block;
  victim->count = count;
  victim->stamp = ++stamp;
}

// Invalidates everything a write touches, overwrite or not. desktopfs writes new blocks rather than
// modifying old ones, so this mostly fires for a freed block that was reallocated, which would
// otherwise serve the previous owner's data.
//
// The entry's capacity is kept, since an invalidated entry is likely to be reused soon.
void Reader::State::cacheDrop(uint64_t block, uint64_t count) {
  ++writes;

  for (auto &entry : cache) {
    if (entry.count && (entry.block < block + count) && (block < entry.block + entry.count)) {
      entry.count = 0;
    }
  }
}

namespace {

// Counts a transfer through a buffer of `pool`, or a flush, as foreground for as long as it lasts.
// A background buffer's transfers are not: their connection is the background one.
class Foreground {
public:
  Foreground(Reader::State &state, unsigned pool)
      : state_((pool == kBackgroundPool) ? nullptr : &state) {
    if (state_) {
      ++state_->foreground;
    }
  }
  Foreground(const Foreground &) = delete;
  Foreground &operator=(const Foreground &) = delete;
  ~Foreground() {
    if (state_) {
      --state_->foreground;
      state_->foregroundEnded = base::MonotonicClock::now();
    }
  }

private:
  Reader::State *state_;
};

// Waits for a buffer from one pool and returns its index.
class BufferAwaiter {
public:
  BufferAwaiter(Reader::State &state, unsigned pool) : state_(state), pool_(pool) {}

  bool await_ready() {
    index_ = state_.take(pool_);
    return index_ != Reader::State::kNone;
  }

  void await_suspend(std::coroutine_handle<> handle) {
    handle_ = handle;
    state_.pools[pool_].waiting.push_back(this);
  }

  size_t await_resume() const { return index_; }

  void grant(size_t index) {
    index_ = index;
    state_.executor.ready(handle_);
  }

private:
  Reader::State &state_;
  unsigned pool_;
  std::coroutine_handle<> handle_;
  size_t index_ = Reader::State::kNone;
};
} // namespace

base::Async<bool> Reader::State::openBackground() {
  while (backgroundOpening == Opening::kOpening) {
    co_await backgroundOpened;
  }
  if (backgroundOpening == Opening::kDone) {
    co_return true;
  }

  backgroundOpening = Opening::kOpening;
  if (block && blocks) {
    auto request = block->openWindowRequest();
    request.setBlock(0);
    request.setCount(blocks);
    request.setReadOnly(readOnly);
    auto opened = co_await request.send();
    if (opened.ok() && active) {
      backgroundTransport.emplace(executor, base::Channel(opened.handles.channel.take()),
                                  rpc::Block::kInterfaceId);
      background.emplace(*backgroundTransport);
      backgroundTransport->start();
    }
  }

  backgroundOpening = Opening::kDone;
  backgroundOpened.notify();
  co_return true;
}

size_t Reader::State::make(unsigned pool) {
  auto &buffers = pools[pool].buffers;
  try {
    auto pages = base::Pageset::create(kPoolBufferSize[pool]);
    pages.alloc(0, kPoolBufferSize[pool]);
    buffers.push_back(std::make_unique<Buffer>(0, std::move(pages), kPoolBufferSize[pool]));
  } catch (const std::exception &) {
    return kNone;
  }
  return buffers.size() - 1;
}

base::Async<size_t> Reader::State::acquire(unsigned pool) {
  if (!active) {
    co_return kNone;
  }

  // Background buffers are borrowed through the connection their transfers go to.
  if (pool == kBackgroundPool) {
    (void)co_await openBackground();
    if (!active) {
      co_return kNone;
    }
  }

  auto &taken = pools[pool];
  if (taken.freeCount || (taken.buffers.size() + taken.borrowing >= kBuffers)) {
    co_return co_await BufferAwaiter(*this, pool);
  }

  // With no device, a buffer is memory of this process's own, which no transfer names. Out of
  // memory, this waits for one the pool already has, if it has one.
  if (!block) {
    if (auto made = make(pool); made != kNone) {
      co_return made;
    }
    if (taken.buffers.empty()) {
      co_return kNone;
    }
    co_return co_await BufferAwaiter(*this, pool);
  }

  ++taken.borrowing;
  auto request = clientFor(pool).allocateRequest();
  request.setSize(kPoolBufferSize[pool]);
  auto lent = co_await request.send();
  --taken.borrowing;

  if (lent.ok() && active) {
    // Mapping fails, as a short buffer would, unless the pages cover what was asked for.
    try {
      taken.buffers.push_back(std::make_unique<Buffer>(
          lent.results().getBuffer(), lent.handles.pages.take(), kPoolBufferSize[pool]));
      co_return taken.buffers.size() - 1;
    } catch (const std::exception &) {
      // Short or unmapped here, so of no use; the driver takes it back when the volume closes.
    }
  }

  // Nothing to wait for if the pool has no buffer to give back, which happens when the very first
  // borrow fails: the device is gone or refusing.
  if (taken.buffers.empty() && !taken.borrowing) {
    co_return kNone;
  }

  co_return co_await BufferAwaiter(*this, pool);
}

void Reader::State::release(unsigned pool, size_t index) noexcept {
  auto &given = pools[pool];
  if (given.waiting.empty()) {
    given.free[given.freeCount++] = index;
    return;
  }

  auto *next = given.waiting.front();
  given.waiting.pop_front();
  next->grant(index);
}

// A buffer from one pool, or an empty Held if none could be had.
static base::Async<Held> hold(Reader &reader, Reader::State &state, unsigned pool) {
  auto index = co_await state.acquire(pool);
  if (index == Reader::State::kNone) {
    co_return Held();
  }
  co_return Held(reader, pool, index);
}

Held &Held::operator=(Held &&other) noexcept {
  // Swapped rather than released and taken: whatever this held is released when `other` is
  // destroyed, the only place a buffer is ever released, so no self-assignment check is needed.
  std::swap(reader_, other.reader_);
  std::swap(pool_, other.pool_);
  std::swap(index_, other.index_);
  return *this;
}

Held::~Held() {
  // The analyzer treats a coroutine promise's `T value{}` as leaving members uninitialized, so
  // every co_return of a Held looks to it like a swap with garbage, reported at the branch below.
  // Held's one constructor sets all three members; there is nothing to fix.
  //
  // NOLINTNEXTLINE(clang-analyzer-core.uninitialized.Branch)
  if (reader_) {
    reader_->state_->release(pool_, index_);
  }
}

uint8_t *Held::data() const { return reader_->state_->pools[pool_].buffers[index_]->at; }

const base::PagesetRef &Held::pages() const {
  return reader_->state_->pools[pool_].buffers[index_]->pages;
}

size_t Held::size() const { return reader_->state_->pools[pool_].buffers[index_]->size; }

uint32_t Held::id() const { return reader_->state_->pools[pool_].buffers[index_]->id; }

Reader::Reader(base::Executor &executor, ChannelHandle volume)
    : state_(std::make_unique<State>(executor, volume)) {}

Reader::Reader(base::Executor &executor) : state_(std::make_unique<State>(executor)) {}

Reader::~Reader() = default;

size_t Reader::bufferSize() const { return kReadBufferSize; }

size_t Reader::claimSize() const { return kClaimBufferSize; }

base::Executor &Reader::executor() const { return state_->executor; }

base::Async<bool> Reader::describe() {
  if (!state_->active) {
    co_return false;
  }

  if (!state_->block) {
    blockSize_ = kPageSize;
    blockCount_ = 0;
    readOnly_ = false;
    discards_ = false;
    pieceBlocks_ = kPieceSize / kPageSize;
    co_return true;
  }

  auto described = co_await state_->block->infoRequest().send();
  if (!described.ok()) {
    co_return false;
  }

  blockSize_ = described.results().getBlockSize();
  blockCount_ = described.results().getBlockCount();

  // The device's own read-only flag, the innermost reason a volume may be read-only. A mount can
  // refuse writes for its own reasons, but nothing can allow them against this.
  readOnly_ = described.results().getReadOnly();
  discards_ = described.results().getDiscards() && !readOnly_;
  if (!blockSize_) {
    co_return false;
  }
  state_->blocks = blockCount_;
  state_->readOnly = readOnly_;

  size_t piece = kPieceSize;
  if (auto most = described.results().getMaximumTransfer(); most && (most < piece)) {
    piece = most;
  }
  pieceBlocks_ = std::max<uint32_t>(1, static_cast<uint32_t>(piece / blockSize_));
  co_return true;
}

base::Async<bool> Reader::transfer(uint64_t block, uint32_t count, const Held &buffer,
                                   uint64_t offset, bool writing) {
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kBlock, "transfer");
  base::traceCounter(desktop::TraceCategory::kBlock, "transferBlocks", count);
  if (!state_->active || !state_->block) {
    co_return false;
  }

  // Invalidate before sending the write, not after it lands: the volume's contents are uncertain
  // from the moment the request is sent, and the cache must never serve old data in between.
  if (writing) {
    state_->cacheDrop(block, count);
  }

  // In pieces sent all at once, since a request costs a round trip to the driver however little it
  // moves, and the driver runs several at once. Each piece starts here, runs until it waits for its
  // first answer, and is collected in turn below.
  auto piece = pieceBlocks_;
  if (!piece || (count <= piece)) {
    co_return co_await transferPiece(block, count, buffer, offset, writing);
  }

  std::vector<std::unique_ptr<base::Async<bool>>> pieces;
  for (uint32_t done = 0; done < count; done += piece) {
    auto left = std::min(piece, count - done);
    pieces.emplace_back(new base::Async<bool>(
        transferPiece(block + done, left, buffer, offset + uint64_t{done} * blockSize_, writing)));
  }

  auto ok = true;
  for (auto &started : pieces) {
    ok = co_await *started && ok;
  }
  co_return ok;
}

base::Async<bool> Reader::transferPiece(uint64_t block, uint32_t count, const Held &buffer,
                                        uint64_t offset, bool writing) {
  // One loop for both directions, as the block driver's own transfer() does, so the bounds
  // arithmetic exists once and read tests exercise the write path too.
  Foreground counted(*state_, buffer.pool_);
  for (uint32_t done = 0; done < count;) {
    auto at = block + done;
    auto left = count - done;
    auto into = offset + uint64_t{done} * blockSize_;

    // On the connection that lent the buffer, the only one that knows it.
    auto &client = state_->clientFor(buffer.pool_);
    uint32_t moved = 0;
    if (writing) {
      auto request = client.writeRequest();
      request.setBlock(at);
      request.setCount(left);
      request.setBuffer(buffer.id());
      request.setOffset(into);
      auto answer = co_await request.send();
      if (!answer.ok()) {
        co_return false;
      }

      moved = answer.results().getTransferred();
    } else {
      auto request = client.readRequest();
      request.setBuffer(buffer.id());
      auto segment = request.initSegments(1)[0];
      segment.setBlock(at);
      segment.setCount(left);
      segment.setOffset(into);
      auto answer = co_await request.send();
      if (!answer.ok()) {
        co_return false;
      }

      moved = answer.results().getTransferred();
    }

    if (!state_->active) {
      co_return false;
    }

    if (!moved || (moved > left)) {
      co_return false;
    }

    done += moved;
  }

  co_return true;
}

base::Async<bool> Reader::readInto(uint64_t block, uint32_t count, const Held &into,
                                   uint64_t offset) {
  // Checked here, since the driver checks only against the whole buffer, whose size this pool's
  // request may have rounded up.
  if (!into || (offset > into.size()) || (uint64_t{count} * blockSize_ > into.size() - offset)) {
    co_return false;
  }

  co_return co_await transfer(block, count, into, offset, false);
}

base::Async<bool> Reader::readSegments(const std::vector<Segment> &segments, const Held &into) {
  DESKTOP_TRACE_SCOPE(desktop::TraceCategory::kBlock, "transfer");
  if (!state_->active || !state_->block || !into) {
    co_return false;
  }

  for (const auto &segment : segments) {
    auto length = uint64_t{segment.count} * blockSize_;
    if (!segment.count || (segment.offset > into.size()) ||
        (length > into.size() - segment.offset)) {
      co_return false;
    }
  }

  // The device answers how far through the segments it got, in blocks; the next request starts
  // there.
  Foreground counted(*state_, into.pool_);
  auto &client = state_->clientFor(into.pool_);
  size_t next = 0;
  uint32_t done = 0;
  while (next < segments.size()) {
    auto request = client.readRequest();
    request.setBuffer(into.id());
    auto sending = std::min(segments.size() - next, kReadSegments);
    auto list = request.initSegments(static_cast<unsigned>(sending));
    uint64_t asked = 0;
    for (size_t index = 0; index < sending; ++index) {
      const auto &segment = segments[next + index];
      auto skip = index ? 0 : done;
      list[index].setBlock(segment.block + skip);
      list[index].setCount(segment.count - skip);
      list[index].setOffset(segment.offset + uint64_t{skip} * blockSize_);
      asked += segment.count - skip;
    }

    auto answer = co_await request.send();
    if (!answer.ok() || !state_->active) {
      co_return false;
    }

    uint64_t moved = answer.results().getTransferred();
    if (!moved || (moved > asked)) {
      co_return false;
    }

    moved += done;
    while (moved && (next < segments.size())) {
      if (moved < segments[next].count) {
        break;
      }
      moved -= segments[next].count;
      ++next;
    }
    done = static_cast<uint32_t>(moved);
  }

  co_return true;
}

base::Async<bool> Reader::writeFrom(uint64_t block, uint32_t count, const Held &from,
                                    uint64_t offset) {
  if (!from || (offset > from.size()) || (uint64_t{count} * blockSize_ > from.size() - offset)) {
    co_return false;
  }

  if (readOnly_) {
    co_return false;
  }

  co_return co_await transfer(block, count, from, offset, true);
}

base::Async<bool> Reader::write(uint64_t block, uint32_t count, const Held &held) {
  if (!count || (size_t{count} * blockSize_ > held.size())) {
    co_return false;
  }

  // The transfer counts itself as one write, so any other count means another write overlapped
  // this one and the bytes here may not be what the volume holds.
  auto writes = state_->writes;
  if (!co_await writeFrom(block, count, held, 0)) {
    co_return false;
  }

  auto length = size_t{count} * blockSize_;
  if ((length <= kCacheableBytes) && (state_->writes == writes + 1)) {
    state_->cacheStore(block, count, held.data(), length);
  }
  co_return true;
}

base::Async<Held> Reader::buffer() {
  if (!state_->active) {
    co_return Held();
  }
  co_return co_await hold(*this, *state_, kReadPool);
}

// The only path that reads from the cache. readInto fills file cache pages, a buffer's worth of
// data read once and then held by the pager, which would gain nothing and evict everything.
base::Async<Held> Reader::read(uint64_t block, uint32_t count) {
  if (!count || (size_t{count} * blockSize_ > kReadBufferSize)) {
    co_return Held();
  }

  auto length = size_t{count} * blockSize_;
  auto cacheable = length <= kCacheableBytes;

  // A buffer even on a hit, since callers receive a Held and need somewhere to keep the bytes. The
  // copy replaces a round trip to another process.
  auto held = co_await hold(*this, *state_, kReadPool);
  if (!held) {
    co_return Held();
  }

  if (cacheable) {
    if (const auto *entry = state_->cached(block, count)) {
      memcpy(held.data(), entry->bytes.data(), length);
      co_return held;
    }
  }

  auto writes = state_->writes;
  if (!co_await readInto(block, count, held, 0)) {
    co_return Held();
  }

  if (cacheable && (state_->writes == writes)) {
    state_->cacheStore(block, count, held.data(), length);
  }

  co_return held;
}

base::Async<bool> Reader::flush() {
  if (!state_->active) {
    co_return false;
  }

  // A read-only volume has nothing to make durable, and a reader with no device nothing to wait
  // for. Returning true saves callers a special case.
  if (readOnly_ || !state_->block) {
    co_return true;
  }

  Foreground counted(*state_, kReadPool);
  auto answer = co_await state_->block->flushRequest().send();
  co_return answer.ok() || (answer.status() == SystemCallError::kNoCall);
}

base::Async<bool> Reader::discard(const std::vector<Range> &ranges) {
  if (!state_->active || !discards_) {
    co_return false;
  }

  // Whatever the cache holds for these blocks is no longer what the device would return.
  for (const auto &range : ranges) {
    state_->cacheDrop(range.block, range.count);
  }

  // Background work, so through the background connection.
  (void)co_await state_->openBackground();
  if (!state_->active) {
    co_return false;
  }
  auto &client = state_->clientFor(kBackgroundPool);

  // The device answers how far through the ranges it got, in blocks; the next request starts there.
  size_t next = 0;
  uint64_t into = 0;
  while (next < ranges.size()) {
    auto request = client.discardRequest();
    auto sending = std::min(ranges.size() - next, kDiscardRanges);
    auto list = request.initRanges(static_cast<unsigned>(sending));
    uint64_t asked = 0;
    for (size_t index = 0; index < sending; ++index) {
      const auto &range = ranges[next + index];
      auto skip = index ? 0 : into;
      list[index].setBlock(range.block + skip);
      list[index].setCount(range.count - skip);
      asked += range.count - skip;
    }

    auto answer = co_await request.send();
    if (!answer.ok() || !state_->active) {
      co_return false;
    }

    auto discarded = answer.results().getDiscarded();
    if (!discarded || (discarded > asked)) {
      co_return false;
    }

    discarded += into;
    while (discarded && (next < ranges.size())) {
      auto whole = ranges[next].count;
      if (discarded < whole) {
        break;
      }
      discarded -= whole;
      ++next;
    }
    into = discarded;
  }

  co_return true;
}

base::Async<bool> Reader::quiet() {
  for (;;) {
    co_await state_->executor.idle();
    if (!state_->active) {
      co_return false;
    }

    // Checked again after each wait, since a transfer may have started meanwhile.
    auto now = base::MonotonicClock::now();
    auto until =
        state_->foreground ? now + kQuietInterval : state_->foregroundEnded + kQuietInterval;
    if (until <= now) {
      co_return true;
    }

    auto timer = base::TimerRef::create();
    timer.set(until);
    co_await base::Awaitable(state_->executor, timer.handle());
  }
}

base::Async<bool> Reader::zero(uint64_t block, uint32_t count) {
  if (!state_->active) {
    co_return false;
  }

  if (!count) {
    co_return true;
  }

  // The read pool rather than the fill pool, since a cache fill holds a fill buffer for its whole
  // duration and this is called beneath one.
  auto held = co_await hold(*this, *state_, kReadPool);
  if (!held) {
    co_return false;
  }
  memset(held.data(), 0, kReadBufferSize);

  auto most = static_cast<uint32_t>(kReadBufferSize / blockSize_);
  for (uint32_t done = 0; done < count;) {
    auto want = count - done;
    if (want > most) {
      want = most;
    }

    if (!co_await writeFrom(block + done, want, held, 0)) {
      co_return false;
    }

    done += want;
  }

  co_return true;
}

base::Async<Held> Reader::claim() {
  if (!state_->active) {
    co_return Held();
  }
  co_return co_await hold(*this, *state_, kFillPool);
}

Held Reader::spare() {
  if (!state_->active || state_->block) {
    return Held();
  }
  auto index = state_->take(kSparePool);
  if ((index == State::kNone) && (state_->pools[kSparePool].buffers.size() < kSpareBuffers)) {
    index = state_->make(kSparePool);
  }
  return (index == State::kNone) ? Held() : Held(*this, kSparePool, index);
}

base::Async<Held> Reader::claimBackground() {
  if (!state_->active) {
    co_return Held();
  }

  (void)co_await state_->openBackground();
  co_return co_await hold(*this, *state_, state_->background ? kBackgroundPool : kFillPool);
}

void Reader::cancel() {
  state_->active = false;
  if (state_->transport) {
    state_->transport->close();
  }
  if (state_->backgroundTransport) {
    state_->backgroundTransport->close();
  }
}
} // namespace desktop::filesystem
