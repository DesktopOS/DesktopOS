/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The clipboard's history
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <window/clipboard.h>

namespace desktop::compositor {

// What a person is shown of a copy, made once as it is copied: its kind, a line of its text, and
// for an image its size in pixels and for files how many. Made from at most the first bytes of
// each format, decoding nothing: an image's size is read from its header alone. See
// services/windows.md, Clipboard history.
struct ClipboardSummary {
  enum class Kind : uint8_t { kText, kImage, kFiles, kOther, kSecret };
  Kind kind = Kind::kOther;

  // A text's start on one line, every run of white space one space and control characters left
  // out; a file list's first file's name; an image's format, as "png"; otherwise the first
  // format's name. At most kText bytes, cut at a whole character. Empty for a secret.
  std::string text;
  static constexpr size_t kText = 256;

  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t count = 0;

  bool operator==(const ClipboardSummary &) const = default;
};

namespace summary {
inline uint32_t big32(std::string_view bytes, size_t at) {
  return (static_cast<uint32_t>(static_cast<uint8_t>(bytes[at])) << 24) |
         (static_cast<uint32_t>(static_cast<uint8_t>(bytes[at + 1])) << 16) |
         (static_cast<uint32_t>(static_cast<uint8_t>(bytes[at + 2])) << 8) |
         static_cast<uint32_t>(static_cast<uint8_t>(bytes[at + 3]));
}
inline uint32_t big16(std::string_view bytes, size_t at) {
  return (static_cast<uint32_t>(static_cast<uint8_t>(bytes[at])) << 8) |
         static_cast<uint32_t>(static_cast<uint8_t>(bytes[at + 1]));
}
inline uint32_t little16(std::string_view bytes, size_t at) {
  return static_cast<uint32_t>(static_cast<uint8_t>(bytes[at])) |
         (static_cast<uint32_t>(static_cast<uint8_t>(bytes[at + 1])) << 8);
}
inline uint32_t little32(std::string_view bytes, size_t at) {
  return little16(bytes, at) | (little16(bytes, at + 2) << 16);
}

// An image's size in pixels from its header, or zeroes: PNG's IHDR, the first JPEG frame header
// within the first 64 KB, GIF's screen and BMP's information header.
inline std::pair<uint32_t, uint32_t> imageSize(std::string_view bytes) {
  if (bytes.size() >= 24 && bytes.starts_with(std::string_view("\x89PNG\r\n\x1a\n", 8)) &&
      bytes.substr(12, 4) == "IHDR") {
    return {big32(bytes, 16), big32(bytes, 20)};
  }
  if (bytes.size() >= 10 && (bytes.starts_with("GIF87a") || bytes.starts_with("GIF89a"))) {
    return {little16(bytes, 6), little16(bytes, 8)};
  }
  if (bytes.size() >= 26 && bytes.starts_with("BM")) {
    auto height = static_cast<int32_t>(little32(bytes, 22));
    return {little32(bytes, 18), static_cast<uint32_t>(height < 0 ? -int64_t{height} : height)};
  }
  if (bytes.size() >= 4 && static_cast<uint8_t>(bytes[0]) == 0xff &&
      static_cast<uint8_t>(bytes[1]) == 0xd8) {
    auto limit = std::min<size_t>(bytes.size(), 64 * 1024);
    for (size_t at = 2; at + 9 <= limit;) {
      if (static_cast<uint8_t>(bytes[at]) != 0xff) {
        break;
      }
      auto marker = static_cast<uint8_t>(bytes[at + 1]);
      auto length = big16(bytes, at + 2);
      // Start of frame: any of 0xc0 to 0xcf but the Huffman, arithmetic and JPEG-LS tables.
      if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc) {
        return {big16(bytes, at + 7), big16(bytes, at + 5)};
      }
      if (length < 2) {
        break;
      }
      at += 2 + length;
    }
  }
  return {0, 0};
}

// Up to `limit` bytes of `text` on one line, white space runs as one space and control characters
// left out, cut at a whole character.
inline std::string line(std::string_view text, size_t limit) {
  std::string out;
  bool space = false;
  for (size_t at = 0; at < text.size() && out.size() < limit; ++at) {
    auto c = static_cast<unsigned char>(text[at]);
    if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
      space = !out.empty();
      continue;
    }
    if (c < 0x20 || c == 0x7f) {
      continue;
    }
    if (space) {
      out += ' ';
      space = false;
    }
    out += static_cast<char>(c);
  }
  if (out.size() > limit) {
    out.resize(limit);
  }
  // Back to the start of a character the cut split.
  if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80)) {
    auto end = out.size();
    auto start = end;
    while (start > 0 && (static_cast<unsigned char>(out[start - 1]) & 0xc0) == 0x80) {
      --start;
    }
    if (start > 0) {
      auto lead = static_cast<unsigned char>(out[start - 1]);
      size_t length = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
      if (end - (start - 1) < length) {
        out.resize(start - 1);
      }
    }
  }
  return out;
}
} // namespace summary

