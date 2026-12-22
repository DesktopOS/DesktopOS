/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   File type tests
 **********************************************************/
#include <applications/ranking.h>
#include <applications/types.h>

#include <cstdio>
#include <media/streams.h>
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

  // The engine names each container it tells apart by a type of the registry's, which is what a
  // media extension claims to read.
  for (const auto &container : desktop::media::kContainerTypes) {
    expect(!types.lineage(container.type).empty(),
           "Every container the media engine identifies is a registered type.");
  }

  expect(types.byExtension("Picture.PNG") == "image/png", "Extensions ignore case.");
  expect(types.byExtension("/Home/archive.tar.gz") == "application/gzip",
         "The extension is after the last dot.");
  expect(types.byExtension(".zshrc").empty() && types.byExtension("notes.").empty() &&
             types.byExtension("notes").empty(),
         "A leading dot, a trailing one or none is no extension.");
  expect(types.byExtension("dir.png/notes").empty(), "A folder's extension is not the file's.");

  expect(types.describe("Picture.PNG") == types.find("image/png")->description,
         "A name is described as the type its extension names.");
  expect(types.describe("pictures.png", true) == types.find(kFolderType)->description,
         "A folder is a folder whatever its name.");
  expect(types.describe("save.Xyz7") == "XYZ7 file",
         "An extension no type has describes the file itself.");
  expect(types.describe("notes") == "File" && types.describe(".zshrc") == "File" &&
             types.describe("libz.so.1") == "File" && types.describe("notes.txt~") == "File",
         "A name with no extension of letters is a file.");
  expect(Types().describe("picture.png") == "PNG file" && Types().describe("a", true) == "Folder",
         "Without a registry, files are described by their extensions.");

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

  auto boxed = [](std::string_view brand) {
    return std::string("\0\0\0\x20"
                       "ftyp",
                       8) +
           std::string(brand);
  };
  expect(types.identify(bytes(boxed("iso5")), "x") == "video/mp4" &&
             types.identify(bytes(boxed("M4A ")), "x") == "audio/mp4" &&
             types.identify(bytes(boxed("qt  ")), "x") == "video/quicktime",
         "An MP4 file's brand says what it holds.");
  expect(types.identify(bytes(boxed("isom")), "song.m4a") == "audio/mp4" &&
             types.conforms("audio/mp4", "audio/*") && types.conforms("audio/mp4", "video/*"),
         "MPEG-4 sound is sound, and an MP4 container that holds only sound is named so.");
  const std::string ebml("\x1a\x45\xdf\xa3", 4);
  expect(types.identify(bytes(ebml), "movie") == "video/x-matroska" &&
             types.identify(bytes(ebml), "clip.webm") == "video/webm" &&
             types.identify(bytes(ebml), "song.mka") == "audio/x-matroska",
         "WebM is Matroska, which its name or what it holds can narrow.");
  expect(types.identify(bytes("OggS"), "clip.ogv") == "video/ogg" &&
             types.identify(bytes("OggS"), "song") == "audio/ogg",
         "Ogg is sound unless its name says it is video.");
  std::string transport(400, '\0');
  transport[0] = transport[188] = transport[376] = '\x47';
  expect(types.identify(bytes(transport), "x") == "video/mp2t" &&
             types.identify(bytes("let a = 1;\n"), "main.ts") == "text/plain",
         "A transport stream is known by its packets, so text named .ts stays text.");
  expect(types.identify(bytes(std::string("\xff\xf1\x50\x80", 4)), "x") == "audio/aac" &&
             types.identify(bytes(std::string("\xff\xfb\x90\x00", 4)), "x") != "audio/aac",
         "ADTS is AAC, and an MP3 frame is not.");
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

