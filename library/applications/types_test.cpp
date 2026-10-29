/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   File type tests
 **********************************************************/
#include <applications/types.h>

#include <cstdio>
#include <span>
#include <string>
#include <vector>

namespace desktop::applications {
namespace {

int failures = 0;

void expect(bool condition, const char *what) {
  if (!condition) {
    std::fprintf(stderr, "FAILED: %s\n", what);
    ++failures;
  }
}

std::span<const unsigned char> bytes(std::string_view text) {
  return {reinterpret_cast<const unsigned char *>(text.data()), text.size()};
}

// A registry of the base types and `more`, which is JSON members to follow them.
std::string registry(const std::string &more) {
  return R"({"types": {
    "application/octet-stream": {"description": "Data"},
    "inode/directory": {"description": "Folder"},
    "text/plain": {"description": "Text", "conforms": ["application/octet-stream"]})" +
         (more.empty() ? std::string() : ", " + more) + "}}";
}

bool refused(const std::string &text, const char *containing) {
  Types types;
  std::string error;
  return !types.parse(text, error) && (error.find(containing) != std::string::npos);
}

void parsing() {
  Types types;
  std::string error;
  expect(types.parse(registry(""), error), "The base types alone are a registry.");
  expect(refused(R"({"types": {"text/plain": {"description": "Text"}}})", "does not define"),
         "A registry without the base types is refused.");
  expect(refused(registry(R"("Text/Rich": {"description": "Rich"})"), "lower case"),
         "A type name in upper case is refused.");
  expect(refused(registry(R"("rich": {"description": "Rich"})"), "media type"),
         "A type name without a subtype is refused.");
  expect(refused(registry(R"("text/rich": {"description": "Rich", "colour": 1})"), "unknown"),
         "An unknown key is refused.");
  expect(refused(registry(R"("text/rich": {"conforms": ["text/plain"]})"), "description"),
         "A type without a description is refused.");
  expect(refused(registry(R"("text/rich": {"description": "Rich", "conforms": ["text/bold"]})"),
                 "not defined"),
         "Conforming to an undefined type is refused.");
  expect(refused(registry(R"("text/a": {"description": "A", "conforms": ["text/b"]},
                             "text/b": {"description": "B", "conforms": ["text/a"]})"),
                 "conforms to it"),
         "A cycle of conformance is refused.");
  expect(refused(registry(R"("text/a": {"description": "A", "extensions": ["a"]},
                             "text/b": {"description": "B", "extensions": ["a"]})"),
                 "more than one"),
         "An extension naming two types is refused.");
  expect(refused(registry(R"("text/a": {"description": "A", "extensions": [".a"]})"), "dots"),
         "An extension with a dot is refused.");
  expect(
      refused(
          registry(R"("text/a": {"description": "A", "magic": [{"offset": 4095, "text": "ab"}]})"),
          "past the first"),
      "A condition past what is read is refused.");
  expect(refused(registry(R"("text/a": {"description": "A", "magic": [{"bytes": "ABCD"}]})"),
                 "hexadecimal"),
         "Bytes in upper-case hexadecimal are refused.");
  expect(refused(
             registry(
                 R"("text/a": {"description": "A", "magic": [{"bytes": "ab", "caseless": true}]})"),
             "caseless"),
         "Caseless bytes are refused.");
}

void installed(const Types &types) {
  expect(types.conforms("text/html", "text/plain") &&
             types.conforms("text/html", "application/octet-stream"),
         "HTML conforms to text, and so to data.");
  expect(!types.conforms("text/plain", "text/html"), "Text does not conform to HTML.");
  expect(!types.conforms("inode/directory", "application/octet-stream"), "A folder is not data.");
  expect(!types.conforms("text/unknown", "text/unknown"), "An unknown type conforms to nothing.");

  expect(types.lineage("image/svg+xml") == std::vector<std::string>{"image/svg+xml", "image/*",
                                                                    "application/xml", "text/plain",
                                                                    "application/octet-stream"},
         "A lineage is nearest first, with each type after those that conform to it.");
  expect(types.lineage("text/unknown").empty(), "An unknown type has no lineage.");

  expect(types.byExtension("Picture.PNG") == "image/png", "Extensions ignore case.");
  expect(types.byExtension("/Home/archive.tar.gz") == "application/gzip",
         "The extension is after the last dot.");
  expect(types.byExtension(".zshrc").empty() && types.byExtension("notes.").empty() &&
             types.byExtension("notes").empty(),
         "A leading dot, a trailing one or none is no extension.");
  expect(types.byExtension("dir.png/notes").empty(), "A folder's extension is not the file's.");

  const std::string png("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16);
  expect(types.identify(bytes(png), "picture.png") == "image/png", "A PNG is a PNG.");
  expect(types.identify(bytes(png), "picture.txt") == "image/png",
         "Contents decide over an extension they contradict.");
  expect(types.identify(bytes(png), "picture") == "image/png", "A PNG needs no extension.");

  expect(types.identify(bytes("int main() {}\n"), "main.cpp") == "text/x-c++src",
         "Text is made specific by its extension.");
  expect(types.identify(bytes("int main() {}\n"), "main") == "text/plain",
         "Text without an extension is text.");
  expect(types.identify(bytes("plain words"), "picture.png") == "text/plain",
         "Text named as a picture is text.");
  expect(types.identify(bytes("BM notes for the meeting"), "notes.txt") == "text/plain" &&
             types.identify(bytes("true\n"), "flag") == "text/plain",
         "Text that begins as a format's mark might is still text.");
  expect(types.identify(bytes("<!DOCTYPE html><title>a</title>"), "page.txt") == "text/html",
         "HTML is known by its contents.");
  expect(types.identify(bytes("<HTML><BODY>"), "page") == "text/html",
         "A caseless mark ignores case.");
  expect(types.identify(bytes("<?xml version=\"1.0\"?><svg/>"), "drawing.svg") == "image/svg+xml",
         "XML named as SVG is SVG, which conforms to XML.");
  expect(types.identify(bytes("<?xml version=\"1.0\"?><svg/>"), "drawing.html") ==
             "application/xml",
         "XML named as HTML is XML.");

  expect(types.identify({}, "settings.json") == "application/json",
         "An empty file is the type of its extension.");
  expect(types.identify({}, "notes") == "text/plain", "An empty file without one is text.");

  const std::string binary("\x01\x02\x03\x00\xff", 5);
  expect(types.identify(bytes(binary), "blob") == "application/octet-stream",
         "Unmarked binary contents are data.");
  expect(types.identify(bytes(binary), "notes.txt") == "application/octet-stream",
         "Binary contents named as text are data.");
  expect(types.identify(bytes(binary), "song.flac") == "audio/flac",
         "Binary contents take a binary extension.");

  expect(types.identify(bytes(std::string("RIFF\0\0\0\0WAVEfmt ", 16)), "x") == "audio/wav" &&
             types.identify(bytes(std::string("RIFF\0\0\0\0WEBPVP8 ", 16)), "x") == "image/webp",
         "Every condition of a mark must hold.");
  expect(types.identify(bytes(std::string("\0\0\0\x20"
                                          "ftypavif",
                                          12)),
                        "x") == "image/avif",
         "A condition may be past the start.");
  expect(types.identify(bytes(png), "folder.png", true) == "inode/directory",
         "A folder is a folder.");

  expect(types.common({"image/png", "image/jpeg"}) == "image/*" &&
             types.common({"text/html", "application/json"}) == "text/plain" &&
             types.common({"image/png", "text/plain"}) == "application/octet-stream" &&
             types.common({"image/png"}) == "image/png",
         "Types share the nearest type they all conform to.");
  expect(types.common({"inode/directory", "image/png"}) == "application/octet-stream",
         "A folder and a file share nothing.");
}

void text() {
  expect(looksLikeText(bytes("caf\xc3\xa9 \xe2\x82\xac\t\r\n\x1b[1m")),
         "UTF-8 with tabs, line breaks and Escape is text.");
  expect(!looksLikeText(bytes(std::string("a\0b", 3))), "A NUL is not text.");
  expect(!looksLikeText(bytes("\xc3\x28")), "A broken sequence is not text.");
  expect(!looksLikeText(bytes("\xc0\xaf")), "An overlong form is not text.");
  expect(!looksLikeText(bytes("\xed\xa0\x80")), "A surrogate is not text.");
  expect(looksLikeText(bytes("ends with \xe2\x82")), "A character cut off at the end is text.");
}

int run(const char *installedPath) {
  parsing();
  text();

  Types types;
  std::string error;
  if (!types.read(installedPath, error)) {
    std::fprintf(stderr, "FAILED: the installed registry: %s.\n", error.c_str());
    ++failures;
  } else {
    installed(types);
  }

  if (failures) {
    std::fprintf(stderr, "%d file type checks failed.\n", failures);
  }
  return failures ? 1 : 0;
}
} // namespace
} // namespace desktop::applications

int main() { return desktop::applications::run(TYPES_REGISTRY); }
