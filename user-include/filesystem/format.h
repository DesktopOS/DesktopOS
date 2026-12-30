/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a file system format has to answer
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <base/async.h>
#include <base/executor.h>
#include <base/pageset.h>
#include <base/system/handle.h>
#include <desktop/export.h>
#include <filesystem/mode.h>
#include <functional>
#include <memory>
#include <optional>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

// A file system format only says where bytes are. It does not move bytes, own pages, or know about
// page faults; that is common to every format and implemented once, in this library. See
// services/files.md.
namespace desktop::filesystem {

// A format's identifier for a file: FAT uses the first cluster, a format with inodes would use the
// inode number. Opaque here, and used as the file cache key, so opening one name twice must produce
// the same value.
using Inode = uint64_t;

// Which file or directory a change is to.
//
// The directory holding its record and the name the record has there, since that record is where
// some formats keep what changes (FAT keeps a file's length and first block in it), and its inode,
// for formats that keep those with the file. A file whose name was removed while something still
// used it (an orphan; see Format::orphan) has no record: its name is empty and its directory zero,
// and a format finds it by inode alone.
struct Place {
  Inode directory = 0;
  std::string name;
  Inode inode = 0;

  bool orphan() const { return name.empty(); }
};

// What a directory entry is. An enum rather than flags, since the kinds are exclusive; matches
// services/filesystem.capnp.
enum class Kind : uint8_t { kFile, kDirectory, kSymlink };

// One entry of a directory.
struct Entry {
  std::string name;
  Inode inode = 0;
  uint64_t size = 0;
  Kind kind = Kind::kFile;

  // Bytes of the volume its data takes (DirectoryEntry.allocated in services/filesystem.capnp).
  uint64_t allocated = 0;

  // Permission bits (kModeBits): as the format stores them, or for one that stores fewer, what it
  // allows. See services/files.md#permissions.
  uint16_t mode = 0;

  // Whether the file's bytes must be produced rather than located (see Format::fetch). Readers
  // never need to know; the library uses it to choose how to fill a page.
  bool compressed = false;

  // Last modification time in seconds since the epoch. A format that records none reports zero,
  // meaning unknown rather than 1970 (see services/filesystem.capnp).
  uint64_t modified = 0;

  // Whether the format refuses to change the bytes whatever the mode says, as desktopfs does a
  // compressed file. Not the owner's write bit, which the mode holds and the owner may set again.
  bool readOnly = false;

  bool directory() const { return kind == Kind::kDirectory; }
  bool symlink() const { return kind == Kind::kSymlink; }

  // Whether the owner may write it: its bytes for a file, its names for a directory.
  bool writable() const { return !readOnly && (mode & kOwnerWrite); }
};

// Volume capacity in format blocks. Free blocks exclude allocated metadata and retained
// snapshot data; they do not promise an equivalent number of writable file bytes.
// See services/storage.md for copy-on-write and deferred-free costs.
struct Space {
  // The format's block size, not necessarily the device's.
  uint64_t blockSize = 0;
  uint64_t totalBlocks = 0;
  uint64_t freeBlocks = 0;

  // Objects in use, or zero if the format does not count them.
  uint64_t files = 0;

  // Free blocks the device has been told it need not keep since the volume was mounted, or zero for
  // a format that tells it nothing. See Format::discardFree.
  uint64_t discardedBlocks = 0;
};

// What a scrub found (Format::scrub), counted in the format's blocks.
struct ScrubReport {
  // Blocks read and checked, each copy of a mirrored one counted.
  uint64_t checked = 0;

  // Copies that did not match their pointers and were written again from one that did.
  uint64_t repaired = 0;

  // Blocks no copy of which matched, which nothing could repair.
  uint64_t damaged = 0;

  // Blocks of metadata with one copy, written where no pair was free, which are mirrored once
  // something rewrites them.
  uint64_t single = 0;

  // What each damaged block held, a line each, such as a file's path and the bytes lost.
  std::vector<std::string> damage;

  // Whether the pass went over the whole volume. A background pass may stop part way.
  bool whole = false;

  // What a repair (Format::repair) did besides: the generation of the checkpoint it repaired from,
  // and whether that is older than the newest, which did not read whole; blocks marked used that
  // nothing reached, freed, and blocks reached that were marked free, marked; object numbers the
  // object map had wrong; objects put back in a directory, named by their numbers; and blocks of
  // file data that were damaged, made holes.
  uint64_t generation = 0;
  bool fellBack = false;
  uint64_t freed = 0;
  uint64_t claimed = 0;
  uint64_t numbers = 0;
  uint64_t reattached = 0;
  uint64_t holes = 0;
};

// How a volume is encrypted (Format::encryption): the key generation it writes under, zero for the
// clear, and while it is converted to that one from another, how far it has got.
struct Encryption {
  uint16_t key = 0;
  bool converting = false;
  uint16_t from = 0;

  // Objects gone over of those the volume has, and blocks written under the new key since it was
  // mounted.
  uint64_t done = 0;
  uint64_t total = 0;
  uint64_t rewritten = 0;

  // Why a conversion is not going on, empty while it is, such as a volume too full for it.
  std::string stopped;
};

// One snapshot of a volume (Format::listSnapshots).
struct SnapshotInfo {
  std::string name;

  // When it was taken, in seconds since the epoch, and the generation it keeps.
  uint64_t time = 0;
  uint64_t generation = 0;

  // Blocks only it holds, the format's, which forgetting it would free.
  uint64_t held = 0;

  // Whether it is mounted (Format::openSnapshot), and whether the next mount of the volume reverts
  // to it (Format::revert).
  bool mounted = false;
  bool reverting = false;

  // Its identity across volumes, which a stream sent from it names, and whether it was received
  // (Format::receive), which a snapshot received keeps from the one it was sent from.
  std::vector<uint8_t> uuid;
  bool received = false;
};

// What a replica is (Format::replica): the identity of the volume whose stream it last received,
// and whether it is part way through receiving one.
struct Replica {
  std::string of;
  bool receiving = false;
};

// A stream of a snapshot as a format sends it (Format::send), made a piece at a time as it is read.
// Holds what it sends: the snapshots it is made from cannot be forgotten until it is destroyed.
class Sending {
public:
  virtual ~Sending() = default;

  // Appends the stream's next bytes to `into`, and nothing once it has ended. False if the volume
  // could not be read, which ends the stream unfinished.
  virtual base::Async<bool> next(std::vector<uint8_t> &into) = 0;
};

// Where a stream a format receives comes from (Format::receive).
class Incoming {
public:
  virtual ~Incoming() = default;

