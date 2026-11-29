/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The index of pinned copies
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include "clipboard-history.h"
#include <cstdint>
#include <settings/value.h>
#include <string>
#include <utility>
#include <vector>

namespace desktop::compositor {

// One pinned copy as the index on the user volume keeps it (ClipboardPins): the file its bytes are
// in, its formats' names and sizes, end to end in that file, and what it is shown as, who copied it
// and when.
struct PinnedCopy {
  // 16 hexadecimal digits, the name of a file in the pinned copies' directory.
  std::string file;
  std::vector<std::pair<std::string, uint64_t>> formats;
  ClipboardSummary summary;
  std::string program;
  int64_t copied = 0;

  uint64_t bytes() const {
    uint64_t total = 0;
    for (const auto &format : formats) {
      total += format.second;
    }
    return total;
  }
};

namespace pinned {
inline const char *kindName(ClipboardSummary::Kind kind) {
  switch (kind) {
  case ClipboardSummary::Kind::kText:
    return "text";
  case ClipboardSummary::Kind::kImage:
    return "image";
  case ClipboardSummary::Kind::kFiles:
    return "files";
  case ClipboardSummary::Kind::kSecret:
    return "secret";
  case ClipboardSummary::Kind::kOther:
    break;
  }
  return "other";
}

inline bool fileName(std::string_view name) {
  return name.size() == 16 && std::ranges::all_of(name, [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
         });
}

// A count the index holds, or nothing for one that is not a whole number from 0 to `limit`.
inline bool count(const settings::Value *value, uint64_t limit, uint64_t &into) {
  if (!value || !value->isInteger() || value->asInteger() < 0 ||
      static_cast<uint64_t>(value->asInteger()) > limit) {
    return false;
  }
  into = static_cast<uint64_t>(value->asInteger());
  return true;
}
} // namespace pinned

// The index's form of `copies`: {"pinned": [{"file", "formats": [{"name", "size"}], "kind",
// "summary", "width", "height", "count", "application", "copied"}]}.
inline settings::Value formatPinned(const std::vector<PinnedCopy> &copies) {
  settings::Value::Array list;
  for (const auto &copy : copies) {
    settings::Value::Array formats;
    for (const auto &[name, size] : copy.formats) {
      settings::Value::Object format;
      format.emplace_back("name", settings::Value(name));
      format.emplace_back("size", settings::Value(static_cast<int64_t>(size)));
      formats.emplace_back(std::move(format));
    }
    settings::Value::Object entry;
    entry.emplace_back("file", settings::Value(copy.file));
    entry.emplace_back("formats", settings::Value(std::move(formats)));
    entry.emplace_back("kind", settings::Value(pinned::kindName(copy.summary.kind)));
    entry.emplace_back("summary", settings::Value(copy.summary.text));
    entry.emplace_back("width", settings::Value(static_cast<int64_t>(copy.summary.width)));
    entry.emplace_back("height", settings::Value(static_cast<int64_t>(copy.summary.height)));
    entry.emplace_back("count", settings::Value(static_cast<int64_t>(copy.summary.count)));
    entry.emplace_back("application", settings::Value(copy.program));
    entry.emplace_back("copied", settings::Value(copy.copied));
    list.emplace_back(std::move(entry));
  }
  settings::Value::Object index;
  index.emplace_back("pinned", settings::Value(std::move(list)));
  return settings::Value(std::move(index));
}

// The copies an index holds, in order. An entry that is malformed, names a format the clipboard
// would refuse, holds more than a history entry may, or would pass the pinned entries' bounds is
// left out, and `why` says why the last one was.
inline std::vector<PinnedCopy> parsePinned(const settings::Value &index, std::string &why) {
  using History = ClipboardHistory<int>;
  std::vector<PinnedCopy> copies;
  const auto *list = index.isObject() ? index.find("pinned") : nullptr;
  if (!list || !list->isArray()) {
    why = "it holds no list of pinned copies";
    return copies;
  }
  uint64_t total = 0;
  for (const auto &entry : list->asArray()) {
    if (!entry.isObject()) {
      why = "an entry is not an object";
      continue;
    }
    PinnedCopy copy;
    const auto *file = entry.find("file");
    const auto *formats = entry.find("formats");
    const auto *kind = entry.find("kind");
    const auto *summary = entry.find("summary");
    const auto *program = entry.find("application");
    const auto *copied = entry.find("copied");
    if (!file || !file->isString() || !pinned::fileName(file->asString()) || !formats ||
        !formats->isArray() || formats->asArray().size() > window::kMaximumClipboardFormats ||
        !kind || !kind->isString() || !summary || !summary->isString() ||
        summary->asString().size() > ClipboardSummary::kText || !program || !program->isString() ||
        !copied || !copied->isInteger()) {
      why = "an entry is malformed";
      continue;
    }
    copy.file = file->asString();
    auto valid = true;
    for (const auto &format : formats->asArray()) {
      const auto *name = format.isObject() ? format.find("name") : nullptr;
      uint64_t size = 0;
      if (!name || !name->isString() || !window::validClipboardFormat(name->asString()) ||
          !pinned::count(format.find("size"), History::kEntryBytes, size) ||
          std::ranges::any_of(copy.formats,
                              [&](const auto &held) { return held.first == name->asString(); })) {
        valid = false;
        break;
      }
      copy.formats.emplace_back(name->asString(), size);
    }
    for (auto kindOf : {ClipboardSummary::Kind::kText, ClipboardSummary::Kind::kImage,
                        ClipboardSummary::Kind::kFiles, ClipboardSummary::Kind::kOther}) {
      if (kind->asString() == pinned::kindName(kindOf)) {
        copy.summary.kind = kindOf;
      }
    }
    uint64_t width = 0, height = 0, count = 0;
    valid = valid && !copy.formats.empty() && (copy.bytes() <= History::kEntryBytes) &&
            (kind->asString() == pinned::kindName(copy.summary.kind)) &&
            pinned::count(entry.find("width"), UINT32_MAX, width) &&
            pinned::count(entry.find("height"), UINT32_MAX, height) &&
            pinned::count(entry.find("count"), UINT32_MAX, count);
    if (!valid) {
      why = "an entry's formats or summary are malformed or too large";
      continue;
    }
    if ((copies.size() >= History::kPinned) || (total + copy.bytes() > History::kPinnedBytes)) {
      why = "it holds more than may be pinned";
      continue;
    }
    copy.summary.text = summary->asString();
    copy.summary.width = static_cast<uint32_t>(width);
    copy.summary.height = static_cast<uint32_t>(height);
    copy.summary.count = static_cast<uint32_t>(count);
    copy.program = program->asString();
    copy.copied = copied->asInteger();
    total += copy.bytes();
    copies.push_back(std::move(copy));
  }
  return copies;
}
} // namespace desktop::compositor
