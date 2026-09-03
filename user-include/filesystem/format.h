/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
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
#include <memory>
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>

// A file system says where a byte is. It does not move bytes, it does not own pages, and it does
// not know what a page fault is -- all of that is the same in every format and is written once, in
// this library. See services/files.md.
namespace desktop::filesystem {

// What a format calls one of its files, in whatever it uses to name one: FAT uses the first
// cluster, and a format with inode numbers would use those. It is opaque here, and it is what a
// cached file is keyed by, so two openings of one name have to produce the same value.
using Inode = uint64_t;

// What a name in a directory holds. Three kinds rather than a pair of flags, because they exclude
// one another; the schema says the same in services/filesystem.capnp.
enum class Kind : uint8_t { kFile, kDirectory, kSymlink };

// What a directory says about one of the things in it.
struct Entry {
  std::string name;
  Inode inode = 0;
  uint64_t size = 0;
  Kind kind = Kind::kFile;

  // Whether this is a program. No read or write bit beside it: isolation here is a process being
  // handed a different root rather than a comparison of who is asking, so a permission bit would
  // describe a question nothing asks. See services/storage.md.
  bool executable = false;

  // Whether this file's bytes have to be produced rather than located -- see Format::fetch. A
  // caller that only reads files never has to know; the library asks so that it knows which of the
  // two ways to fill a page.
  bool compressed = false;

  // When the format says it was last written, in seconds since the epoch, and whether the format
  // says it may not be. Zero and false are what a format that records neither answers, which is
  // "unknown" rather than 1970 -- see the note in services/filesystem.capnp.
  uint64_t modified = 0;
  bool readOnly = false;

  bool directory() const { return kind == Kind::kDirectory; }
  bool symlink() const { return kind == Kind::kSymlink; }
};

// Where a run of a file's bytes lives on the volume.
//
// This is the whole of the contract, and it is enough: given a range of a file to fetch, the
// library asks for the extents covering it, turns them into block reads, and supplies the pages.
// A format whose bytes are not laid out on a volume at all -- a compressed one, a network one --
// would need a second entry point that produces bytes rather than locations, and that is a real
// extension rather than something to design in now.
// How much room a volume has, in the format's own blocks.
//
// **Free blocks is not bytes a caller can write, and on some formats it is not close.** A
// copy-on-write volume spends new blocks for the data, for every pointer node on the path down to
// it, and for a page of the object table -- so writing one byte of an existing file costs more than
// one block. A block a snapshot still points at is not free after the file that used it is deleted,
// either. See services/storage.md.
//
// A number that is right about the wrong question is still worth reporting, because "how full is
// this volume" is a real question and this is the honest answer to it. What it is not is a promise
// about the next write.
struct Space {
  // The format's own block, which is not always the device's.
  uint64_t blockSize = 0;
  uint64_t totalBlocks = 0;
  uint64_t freeBlocks = 0;

  // Objects in use, and zero for a format that does not count them.
  uint64_t files = 0;
};

struct Extent {
  // The device block holding the byte that was asked about, and how many bytes from it are
  // consecutive on the device. Zero length is a hole or the end of the file.
  uint64_t block = 0;
  uint64_t length = 0;
};

class Reader;

// One buffer of a volume's, held for as long as this lives.
//
// Both what a read landed in and what a page of the cache is filled in, which is one class because
// it is one thing: a page-aligned run of memory with a pageset behind it, so that a driver can be
// pointed at it and the kernel can be handed its pages.
//
// Move-only, and giving the buffer back is what its destructor is for: the paths below throw, and a
// read that failed must not leave a mounted volume one buffer poorer.
class Export Held {
public:
  // Written out rather than defaulted, so that every member is set in one place. A defaulted
  // constructor over default member initialisers is the same thing to the compiler and not to the
  // static analyser, which reads it as leaving them untouched.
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