  // Appends up to `wanted` of the stream's next bytes to `into`, at least one unless the stream has
  // ended. False if it could not be read.
  virtual base::Async<bool> read(size_t wanted, std::vector<uint8_t> &into) = 0;
};

struct Extent {
  // Device block and consecutive byte length. Block zero with nonzero length is a hole;
  // zero length marks the end of the file.
  uint64_t block = 0;
  uint64_t length = 0;

  // The key generation the run's blocks are under, on a format that encrypts: every block of a run
  // is under the same one. Zero for blocks in the clear.
  uint16_t key = 0;
};

class Reader;

// One buffer from a volume's pool, held for the lifetime of this object.
//
// Used both for read results and for filling cache pages: a page-aligned run of memory the block
// driver lent (see drivers/block.capnp), so a transfer can name it and the kernel can be given its
// pages.
//
// Move-only; the destructor returns the buffer, so a failed read does not leak one.
class Export Held {
public:
  // Written out rather than defaulted so every member is set in one place; the static analyzer
  // treats a defaulted constructor over member initializers as leaving them unset.
  Held() : reader_(nullptr), pool_(0), index_(0) {}
  Held(Reader &reader, unsigned pool, size_t index)
      : reader_(&reader), pool_(pool), index_(index) {}
  Held(Held &&other) noexcept : reader_(other.reader_), pool_(other.pool_), index_(other.index_) {
    other.reader_ = nullptr;
  }
  Held(const Held &) = delete;
  Held &operator=(const Held &) = delete;
  Held &operator=(Held &&other) noexcept;
  ~Held();

  explicit operator bool() const { return reader_ != nullptr; }

  // The buffer's address in this process, and the pageset behind it. The pageset goes to drivers
  // and to the kernel; the address is for inspecting what arrived and filling what no read covers.
  uint8_t *data() const;
  const base::PagesetRef &pages() const;

  // How many bytes the buffer holds, which depends on the pool it came from.
  size_t size() const;

  // The block driver's name for the buffer, which transfers give.
  uint32_t id() const;

private:
  // Which connection a transfer through the buffer goes to depends on its pool.
  friend class Reader;

  Reader *reader_;
  unsigned pool_;
  size_t index_;
};

// Reads a volume: the part of a file system a format does not implement.
//
// Several reads can be in flight, since the block driver runs several transfers at once and the
// callers are page faults. A read that finds every buffer taken waits for one.
class Export Reader {
public:
  Reader(base::Executor &executor, ChannelHandle volume);

  // A reader with no device, for a format that moves its files' bytes itself (Format::movesBytes):
  // its buffers are this process's own memory, describe() reports page-sized blocks and none of
  // them, flush() has nothing to wait for, and every block transfer fails.
  explicit Reader(base::Executor &executor);
  ~Reader();

  Reader(const Reader &) = delete;
  Reader &operator=(const Reader &) = delete;

  // Queries the volume's geometry. False if it did not answer.
  base::Async<bool> describe();

  uint32_t blockSize() const { return blockSize_; }
  uint64_t blockCount() const { return blockCount_; }

  // Whether the device reports itself read-only. A mount can also be read-only for its own reasons
  // (the system volume is), but nothing can be writable if the device is not.
  bool readOnly() const { return readOnly_; }

  // Whether the device accepts discard(), which a read-only one never does.
  bool discards() const { return discards_; }

  // The size of a buffer read() returns, which large reads are split around. Every buffer is at
  // least this large.
  size_t bufferSize() const;

  // The size of a buffer claim() returns, which is larger: writeback collects into one, and sends
  // what it collected to the device at once.
  size_t claimSize() const;

  // The executor every transfer runs on, for a format that needs its own AsyncMutex.
  base::Executor &executor() const;

  // Reads into one of this reader's buffers and returns it. An empty result means the read failed.
  // `count` blocks must fit in bufferSize().
  base::Async<Held> read(uint64_t block, uint32_t count);

  // An empty buffer for a caller that fills it and passes its pages on.
  //
  // From a separate pool from read()'s: filling a cache page asks the format where the bytes are,
  // and that read must not wait for a buffer the fill is holding.
  base::Async<Held> claim();

  // Another buffer like claim()'s if one is to be had without waiting, for writeback to a format
  // that stores several at once (Format::storesAtOnce): from a pool of its own, so that filling
  // pages does not wait for what is on its way to a server. Empty when none is, and always from a
  // reader with a device.
  Held spare();

  // A buffer for background reading, as a prefetch does, from a pool of its own of the largest
  // buffers a driver lends, 1 MB: size() says how much it holds. Its transfers, and discard()'s,
  // go through a second connection to the device, a window the reader opens within its own, which
  // a driver with several queues serves on another, so they do not wait behind the transfers faults
  // wait for. If the reader's connection opens no windows, a buffer like claim()'s, through it.
  base::Async<Held> claimBackground();

  // Reads into a held buffer at `offset`, as cache filling does into a claimed one before giving
  // its pages to the file. False if the blocks do not fit there or the transfer failed.
  base::Async<bool> readInto(uint64_t block, uint32_t count, const Held &into, uint64_t offset);

  // `count` blocks from `block`, in the device's blocks, to go `offset` bytes into a buffer.
  struct Segment {
    uint64_t block = 0;
    uint32_t count = 0;
    uint64_t offset = 0;

    // Extent::key of the run it reads, which the Reader passes on untouched for the format to
    // decrypt with.
    uint16_t key = 0;
  };

  // The most segments readSegments() sends to the device at once.
  static constexpr size_t kReadSegments = 256;

  // Reads several runs of blocks into a held buffer, up to kReadSegments in one request to the
  // device, which a driver that runs several commands at once, as NVMe does, reads together: the
  // pieces of a fragmented file cost one round trip rather than one each. False if a segment does
  // not fit the buffer or the transfer failed.
  base::Async<bool> readSegments(const std::vector<Segment> &segments, const Held &into);

  // The reverse, used by writeback: pages collected into a claimed buffer go to the device from
  // there. False if the device is read-only, the blocks do not fit, or the transfer failed.
  base::Async<bool> writeFrom(uint64_t block, uint32_t count, const Held &from, uint64_t offset);

