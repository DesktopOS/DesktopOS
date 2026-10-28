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
#include <base/vmar.h>
#include <map>
#include <memory>
#include <stddef.h>
#include <stdint.h>
#include <utility>
#include <vector>

namespace desktop::loader {

class ImageRegistry;

// One file the Loader has given a base, which every process that loads the file places it at for as
// long as this lasts. See library/address-randomization.md.
//
// Shared by the objects placed from the file, so it lasts as long as a process holds one, and
// longer for a sealed file, which the registry keeps.
struct Image {
  Image(ImageRegistry &registry, uint64_t file, size_t offset, uintptr_t base, size_t span,
        bool sealed)
      : registry(registry), file(file), offset(offset), base(base), span(span), sealed(sealed) {}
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

  // Whether the file can never change, so the registry keeps the image after its last process.
  bool sealed;

  // One of the file's writable segments relocated at this base: its reference copy, which every
  // process maps copy-on-write in place of a copy of its own. Only the pages holding file content
  // are here; the rest of the segment is zero-filled memory each process has to itself.
  struct Segment {
    // The segment's first page and the end of the pages holding file content.
    uintptr_t start = 0;
    uintptr_t fileLimit = 0;

    // Those pages, which nothing writes once the segment is complete, and the Loader's read-only
    // view of them, which later placements compare their own values with. Both empty for a
    // segment with no file content.
    desktop::base::Pageset pages;
    desktop::base::Vmar view;
  };

  // The file's writable segments in program header order, relocated as the first process to place
  // the file at this base bound them, and whether they are complete. A placement that fails before
  // completing them leaves them to the next.
  std::vector<Segment> segments;
  bool relocated = false;
};

// A program's graph as the Loader built it once: its objects' files in initialization order, and
// what each object's writable segments differ from their files' reference copies in. The same
// files at the same bases bind the same way every time, so a later launch of the graph maps these
// rather than binding anything. See library/address-randomization.md#the-graph-cache.
struct Graph {
  // One writable segment's pages that differ, as Span::differs has them, and those pages, which
  // nothing writes once the graph is made. Empty when it differs in none.
  struct Segment {
    std::vector<bool> differs;
    desktop::base::Pageset pages;
  };

  // Each object's image, which this keeps, and its segments in Image::segments order.
  std::vector<std::shared_ptr<Image>> images;
  std::vector<std::vector<Segment>> objects;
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

  // The graph made of these images in this order, if the Loader has built it and still has it.
  std::shared_ptr<Graph> findGraph(const std::vector<const Image *> &images);

  // Remembers a graph for later launches of the same one: kept while a process holds it, and
  // after for a graph of sealed files only.
  void addGraph(const std::shared_ptr<Graph> &graph);

  // Lets go of the sealed graphs and images no process holds, with their reference copies and
  // differing pages, under memory pressure. Returns how many images went. A file placed again gets
  // a new base.
  size_t trim();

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

  // Every graph that exists, by its images, and the sealed ones kept whether or not a process holds
  // them. A graph keeps its images, so while one can be locked its key names those images.
  std::map<std::vector<const Image *>, std::weak_ptr<Graph>> graphs_;
  std::vector<std::shared_ptr<Graph>> keptGraphs_;
};
} // namespace desktop::loader