  // Where this process can reach it, and the pages behind it. The second is what goes to a driver
  // and what is supplied to the kernel; the first is for looking at what arrived and for the parts
  // no read covers.
  uint8_t *data() const;
  const base::PagesetRef &pages() const;

private:
  Reader *reader_;
  unsigned pool_;
  size_t index_;
};

// Reading the volume, which is the half of a file system a format does not do.
//
// Several reads of one volume can be in flight, because the block driver underneath runs several
// transfers at once and because the callers here are page faults. A read that finds every buffer
// taken waits for one.
class Export Reader {
public:
  Reader(base::Executor &executor, ChannelHandle volume);
  ~Reader();

  Reader(const Reader &) = delete;
  Reader &operator=(const Reader &) = delete;

  // Asks the volume what it is. False for one that would not answer.
  base::Async<bool> describe();

  uint32_t blockSize() const { return blockSize_; }
  uint64_t blockCount() const { return blockCount_; }

  // Whether the device underneath says it may not be written to. A mount can be read-only for
  // reasons of its own above this -- the system volume is -- but nothing can be writable against
  // it.
  bool readOnly() const { return readOnly_; }

  // How large a buffer is, which is what every loop over a large read is written around.
  size_t bufferSize() const;

  // Reads into a buffer of this reader's and hands it over. A falsy answer is a read that failed;
  // `count` blocks must fit in bufferSize().
  base::Async<Held> read(uint64_t block, uint32_t count);

  // An empty buffer, for a caller that will fill it itself and then hand its pages somewhere.
  //
  // Its own pool, separate from the one read() draws on: filling a page of the cache asks the
  // format where the bytes are, and that read must not be waiting for a buffer the fill is holding.
  base::Async<Held> claim();

  // Reads straight into somebody else's pages, which is what filling the cache does: the driver
  // writes where the data is wanted rather than into a buffer here that would then be copied on.
  base::Async<bool> readInto(uint64_t block, uint32_t count, const base::PagesetRef &into,
                             uint64_t offset);

  // And the other direction, which is what writeback does: the pages the kernel collected go
  // straight to the device rather than through a buffer here. False for a device that says it may
  // not be written to, as well as for a transfer that failed.
  base::Async<bool> writeFrom(uint64_t block, uint32_t count, const base::PagesetRef &from,
                              uint64_t offset);

  // Writes out a buffer of this reader's, which is what a format changing its own metadata does:
  // read a block, alter it, write it back. `count` blocks must fit in bufferSize().
  base::Async<bool> write(uint64_t block, uint32_t count, const Held &held);

  // Waits for everything already written to be on the medium.
  //
  // What makes an ordering promise possible: a device may report a write complete and put the bytes
  // down later, so a format that has to write B strictly after A calls this in between. See
  // services/storage.md.
  //
  // True for a device that has no volatile cache to empty, which is what a driver answering kNoCall
  // means -- there is nothing outstanding, so the promise is already kept. False is a barrier that
  // was asked for and did not happen, and a format that was ordering writes around it has to stop
  // rather than commit.
  base::Async<bool> flush();

  // Fills a run of blocks with zeroes.
  //
  // Which is what a format has to do to space it has just given to a file: the blocks hold whatever
  // was written to them before, and handing them over unread would be handing over somebody else's
  // deleted file. It is also what makes the part of a file past what anything has written read as
  // zeroes, which is what growing one promises.
  base::Async<bool> zero(uint64_t block, uint32_t count);

  // Makes every outstanding and future transfer fail. Used for surprise removal; no writeback is
  // attempted because the medium is already gone.
  void cancel();

  // Everything this holds, out of line so that the header costs its includers nothing but the base
  // library. Named here rather than hidden because the buffer pools are what Held reaches through.
  struct State;

private:
  friend class Held;

  std::unique_ptr<State> state_;

  // One transfer in whichever direction, which the two above are named views of.
  base::Async<bool> transfer(uint64_t block, uint32_t count, const base::PagesetRef &buffer,
                             uint64_t offset, bool writing);

  uint32_t blockSize_ = 0;
  uint64_t blockCount_ = 0;
  bool readOnly_ = false;
};

// What a format has to know how to do.
class Format {
public:
  virtual ~Format() = default;

  // What this format is called, for anything that prints what it mounted.
  virtual const char *name() const = 0;