  // Writes one of this reader's buffers, as a format updating its metadata does (read, modify,
  // write back). `count` blocks must fit in the buffer.
  //
  // A write small enough to cache replaces what read() caches for the same blocks once it lands,
  // so a format rewriting a block it reads again does not read it back from the device.
  base::Async<bool> write(uint64_t block, uint32_t count, const Held &held);

  // A buffer from read()'s pool, for a format that assembles blocks itself and passes them to
  // write(). It holds whatever its last use left.
  base::Async<Held> buffer();

  // Waits until everything already written is on the medium.
  //
  // This is what makes write ordering possible: a device may report a write complete before the
  // data is persistent, so a format that must write B after A calls this between them. See
  // services/storage.md.
  //
  // True for a device with no volatile cache (a driver returning kNoCall), since nothing is
  // outstanding. False means the barrier failed, and a format ordering writes around it must stop
  // rather than commit.
  base::Async<bool> flush();

  // `count` blocks from `block`, in the device's blocks.
  struct Range {
    uint64_t block = 0;
    uint64_t count = 0;
  };

  // The most ranges one discard() sends to the device at once.
  static constexpr size_t kDiscardRanges = 256;

  // Tells the device that runs of blocks hold nothing the format will read again, so a solid-state
  // device can stop preserving them. Until written again, the blocks read as unspecified contents.
  // Up to kDiscardRanges ranges go to the device in one request, which a device that takes several
  // ranges a command discards together. See Block.discard in drivers/block.capnp.
  //
  // The caller must not be transferring any of these blocks at the same time. False if the device
  // does not discard, refused or failed.
  //
  // A solid-state device may answer no read, on any queue, until a discard finishes, so background
  // discards wait for quiet() first.
  base::Async<bool> discard(const std::vector<Range> &ranges);

  // Waits until the executor is idle and no transfer anything waits for has been in flight for a
  // quarter of a second: reads and writes through the reader's own connection and flushes, not a
  // background buffer's transfers. For background work that would hold such transfers up. False
  // once the volume is gone.
  base::Async<bool> quiet();

  // Fills a run of blocks with zeroes.
  //
  // A format must do this to space it has just allocated to a file: the blocks hold old data, and
  // exposing it would leak another file's deleted contents. It also makes the unwritten part of a
  // grown file read as zeroes.
  base::Async<bool> zero(uint64_t block, uint32_t count);

  // Makes every outstanding and future transfer fail. Used for surprise removal; nothing is written
  // back, since the medium is gone.
  void cancel();

  // Out of line so this header only costs includers the base library. Named because Held reaches
  // the buffer pools through it.
  struct State;

private:
  friend class Held;

  std::unique_ptr<State> state_;

  // One transfer in either direction; the two functions above are views of it.
  base::Async<bool> transfer(uint64_t block, uint32_t count, const Held &buffer, uint64_t offset,
                             bool writing);

  // One piece of a transfer, asked of the device again for whatever it leaves short.
  base::Async<bool> transferPiece(uint64_t block, uint32_t count, const Held &buffer,
                                  uint64_t offset, bool writing);

  uint32_t blockSize_ = 0;
  uint64_t blockCount_ = 0;
  bool readOnly_ = false;
  bool discards_ = false;

  // Blocks per request to the device: what it moves in one, up to a claimed buffer.
  uint32_t pieceBlocks_ = 0;
};

// The operations a file system format implements.
class Format {
public:
  virtual ~Format() = default;

  // The format's name, for printing what was mounted.
  virtual const char *name() const = 0;

  // Reads the format's header from the front of a volume. False if this format cannot read it,
  // which is how a volume is matched to a format, not an error.
  virtual base::Async<bool> probe(Reader &reader) = 0;

  // The volume label, read while probing. Empty if there is none.
  virtual const std::string &label() const = 0;

  // A stable, format-qualified identity read while probing. Unlike the label, it is for selecting a
  // volume, not naming a mount point.
  virtual const std::string &identifier() const = 0;

  // Whether a probe found the volume encrypted and has no key for it yet. Nothing on it can be read
  // until unlock() is given one, so it is not mounted until then. See
  // services/encryption-proposal.md#unlocking-at-boot.
  virtual bool locked() const { return false; }

  // Gives a locked volume the key of one of its key generations, and when that is the one its
  // newest checkpoint is under, reads what a probe of an unlocked volume reads. False if the key
  // does not open it, which a format can tell only by reading something with it.
  virtual base::Async<bool> unlock(Reader &reader, uint16_t generation, const uint8_t *key,
                                   size_t length) {
    (void)reader, (void)generation, (void)key, (void)length;
    co_return false;
  }

  // What the volume's key area holds, which is in the clear whether or not the volume is
  // encrypted, and replacing it. A format with no key area answers false to both.
  virtual base::Async<bool> readKeyArea(Reader &reader, std::vector<uint8_t> &into) {
    (void)reader, (void)into;
    co_return false;
  }
  virtual base::Async<bool> writeKeyArea(Reader &reader, const std::vector<uint8_t> &from) {
    (void)reader, (void)from;
    co_return false;
  }

  // Gives the volume a new random identity and writes it to the volume, so identifier() names it
  // from then on, as the namespace does to a first boot's data volume, whose identity every copy of
  // its image shares (services/storage.md#a-first-boot). False for a format with no identity it can
  // change, and for a volume it would not write.
  virtual base::Async<bool> renewIdentity(Reader &reader) {
    (void)reader;
    co_return false;
  }

  // Marks the volume as made to hold a person's files, or no longer, and writes that to the volume,
  // so userVolume() answers it from then on and the namespace reads it at the next boot
  // (services/storage.md#marking-a-user-volume). True if it is so already. False for a format with
  // no such mark, and for a volume it would not write, which a locked one is until it is unlocked.
  virtual base::Async<bool> setUserVolume(Reader &reader, bool userVolume) {
    (void)reader, (void)userVolume;
    co_return false;
  }

  // Gives the volume another label and writes it to the volume, so label() answers it from then on,
  // as the format keeps it: FAT's are in upper case. None is the empty string. `when` is the time
  // now, for a format that records when its label changed. kInvalid for a label the format cannot
  // hold, kNoMemory for a volume with no room for one, and kNoCall for a format whose labels cannot
  // change and for a volume it would not write, which a locked one is until it is unlocked.
  virtual base::Async<SystemCallError> setLabel(Reader &reader, const std::string &label,
                                                uint64_t when) {
    (void)reader, (void)label, (void)when;
    co_return SystemCallError::kNoCall;
  }