// The order the Open service chooses applications in (applications/ranking.h), over the installed
// registry and a few handlers as the catalog lists them, by name.
void ranking(const Types &types) {
  auto handler = [](std::string name, std::string bundle, std::vector<std::string> opens,
                    std::vector<std::string> schemes = {}) {
    Handler made;
    made.name = name;
    made.program = name;
    made.bundle = bundle;
    made.path = bundle.empty() ? "/Desktop/Apps/" + name : bundle + "/" + name;
    made.types = std::move(opens);
    made.schemes = std::move(schemes);
    return made;
  };
  const std::vector<Handler> handlers = {
      handler("Chromium", "/User/Apps/Chromium", {"text/html", "image/*"}, {"http", "https"}),
      handler("Editor", {}, {"text/plain"}),
      handler("Terminal", {}, {"text/plain"}),
      handler("Viewer", {}, {"image/*"}),
  };
  auto names = [&](const Chosen &chosen, std::vector<std::string> asked) {
    std::vector<std::string> ranked;
    for (const auto &each : rank(handlers, types, chosen, asked)) {
      ranked.push_back(each.handler->name + (each.chosen ? "*" : ""));
    }
    return ranked;
  };
  using Names = std::vector<std::string>;
  expect(names({}, {"text/plain"}) == Names{"Editor", "Terminal"},
         "Applications that declare a type alike are ranked by name.");
  expect(names({}, {"text/html"}) == Names{"Chromium", "Editor", "Terminal"},
         "One that declares the type itself comes before those that declare a broader one.");
  expect(names({}, {"image/png"}) == Names{"Viewer", "Chromium"},
         "The system's programs come before bundles that declare the same type.");
  expect(names({}, {"image/png", "text/plain"}).empty(), "Nothing opens a picture and text.");
  expect(names({}, {"application/pdf"}).empty(), "Nothing opens what none declares.");

  const Chosen text = {{"text/plain", "Terminal"}};
  expect(names(text, {"text/plain"}) == Names{"Terminal*", "Editor"},
         "The application chosen for a type comes first.");
  expect(names(text, {"text/x-c++src"}) == Names{"Terminal*", "Editor"},
         "A choice for a type covers the types that conform to it.");
  expect(names(text, {"text/html"}) == Names{"Chromium", "Editor", "Terminal"},
         "Except one that an application declares in particular.");
  const Chosen html = {{"text/plain", "Terminal"}, {"text/html", "Editor"}};
  expect(names(html, {"text/html"}) == Names{"Editor*", "Chromium", "Terminal"},
         "Or one with a choice of its own.");
  expect(names({{"text/plain", "/User/Apps/Gone/Gone"}}, {"text/plain"}) ==
             Names{"Editor", "Terminal"},
         "A choice of an application that is not installed is passed over.");
  expect(names({{"image/*", "/User/Apps/Chromium/Chromium"}}, {"image/gif"}) ==
             Names{"Chromium*", "Viewer"},
         "A bundle is chosen by its program's path.");

  auto schemes = [&](const Chosen &chosen, std::string_view scheme) {
    std::vector<std::string> ranked;
    for (const auto &each : rankScheme(handlers, chosen, scheme)) {
      ranked.push_back(each.handler->name + (each.chosen ? "*" : ""));
    }
    return ranked;
  };
  expect(schemes({}, "https") == Names{"Chromium"} && schemes({}, "ftp").empty(),
         "URLs go to the applications that declare their scheme.");
  expect(schemes({{"https", "Editor"}}, "https") == Names{"Chromium"},
         "A choice of an application that does not open the scheme is passed over.");

  // Entries a program keeps for itself, as Chromium keeps its web apps: after every application
  // that declares what they open, however particularly, unless a person chooses one.
  auto entry = [&](std::string name, std::string id, std::vector<std::string> opens,
                   std::vector<std::string> schemes = {}) {
    auto made = handler(name, "/User/Apps/Chromium", std::move(opens), std::move(schemes));
    made.program = "Chromium";
    made.path = "/User/Apps/Chromium/Chromium";
    made.kept = std::move(id);
    made.arguments = {"--app-id=" + made.kept};
    return made;
  };
  auto withEntries = handlers;
  withEntries.push_back(entry("Notes", "notes", {"text/markdown"}, {"mailto", "https"}));
  withEntries.push_back(entry("Archives", "archives", {"application/zip"}));
  withEntries.push_back(entry("Albums", "albums", {"image/*"}));
  auto ranked = [&](const Chosen &chosen, std::vector<std::string> asked) {
    std::vector<std::string> made;
    for (const auto &each : rank(withEntries, types, chosen, asked)) {
      made.push_back(each.handler->name + (each.chosen ? "*" : ""));
    }
    return made;
  };
  expect(ranked({}, {"text/markdown"}) == Names{"Editor", "Terminal", "Notes"},
         "A kept entry comes after every application that opens the type, even one that declares "
         "only a broader type.");
  expect(ranked({}, {"image/png"}) == Names{"Viewer", "Chromium", "Albums"},
         "A kept entry comes after bundles too.");
  expect(ranked({}, {"application/zip"}) == Names{"Archives"},
         "A kept entry is first where nothing declares the type.");
  const auto notes = entryIdentity("/User/Apps/Chromium/Chromium", "notes");
  expect(ranked({{"text/markdown", notes}}, {"text/markdown"}) ==
             Names{"Notes*", "Editor", "Terminal"},
         "A person chooses a kept entry by its identity.");
  expect(ranked({{"text/plain", notes}}, {"text/markdown"}) ==
             Names{"Notes*", "Editor", "Terminal"},
         "A choice of a kept entry for a broader type covers the narrower one it opens.");
  expect(ranked({{"text/plain", notes}}, {"text/plain"}) == Names{"Editor", "Terminal"},
         "A choice of a kept entry that does not open the type is passed over.");
  auto entrySchemes = [&](const Chosen &chosen, std::string_view scheme) {
    std::vector<std::string> made;
    for (const auto &each : rankScheme(withEntries, chosen, scheme)) {
      made.push_back(each.handler->name + (each.chosen ? "*" : ""));
    }
    return made;
  };
  expect(entrySchemes({}, "mailto") == Names{"Notes"},
         "A kept entry opens a scheme nothing declares.");
  expect(entrySchemes({}, "https") == Names{"Chromium", "Notes"},
         "A kept entry comes after the applications that declare its scheme.");
  expect(entrySchemes({{"https", notes}}, "https") == Names{"Notes*", "Chromium"},
         "Unless a person chooses it.");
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
    ranking(types);
  }

  if (failures) {
    std::fprintf(stderr, "%d file type checks failed.\n", failures);
  }
  return failures ? 1 : 0;
}
} // namespace
} // namespace desktop::applications

int main() { return desktop::applications::run(TYPES_REGISTRY); }
