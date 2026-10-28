/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Image bases
 *   Desktop Loader
 **********************************************************/
#include "images.h"

#include <algorithm>
#include <base/handle.h>
#include <base/log.h>
#include <base/system/random.h>
#include <base/system/vmar.h>
#include <chrono>
#include <iterator>

namespace desktop::loader {
namespace {
constexpr size_t kPage = 0x1000;

// The room left unmapped on either side of an image, so running off one end faults rather than
// reaching another.
constexpr size_t kGuard = kPage;

// The smallest window. A gigabyte holds every library the system has, and its directory pages are
// all a process needs to reach any of them; a larger image gets a window of its own size.
constexpr size_t kWindowSize = size_t{1} << 30;

size_t alignUp(size_t value, size_t alignment) {
  return (value + alignment - 1) & ~(alignment - 1);
}
} // namespace

Image::~Image() { registry.release(*this); }

std::shared_ptr<Image> ImageRegistry::enter(desktop::base::PagesetRef pages, size_t offset,
                                            size_t span, bool sealed) {
  desktop::ObjectInfo info{};
  if (desktop::base::objectInfo(pages.handle(), &info) != SystemCallError::kSuccess) {
    return nullptr;
  }

  auto key = std::make_pair(info.id, offset);
  if (auto found = images_.find(key); found != images_.end()) {
    if (auto image = found->second.lock()) {
      // The same file has the same span; anything else is not the file the image was made for.
      return (image->span == span) ? image : nullptr;
    }
  }

  auto base = place(span);
  if (!base) {
    desktop::base::logInfo("No window has room for an image of %zu bytes.", span);
    return nullptr;
  }

  auto image = std::make_shared<Image>(*this, info.id, offset, base, span, sealed);
  taken_[base] = base + span;
  images_[key] = image;
  if (sealed) {
    kept_.push_back(image);
  }

  return image;
}

std::shared_ptr<Graph> ImageRegistry::findGraph(const std::vector<const Image *> &images) {
  auto found = graphs_.find(images);
  if (found == graphs_.end()) {
    return nullptr;
  }

  auto graph = found->second.lock();
  if (!graph) {
    graphs_.erase(found);
  }
  return graph;
}

void ImageRegistry::addGraph(const std::shared_ptr<Graph> &graph) {
  std::vector<const Image *> key;
  auto sealed = true;
  for (const auto &image : graph->images) {
    key.push_back(image.get());
    sealed = sealed && image->sealed;
  }

  std::erase_if(graphs_, [](const auto &entry) { return entry.second.expired(); });
  graphs_[key] = graph;
  if (sealed) {
    keptGraphs_.push_back(graph);
  }
}

size_t ImageRegistry::trim() {
  // Graphs first, since each keeps its images.
  std::erase_if(keptGraphs_,
                [](const std::shared_ptr<Graph> &graph) { return graph.use_count() == 1; });
  std::erase_if(graphs_, [](const auto &entry) { return entry.second.expired(); });

  auto before = kept_.size();
  std::erase_if(kept_, [](const std::shared_ptr<Image> &image) { return image.use_count() == 1; });
  return before - kept_.size();
}

bool ImageRegistry::free(uintptr_t start, size_t size) const {
  auto low = start - kGuard;
  auto high = start + size + kGuard;

  auto next = taken_.lower_bound(low);
  if ((next != taken_.end()) && (next->first < high)) {
    return false;
  }

  return (next == taken_.begin()) || (std::prev(next)->second <= low);
}

uintptr_t ImageRegistry::firstFree(const Window &window, uintptr_t from, size_t size) const {
  for (auto candidate = from; candidate + size + kGuard <= window.limit;) {
    auto low = candidate - kGuard;
    auto high = candidate + size + kGuard;

    auto next = taken_.lower_bound(low);
    if ((next != taken_.begin()) && (std::prev(next)->second > low)) {
      candidate = std::prev(next)->second + kGuard;
    } else if ((next != taken_.end()) && (next->first < high)) {
      candidate = next->second + kGuard;
    } else {
      return candidate;
    }
  }

  return 0;
}

uintptr_t ImageRegistry::place(size_t size) {
  auto placeIn = [&](const Window &window) -> uintptr_t {
    if (size + 2 * kGuard > window.limit - window.start) {
      return 0;
    }

    auto lowest = window.start + kGuard;
    if (!randomized_) {
      return firstFree(window, lowest, size);
    }

    // Random pages until one is free, which in a mostly empty window is the first. A crowded window
    // takes the first free page after a random one, and then the first anywhere in it.
    auto choices = (window.limit - window.start - size - 2 * kGuard) / kPage + 1;
    uintptr_t candidate = lowest;
    for (int attempt = 0; attempt < 16; ++attempt) {
      candidate = lowest + (random() % choices) * kPage;
      if (free(candidate, size)) {
        return candidate;
      }
    }

    auto found = firstFree(window, candidate, size);
    return found ? found : firstFree(window, lowest, size);
  };

  for (const auto &window : windows_) {
    if (auto base = placeIn(window)) {
      return base;
    }
  }

  auto *window = open(size);
  return window ? placeIn(*window) : 0;
}

const ImageRegistry::Window *ImageRegistry::open(size_t size) {
  auto extent = std::max(kWindowSize, alignUp(size + 2 * kGuard, kWindowSize));
  if (extent > kUserImageLimit - kUserImageStart) {
    return nullptr;
  }

  auto overlaps = [&](uintptr_t start) {
    return std::any_of(windows_.begin(), windows_.end(), [&](const Window &window) {
      return (start < window.limit) && (window.start < start + extent);
    });
  };

  auto opened = [&](uintptr_t start) {
    windows_.push_back({start, start + extent});
    desktop::base::logDebug("Images are placed in a window at %llx, %zu bytes.",
                            static_cast<unsigned long long>(start), extent);
    return &windows_.back();
  };

  auto choices = (kUserImageLimit - kUserImageStart - extent) / kWindowSize + 1;
  if (randomized_) {
    for (int attempt = 0; attempt < 64; ++attempt) {
      auto start = kUserImageStart + (random() % choices) * kWindowSize;
      if (!overlaps(start)) {
        return opened(start);
      }
    }
  }

  for (uintptr_t index = 0; index < choices; ++index) {
    auto start = kUserImageStart + index * kWindowSize;
    if (!overlaps(start)) {
      return opened(start);
    }
  }

  return nullptr;
}

uint64_t ImageRegistry::random() {
  uint64_t value = 0;
  if (desktop::base::randomRead(&value, sizeof(value), 0) == SystemCallError::kSuccess) {
    return value;
  }

  // Without a seed the generator answers nothing, and the clock is all that is left. Said once, so
  // a machine that boots this way says why its layout repeats.
  if (!warned_) {
    desktop::base::logWarning("The random generator is not seeded, so where programs and "
                              "libraries are placed is predictable.");
    warned_ = true;
  }

  auto now = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
  return now * 0x9e3779b97f4a7c15;
}

void ImageRegistry::release(const Image &image) {
  taken_.erase(image.base);

  auto found = images_.find(std::make_pair(image.file, image.offset));
  if ((found != images_.end()) && found->second.expired()) {
    images_.erase(found);
  }
}
} // namespace desktop::loader