  // Whether writeback is likely to hand file data to sending(), so it keeps a copy of what it
  // collected from the start. What decides is the key each run is placed under.
  virtual bool encrypts() const { return false; }

  // Prepares a file's bytes for the device, in place: `bytes` are `length` of them, going to
  // `block`, in the device's blocks, as extent() or place() put them, under the key generation that
  // run's Extent::key names, which writeback passes on. Asked only for a run under a key. Writeback
  // keeps its own copy of what was collected, so a retried transfer starts again from the file's
  // bytes.
  virtual base::Async<bool> sending(Reader &reader, Inode file, uint64_t block, uint8_t *bytes,
                                    uint64_t length, uint16_t key) {
    (void)reader, (void)file, (void)block, (void)bytes, (void)length, (void)key;
    co_return true;
  }

  // Starts converting the volume to key generation `generation`, given its key, `length` bytes, or
  // to the clear, generation zero, with none: from now on everything is written under it, and what
  // the volume already holds is rewritten under it by convertPass(). The volume's key area must
  // hold the new key before this is asked. False for a format that does not encrypt, a volume that
  // is locked, read-only, already converting, under that generation or holding a snapshot, and
  // for a key this processor cannot use. See services/storage.md#converting.
  virtual base::Async<bool> convert(Reader &reader, uint16_t generation, const uint8_t *key,
                                    size_t length) {
    (void)reader, (void)generation, (void)key, (void)length;
    co_return false;
  }

  // Goes on with a conversion convert() started, here or before the volume was last mounted, a
  // piece at a time while the volume is quiet, until it is done or cannot go on. The library asks
  // once whatever was being written when it started has been written back, and again after
  // writeback commits. False if it stopped.
  virtual base::Async<bool> convertPass(Reader &reader) {
    (void)reader;
    co_return false;
  }

  // How the volume is encrypted now. False for a format that does not encrypt.
  virtual bool encryption(Encryption &into) const {
    (void)into;
    return false;
  }

  // Checks the volume as a whole, once, before the first mount serves anything from it. True by
  // default; a sealed desktopfs volume compares itself with its digest here.
  //
  // Separate from probe(), which the namespace asks of every volume on the machine at boot: a probe
  // should cost a few blocks, and a check that reads the whole volume is paid only for a volume
  // that something mounts.
  virtual base::Async<bool> verify(Reader &reader) {
    (void)reader;
    co_return true;
  }

  // The digest a sealed volume was built with, in hexadecimal, read while probing. Empty for a
  // volume that is not sealed and a format with no seals. It is the volume's claim; verify() is
  // what checks the volume against it.
  virtual std::string seal() const { return {}; }

  // Whether the volume itself refuses writes, regardless of the device and mount.
  //
  // Called after probe(), since it is read from the volume. A sealed volume returns true: a digest
  // of a volume that then changed would be meaningless.
  virtual bool readOnly() const { return false; }

  // Whether the volume was made to hold a person's files, which the namespace may choose as the
  // user volume without being told its identity, and which the volume itself would write: never a
  // sealed volume, a snapshot or a replica. Read while probing; a locked volume's replica state is
  // read only once it is unlocked. See services/storage.md#the-system-and-user-volumes.
  virtual bool userVolume() const { return false; }

  // The root directory's inode.
  virtual Inode root() const = 0;

  // The root directory's mode, read while probing, since no directory holds an entry for it. A
  // format that stores none reports what it allows.
  virtual uint16_t rootMode() const { return kDirectoryMode; }

  // Every entry in a directory, in the format's order.
  virtual base::Async<SystemCallError> list(Reader &reader, Inode directory,
                                            std::vector<Entry> &into) = 0;

  // Whether the format stores symbolic links. A format that does overrides this, readLink and
  // createLink, and reports Kind::kSymlink in listings. For one that does not, the library answers
  // Directory.createLink with kNoCall, which a caller can tell apart from failing to store a link.
  virtual bool links() const { return false; }

  // A symbolic link's target. False for anything that is not a link, and for formats without links
  // (the default).
  virtual base::Async<bool> readLink(Reader &reader, Inode link, std::string &into) {
    (void)reader, (void)link, (void)into;
    co_return false;
  }

  // Where the byte at `offset` of a file is stored, to read it, or, for a format that does not
  // place() its writes, where writeback is to write it. A zero length marks the end of the file,
  // which ends the fetch loop.
  virtual base::Async<Extent> extent(Reader &reader, Inode file, uint64_t offset) = 0;

  // Whether the format chooses where a file's data goes when writeback writes it, rather than when
  // allocate() grants it, as desktopfs does: writeback then asks place() where to write, and never
  // writes over anything a reader may still be given. See services/storage.md.
  virtual bool places() const { return false; }

  // New blocks for writeback to write bytes [offset, offset + length) of a file into, which wrote()
  // installs once they are written: a run from `offset`, as much of the range as one run holds.
  // Blocks placed for a range before and never written, as by a transfer that failed, are placed
  // again. A zero length if there is nowhere to put them. Asked only of a format that places().
  virtual base::Async<Extent> place(Reader &reader, Inode file, uint64_t offset, uint64_t length) {
    (void)reader, (void)file, (void)offset, (void)length;
    co_return Extent{};
  }

  // The bytes of a range of a file whose contents are not stored as-is on the volume.
  //
  // `extent` returns a location, which suffices when the bytes on disk are the file's bytes. A
  // compressed file's stored bytes differ in content and length, so this produces them instead.
  //
  // `into` is `length` bytes, already zeroed, so ranges past the end of the file need nothing.
  // Called for files a listing marked `compressed`, and for every file of a format that moves its
  // files' bytes itself (movesBytes).
  virtual base::Async<bool> fetch(Reader &reader, Inode file, uint64_t offset, uint64_t length,
                                  uint8_t *into) {
    (void)reader, (void)file, (void)offset, (void)length, (void)into;
    co_return false;
  }

  // Checks what a fill read from the device before a program sees it, decrypting it in place first
  // on a format that encrypts: `segments` are the runs extent() placed, each with its offset in
  // `bytes`, which holds the file's bytes from `offset`. False if a block does not match what the
  // format recorded of it, which fails the fill. A format with nothing to check against accepts
  // everything, the default.
  virtual base::Async<bool> checkRead(Reader &reader, Inode file, uint64_t offset,
                                      const std::vector<Reader::Segment> &segments,
                                      uint8_t *bytes) {
    (void)reader, (void)file, (void)offset, (void)segments, (void)bytes;
    co_return true;
  }

