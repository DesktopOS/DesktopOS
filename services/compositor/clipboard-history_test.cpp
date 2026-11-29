/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Clipboard history tests
 *   Desktop Core Program
 **********************************************************/
#include "clipboard-history.h"

#include <stdio.h>

namespace {

using desktop::compositor::ClipboardHistory;
using desktop::compositor::ClipboardSummary;
using desktop::window::ClipboardKeep;

int failures = 0;

void check(bool condition, const char *what) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", what);
    ++failures;
  }
}

// A stand-in for the compositor's Clip: some bytes.
struct Bytes {
  std::string held;
  uint64_t size = 0;
  uint64_t bytes() const { return size ? size : held.size(); }
  bool same(const Bytes &other) const { return held == other.held && bytes() == other.bytes(); }
};

std::shared_ptr<const Bytes> bytes(std::string text, uint64_t size = 0) {
  return std::make_shared<const Bytes>(Bytes{std::move(text), size});
}

using History = ClipboardHistory<Bytes>;

std::vector<std::string> held(const History &history) {
  std::vector<std::string> texts;
  for (const auto &entry : history.entries()) {
    texts.push_back(entry.data ? entry.data->held : "?");
  }
  return texts;
}

std::string current(const History &history) {
  const auto *entry = history.current();
  return entry && entry->data ? entry->data->held : "";
}

// Copies go to the front, the current first; one the same as an entry makes that entry current.
void testOrder() {
  History history;
  history.write(bytes("one"), ClipboardKeep::kHistory, "A", 1, 10, {});
  history.write(bytes("two"), ClipboardKeep::kHistory, "B", 2, 11, {});
  check(held(history) == std::vector<std::string>{"two", "one"} && current(history) == "two",
        "copies are newest first, the newest current");
  auto generation = history.generation();
  auto id = history.write(bytes("one"), ClipboardKeep::kHistory, "B", 2, 12, {});
  check(held(history) == std::vector<std::string>{"one", "two"} && current(history) == "one" &&
            history.current()->id == id && history.current()->program == "B" &&
            history.generation() != generation,
        "a copy the same as an entry makes that entry current, by its new writer");
  auto older = history.entries().back().id;
  check(history.use(older) && current(history) == "two" && history.entries().front().id == older,
        "using an entry makes it current and the newest");
  check(!history.use(999), "using an entry not held");
}

// A transient copy is current until another is, and is kept nowhere else.
void testTransient() {
  History history;
  history.write(bytes("kept"), ClipboardKeep::kHistory, "A", 1, 10, {});
  history.write(bytes("hunter2"), ClipboardKeep::kSecret, "P", 2, 11, {});
  check(current(history) == "hunter2" && history.entries().size() == 2, "a secret is current");
  check(history.pin(history.current()->id, true) == History::Pinning::kRefused,
        "a secret cannot be pinned");
  history.write(bytes("next"), ClipboardKeep::kHistory, "A", 1, 12, {});
  check(held(history) == std::vector<std::string>{"next", "kept"},
        "a secret goes once another copy is current");
  history.write(bytes("deleted"), ClipboardKeep::kCurrent, "E", 3, 13, {});
  history.clear();
  check(history.current() == nullptr && held(history) == std::vector<std::string>{"next", "kept"},
        "clearing the clipboard forgets a transient copy and keeps the history");
  history.write(bytes("kept"), ClipboardKeep::kCurrent, "E", 3, 14, {});
  check(held(history) == std::vector<std::string>{"kept", "next", "kept"},
        "a transient copy never makes a kept one current");
}

// An amending copy replaces the newest entry while its writer's copy is still current.
void testAmend() {
  History history;
  history.write(bytes("line"), ClipboardKeep::kHistory, "Editor", 1, 10, {});
  history.write(bytes("line\n"), ClipboardKeep::kAmend, "Editor", 1, 11, {});
  check(held(history) == std::vector<std::string>{"line\n"}, "an amend replaces the newest entry");
  history.write(bytes("other"), ClipboardKeep::kAmend, "Terminal", 2, 12, {});
  check(held(history) == std::vector<std::string>{"other", "line\n"},
        "another program's amend adds an entry");
  history.clear();
  history.write(bytes("other more"), ClipboardKeep::kAmend, "Terminal", 2, 13, {});
  check(held(history).size() == 3, "an amend with nothing current adds an entry");
}

// The bounds: at most kEntries unpinned entries, at most kBytes beside the current one, nothing
// over kEntryBytes once it is not current.
void testBounds() {
  History history;
  for (size_t index = 0; index < History::kEntries + 5; ++index) {
    history.write(bytes(std::to_string(index)), ClipboardKeep::kHistory, "A", 1, 10, {});
  }
  check(history.entries().size() == History::kEntries && history.entries().back().data->held == "5",
        "the oldest go past the entries the history keeps");

  History large;
  large.write(bytes("small"), ClipboardKeep::kHistory, "A", 1, 10, {});
  large.write(bytes("huge", History::kEntryBytes + 1), ClipboardKeep::kHistory, "A", 1, 11, {});
  check(large.entries().size() == 2, "a copy too large for the history is kept while current");
  large.write(bytes("after"), ClipboardKeep::kHistory, "A", 1, 12, {});
  check(held(large) == std::vector<std::string>{"after", "small"}, "and goes once it is not");

  History heavy;
  for (int index = 0; index < 5; ++index) {
    heavy.write(bytes(std::to_string(index), History::kBytes / 4), ClipboardKeep::kHistory, "A", 1,
                10, {});
  }
  check(held(heavy) == std::vector<std::string>{"4", "3", "2", "1", "0"},
        "the current copy does not count toward the history's bytes");
  heavy.write(bytes("5", History::kBytes / 4), ClipboardKeep::kHistory, "A", 1, 10, {});
  check(held(heavy) == std::vector<std::string>{"5", "4", "3", "2", "1"},
        "the oldest go past the history's bytes");
}