// What `formats`, each a name and its bytes, are shown as; a `secret` shows nothing.
inline ClipboardSummary
summarize(std::span<const std::pair<std::string_view, std::string_view>> formats, bool secret) {
  ClipboardSummary result;
  if (secret) {
    result.kind = ClipboardSummary::Kind::kSecret;
    return result;
  }
  auto find = [&](auto predicate) -> const std::pair<std::string_view, std::string_view> * {
    auto found =
        std::ranges::find_if(formats, [&](const auto &format) { return predicate(format.first); });
    return found == formats.end() ? nullptr : &*found;
  };
  if (const auto *files =
          find([](std::string_view name) { return name == window::kClipboardFiles; })) {
    if (auto listed = window::parseClipboardFiles(files->second)) {
      result.kind = ClipboardSummary::Kind::kFiles;
      result.count = static_cast<uint32_t>(listed->paths.size());
      const auto &first = listed->paths.front();
      result.text = summary::line(first.substr(first.rfind('/') + 1), ClipboardSummary::kText);
      return result;
    }
  }
  if (const auto *text =
          find([](std::string_view name) { return name == window::kClipboardText; })) {
    result.kind = ClipboardSummary::Kind::kText;
    result.text = summary::line(text->second, ClipboardSummary::kText);
    return result;
  }
  if (const auto *image = find([](std::string_view name) { return name.starts_with("image/"); })) {
    result.kind = ClipboardSummary::Kind::kImage;
    result.text = std::string(image->first.substr(6));
    std::tie(result.width, result.height) = summary::imageSize(image->second);
    return result;
  }
  if (!formats.empty()) {
    result.text = std::string(formats.front().first);
  }
  return result;
}