  // Whether the format reads and writes its files' bytes itself, through fetch() and store(),
  // rather than saying where on a device they are: a format with no device, such as a share another
  // machine serves, whose volume has a Reader without one. A page fetch() could not produce is
  // failed for the faulters waiting for it then, and asked for again by the next, since such a
  // failure may pass, as a server's that did not answer in time does. See
  // services/files.md#formats-without-a-device.
  virtual bool movesBytes() const { return false; }

  // Whether allocate() backs a file's pages whole, as a format whose blocks are a page does, so the
  // page a file's length ends in stays backed to its end as the file grows and the library keeps
  // its grant there. Otherwise, the default, a file growing past the middle of a page drops the
  // grant over it, which writes the file back, since the rest of that page may be unbacked.
  virtual bool allocatesPages() const { return false; }

  // How far ahead of a reader going through a file in order the volume may read the file into
  // memory of its own before any fault asks for it, in bytes; none for zero, the default. Only
  // while what it reads stays what the file holds: always for a volume nothing else changes, and
  // for a share, while the server lets it cache the file's reads. Asked at each fault, so a format
  // that can no longer promise that stops it there. See services/files.md#reading-ahead.
  virtual uint64_t readAhead(Inode file) const {
    (void)file;
    return 0;
  }

  // Whether what the volume holds also changes without this volume changing it, as a share changes
  // when other machines write to it. Its directories are listed again when used a second or more
  // after they last were, unless the format holds their listings (listingHeld), and an open file
  // the new listing gives another length or time has its cached pages dropped, unless it holds
  // writes not yet written back. Writing a file back takes back the grants of its clean pages, so
  // a file written here is checked as any other once its writes are back.
  virtual bool changedElsewhere() const { return false; }

  // For a format whose volume is changed elsewhere: returns once something in a directory may have
  // changed, as a share's server says, which may take any time, and false once it cannot say, or
  // never could (the default). The library asks while something watches the directory, lists it
  // again each time, and tells the watchers what the listing changed; stopAwaiting() ends it. See
  // services/files.md#formats-without-a-device.
  virtual base::Async<bool> awaitChange(Reader &reader, Inode directory) {
    (void)reader, (void)directory;
    co_return false;
  }

  // Ends what awaitChange() waits on for a directory, which then returns false, once nothing
  // watches the directory any more. Nothing to do by default.
  virtual base::Async<bool> stopAwaiting(Reader &reader, Inode directory) {
    (void)reader, (void)directory;
    co_return true;
  }

  // What a format whose server lets it cache, until the server takes that back, says the volume
  // must do when it is taken back, as SMB's lease breaks say. See
  // services/files.md#formats-without-a-device.
  struct Break {
    Inode inode = 0;
    // Hand what is written to the file here but not yet stored to the format, through store()
    // and then sync(): the server lets others at the file once the format answers.
    bool writeBack = false;
    // What the volume holds of it may no longer be what the server has: a file's pages are
    // dropped, unless they hold writes not yet stored, and a directory is listed again.
    bool stale = false;
    // The format's own, for answer().
    uint64_t token = 0;
  };

  // For a format whose volume is changed elsewhere: returns once its server takes back something
  // the volume may hold, which may take any time, and nothing once it will say no more (the
  // default). The library asks from mounting on, does what each asks, then answers it.
  virtual base::Async<std::optional<Break>> awaitBreak(Reader &reader) {
    (void)reader;
    co_return std::nullopt;
  }

  // Tells the format the volume did what a break asked.
  virtual base::Async<bool> answer(Reader &reader, const Break &done) {
    (void)reader, (void)done;
    co_return true;
  }

  // For a format whose volume is changed elsewhere: whether its server has promised to say when a
  // directory changes (awaitBreak), so that its listing is not listed again for being old.
  virtual bool listingHeld(Inode directory) const {
    (void)directory;
    return false;
  }

  // For a format that moves its files' bytes itself: writes `length` bytes of a file at `offset`,
  // as writeback does instead of writing where extent() says. The range ends at the file's length
  // or on a page boundary. False if they were not written; writeback keeps them and tries again,
  // unless the file is gone().
  virtual base::Async<bool> store(Reader &reader, Inode file, uint64_t offset, const uint8_t *bytes,
                                  uint64_t length) {
    (void)reader, (void)file, (void)offset, (void)bytes, (void)length;
    co_return false;
  }

  // How many stores of a file writeback may have under way at once, in any order and each of its
  // own part of the file: more than one where each waits for a server to answer. See
  // services/files.md#formats-without-a-device.
  virtual unsigned storesAtOnce() const { return 1; }

  // For a format whose volume is changed elsewhere: whether a file is out of reach for good,
  // because another machine removed or replaced it, so that store() has nowhere to put what was
  // written to it here. Writeback then drops that and fails once, rather than keeping it to try
  // again.
  virtual bool gone(Inode file) const {
    (void)file;
    return false;
  }

  // Everything below modifies the volume. A read-only format leaves the default implementations,
  // which refuse.
  //
  // A change to a file or directory takes its Place rather than its inode alone, since for some
  // formats the parent's record is what changes: FAT records a file's length, first block and
  // modification time there. It also lets a file with no blocks acquire some, which for a format
  // whose inode is its first block (FAT) changes the file's inode. `into` receives the updated
  // entry, with the inode the file is known by afterwards, and with no name for an orphan.
  //
  // One that answers a SystemCallError says why it changed nothing, which the library passes to
  // whoever asked and the C library turns into an errno (services/filesystem.capnp): kNotFound for
  // a name that is not there, kExists for one that is, kNotReady for a directory that is not empty,
  // kBadFormat for a name the format cannot store, kNoMemory for no room, kAccessDenied where a
  // server the files are on refuses, kBusy for what another machine has open and does not share,
  // and kUnexpected for a device or server that failed. A read-only format's answer kNoCall, the
  // default, is never asked for.

  // Ensures the volume has space for bytes [offset, offset + length) of a file: allocates it, or
  // for a format that places() its writes, sets it aside for writeback to take.
  //
  // Called before a write is allowed rather than at writeback, so running out of space is
  // discovered before the data is written. The range ends within the file's last page: the library
  // grants nothing past the file's length.
  virtual base::Async<bool> allocate(Reader &reader, const Place &file, uint64_t offset,
                                     uint64_t length, uint64_t modified, Entry &into) {
    (void)reader, (void)file, (void)offset, (void)length, (void)modified, (void)into;
    co_return false;
  }

