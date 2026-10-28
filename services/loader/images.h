/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Image bases
 *   Desktop Loader
 **********************************************************/
#pragma once
#include <base/pageset.h>
#include <map>
#include <memory>
#include <stddef.h>
#include <stdint.h>
#include <utility>
#include <vector>

namespace desktop::loader {

class ImageRegistry;

// One file the Loader has given a base, which every process that loads the file places it at for as
// long as this lasts. See library/address-randomization-proposal.md.
//
// Shared by the objects placed from the file, so it lasts as long as a process holds one, and
// longer for a sealed file, which the registry keeps.
struct Image {
  Image(ImageRegistry &registry, uint64_t file, size_t offset, uintptr_t base, size_t span)
      : registry(registry), file(file), offset(offset), base(base), span(span) {}
  ~Image();

  Image(const Image &) = delete;
  Image &operator=(const Image &) = delete;

  ImageRegistry &registry;

  // The file: its pageset's object ID, which no other object is ever given, and where in that
  // pageset it starts, since the boot archive holds every file in one pageset.
  uint64_t file;
  size_t offset;

  // Where every process places it, and the size of its reservation.
  uintptr_t base;
  size_t span;
};

// The files the Loader has given bases, and the windows of the address space it gives them from.
//
// A window is a gigabyte, at least, at a random boundary in the half of the address space the
// kernel's automatic placement leaves alone (kUserImageStart). Each file gets a random page in a
// window where it fits with a guard page on either side, chosen independently of every other file,
// so one address learned in one file says nothing about where another is beyond its window.
//
// Bases are the same in every process, so a range given out here is taken in no process except by
// the image it was given to. A process can still reserve one explicitly, and the Loader then places
// that file elsewhere for that process alone.
class ImageRegistry {
public:
  // `randomized` is false for the boot option aslr=0, which takes windows and offsets in order.
  explicit ImageRegistry(bool randomized) : randomized_(randomized) {}

  // The image for a file, given a base if the Loader holds none: `pages` and `offset` say which
  // file, `span` is its reservation's size and `sealed` whether the file can never change, in which
  // case the image is kept after its last process ends. Null if no window has room, which leaves
  // the caller to place the object for its process alone.
  std::shared_ptr<Image> enter(desktop::base::PagesetRef pages, size_t offset, size_t span,
                               bool sealed);

private:
  friend struct Image;

  // A window, and the ranges given out in it, start to limit.
  struct Window {
    uintptr_t start;
    uintptr_t limit;
  };

  // The lowest address of `size` bytes with a guard page on either side free in `window`, at or
  // after `from`, or zero.
  uintptr_t firstFree(const Window &window, uintptr_t from, size_t size) const;

  // Whether [start, start + size) and a guard page on either side are free.
  bool free(uintptr_t start, size_t size) const;

  // A base for `size` bytes, from an existing window or a new one, or zero.
  uintptr_t place(size_t size);

  // A window that holds at least `size` bytes, added to windows_, or null.
  const Window *open(size_t size);

  // A random number, or the next in a fixed sequence if the kernel's generator is not seeded.
  uint64_t random();

  // Called by ~Image: the range goes back to its window.
  void release(const Image &image);

  bool randomized_;
  bool warned_ = false;
  std::vector<Window> windows_;

  // Every range given out, by start, to its limit.
  std::map<uintptr_t, uintptr_t> taken_;

  // Every image that exists, by file, and the sealed ones kept whether or not a process holds them.
  std::map<std::pair<uint64_t, size_t>, std::weak_ptr<Image>> images_;
  std::vector<std::shared_ptr<Image>> kept_;
};
} // namespace desktop::loader
