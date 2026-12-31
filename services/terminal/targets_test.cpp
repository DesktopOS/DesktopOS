#include "targets.h"
#include <cstdio>
#include <string>
#include <string_view>

// What the Terminal finds in a line of text to open, copy or type.
namespace {
using desktop::terminal::Target;

int failures = 0;

// What was found, each as its kind's letter and what it is, and the text it is written as where
// that differs.
std::string found(std::string_view line) {
  std::u32string text;
  for (size_t offset = 0; offset < line.size();) {
    text.push_back(desktop::text::next(line, offset));
  }
  std::string all;
  for (const auto &target : desktop::terminal::targetsIn(text)) {
    all += all.empty() ? "" : " ";
    all += target.kind == Target::Kind::kUrl    ? 'U'
           : target.kind == Target::Kind::kPath ? 'P'
           : target.kind == Target::Kind::kHash ? 'H'
                                                : 'A';
    all += ":" + target.named();
    auto shown = desktop::terminal::targets::narrow(
        std::u32string_view(text).substr(target.first, target.last - target.first));
    if (shown != target.named()) {
      all += "[" + shown + "]";
    }
  }
  return all;
}

void expect(std::string_view line, std::string_view expected) {
  if (auto got = found(line); got != expected) {
    std::fprintf(stderr, "%.*s\n  gave     %s\n  expected %.*s\n", static_cast<int>(line.size()),
                 line.data(), got.c_str(), static_cast<int>(expected.size()), expected.data());
    ++failures;
  }
}
} // namespace

int main() {
  // Compilers, searches and tracebacks.
  expect("src/main.cpp:42:7: error: expected ';'", "P:src/main.cpp:42:7");
  expect("In file included from ../a/b.h:3:", "P:../a/b.h:3");
  expect("src/main.cpp:42:int main() {", "P:src/main.cpp:42");
  expect("src/main.cpp:  return", "P:src/main.cpp");
  expect("Makefile:12: *** missing separator.", "P:Makefile:12");
  expect("main.c(12,5): error C2065", "P:main.c:12:5[main.c(12,5)]");
  expect("(src/main.c:9)", "P:src/main.c:9");
  expect("  --> src/main.rs:4:5", "P:src/main.rs:4:5");
  expect("  File \"tools/a.py\", line 12, in main", "P:tools/a.py:12[tools/a.py\", line 12]");
  expect("at run (/srv/app/index.js:10:3)", "P:/srv/app/index.js:10:3");

  // Files on their own.
  expect("wrote /tmp/out.txt, ~/notes and ./run.", "P:/tmp/out.txt P:~/notes P:./run");
  expect("modified:   services/terminal/keys.h", "P:services/terminal/keys.h");
  expect("--- a/src/x.c", "P:src/x.c");
  expect("diff --git a/src/x.c b/src/x.c", "P:src/x.c P:src/x.c");
  expect("'one.txt' \"two.md\" `three/four.h`", "P:one.txt P:two.md P:three/four.h");
  expect("--prefix=/usr/local CC=clang", "P:/usr/local");
  expect("\xe2\x94\x82 docs/\xc3\xa9t\xc3\xa9.md \xe2\x94\x82", "P:docs/\xc3\xa9t\xc3\xa9.md");
  expect("services/terminal/ build/out feature/labels .config/app/",
         "P:services/terminal/ P:build/out P:feature/labels P:.config/app/");
  expect("cp main.c Notes.TXT", "P:main.c P:Notes.TXT");

  // Not files.
  expect("12:30:45 took 3.14 s, -Wall $HOME/x a\\b // 100% / ..", "");
  expect("and/or I/O 1/2 12/31/2026 e.g. example.com event.kind:3 a.b", "");
  expect("server:/srv/file localhost:8080 error:12", "");

  // URLs, without what ends the sentence or the brackets around them.
  expect("See https://example.com/a_(b)?q=1,2#c.", "U:https://example.com/a_(b)?q=1,2#c");
  expect("(http://localhost:8080/)", "U:http://localhost:8080/");
  expect("url=ssh://host/x https:// ://", "U:ssh://host/x");

  // Commits and addresses.
  expect("commit 0123456789abcdef0123456789abcdef01234567",
         "H:0123456789abcdef0123456789abcdef01234567");
  expect("[master cdd547f] Draw", "H:cdd547f");
  expect("   3f2a9c1..d0c66bf  master", "H:3f2a9c1 H:d0c66bf");
  expect("1048576 deface 1234567 DEADBEEF1", "");
  expect("from 10.0.0.1:22, 192.168.1.0/24 and fe80::1.", "A:10.0.0.1 A:192.168.1.0 A:fe80::1");
  expect("Author: A <a.b@example.com>", "A:a.b@example.com");

  if (!failures) {
    std::puts("Terminal targets: passed");
  }
  return failures ? 1 : 0;
}
