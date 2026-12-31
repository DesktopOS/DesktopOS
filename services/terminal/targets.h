/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   What a line of a Terminal's text names
 *   Desktop Core Program
 **********************************************************/
#pragma once
#include <algorithm>
#include <arpa/inet.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <text/utf8.h>
#include <utility>
#include <vector>

// Finds the URLs, files, commit hashes and addresses in text, by their looks alone: no screen and
// no file system, so it can be tested on the build machine. See
// services/terminal.md#picking-from-the-screen.
namespace desktop::terminal {

struct Target {
  enum class Kind : uint8_t { kUrl, kPath, kHash, kAddress };
  Kind kind = Kind::kPath;

  // The characters of the line it is, [first, last).
  size_t first = 0, last = 0;

  // The URL, hash or address, or the path without the place in the file, which is `line` and
  // `column` where they are given, from one, and zero otherwise.
  std::string text;
  uint32_t line = 0, column = 0;

  // As a compiler writes it: `src/main.c:12:5`.
  std::string named() const {
    return text + (line ? ":" + std::to_string(line) : "") +
           (line && column ? ":" + std::to_string(column) : "");
  }

  bool operator==(const Target &) const = default;
};

namespace targets {
using Text = std::u32string_view;

constexpr bool isDigit(char32_t c) { return c >= U'0' && c <= U'9'; }
constexpr bool isLetter(char32_t c) { return (c | 0x20) >= U'a' && (c | 0x20) <= U'z'; }
constexpr bool isIn(char32_t c, Text set) { return set.find(c) != Text::npos; }

inline std::string narrow(Text text) {
  std::string bytes;
  for (auto c : text) {
    desktop::text::append(bytes, c);
  }
  return bytes;
}

// The number `text` begins with, taken off it, or nothing without one that counts from one.
inline std::optional<uint32_t> takeNumber(Text &text) {
  uint64_t value = 0;
  size_t digits = 0;
  while (digits < text.size() && digits < 9 && isDigit(text[digits])) {
    value = value * 10 + (text[digits++] - U'0');
  }
  if (!value || (digits < text.size() && isDigit(text[digits]))) {
    return std::nullopt;
  }
  text.remove_prefix(digits);
  return static_cast<uint32_t>(value);
}

// What ends a sentence or closes a bracket opened before it is no part of a URL.
inline Text trimmedUrl(Text url) {
  while (!url.empty()) {
    auto last = url.back();
    auto closes = last == U')' ? U'(' : last == U']' ? U'[' : last == U'}' ? U'{' : U'\0';
    auto unopened = closes && std::ranges::count(url, last) > std::ranges::count(url, closes);
    if (!unopened && !isIn(last, U".,;:!?*")) {
      break;
    }
    url.remove_suffix(1);
  }
  return url;
}

// The extensions a name alone, such as `main.c`, is known as a file by. Much else is written with a
// dot, such as `event.kind` and `example.com`.
inline constexpr std::string_view kExtensions[] = {
    "7z",   "a",    "asm",   "avi",   "bash",   "bat",  "bin",   "bmp",  "bz2",  "c",    "capnp",
    "cc",   "cfg",  "cmake", "conf",  "cpp",    "cs",   "css",   "csv",  "cxx",  "d",    "dart",
    "dat",  "db",   "deb",   "diff",  "dll",    "dmg",  "doc",   "docx", "el",   "exe",  "flac",
    "gif",  "gn",   "go",    "gz",    "h",      "hh",   "hpp",   "hs",   "htm",  "html", "hxx",
    "ico",  "img",  "ini",   "ipynb", "iso",    "java", "jpeg",  "jpg",  "js",   "json", "jsx",
    "kt",   "lock", "log",   "lua",   "m",      "md",   "mk",    "mkv",  "ml",   "mm",   "mov",
    "mp3",  "mp4",  "o",     "odt",   "ogg",    "otf",  "patch", "pdf",  "php",  "pl",   "png",
    "ppt",  "pptx", "proto", "ps1",   "py",     "rb",   "rpm",   "rs",   "rst",  "s",    "scala",
    "scss", "sh",   "so",    "sql",   "sqlite", "svg",  "swift", "tar",  "tex",  "tgz",  "toml",
    "ts",   "tsv",  "tsx",   "ttf",   "txt",    "vim",  "wasm",  "wav",  "webm", "webp", "woff2",
    "xls",  "xlsx", "xml",   "xz",    "yaml",   "yml",  "zig",   "zip",  "zsh",  "zst"};

// Files without an extension that tools name lines of.
inline constexpr std::string_view kNames[] = {"makefile", "gnumakefile", "dockerfile", "kconfig"};

inline std::string lowered(Text text) {
  auto bytes = narrow(text);
  std::ranges::transform(bytes, bytes.begin(), [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c | 0x20) : c;
  });
  return bytes;
}

// Whether `path` names a file, by its looks. `placed` is whether a line number follows it.
inline bool isPath(Text path, bool placed) {
  auto written = [](char32_t c) { return isLetter(c) || c >= 0x80; };
  if (std::ranges::any_of(
          path, [&](char32_t c) { return !written(c) && !isDigit(c) && !isIn(c, U"/._-+@%~^"); })) {
    return false;
  }
  if (path.starts_with(U'/') || path.starts_with(U"~/") || path.starts_with(U"./") ||
      path.starts_with(U"../")) {
    return std::ranges::any_of(path, [&](char32_t c) { return written(c) || isDigit(c); });
  }
  if (path.empty() || path.front() == U'-' || path.contains(U"//")) {
    return false;
  }
  auto name = path.substr(path.rfind(U'/') + 1);
  auto dot = name.rfind(U'.');
  auto extension = dot == Text::npos ? Text() : name.substr(dot + 1);
  auto extended = !extension.empty() && extension.size() <= 8 && isLetter(extension.front());
  if (path.contains(U'/')) {
    if (extended || placed || path.ends_with(U'/')) {
      return std::ranges::any_of(path, written);
    }
    // Words and dates are written with a slash too, but in short parts: `and/or`, `I/O`.
    size_t parts = 0;
    for (auto rest = path; !rest.empty();) {
      auto part = rest.substr(0, rest.find(U'/'));
      rest.remove_prefix(std::min(part.size() + 1, rest.size()));
      if (part.size() < 3 || !std::ranges::any_of(part, written)) {
        return false;
      }
      ++parts;
    }
    return parts >= 2;
  }
  if (extended && dot) {
    return std::ranges::contains(kExtensions, lowered(extension));
  }
  return placed && std::ranges::contains(kNames, lowered(path));
}

// A commit as git writes one: lower-case hexadecimal, at least seven of it, and all 40 or 64 at
// most. One without a letter or a digit is more likely a number or a word.
inline bool isHash(Text text) {
  return ((text.size() >= 7 && text.size() <= 40) || text.size() == 64) &&
         std::ranges::all_of(text,
                             [](char32_t c) { return isDigit(c) || (c >= U'a' && c <= U'f'); }) &&
         std::ranges::any_of(text, isDigit) && !std::ranges::all_of(text, isDigit);
}

inline bool isNetworkAddress(const std::string &text) {
  in6_addr address;
  return text.size() >= 3 && (::inet_pton(AF_INET, text.c_str(), &address) == 1 ||
                              ::inet_pton(AF_INET6, text.c_str(), &address) == 1);
}

inline bool isMail(Text text) {
  auto at = text.find(U'@');
  if (at == Text::npos || !at || text.find(U'@', at + 1) != Text::npos) {
    return false;
  }
  auto host = text.substr(at + 1);
  auto named = [](Text part, Text marks) {
    return std::ranges::all_of(
        part, [&](char32_t c) { return isDigit(c) || isLetter(c) || isIn(c, marks); });
  };
  return host.contains(U'.') && isLetter(host.back()) && isLetter(host.front()) &&
         named(host, U".-") && named(text.substr(0, at), U"._%+-");
}

} // namespace targets