  // Sets a file's length, allocating or freeing space. kInvalid for one longer than the format
  // stores.
  virtual base::Async<SystemCallError> truncate(Reader &reader, const Place &file, uint64_t size,
                                                uint64_t modified, Entry &into) {
    (void)reader, (void)file, (void)size, (void)modified, (void)into;
    co_return SystemCallError::kNoCall;
  }

  // Changes only the modification time. Separate from truncate so directories and symbolic links
  // can be timestamped without a file length. The library asks whatever the entry's mode says,
  // since the owner may date what it may not write.
  virtual base::Async<SystemCallError> setModified(Reader &reader, const Place &target,
                                                   uint64_t modified, Entry &into) {
    (void)reader, (void)target, (void)modified, (void)into;
    co_return SystemCallError::kNoCall;
  }

  // Sets a file's or directory's permission bits. A format that stores fewer keeps what it can and
  // reports in `into` what it kept, as FAT keeps only the owner's write bit, which the library
  // answers with; see services/files.md#permissions. Never asked of a symbolic link.
  virtual base::Async<SystemCallError> setMode(Reader &reader, const Place &target, uint16_t mode,
                                               Entry &into) {
    (void)reader, (void)target, (void)mode, (void)into;
    co_return SystemCallError::kNoCall;
  }

  // Adds a name to a directory with permission bits `mode`, kept as setMode() keeps them.
  virtual base::Async<SystemCallError> create(Reader &reader, Inode directory,
                                              const std::string &name, bool isDirectory,
                                              uint16_t mode, uint64_t modified, Entry &into) {
    (void)reader, (void)directory, (void)name, (void)isDirectory, (void)mode, (void)modified,
        (void)into;
    co_return SystemCallError::kNoCall;
  }

  // Adds a name to a directory as a symbolic link to `target`, which the library has checked is
  // neither empty nor longer than kMaximumLinkLength (filesystem/name.h).
  virtual base::Async<SystemCallError> createLink(Reader &reader, Inode directory,
                                                  const std::string &name,
                                                  const std::string &target, uint64_t modified,
                                                  Entry &into) {
    (void)reader, (void)directory, (void)name, (void)target, (void)modified, (void)into;
    co_return SystemCallError::kNoCall;
  }

  // Removes a name and frees what it occupied. A non-empty directory is refused rather than
  // emptied. The library removes regular files with orphan() and release() instead.
  virtual base::Async<SystemCallError> remove(Reader &reader, Inode directory,
                                              const std::string &name) {
    (void)reader, (void)directory, (void)name;
    co_return SystemCallError::kNoCall;
  }

  // Removes a regular file's name but keeps its storage, making it an orphan: a file no directory
  // names, which is what POSIX unlink leaves while a program still has the file open. `into`
  // receives the inode it is known by from now on. Until release(), it is read through extent()
  // and fetch() as before, and changed through a Place with no name.
  //
  // Nothing on the volume records an orphan, so a volume stopped before release() keeps no trace
  // of the file's name; what its storage becomes depends on the format (see services/storage.md).
  virtual base::Async<SystemCallError> orphan(Reader &reader, Inode directory,
                                              const std::string &name, Inode &into) {
    (void)reader, (void)directory, (void)name, (void)into;
    co_return SystemCallError::kNoCall;
  }

  // Frees what an orphan occupies. Its inode means nothing afterwards, and may be given to another
  // file.
  virtual base::Async<bool> release(Reader &reader, Inode orphan) {
    (void)reader, (void)orphan;
    co_return false;
  }

  // Whether draft() and exchange() work, which the library answers kNoCall for otherwise.
  virtual bool exchanges() const { return false; }

  // Whether clone() works, which the library answers kNoCall for otherwise.
  virtual bool clones() const { return false; }

  // Makes the regular file `into` hold what `from` holds, its bytes and length, sharing the blocks
  // they are stored in rather than copying them, where a later write to either takes a block of its
  // own; what `into` held goes, and its modification time becomes `modified`. The library writes
  // both back first and drops `into`'s cached pages after. `cloned` receives `into`'s entry. False
  // for a format that cannot, the default. See services/files.md#clones.
  virtual base::Async<bool> clone(Reader &reader, const Place &from, const Place &into,
                                  uint64_t modified, Entry &cloned) {
    (void)reader, (void)from, (void)into, (void)modified, (void)cloned;
    co_return false;
  }

  // Whether copyRange() works, which the library answers kNoCall for otherwise.
  virtual bool copiesRanges() const { return false; }

  // Copies up to `length` bytes of the regular file `from`, from `fromOffset`, into the regular
  // file `into` at `offset`, where whatever stores them can without their coming here, and
  // lengthens `into` as needed; its modification time becomes `modified`. `from` is a file of
  // `source`, which is this format or one the volume was told it copies from
  // (Volume::copyAlsoFrom), and holds all of the range, which does not overlap itself. The library
  // writes both files back first and drops `into`'s cached pages after. `copied` receives how many
  // bytes were, at least one and no more than takes a moment, and `updated` the entry of `into`.
  // kNoCall for files this cannot copy between, as the default is. See
  // services/files.md#copying-within-a-file-system.
  virtual base::Async<SystemCallError> copyRange(Reader &reader, Format &source, const Place &from,
                                                 uint64_t fromOffset, const Place &into,
                                                 uint64_t offset, uint64_t length,
                                                 uint64_t modified, uint64_t &copied,
                                                 Entry &updated) {
    (void)reader, (void)source, (void)from, (void)fromOffset, (void)into, (void)offset,
        (void)length, (void)modified, (void)copied, (void)updated;
    co_return SystemCallError::kNoCall;
  }

  // Whether punch() works, which the library answers kNoCall for otherwise.
  virtual bool punches() const { return false; }

  // Frees the blocks of a regular file's whole pages [offset, offset + length), and whatever was
  // set aside or placed for them, so they read as zeroes, leaving its length as it is: a hole. Its
  // modification time becomes `modified`. The range ends within the file's last page. The library
  // holds the file's write lock, so no writeback is under way, and drops the range's grants and
  // cached pages after. `into` receives the file's entry. False for a format that cannot, the
  // default. See services/files.md#holes.
  virtual base::Async<bool> punch(Reader &reader, const Place &file, uint64_t offset,
                                  uint64_t length, uint64_t modified, Entry &into) {
    (void)reader, (void)file, (void)offset, (void)length, (void)modified, (void)into;
    co_return false;
  }

