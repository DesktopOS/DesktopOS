/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a copy or a drag holds, as the compositor keeps it
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <base/log.h>
#include <base/pageset.h>
#include <base/process.h>
#include <base/vmar.h>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <window/clipboard.h>

namespace desktop::compositor {

// One copy's or drag's formats and their bytes, as the compositor holds them: made once, from bytes
// a client sent in a message or a pageset, and never changed after, so what was checked is what is
// read. Up to window::kInlineClipboardBytes in the compositor's memory; more in an anonymous
// pageset of its own, charged to the program that wrote it while that runs, which the kernel can
// compress while nothing reads it. See services/windows.md, Clipboard.
//
// What makes, reads, copies or compares the bytes takes time by how many there are, so the
// compositor does it on a worker for a clip past the inline bound. Any thread may, since a clip
// never changes.
class Clip {
public:
  // A format's name and where its bytes are among the clip's, which lie end to end in the order
  // the formats were given.
  struct Format {
    std::string name;
    uint64_t offset = 0;
    uint64_t size = 0;
  };

  // A clip of `formats`, whose offsets are set here, `fill` writing their bytes, end to end, into
  // the memory it is given. Its pageset, where it needs one, is charged to `payer` when that
  // runs. Null when the memory cannot be had or `fill` fails.
  static std::shared_ptr<const Clip> make(std::vector<Format> formats,
                                          const std::function<bool(uint8_t *)> &fill,
                                          const base::Process *payer) {
    auto clip = std::make_shared<Clip>();
    uint64_t total = 0;
    for (auto &format : formats) {
      format.offset = total;
      total += format.size;
    }
    clip->formats_ = std::move(formats);
    clip->bytes_ = total;
    if (!clip->large()) {
      clip->held_.resize(total);
      if (total && !fill(reinterpret_cast<uint8_t *>(clip->held_.data()))) {
        return nullptr;
      }
      return clip;
    }
    try {
      clip->pages_ = base::Pageset::create(total);
      clip->pages_.alloc(0, total);
      if (payer && payer->valid()) {
        clip->pages_.chargeIfRunning(payer->handle());
      }
      auto mapped = map(clip->pages_, total, MemoryPermissions::kReadWrite);
      if (!mapped.at || !fill(mapped.at)) {
        return nullptr;
      }
    } catch (const std::exception &thrown) {
      base::logWarning("A copy of %llu bytes could not be held: %s.",
                       static_cast<unsigned long long>(total), thrown.what());
      return nullptr;
    }
    return clip;
  }

  const std::vector<Format> &formats() const { return formats_; }

  // Every format's bytes together, and whether they are past the inline bound.
  uint64_t bytes() const { return bytes_; }
  bool large() const { return bytes_ > window::kInlineClipboardBytes; }

  // The format named `name`, or null.
  const Format *find(std::string_view name) const {
    for (const auto &format : formats_) {
      if (format.name == name) {
        return &format;
      }
    }
    return nullptr;
  }

  // Calls `use` with every byte, end to end, mapped for the call where they are in a pageset.
  // False, without calling it, when they cannot be mapped.
  bool view(const std::function<void(std::string_view)> &use) const {
    if (!pages_.valid()) {
      use(held_);
      return true;
    }
    auto mapped = map(pages_, bytes_, MemoryPermissions::kRead);
    if (!mapped.at) {
      return false;
    }
    use(std::string_view(reinterpret_cast<const char *>(mapped.at), bytes_));
    return true;
  }

  // `format`'s bytes, copied, or nothing when they cannot be mapped.
  bool read(const Format &format, std::string &into) const {
    return view([&](std::string_view bytes) { into = bytes.substr(format.offset, format.size); });
  }

  // A new pageset holding `size` bytes from `offset`, charged to `payer` when that runs, for a
  // reader to hold alone; invalid when it cannot be made.
  base::Pageset copy(uint64_t offset, uint64_t size, const base::Process *payer) const {
    if (!size || (offset > bytes_) || (size > bytes_ - offset)) {
      return {};
    }
    try {
      auto pages = base::Pageset::create(size);
      pages.alloc(0, size);
      auto into = map(pages, size, MemoryPermissions::kReadWrite);
      if (!into.at || !view([&](std::string_view bytes) {
            std::memcpy(into.at, bytes.data() + offset, size);
          })) {
        return {};
      }
      if (payer && payer->valid()) {
        pages.chargeIfRunning(payer->handle());
      }
      return pages;
    } catch (const std::exception &thrown) {
      base::logWarning("A copy of %llu bytes could not be made for a reader: %s.",
                       static_cast<unsigned long long>(size), thrown.what());
      return {};
    }
  }

  // Whether `other` holds formats of the same names and sizes, in the same order, without comparing
  // their bytes; and whether it holds the same bytes too.
  bool alike(const Clip &other) const {
    return std::ranges::equal(formats_, other.formats_, [](const auto &mine, const auto &theirs) {
      return (mine.name == theirs.name) && (mine.size == theirs.size);
    });
  }
  bool same(const Clip &other) const {
    if (!alike(other)) {
      return false;
    }
    auto equal = false;
    (void)view([&](std::string_view mine) {
      (void)other.view([&](std::string_view theirs) { equal = mine == theirs; });
    });
    return equal;
  }

  // A pageset mapped for as long as this lives.
  struct Mapped {
    base::Vmar vmar;
    uint8_t *at = nullptr;
  };

  // Maps `size` bytes of `pages`, or gives null `at`.
  static Mapped map(base::PagesetRef pages, uint64_t size, MemoryPermissions permissions) {
    Mapped mapped;
    try {
      mapped.vmar = base::Vmar::reserve(kCurrentAddressSpace, size);
      mapped.at = reinterpret_cast<uint8_t *>(mapped.vmar.map(
          pages, size, permissions, MemoryCache::kWriteBack, 0, mapped.vmar.start()));
    } catch (const std::exception &thrown) {
      base::logWarning("Clipboard memory could not be mapped: %s.", thrown.what());
      mapped.at = nullptr;
    }
    return mapped;
  }

private:
  std::vector<Format> formats_;
  uint64_t bytes_ = 0;

  // The bytes, where they fit window::kInlineClipboardBytes, or the pageset holding them.
  std::string held_;
  base::Pageset pages_;
};
} // namespace desktop::compositor