// Pinned entries stay past the bounds, and have bounds of their own.
void testPinned() {
  History history;
  history.write(bytes("pinned"), ClipboardKeep::kHistory, "A", 1, 10, {});
  check(history.pin(history.current()->id, true) == History::Pinning::kDone, "pinning an entry");
  for (size_t index = 0; index < History::kEntries + 1; ++index) {
    history.write(bytes(std::to_string(index)), ClipboardKeep::kHistory, "A", 1, 11, {});
  }
  check(std::ranges::any_of(
            history.entries(),
            [](const auto &entry) { return entry.pinned && entry.data->held == "pinned"; }),
        "a pinned entry outlasts the entries the history keeps");
  history.clearUnpinned();
  check(held(history) == std::vector<std::string>{std::to_string(History::kEntries), "pinned"},
        "clearing the history keeps the pinned and the current");

  History full;
  for (size_t index = 0; index < History::kPinned; ++index) {
    full.write(bytes("p" + std::to_string(index)), ClipboardKeep::kHistory, "A", 1, 10, {});
    full.pin(full.current()->id, true);
  }
  full.write(bytes("one more"), ClipboardKeep::kHistory, "A", 1, 10, {});
  check(full.pin(full.current()->id, true) == History::Pinning::kFull, "pinning past the pinned");

  History restored;
  History::Entry kept;
  kept.bytes = 5;
  kept.summary.text = "saved";
  auto id = restored.restorePinned(kept);
  check(id && !restored.use(id), "a restored entry is not used before its bytes are read back");
  restored.restored(id, bytes("saved"));
  check(restored.use(id) && current(restored) == "saved", "and is used once they are");
  auto lost = restored.restorePinned(kept);
  restored.restored(lost, nullptr);
  check(restored.find(lost) == nullptr, "a restored entry whose bytes are lost is forgotten");
}

// With the history off only the current copy and the pinned are kept.
void testDisabled() {
  History history;
  history.write(bytes("one"), ClipboardKeep::kHistory, "A", 1, 10, {});
  history.pin(history.current()->id, true);
  history.write(bytes("two"), ClipboardKeep::kHistory, "A", 1, 10, {});
  history.write(bytes("three"), ClipboardKeep::kHistory, "A", 1, 10, {});
  history.setEnabled(false);
  check(held(history) == std::vector<std::string>{"three", "one"},
        "turning the history off forgets all but the current and the pinned");
  history.write(bytes("four"), ClipboardKeep::kHistory, "A", 1, 10, {});
  check(held(history) == std::vector<std::string>{"four", "one"}, "and keeps no more");
}

// A summary reads only headers and text, and shows a secret as nothing.
void testSummary() {
  using Formats = std::vector<std::pair<std::string_view, std::string_view>>;
  auto text = desktop::compositor::summarize(
      Formats{{"text/html", "<b>x</b>"}, {"text/plain", "  first\tline\n\nsecond\x01 "}}, false);
  check(text.kind == ClipboardSummary::Kind::kText && text.text == "first line second",
        "text shows its start on one line");
  std::string long_(1000, 'a');
  long_[255] = '\xc3';
  long_[256] = '\xa9';
  auto cut = desktop::compositor::summarize(Formats{{"text/plain", long_}}, false);
  check(cut.text.size() == 255, "a summary is cut at a whole character");

  std::string png("\x89PNG\r\n\x1a\n\0\0\0\x0dIHDR\0\0\x07\x80\0\0\x04\x38", 24);
  auto image = desktop::compositor::summarize(Formats{{"image/png", png}}, false);
  check(image.kind == ClipboardSummary::Kind::kImage && image.text == "png" &&
            image.width == 1920 && image.height == 1080,
        "a PNG's size comes from its header");
  std::string jpeg("\xff\xd8\xff\xe0\0\x04xx\xff\xc0\0\x11\x08\x02\x58\x03\x20", 19);
  auto photo = desktop::compositor::summarize(Formats{{"image/jpeg", jpeg}}, false);
  check(photo.width == 800 && photo.height == 600, "a JPEG's size comes from its frame header");
  auto broken = desktop::compositor::summarize(Formats{{"image/png", "\x89PN"}}, false);
  check(broken.kind == ClipboardSummary::Kind::kImage && broken.width == 0,
        "a header too short gives no size");

  std::string files = std::string("copy") + '\0' + "/Home/report.txt" + '\0' + "/Home/b";
  auto listed = desktop::compositor::summarize(
      Formats{{desktop::window::kClipboardFiles, files}, {"text/plain", "/Home/report.txt"}},
      false);
  check(listed.kind == ClipboardSummary::Kind::kFiles && listed.count == 2 &&
            listed.text == "report.txt",
        "files show how many and the first one's name");
  auto secret = desktop::compositor::summarize(Formats{{"text/plain", "hunter2"}}, true);
  check(secret.kind == ClipboardSummary::Kind::kSecret && secret.text.empty(),
        "a secret shows nothing");
  auto other = desktop::compositor::summarize(Formats{{"chromium/x-web-custom-data", "x"}}, false);
  check(other.kind == ClipboardSummary::Kind::kOther && other.text == "chromium/x-web-custom-data",
        "anything else shows its first format");
}
} // namespace

int main() {
  testOrder();
  testTransient();
  testAmend();
  testBounds();
  testPinned();
  testDisabled();
  testSummary();
  if (failures) {
    fprintf(stderr, "%d clipboard history checks failed.\n", failures);
    return 1;
  }
  return 0;
}