  // Makes an empty regular file on the volume that no directory names, an orphan from the start
  // (see orphan()), with permission bits `mode`, as `near` is one: a draft, which release() frees
  // as any orphan once nothing uses it, as Linux's O_TMPFILE files are. `into` receives its entry,
  // with no name. False for a format that makes none, the default. See
  // services/files.md#safe-saves.
  virtual base::Async<bool> draft(Reader &reader, Inode near, uint16_t mode, uint64_t modified,
                                  Entry &into) {
    (void)reader, (void)near, (void)mode, (void)modified, (void)into;
    co_return false;
  }

  // Swaps what two regular files hold, their bytes, length and modification time, each keeping
  // its inode, name, mode and creation time, in one step, so nothing reading the volume, after a
  // stop included, sees one swapped and not the other. The library writes both back first and
  // drops their cached pages after. `oneInto` and `otherInto` receive the entries as they are
  // then. False for a format that cannot, the default. See services/files.md#safe-saves.
  virtual base::Async<bool> exchange(Reader &reader, const Place &one, const Place &other,
                                     Entry &oneInto, Entry &otherInto) {
    (void)reader, (void)one, (void)other, (void)oneInto, (void)otherInto;
    co_return false;
  }

  // Reports data written to a file, once the write to where extent() or place() said has
  // completed.
  //
  // Formats that record nothing about contents ignore this (the default, and what FAT does). A
  // format whose pointers carry checksums of their targets needs it: the library moves the bytes,
  // so the format would otherwise record hashes of data it never saw. A format that places() its
  // writes installs the blocks it placed here, in place of the ones the file had.
  //
  // `offset` is the data's position in the file, `bytes` is valid only for the call, and `length`
  // is a whole number of format blocks.
  virtual base::Async<bool> wrote(Reader &reader, Inode file, uint64_t offset, const uint8_t *bytes,
                                  uint64_t length) {
    (void)reader, (void)file, (void)offset, (void)bytes, (void)length;
    co_return true;
  }

  // Bytes of the volume a file takes now (Entry::allocated), for a format that places() its
  // writes, whose blocks writeback installs: the library asks once it has written a file back.
  // Nothing for a file the format has not loaded.
  virtual std::optional<uint64_t> allocated(Inode file) const {
    (void)file;
    return std::nullopt;
  }

  // Records the volume's current state under a name, `when` in seconds since the epoch.
  //
  // Instant without deferring work: a format that never overwrites already has every block of the
  // current state on disk, so a snapshot is just a named root. Formats that overwrite cannot
  // support this (the default answers kNoCall).
  //
  // The cost comes later: a block a later write stops using may still belong to the snapshot, so
  // it stays in use until the snapshot is forgotten; see `forgetSnapshot` and services/storage.md.
  // kExists for a name it has, kInvalid for one it cannot keep, kNoMemory without the room a
  // snapshot needs, and kBusy while the volume converts or waits to revert.
  virtual base::Async<SystemCallError> snapshot(Reader &reader, const std::string &name,
                                                uint64_t when) {
    (void)reader, (void)name, (void)when;
    co_return SystemCallError::kNoCall;
  }

  // Every snapshot on the volume, oldest first. False for a format without snapshots.
  virtual base::Async<bool> listSnapshots(Reader &reader, std::vector<SnapshotInfo> &into) {
    (void)reader, (void)into;
    co_return false;
  }

  // Deletes a snapshot and frees whatever nothing else uses.
  //
  // The cost of keeping the snapshot is paid here: desktopfs walks the list of blocks the volume
  // stopped using while it was held, so this costs in proportion to what changed since. kNotFound
  // for a name it has not, and kBusy while the snapshot is mounted or the volume waits to revert to
  // it.
  virtual base::Async<SystemCallError> forgetSnapshot(Reader &reader, const std::string &name) {
    (void)reader, (void)name;
    co_return SystemCallError::kNoCall;
  }

  // Has the volume's next mount return it to the snapshot `name`, which must be its newest, before
  // it serves anything; an empty name takes back a revert asked for before. Durable once answered.
  // Everything the volume holds that the snapshot does not is lost then, as is everything written
  // meanwhile. kNotFound for a name it has not, kInvalid for one that is not the newest. See
  // services/storage.md#reverting.
  virtual base::Async<SystemCallError> revert(Reader &reader, const std::string &name) {
    (void)reader, (void)name;
    co_return SystemCallError::kNoCall;
  }

  // A format reading the snapshot `name` as a volume of its own, read-only, which a Volume over
  // another Reader of the same device probes and serves. The snapshot cannot be forgotten until
  // that format is detached(). kNotFound for a name the volume has not.
  virtual base::Async<SystemCallError> openSnapshot(Reader &reader, const std::string &name,
                                                    std::unique_ptr<Format> &into) {
    (void)reader, (void)name, (void)into;
    co_return SystemCallError::kNoCall;
  }

  // The volume is no longer served: its device went, or what it is a snapshot of let it go.
  virtual void detached() {}

  // A stream of the snapshot `name` for another volume to receive: everything it holds, or with
  // `from`, an older snapshot, only what changed since that one. Neither can be forgotten while the
  // stream exists. kNotFound for a name the volume has not, kInvalid for a `from` no older than
  // `name`. See services/storage.md#sending-and-receiving.
  virtual base::Async<SystemCallError> send(Reader &reader, const std::string &name,
                                            const std::string &from,
                                            std::unique_ptr<Sending> &into) {
    (void)reader, (void)name, (void)from, (void)into;
    co_return SystemCallError::kNoCall;
  }

  // Receives a stream another volume sent, which makes this volume a replica of that one, ending in
  // a snapshot named, taken and identified as the one sent, whose name is `snapshot`. A full stream
  // goes to a volume holding nothing, or to a replica part way through receiving it; any other to a
  // replica whose newest snapshot is the one it starts from. Calls `starting` once the stream's
  // start is accepted, before anything changes, and from then on the volume serves nothing it held
  // before. Refused, with nothing changed: kInvalid for what is not a stream, kExists for a volume
  // holding something, or a snapshot of the name or identity the stream ends in, kNotFound for one
  // without the snapshot the stream starts from, and kBusy for one converting, reverting or
  // receiving another stream. Once started: kBadFormat for a stream that does not end whole,
  // kNoMemory for a volume too full and kUnexpected for one that could not be written; receiving
  // the same stream again goes on from there.
  virtual base::Async<SystemCallError> receive(Reader &reader, Incoming &from,
                                               const std::function<void()> &starting,
                                               std::string &snapshot) {
    (void)reader, (void)from, (void)starting, (void)snapshot;
    co_return SystemCallError::kNoCall;
  }

