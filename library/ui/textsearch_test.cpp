#include "textsearch.h"
#include <algorithm>
#include <cstdio>
#include <cstring>

// Finding text in files: across the pieces they are read in, in any case, and not in what is not
// text.
namespace desktop::ui::files {
namespace {
int failures = 0;
void check(bool ok, const char *what) {
  if (!ok) {
    std::printf("FAILED: %s\n", what);
    ++failures;
  }
}

// Whether `sought` is in `contents`, read at most `most` bytes at a time.
bool found(std::string_view contents, std::string_view sought, size_t most = SIZE_MAX) {
  TextSearch search(sought);
  size_t at = 0;
  return search.in([&](char *into, size_t count) {
    count = std::min({count, most, contents.size() - at});
    std::memcpy(into, contents.data() + at, count);
    at += count;
    return static_cast<long>(count);
  });
}

int tests() {
  check(found("one two three", "TWO") && found("ONE TWO", "one") && found("x", "X"),
        "text is found whatever its case");
  check(!found("one two", "tow") && !found("", "a") && !found("on", "one"), "and only where it is");
  check(!found("anything", ""), "nothing is not found in anything");
  check(found("caf\xc3\x89 au lait", "Caf\xc3\xa9") &&
            found("\xd0\x9f\xd0\xa0\xd0\x98\xd0\x92\xd0\x95\xd0\xa2",
                  "\xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82"),
        "letters beyond ASCII are compared ignoring case too");
  check(found("300 \xe2\x84\xaa", "300 k"), "a character of other bytes compares as names have it");
  check(!found(std::string_view("text\0text", 9), "text"), "a file with a zero byte is not text");
  check(found("bad \xff\xfe bytes", "BYTES"), "bytes that are no character are passed over");

  // However the pieces fall, down to a byte each.
  std::string_view contents = "aaab aaaab caf\xc3\x89s";
  bool all = true;
  for (size_t most = 1; most <= contents.size(); ++most) {
    all = all && found(contents, "aaaab", most) && found(contents, "caf\xc3\xa9s", most) &&
          !found(contents, "aaaaab", most);
  }
  check(all, "a match may begin in one piece and end in another");
  for (size_t before :
       {size_t{0}, TextSearch::kPiece - 3, TextSearch::kPiece, 3 * TextSearch::kPiece - 1}) {
    std::string large(before, 'n');
    check(!found(large, "needle") && found(large + "needle" + large, "Needle"),
          "a large file is read to its end");
  }
  // A zero byte past the first piece leaves the file text.
  auto mixed = std::string(TextSearch::kPiece, 'a') + std::string(1, '\0') + "needle";
  check(found(mixed, "needle"), "only the first piece says whether a file is text");
  std::printf("%s\n", failures ? "text search tests failed" : "text search tests passed");
  return failures ? 1 : 0;
}
} // namespace
} // namespace desktop::ui::files

int main() { return desktop::ui::files::tests(); }