// The copies a session made, newest first: the one the clipboard holds, the copies before it, and
// those a person pinned, which are kept apart from the bounds below. `Data` is what the compositor
// holds of a copy, with bytes(); the Clip, or a stand-in on the build machine. Comparing copies'
// bytes is the caller's, since it can take a while: it gives a copy the same as one held as that
// one's Data. Pure policy, tested on the build machine as `clipboard history`. See
// services/windows.md, Clipboard history.
template <typename Data> class ClipboardHistory {
public:
  // At most kEntries unpinned entries, the current one among them; those other than the current
  // one at most kBytes together, and each at most kEntryBytes.
  static constexpr size_t kEntries = 25;
  static constexpr uint64_t kBytes = 64 * 1024 * 1024;
  static constexpr uint64_t kEntryBytes = 16 * 1024 * 1024;

  // At most kPinned pinned entries, at most kPinnedBytes together.
  static constexpr size_t kPinned = 25;
  static constexpr uint64_t kPinnedBytes = 64 * 1024 * 1024;

  struct Entry {
    // Unique among a history's entries, never reused while it runs.
    uint64_t id = 0;

    // Its bytes; null for a pinned entry whose bytes are still to be read back.
    std::shared_ptr<const Data> data;
    uint64_t bytes = 0;

    window::ClipboardKeep keep = window::ClipboardKeep::kHistory;

    // The program that wrote it, by name and session, and when, in seconds since the epoch.
    std::string program;
    uint64_t session = 0;
    int64_t copied = 0;

    bool pinned = false;
    ClipboardSummary summary;

    // Kept beside the history only while it is the clipboard's.
    bool transient() const {
      return (keep == window::ClipboardKeep::kCurrent) || (keep == window::ClipboardKeep::kSecret);
    }
  };

  const std::vector<Entry> &entries() const { return entries_; }

  // The entry the clipboard holds, or null.
  const Entry *current() const { return find(current_); }
  const Entry *find(uint64_t id) const {
    auto found = std::ranges::find_if(entries_, [&](const Entry &entry) { return entry.id == id; });
    return (id && found != entries_.end()) ? &*found : nullptr;
  }

  // Changes whenever the entries, their order, or which is current do.
  uint64_t generation() const { return generation_; }

  // Whether copies join the history; off, only the current one and the pinned are kept.
  bool enabled() const { return enabled_; }
  void setEnabled(bool enabled) {
    if (enabled_ == enabled) {
      return;
    }
    enabled_ = enabled;
    evict();
    ++generation_;
  }

  // A copy: it becomes what the clipboard holds, as `keep` says (window::ClipboardKeep), written by
  // `program`. A copy given as the Data of one held makes that one current again instead. Null
  // clears the clipboard, as clear() does. Returns the current entry's identifier, or zero.
  uint64_t write(std::shared_ptr<const Data> data, window::ClipboardKeep keep, std::string program,
                 uint64_t session, int64_t now, ClipboardSummary summary) {
    if (!data) {
      clear();
      return 0;
    }
    if (!enabled_ && !isTransient(keep)) {
      keep = window::ClipboardKeep::kCurrent;
    }
    auto *was = mutableFind(current_);
    if (keep == window::ClipboardKeep::kAmend) {
      if (was && !was->pinned && !was->transient() && (was->program == program) &&
          (&entries_.front() == was)) {
        was->data = std::move(data);
        was->bytes = was->data->bytes();
        was->copied = now;
        was->summary = std::move(summary);
        evict();
        ++generation_;
        return was->id;
      }
      keep = window::ClipboardKeep::kHistory;
    }
    dropTransient();
    if (keep == window::ClipboardKeep::kHistory) {
      auto same = std::ranges::find_if(
          entries_, [&](const Entry &entry) { return !entry.transient() && (entry.data == data); });
      if (same != entries_.end()) {
        same->copied = now;
        same->program = std::move(program);
        same->session = session;
        current_ = same->id;
        toFront(same->id);
        ++generation_;
        return current_;
      }
    }
    Entry entry;
    entry.id = nextId_++;
    entry.bytes = data->bytes();
    entry.data = std::move(data);
    entry.keep = keep;
    entry.program = std::move(program);
    entry.session = session;
    entry.copied = now;
    entry.summary = std::move(summary);
    current_ = entry.id;
    entries_.insert(entries_.begin(), std::move(entry));
    evict();
    ++generation_;
    return current_;
  }

  // The clipboard holds nothing: a transient entry goes, any other stays in the history.
  void clear() {
    if (!current_) {
      return;
    }
    dropTransient();
    current_ = 0;
    evict();
    ++generation_;
  }

  // Makes an entry what the clipboard holds, the newest. False for one not held, or a pinned entry
  // whose bytes are still to be read back.
  bool use(uint64_t id) {
    const auto *entry = find(id);
    if (!entry || !entry->data) {
      return false;
    }
    if (id != current_) {
      dropTransient();
      current_ = id;
    }
    toFront(id);
    evict();
    ++generation_;
    return true;
  }

  // Gives a pinned entry whose bytes were read back its bytes, or forgets it when they could not
  // be, for a null `data`.
  void restored(uint64_t id, std::shared_ptr<const Data> data) {
    auto *entry = mutableFind(id);
    if (!entry || entry->data) {
      return;
    }
    if (!data) {
      remove(id);
      return;
    }
    entry->bytes = data->bytes();
    entry->data = std::move(data);
  }

  // Gives an entry other bytes and summary where it stands, as a file list no longer offered leaves
  // what it held besides. Nothing for an entry not held or null `data`.
  void replace(uint64_t id, std::shared_ptr<const Data> data, ClipboardSummary summary) {
    auto *entry = mutableFind(id);
    if (!entry || !data) {
      return;
    }
    entry->bytes = data->bytes();
    entry->data = std::move(data);
    entry->summary = std::move(summary);
    evict();
    ++generation_;
  }

  enum class Pinning : uint8_t { kDone, kNotFound, kRefused, kFull };

  // Pins an entry, or unpins it. kRefused for a transient one or one past kEntryBytes, and kFull
  // past kPinned or kPinnedBytes.
  Pinning pin(uint64_t id, bool pinned) {
    auto *entry = mutableFind(id);
    if (!entry) {
      return Pinning::kNotFound;
    }
    if (entry->pinned == pinned) {
      return Pinning::kDone;
    }
    if (pinned) {
      if (entry->transient() || (entry->bytes > kEntryBytes)) {
        return Pinning::kRefused;
      }
      uint64_t bytes = 0;
      size_t count = 0;
      for (const auto &other : entries_) {
        if (other.pinned) {
          bytes += other.bytes;
          ++count;
        }
      }
      if ((count >= kPinned) || (bytes + entry->bytes > kPinnedBytes)) {
        return Pinning::kFull;
      }
    }
    entry->pinned = pinned;
    evict();
    ++generation_;
    return Pinning::kDone;
  }

  // Forgets an entry, pinned or not; the current one clears the clipboard.
  bool remove(uint64_t id) {
    auto found = std::ranges::find_if(entries_, [&](const Entry &entry) { return entry.id == id; });
    if (found == entries_.end()) {
      return false;
    }
    if (current_ == id) {
      current_ = 0;
    }
    entries_.erase(found);
    ++generation_;
    return true;
  }

  // Forgets every entry but the pinned and the current one.
  void clearUnpinned() {
    auto before = entries_.size();
    std::erase_if(entries_,
                  [&](const Entry &entry) { return !entry.pinned && entry.id != current_; });
    if (entries_.size() != before) {
      ++generation_;
    }
  }

  // Adds a pinned entry kept from an earlier session, whose bytes are read back when it is used,
  // after those held already. Ignored past the pinned bounds. Returns its identifier, or zero.
  uint64_t restorePinned(Entry entry) {
    uint64_t bytes = 0;
    size_t count = 0;
    for (const auto &other : entries_) {
      if (other.pinned) {
        bytes += other.bytes;
        ++count;
      }
    }
    if (entry.transient() || (entry.bytes > kEntryBytes) || (count >= kPinned) ||
        (bytes + entry.bytes > kPinnedBytes)) {
      return 0;
    }
    entry.id = nextId_++;
    entry.pinned = true;
    entries_.push_back(std::move(entry));
    ++generation_;
    return entries_.back().id;
  }

private:
  static bool isTransient(window::ClipboardKeep keep) {
    return (keep == window::ClipboardKeep::kCurrent) || (keep == window::ClipboardKeep::kSecret);
  }

  Entry *mutableFind(uint64_t id) {
    auto found = std::ranges::find_if(entries_, [&](const Entry &entry) { return entry.id == id; });
    return (id && found != entries_.end()) ? &*found : nullptr;
  }

  // The current entry goes if it is transient, as another becomes current or none does.
  void dropTransient() {
    if (const auto *was = find(current_); was && was->transient()) {
      std::erase_if(entries_, [&](const Entry &entry) { return entry.id == current_; });
      current_ = 0;
    }
  }

  void toFront(uint64_t id) {
    auto found = std::ranges::find_if(entries_, [&](const Entry &entry) { return entry.id == id; });
    if (found != entries_.end() && found != entries_.begin()) {
      std::rotate(entries_.begin(), found, found + 1);
    }
  }

  // Drops the oldest unpinned entries other than the current one past the bounds, every one too
  // large to keep, and with the history off every one.
  void evict() {
    std::erase_if(entries_, [&](const Entry &entry) {
      return !entry.pinned && (entry.id != current_) &&
             (!enabled_ || entry.transient() || (entry.bytes > kEntryBytes));
    });
    size_t count = 0;
    uint64_t bytes = 0;
    for (auto entry = entries_.begin(); entry != entries_.end();) {
      if (entry->pinned) {
        ++entry;
        continue;
      }
      ++count;
      auto isCurrent = entry->id == current_;
      if (!isCurrent) {
        bytes += entry->bytes;
      }
      if (!isCurrent && ((count > kEntries) || (bytes > kBytes))) {
        bytes -= entry->bytes;
        --count;
        entry = entries_.erase(entry);
        continue;
      }
      ++entry;
    }
  }

  std::vector<Entry> entries_;
  uint64_t current_ = 0;
  uint64_t nextId_ = 1;
  uint64_t generation_ = 0;
  bool enabled_ = true;
};
} // namespace desktop::compositor