  // Whether the volume is a replica, which nothing but receive() writes, and if it is, what of.
  // readOnly() answers true for one.
  virtual bool replica(Replica &into) const {
    (void)into;
    return false;
  }

  // How much space the volume has. False if the format cannot say (an in-memory archive has no free
  // space and no way to get any); not an error.
  //
  // Computed on request rather than maintained, since some formats need a scan, which is why
  // mounting does not ask and only df does.
  virtual base::Async<bool> space(Reader &reader, Space &into) {
    (void)reader, (void)into;
    co_return false;
  }

  // Writes everything this transaction changed to the volume, returning once it is there.
  //
  // Called at the library's flush points (File.flush and the timer), so a format that writes as it
  // goes has nothing to do. A format that never overwrites, and so must publish a whole new tree at
  // once, does all its writing here. See services/storage.md.
  //
  // Both flush points can call this at once, so a format whose commit awaits must keep two from
  // interleaving.
  virtual base::Async<bool> commit(Reader &reader) {
    (void)reader;
    co_return true;
  }

  // Makes what the volume holds of one file durable, once its written pages are written back: what
  // File.flush, and so fsync, asks. Its contents and attributes; its name only where the format
  // keeps the name with the file.
  //
  // The default commits and then has the device flush its cache, since a format that writes as it
  // goes has nothing in its commit to order the writes before. A format that knows which files a
  // commit would change can answer for a file the last commit already made durable without either.
  virtual base::Async<bool> sync(Reader &reader, Inode file) {
    (void)file;
    co_return (co_await commit(reader)) && (co_await reader.flush());
  }

  // A number that changes whenever the bytes of `file` change and that nothing but the format sets,
  // which File.version answers once writeback has given the format every store made before it.
  // Zero for a format that keeps none, or when it cannot say, as for an object changed again while
  // this published it. May commit, so that what it answers is what the volume holds.
  virtual base::Async<uint64_t> version(Reader &reader, Inode file) {
    (void)reader, (void)file;
    co_return 0;
  }

  // Tells the device which free blocks it need not keep, through Reader::discard, for a device that
  // discards. Started by the library after the writeback timer's commit, as a task of its own and
  // one at a time, so a format sends what accumulated in a pass rather than a command per freed
  // block, and the timer's next writeback does not wait for it. A pass should wait for
  // Reader::quiet before each discard. False if a discard failed.
  virtual base::Async<bool> discardFree(Reader &reader) {
    (void)reader;
    co_return true;
  }

  // Called when every volume is flushed (Vfs.flush: sync(), and before the machine stops or
  // sleeps), after the commit: discards what is still to be discarded at once rather than when the
  // volume is quiet, and records that, so the next mount need not discard every free block. False
  // if a discard or the commit recording it failed.
  virtual base::Async<bool> settleDiscards(Reader &reader) {
    (void)reader;
    co_return true;
  }

  // Reads every block the volume's checkpoint and snapshots reach, and checks it against the
  // pointer naming it: each copy of a mirrored block, a damaged copy written again from a good one.
  // When `asked`, as Vfs.scrub asks, at once, over the whole volume, filling `into`. Otherwise, as
  // the library asks after the writeback timer's commit, a background pass that the format starts
  // only when one is due, and goes on a piece at a time while the volume is quiet. On a volume
  // mounted read-only, not `writable`, nothing is written: no copy is repaired and the pass is not
  // recorded. False for a format that does not scrub, or a volume that could not be read.
  virtual base::Async<bool> scrub(Reader &reader, bool asked, bool writable, ScrubReport &into) {
    (void)reader;
    (void)asked;
    (void)writable;
    (void)into;
    co_return false;
  }

  // Repairs a volume nothing has mounted, on a reader over its device, in place of probe(): goes
  // over it as scrub() does, from the newest checkpoint whose trees read whole, and then makes what
  // the checkpoint holds agree with what it reaches, and puts back in a directory every object no
  // directory names. With `holes`, file data no copy of which matched becomes holes, so the rest of
  // each file reads. Writes what it changed with a commit. False for a format that does not repair,
  // or a volume it could not read, or that is locked.
  virtual base::Async<bool> repair(Reader &reader, bool holes, ScrubReport &into) {
    (void)reader;
    (void)holes;
    (void)into;
    co_return false;
  }

  // Whether create(), createLink() and rename() give the entry list() would for the name they make,
  // so that after one the library changes that entry rather than listing the directory again, which
  // costs what the directory holds. False, the default, for a format that may store a name other
  // than as given, as FAT can.
  virtual bool entriesAsListed() const { return false; }

  // Whether rename() can move a name into another directory. A format that cannot is asked only to
  // rename within one, and the library answers a move with kNoCall.
  virtual bool moves() const { return false; }

  // Whether rename() can replace an existing destination itself, in the same step as the rename. A
  // format that cannot is asked to rename only after the library has removed the destination,
  // which leaves a moment at which the volume has neither.
  virtual bool replaces() const { return false; }

  // Gives the entry `name` in `directory` the name `to` in `into`, which is `directory` for a
  // rename within one. The target is unchanged (same blocks, length and time); only the records
  // naming it are rewritten. A moved directory is the library's to check: it never asks for one to
  // be moved into itself or below.
  //
  // Without `replace`, kExists if `to` exists. `replace` is passed only to a format whose
  // replaces() is true, which then replaces an existing `to` in the same step: a regular file is
  // orphaned, as orphan() leaves one, and `displaced` receives its inode from then on; an empty
  // directory or a link is removed. The library has checked that the two are of one kind; a
  // non-empty directory is refused.
  virtual base::Async<SystemCallError> rename(Reader &reader, Inode directory,
                                              const std::string &name, Inode into,
                                              const std::string &to, bool replace, Entry &renamed,
                                              Inode &displaced) {
    (void)reader, (void)directory, (void)name, (void)into, (void)to, (void)replace, (void)renamed,
        (void)displaced;
    co_return SystemCallError::kNoCall;
  }
};
} // namespace desktop::filesystem