// What `line` names, in order, none over another. Rows that wrap are one line.
inline std::vector<Target> targetsIn(std::u32string_view line) {
  using namespace targets;
  using Kind = Target::Kind;
  std::vector<Target> found;
  auto add = [&](Kind kind, size_t first, size_t last, std::string text) -> Target & {
    return found.emplace_back(
        Target{.kind = kind, .first = first, .last = last, .text = std::move(text)});
  };
  constexpr Text kSpaces = U" \t\u00a0";
  constexpr Text kQuotes = U"\"'`<>|\u2018\u2019\u201c\u201d";

  // One word, or what is between quotes: a file with a place in it, or a hash or an address.
  auto word = [&](size_t first, size_t last) {
    // Brackets around it and the punctuation of a sentence after it.
    while (first < last && isIn(line[first], U"([{,;:*")) {
      ++first;
    }
    while (first < last && isIn(line[last - 1], U",;:!?.*")) {
      --last;
    }
    auto text = line.substr(first, last - first);
    // `main.c(12,5)`, before the brackets go.
    if (auto open = text.find(U'('); open != Text::npos && open) {
      auto rest = text.substr(open + 1);
      auto row = takeNumber(rest);
      std::optional<uint32_t> column;
      if (row && rest.starts_with(U',')) {
        rest.remove_prefix(1);
        column = takeNumber(rest);
      }
      if (row && rest.starts_with(U')') && isPath(text.substr(0, open), true)) {
        auto &target =
            add(Kind::kPath, first, last - rest.size() + 1, narrow(text.substr(0, open)));
        target.line = *row;
        target.column = column.value_or(0);
        return;
      }
    }
    while (first < last && isIn(line[last - 1], U")]}") &&
           !Text(line.substr(first, last - first))
                .contains(line[last - 1] == U')'   ? U'('
                          : line[last - 1] == U']' ? U'['
                                                   : U'{')) {
      --last;
      while (first < last && isIn(line[last - 1], U",;:!?.")) {
        --last;
      }
    }
    text = line.substr(first, last - first);
    if (text.size() < 2) {
      return;
    }
    // Two commits of a range, as `git fetch` says.
    if (auto dots = text.find(U".."); dots != Text::npos) {
      auto after = dots + (text.substr(dots).starts_with(U"...") ? 3 : 2);
      if (isHash(text.substr(0, dots)) && isHash(text.substr(after))) {
        add(Kind::kHash, first, first + dots, narrow(text.substr(0, dots)));
        add(Kind::kHash, first + after, last, narrow(text.substr(after)));
        return;
      }
    }
    if (isHash(text)) {
      add(Kind::kHash, first, last, narrow(text));
      return;
    }
    if (isMail(text)) {
      add(Kind::kAddress, first, last, narrow(text));
      return;
    }
    // An address, without the port or the length of the network after it.
    auto host = text.substr(0, text.find(U'/'));
    if (std::ranges::count(host, U'.') == 3) {
      host = host.substr(0, host.find(U':'));
    }
    if (auto written = narrow(host); isNetworkAddress(written)) {
      add(Kind::kAddress, first, first + host.size(), std::move(written));
      return;
    }

    // A path, up to what cannot be in one, which may be a line and a column.
    auto colon = text.find(U':');
    auto path = text.substr(0, std::min(colon, text.find(U'#')));
    auto length = path.size();
    std::optional<uint32_t> row, column;
    if (colon == length) {
      auto rest = text.substr(colon + 1);
      if (row = takeNumber(rest); row) {
        // The rest of the word is the text of the line, as `grep -n` writes it.
        length = text.size() - rest.size();
        if (rest.starts_with(U':')) {
          rest.remove_prefix(1);
          if (column = takeNumber(rest); column) {
            length = text.size() - rest.size();
          }
        }
      }
    }
    if (!isPath(path, row.has_value())) {
      return;
    }
    auto &target = add(Kind::kPath, first, first + length, narrow(path));
    target.line = row.value_or(0);
    target.column = column.value_or(0);
  };

  auto ends = [&](size_t at) {
    return at >= line.size() || isIn(line[at], kSpaces) || isIn(line[at], kQuotes) ||
           (line[at] >= 0x2500 && line[at] < 0x2580);
  };
  // Paths `diff` gives a side before.
  auto compared = line.starts_with(U"--- a/") || line.starts_with(U"+++ b/") ||
                  line.starts_with(U"diff --git a/");
  for (size_t at = 0; at < line.size();) {
    if (ends(at)) {
      ++at;
      continue;
    }
    auto last = at;
    while (!ends(last)) {
      ++last;
    }
    auto text = line.substr(at, last - at);
    // A URL, from its scheme.
    if (auto colon = text.find(U"://"); colon != Text::npos) {
      auto start = colon;
      while (start && (isLetter(text[start - 1]) || isDigit(text[start - 1]) ||
                       isIn(text[start - 1], U"+-."))) {
        --start;
      }
      while (start < colon && !isLetter(text[start])) {
        ++start;
      }
      if (auto url = trimmedUrl(text.substr(start));
          start < colon && url.size() > colon - start + 3) {
        add(Kind::kUrl, at + start, at + start + url.size(), narrow(url));
      }
      at = last;
      continue;
    }
    // Python's traceback: File "main.py", line 12, in main
    constexpr Text kLine = U"\", line ";
    if (at >= 6 && line.substr(at - 6, 6) == U"File \"" && line.substr(last).starts_with(kLine)) {
      auto rest = line.substr(last + kLine.size());
      if (auto row = takeNumber(rest); row && isPath(text, true)) {
        auto &target = add(Kind::kPath, at, line.size() - rest.size(), narrow(text));
        target.line = *row;
        at = target.last;
        continue;
      }
    }
    if (compared && (text.starts_with(U"a/") || text.starts_with(U"b/"))) {
      at += 2;
    }
    // Around `=`, as in a setting or an option.
    for (auto from = at; from < last;) {
      auto to = std::min(line.find(U'=', from), last);
      word(from, to);
      from = to + 1;
    }
    at = last;
  }
  return found;
}

} // namespace desktop::terminal