  // Reads whatever the format keeps at the front of a volume. False for one this cannot read, which
  // is the ordinary answer rather than a failure: it is how a volume is matched to a format.
  virtual base::Async<bool> probe(Reader &reader) = 0;

  // What the volume calls itself, learned while probing. Empty for one that carries no label.
  virtual const std::string &label() const = 0;

  // A stable, format-qualified identity learned while probing. Unlike a label, this is for
  // selecting a volume rather than naming a mount point.
  virtual const std::string &identifier() const = 0;

  // Whether the volume itself refuses to be written to, whatever the device and the mount allow.
  //
  // Asked after probe(), because it is something a format learns by reading the volume. A sealed
  // volume answers true: a digest of a volume that then changed would be a digest of nothing, so
  // the only way for the answer to stay true is for there to be no second answer.
  virtual bool readOnly() const { return false; }

  // The directory a mount produces.
  virtual Inode root() const = 0;

  // Everything in a directory, in the order the format holds it.
  virtual base::Async<bool> list(Reader &reader, Inode directory, std::vector<Entry> &into) = 0;

  // What a symbolic link names. False for anything that is not one, and for a format that cannot
  // hold one -- which is what the default here says, so a format gains links by overriding this and
  // saying Kind::kSymlink in a listing, and by nothing else.
  virtual base::Async<bool> readLink(Reader &reader, Inode link, std::string &into) {
    (void)reader, (void)link, (void)into;
    co_return false;
  }

  // Where the byte at `offset` of a file lives. A length of zero is the end of what this file has
  // there, which is what stops the fetch loop.
  virtual base::Async<Extent> extent(Reader &reader, Inode file, uint64_t offset) = 0;

  // The bytes at a range of a file, for a file whose bytes are not simply somewhere on the volume.
  //
  // The second entry point services/files.md anticipated. `extent` answers with a location, which
  // is the whole of what a format has to say when the bytes on the disk are the bytes of the file;
  // a compressed one has neither the same bytes nor the same number of them, so there is nothing a
  // location could mean. This produces them instead.
  //
  // `into` is `length` bytes and is already zeroed, so a range that runs past the end of the file
  // needs nothing done to it. Only called for a file a listing marked `compressed`.
  virtual base::Async<bool> fetch(Reader &reader, Inode file, uint64_t offset, uint64_t length,
                                  uint8_t *into) {
    (void)reader, (void)file, (void)offset, (void)length, (void)into;
    co_return false;
  }

  // Everything below this line changes the volume. A format that cannot write says so by leaving
  // them refusing, which is what the base implementations do.
  //
  // They are named by parent and name rather than by inode, because what has to change is the entry
  // the *parent* holds: a file's length, its first block and the time it was written are all
  // recorded there, and an inode is not enough to find it. It is also what lets a file that had no
  // blocks at all acquire some -- which for a format whose inode is its first block, as FAT's is,
  // changes what the file is called.

  // Makes sure the volume has somewhere for the bytes at [offset, offset + length) of a file to go,
  // finding room for them if it does not.
  //
  // Asked before a write is allowed rather than at writeback, which is the whole reason it exists:
  // discovering there was nowhere to put the bytes once they had already been written is the
  // failure this avoids. `into` receives what the file's entry says afterwards.
  virtual base::Async<bool> allocate(Reader &reader, Inode directory, const std::string &name,
                                     uint64_t offset, uint64_t length, uint64_t modified,
                                     Entry &into) {
    (void)reader, (void)directory, (void)name, (void)offset, (void)length, (void)modified,
        (void)into;
    co_return false;
  }

  // Sets a file's length, finding room for it or giving room back. `into` receives what its entry
  // says afterwards.
  virtual base::Async<bool> truncate(Reader &reader, Inode directory, const std::string &name,
                                     uint64_t size, uint64_t modified, Entry &into) {
    (void)reader, (void)directory, (void)name, (void)size, (void)modified, (void)into;
    co_return false;
  }

  // Changes only the time in a name's entry. Kept separate from truncate so that directories and
  // symbolic links can be timestamped without pretending they have a file length to change.
  virtual base::Async<bool> setModified(Reader &reader, Inode directory, const std::string &name,
                                        uint64_t modified, Entry &into) {
    (void)reader, (void)directory, (void)name, (void)modified, (void)into;
    co_return false;
  }

