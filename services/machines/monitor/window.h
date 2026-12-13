/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The window Linux maps the host's files into
 *   Desktop Machines Service
 **********************************************************/
#pragma once
#include "state.h"
#include <base/system/handle.h>
#include <base/system/systemcall.h>
#include <bitset>
#include <functional>
#include <mutex>
#include <stdint.h>
#include <unordered_map>
#include <vector>

namespace desktop::machines::monitor {

// Guest physical addresses past the memory and the system image where Linux maps files in shared
// folders, as virtio-fs's DAX window: FUSE_SETUPMAPPING shows 2 MiB of a file at an offset in it,
// and Linux reads, writes and runs the file there as it does its own memory, in the host's cache of
// the file and not a copy. The file server maps and unmaps on its thread, and the processors'
// threads take the faults the guest meets in the window. See services/machines.md#mapped-files.
class Window {
public:
  // What Linux maps at a time, and the window's offsets and lengths are multiples of.
  static constexpr uint64_t kRange = uint64_t{2} << 20;

  // A file a node names, opened for the window: the descriptor, and the pages its `pages` hook
  // gives, in which the file starts at `base`.
  struct Source {
    int descriptor = -1;
    PagesetHandle pages;
    uint64_t base = 0;
    bool write = false;
  };

  // `guest` is the guest's physical address space, and [address, address + size) the window in it,
  // a multiple of kRange from a multiple of kRange.
  Window(VmarHandle guest, uint64_t address, uint64_t size);
  ~Window();
  Window(const Window &) = delete;
  Window &operator=(const Window &) = delete;

  // Makes the page the window shows where a file's are not. False if it cannot, and then there is
  // no window.
  bool start();

  uint64_t address() const { return address_; }
  uint64_t size() const { return size_; }
  bool contains(uint64_t address) const { return address - address_ < size_; }

  // Whether the window holds the file `node` names open, to write too where `write` says; and its
  // descriptor, -1 if it holds none.
  bool holds(uint64_t node, bool write);
  int descriptor(uint64_t node);

  // Whether a range shows `node`'s file to write.
  bool writing(uint64_t node);

  // Takes `source` as `node`'s file, closing the one it held before. A range that showed that one
  // shows the same pages until it is mapped again.
  void hold(uint64_t node, Source source);

  // Shows `size` bytes of `node`'s file from `offset` at `at` in the window, to write too where
  // `write` says, in place of what was there. 0, or a negative errno for Linux.
  int map(uint64_t node, uint64_t offset, uint64_t at, uint64_t size, bool write);

  // Shows nothing at [at, at + size), and closes the files no range shows. 0, or -EINVAL.
  int unmap(uint64_t at, uint64_t size);

  // Shows nothing anywhere, and closes every file.
  void clear();

  // The ranges and which files they show into a saved guest's record, and back into a window made
  // as this one was, which shows nothing yet: `open` opens a node's file again, to write too where
  // it says, false if it cannot. Pages are shown as Linux touches them, and a range whose file
  // cannot be opened again is one whose file has gone. load is false if the record does not fit.
  void save(Saved &saved);
  bool load(Loaded &loaded, const std::function<bool(uint64_t node, bool write, Source &)> &open);

  // Whether the window shows its own page anywhere in place of a file's, and stops showing it
  // there, now that Linux has been told the files' lengths: their pages are shown again once Linux
  // touches them.
  bool scratched();
  void unscratch();

  // What a processor's thread is to do about an access the guest could not make at `address`,
  // which failed with `error`.
  enum class Fault {
    // Run the instruction again: the page is shown now.
    kAgain,
    // The file's volume is full. Run the instruction again later.
    kFull,
    // Not the window's to answer: an address where Linux mapped nothing.
    kNotMapped,
  };
  Fault fault(uint64_t address, SystemCallError error);

private:
  static constexpr uint64_t kPagesPerRange = kRange / 4096;

  struct Range {
    // The node whose file the range shows, zero for none, from `offset` in the file for `size`
    // bytes.
    uint64_t node = 0;
    uint64_t offset = 0;
    uint64_t size = 0;
    bool write = false;

    // The pages mapped, and those of them that are the window's own page.
    std::bitset<kPagesPerRange> shown;
    std::bitset<kPagesPerRange> scratch;
  };

  struct Held {
    Source source;
    // How many ranges show it, and of those how many to write.
    unsigned ranges = 0;
    unsigned writing = 0;
  };

  // Maps the range's pages from `first`, which is not shown, up to the next that is or the end of
  // the file's pages: kOutOfBounds if `first` is past it, or why vmarMap failed. Under lock_.
  SystemCallError show(size_t index, size_t first);

  // Shows the window's own page at the range's page `page` in place of whatever was there, and
  // says whether it could. Under lock_.
  bool scratch(size_t index, size_t page);

  // Unmaps a range whole, and lets go of its file. Under lock_.
  void empty(size_t index);

  static void close(Source &source);

  std::mutex lock_;
  VmarHandle guest_;
  uint64_t address_;
  uint64_t size_;
  std::vector<Range> ranges_;
  std::unordered_map<uint64_t, Held> held_;
  PagesetHandle scratch_;
  bool scratched_ = false;
};
} // namespace desktop::machines::monitor
