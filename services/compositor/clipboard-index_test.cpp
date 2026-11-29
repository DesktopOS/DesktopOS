/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Pinned copies' index tests
 *   Desktop Core Program
 **********************************************************/
#include "clipboard-index.h"

#include <stdio.h>

namespace {

using desktop::compositor::ClipboardHistory;
using desktop::compositor::ClipboardSummary;
using desktop::compositor::PinnedCopy;
using History = ClipboardHistory<int>;

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

PinnedCopy copy(std::string file, uint64_t size) {
  PinnedCopy made;
  made.file = std::move(file);
  made.formats = {{"text/plain", size}, {"text/html", 3}};
  made.summary.kind = ClipboardSummary::Kind::kText;
  made.summary.text = "a line";
  made.program = "/Desktop/Apps/Editor";
  made.copied = 1764400000;
  return made;
}

// What is written reads back the same.
void testRoundTrip() {
  std::vector<PinnedCopy> copies{copy("0123456789abcdef", 10), copy("fedcba9876543210", 20)};
  copies[1].summary.kind = ClipboardSummary::Kind::kImage;
  copies[1].summary.width = 1920;
  copies[1].summary.height = 1080;
  std::string why;
  auto read = desktop::compositor::parsePinned(desktop::compositor::formatPinned(copies), why);
  check(why.empty() && read.size() == 2 && read[0].file == "0123456789abcdef" &&
            read[0].formats == copies[0].formats && read[0].summary == copies[0].summary &&
            read[0].program == copies[0].program && read[0].copied == copies[0].copied &&
            read[1].summary == copies[1].summary,
        "the index reads back what it held");
}

// What would let a damaged or hostile index reach outside its directory, or past the bounds, is
// left out.
void testRefused() {
  auto index = [](std::vector<PinnedCopy> copies) {
    return desktop::compositor::formatPinned(copies);
  };
  std::string why;
  auto escaping = copy("../../Settings/x", 10);
  auto capital = copy("0123456789ABCDEF", 10);
  auto badFormat = copy("0123456789abcdee", 10);
  badFormat.formats[0].first = "Text/Plain";
  auto large = copy("0123456789abcded", History::kEntryBytes);
  auto secret = copy("0123456789abcdec", 10);
  secret.summary.kind = ClipboardSummary::Kind::kSecret;
  auto read = desktop::compositor::parsePinned(
      index({escaping, capital, badFormat, large, secret, copy("0123456789abcdeb", 10)}), why);
  check(read.size() == 1 && read[0].file == "0123456789abcdeb" && !why.empty(),
        "a file name that is not its own, a format the clipboard refuses, an entry too large and a "
        "secret are left out");

  std::vector<PinnedCopy> many;
  for (size_t index = 0; index <= History::kPinned; ++index) {
    char name[17];
    std::snprintf(name, sizeof(name), "%016zx", index);
    many.push_back(copy(name, 1));
  }
  read = desktop::compositor::parsePinned(index(many), why);
  check(read.size() == History::kPinned, "no more than may be pinned are read");

  read = desktop::compositor::parsePinned(desktop::settings::Value("not an index"), why);
  check(read.empty() && !why.empty(), "an index that is not one reads as none");
}
} // namespace

int main() {
  testRoundTrip();
  testRefused();
  if (failures) {
    fprintf(stderr, "%d pinned index checks failed.\n", failures);
    return 1;
  }
  return 0;
}