  // Puts a new name in a directory. False for a name that already exists, one this format cannot
  // hold, or a volume with no room for it.
  virtual base::Async<bool> create(Reader &reader, Inode directory, const std::string &name,
                                   bool isDirectory, uint64_t modified, Entry &into) {
    (void)reader, (void)directory, (void)name, (void)isDirectory, (void)modified, (void)into;
    co_return false;
  }

  // Takes one out, and gives back whatever it occupied. A directory that still holds something is
  // refused rather than emptied.
  virtual base::Async<bool> remove(Reader &reader, Inode directory, const std::string &name) {
    (void)reader, (void)directory, (void)name;
    co_return false;
  }

  // What was just written to a file, before it goes to the volume.
  //
  // A format that records nothing about the bytes themselves ignores this, which is what the
  // default does and what FAT wants. A format whose pointers carry the checksum of what they point
  // at cannot: the library is what moves the bytes, so the format would otherwise be recording a
  // hash of something it never saw. This is the one place a format is told about contents, and it
  // is told rather than asked -- it still does not decide where they go or when they are written.
  //
  // `offset` is where in the file they belong, `bytes` is what is about to be written and stays
  // valid only for the call, and `length` is a whole number of the format's own blocks.
  virtual base::Async<bool> wrote(Reader &reader, Inode file, uint64_t offset, const uint8_t *bytes,
                                  uint64_t length) {
    (void)reader, (void)file, (void)offset, (void)bytes, (void)length;
    co_return true;
  }

  // Keeps the volume as it is now, under a name.
  //
  // Instant, and not because it is deferred: a format that never overwrites already has every block
  // of the current state on the disk, so keeping it is keeping a root -- a name and the header that
  // names the tree. There is nothing to copy. A format that overwrites cannot do this at all, which
  // is what the refusing default says.
  //
  // What it costs is on the other side. A block a later write stops using may still be the
  // snapshot's, so the space cannot be given back one transaction at a time any more; see
  // `forgetSnapshot` and services/storage.md.
  virtual base::Async<bool> snapshot(Reader &reader, const std::string &name, uint64_t when) {
    (void)reader, (void)name, (void)when;
    co_return false;
  }

  // Every snapshot this volume holds, oldest first.
  virtual base::Async<bool> listSnapshots(Reader &reader, std::vector<std::string> &into) {
    (void)reader, (void)into;
    co_return true;
  }

  // Drops one, and takes back whatever nothing else is still using.
  //
  // Which is the expensive half and is meant to be: what a block is still needed by is any live
  // root, and working that out is a walk of all of them. It is why taking a snapshot and living
  // with one cost nothing.
  virtual base::Async<bool> forgetSnapshot(Reader &reader, const std::string &name) {
    (void)reader, (void)name;
    co_return false;
  }

  // Puts everything this transaction changed on the volume, and does not answer until it is there.
  //
  // Called at the flush points the library already has -- File.flush, the timer, and a resize -- so
  // a format that writes as it goes has nothing to do here. One that does not, because it never
  // overwrites and so has to publish a whole new tree at once, does all of its writing here. See
  // services/storage.md.
  // How much room the volume has. False is a format that cannot say, which is a real answer rather
  // than a failure: an archive already in memory has no free space and no way to have any.
  //
  // Asked rather than kept, because on some formats it costs a scan -- which is why mounting does
  // not ask and only df does.
  virtual base::Async<bool> space(Reader &reader, Space &into) {
    (void)reader, (void)into;
    co_return false;
  }

  virtual base::Async<bool> commit(Reader &reader) {
    (void)reader;
    co_return true;
  }

  // Gives one of them a different name, within the one directory. What it names is unchanged --
  // same blocks, same length, same time -- so this is the entry being rewritten and nothing else.
  virtual base::Async<bool> rename(Reader &reader, Inode directory, const std::string &name,
                                   const std::string &to, Entry &into) {
    (void)reader, (void)directory, (void)name, (void)to, (void)into;
    co_return false;
  }
};
} // namespace desktop::filesystem
