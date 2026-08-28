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

// What a directory says about one of the things in it.
struct Entry {
  std::string name;
  Inode inode = 0;
  uint64_t size = 0;
  bool directory = false;

  // When the format says it was last written, in seconds since the epoch, and whether the format
  // says it may not be. Zero and false are what a format that records neither answers, which is
  // "unknown" rather than 1970 -- see the note in services/filesystem/filesystem.capnp.
  uint64_t modified = 0;
  bool readOnly = false;
};

// Where a run of a file's bytes lives on the volume.
//
// This is the whole of the contract, and it is enough: given a range of a file to fetch, the
// library asks for the extents covering it, turns them into block reads, and supplies the pages.
// A format whose bytes are not laid out on a volume at all -- a compressed one, a network one --
// would need a second entry point that produces bytes rather than locations, and that is a real
// extension rather than something to design in now.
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
class Held {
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
class Reader {
public:
  Reader(base::Executor &executor, ChannelHandle volume);
  ~Reader();

  Reader(const Reader &) = delete;
  Reader &operator=(const Reader &) = delete;

  // Asks the volume what it is. False for one that would not answer.
  base::Async<bool> describe();

  uint32_t blockSize() const { return blockSize_; }
  uint64_t blockCount() const { return blockCount_; }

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

  // Everything this holds, out of line so that the header costs its includers nothing but the base
  // library. Named here rather than hidden because the buffer pools are what Held reaches through.
  struct State;

private:
  friend class Held;

  std::unique_ptr<State> state_;

  uint32_t blockSize_ = 0;
  uint64_t blockCount_ = 0;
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

  // The directory a mount produces.
  virtual Inode root() const = 0;

  // Everything in a directory, in the order the format holds it.
  virtual base::Async<bool> list(Reader &reader, Inode directory, std::vector<Entry> &into) = 0;

  // Where the byte at `offset` of a file lives. A length of zero is the end of what this file has
  // there, which is what stops the fetch loop.
  virtual base::Async<Extent> extent(Reader &reader, Inode file, uint64_t offset) = 0;
};
} // namespace desktop::filesystem
