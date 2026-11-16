/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   The pictures documents carry of themselves, for a preview
 *   Desktop Applications
 **********************************************************/
#include <algorithm>
#include <archive.h>
#include <archive_entry.h>
#include <cstring>
#include <expat.h>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "previewer.h"

// Documents kept as Zip archives of their parts, Office Open XML, OpenDocument, EPUB and iWork, and
// comic books kept as Zip archives of their pages, are shown as the picture they carry of
// themselves, read out of the archive with libarchive: a thumbnail, a book's cover, or a comic's
// first page. See library/ui/files.md#documents-that-carry-a-picture.
namespace desktop::ui::files::previewer {
namespace {

// The most of any one part read, which a thumbnail or a package file is far within.
constexpr size_t kLargestPart = 16u << 20;

// The names of the entries of the Zip archive `contents` hold, in its order, or none for anything
// else.
std::vector<std::string> namesOf(const SkData &contents) {
  std::vector<std::string> names;
  auto *archive = archive_read_new();
  archive_read_support_format_zip(archive);
  if (archive_read_open_memory(archive, contents.data(), contents.size()) == ARCHIVE_OK) {
    struct archive_entry *entry = nullptr;
    while (archive_read_next_header(archive, &entry) == ARCHIVE_OK && names.size() < 100000) {
      if (archive_entry_filetype(entry) == AE_IFREG) {
        const char *name = archive_entry_pathname_utf8(entry);
        names.emplace_back(name ? name : "");
      }
    }
  }
  archive_read_free(archive);
  return names;
}

// The parts of the Zip archive `contents` hold named `wanted`, those it has, each up to
// kLargestPart.
std::map<std::string, std::string> partsOf(const SkData &contents,
                                           const std::vector<std::string> &wanted) {
  std::map<std::string, std::string> parts;
  auto *archive = archive_read_new();
  archive_read_support_format_zip(archive);
  if (archive_read_open_memory(archive, contents.data(), contents.size()) == ARCHIVE_OK) {
    struct archive_entry *entry = nullptr;
    while (parts.size() < wanted.size() &&
           archive_read_next_header(archive, &entry) == ARCHIVE_OK) {
      const char *name = archive_entry_pathname_utf8(entry);
      if (!name || std::find(wanted.begin(), wanted.end(), name) == wanted.end()) {
        continue;
      }
      std::string part;
      char buffer[65536];
      la_ssize_t got = 0;
      while ((got = archive_read_data(archive, buffer, sizeof(buffer))) > 0 &&
             part.size() < kLargestPart) {
        part.append(buffer, static_cast<size_t>(got));
      }
      if (got >= 0 && part.size() <= kLargestPart) {
        parts.emplace(name, std::move(part));
      }
    }
  }
  archive_read_free(archive);
  return parts;
}

// An XML document's elements, each by its name without its namespace prefix, with its attributes
// the same way, and the text directly in it, in document order.
struct Element {
  std::string name;
  std::map<std::string, std::string> attributes;
  std::string text;
};

std::string_view local(std::string_view name) {
  auto colon = name.rfind(':');
  return colon == std::string_view::npos ? name : name.substr(colon + 1);
}

std::vector<Element> elementsOf(std::string_view xml) {
  struct State {
    std::vector<Element> elements;
    std::vector<size_t> open;
  } state;
  auto *parser = XML_ParserCreate("UTF-8");
  if (!parser) {
    return {};
  }
  XML_SetUserData(parser, &state);
  XML_SetElementHandler(
      parser,
      [](void *data, const XML_Char *name, const XML_Char **attributes) {
        auto &state = *static_cast<State *>(data);
        Element element;
        element.name = local(name);
        for (size_t at = 0; attributes[at] && attributes[at + 1]; at += 2) {
          element.attributes.emplace(local(attributes[at]), attributes[at + 1]);
        }
        state.open.push_back(state.elements.size());
        state.elements.push_back(std::move(element));
      },
      [](void *data, const XML_Char *) {
        auto &state = *static_cast<State *>(data);
        if (!state.open.empty()) {
          state.open.pop_back();
        }
      });
  XML_SetCharacterDataHandler(parser, [](void *data, const XML_Char *text, int length) {
    auto &state = *static_cast<State *>(data);
    if (!state.open.empty() && length > 0) {
      state.elements[state.open.back()].text.append(text, static_cast<size_t>(length));
    }
  });
  auto parsed = XML_Parse(parser, xml.data(), static_cast<int>(xml.size()), 1) == XML_STATUS_OK;
  XML_ParserFree(parser);
  return parsed ? std::move(state.elements) : std::vector<Element>();
}

const Element *find(const std::vector<Element> &elements,
                    const std::function<bool(const Element &)> &matches) {
  auto found = std::find_if(elements.begin(), elements.end(), matches);
  return found == elements.end() ? nullptr : &*found;
}

std::string attribute(const Element *element, const std::string &name) {
  if (!element) {
    return {};
  }
  auto found = element->attributes.find(name);
  return found == element->attributes.end() ? std::string() : found->second;
}

std::string trimmed(std::string text) {
  auto start = text.find_first_not_of(" \t\r\n");
  auto end = text.find_last_not_of(" \t\r\n");
  return start == std::string::npos ? std::string() : text.substr(start, end - start + 1);
}

// `path` resolved against the folder `from` is in, as a package's references are: "../" goes up,
// and a path beginning with "/" starts at the archive's root.
std::string resolved(const std::string &from, std::string path) {
  std::string folder;
  if (path.starts_with('/')) {
    path.erase(0, 1);
  } else if (auto slash = from.rfind('/'); slash != std::string::npos) {
    folder = from.substr(0, slash + 1);
  }
  auto whole = folder + path;
  std::vector<std::string> kept;
  size_t start = 0;
  while (start <= whole.size()) {
    auto end = whole.find('/', start);
    auto part = whole.substr(start, end == std::string::npos ? std::string::npos : end - start);
    if (part == "..") {
      if (!kept.empty()) {
        kept.pop_back();
      }
    } else if (!part.empty() && part != ".") {
      kept.push_back(part);
    }
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  std::string result;
  for (const auto &part : kept) {
    result += (result.empty() ? "" : "/") + part;
  }
  // References in a package are URLs: a space is %20.
  for (size_t at = result.find("%20"); at != std::string::npos; at = result.find("%20", at)) {
    result.replace(at, 3, " ");
  }
  return result;
}

bool pictureName(std::string_view name) {
  auto dot = name.rfind('.');
  if (dot == std::string_view::npos) {
    return false;
  }
  std::string extension(name.substr(dot + 1));
  for (auto &character : extension) {
    character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  }
  return extension == "jpg" || extension == "jpeg" || extension == "png" || extension == "gif" ||
         extension == "webp" || extension == "avif" || extension == "bmp";
}

// What kind of document the Zip archive `contents` hold is, if it is one this knows, and where the
// picture it carries is, if it carries one, and what it says its title is.
struct Recognized {
  std::string format;
  std::string picture;
  std::string title;
};

std::optional<Recognized> recognize(const SkData &contents) {
  auto names = namesOf(contents);
  if (names.empty()) {
    return std::nullopt;
  }
  auto has = [&names](std::string_view name) {
    return std::find(names.begin(), names.end(), name) != names.end();
  };

  // OpenDocument and EPUB say what they are in a part named mimetype, which comes first.
  if (has("mimetype")) {
    auto parts = partsOf(contents, {"mimetype", "META-INF/container.xml"});
    auto mimetype = trimmed(parts["mimetype"]);
    if (mimetype.starts_with("application/vnd.oasis.opendocument.")) {
      auto kind = mimetype.substr(std::strlen("application/vnd.oasis.opendocument."));
      Recognized found;
      found.format = kind.starts_with("text")           ? "OpenDocument text"
                     : kind.starts_with("spreadsheet")  ? "OpenDocument spreadsheet"
                     : kind.starts_with("presentation") ? "OpenDocument presentation"
                     : kind.starts_with("graphics")     ? "OpenDocument drawing"
                                                        : "OpenDocument";
      if (has("Thumbnails/thumbnail.png")) {
        found.picture = "Thumbnails/thumbnail.png";
      }
      if (has("meta.xml")) {
        auto meta = elementsOf(partsOf(contents, {"meta.xml"})["meta.xml"]);
        if (const auto *title = find(meta, [](const Element &e) { return e.name == "title"; })) {
          found.title = trimmed(title->text);
        }
      }
      return found;
    }
    if (mimetype == "application/epub+zip") {
      // The package file container.xml names, and in it the cover: the item whose properties say
      // it is the cover image (EPUB 3), or the one the cover meta names (EPUB 2).
      Recognized found;
      found.format = "EPUB book";
      auto container = elementsOf(parts["META-INF/container.xml"]);
      auto package = attribute(
          find(container, [](const Element &e) { return e.name == "rootfile"; }), "full-path");
      if (package.empty()) {
        return found;
      }
      auto opf = elementsOf(partsOf(contents, {package})[package]);
      if (const auto *title = find(opf, [](const Element &e) { return e.name == "title"; })) {
        found.title = trimmed(title->text);
      }
      const auto *cover = find(opf, [](const Element &e) {
        if (e.name != "item") {
          return false;
        }
        auto properties = e.attributes.find("properties");
        return properties != e.attributes.end() &&
               properties->second.find("cover-image") != std::string::npos;
      });
      if (!cover) {
        auto id = attribute(find(opf,
                                 [](const Element &e) {
                                   auto name = e.attributes.find("name");
                                   return e.name == "meta" && name != e.attributes.end() &&
                                          name->second == "cover";
                                 }),
                            "content");
        cover = find(opf, [&id](const Element &e) {
          auto found = e.attributes.find("id");
          return e.name == "item" && !id.empty() && found != e.attributes.end() &&
                 found->second == id;
        });
      }
      if (auto href = attribute(cover, "href"); !href.empty()) {
        found.picture = resolved(package, href);
      }
      return found;
    }
  }

  // Office Open XML names its parts in [Content_Types].xml, and its main part says which program's
  // it is.
  if (has("[Content_Types].xml")) {
    Recognized found;
    found.format = has("word/document.xml")      ? "Word document"
                   : has("xl/workbook.xml")      ? "Excel workbook"
                   : has("ppt/presentation.xml") ? "PowerPoint presentation"
                   : has("visio/document.xml")   ? "Visio drawing"
                                                 : "Office document";
    for (const char *thumbnail :
         {"docProps/thumbnail.jpeg", "docProps/thumbnail.jpg", "docProps/thumbnail.png"}) {
      if (has(thumbnail)) {
        found.picture = thumbnail;
        break;
      }
    }
    if (has("docProps/core.xml")) {
      auto core = elementsOf(partsOf(contents, {"docProps/core.xml"})["docProps/core.xml"]);
      if (const auto *title = find(core, [](const Element &e) { return e.name == "title"; })) {
        found.title = trimmed(title->text);
      }
    }
    return found;
  }

  // iWork keeps its document in Index/, with a preview beside it.
  if (std::any_of(names.begin(), names.end(),
                  [](const std::string &name) { return name.starts_with("Index/"); }) &&
      (has("preview.jpg") || has("QuickLook/Thumbnail.jpg"))) {
    return Recognized{
        "iWork document", has("preview.jpg") ? "preview.jpg" : "QuickLook/Thumbnail.jpg", {}};
  }

  // A comic book is pictures alone, perhaps with a ComicInfo.xml, its first page first by name.
  std::vector<std::string> pages;
  for (const auto &name : names) {
    if (pictureName(name)) {
      pages.push_back(name);
    } else if (name != "ComicInfo.xml") {
      return std::nullopt;
    }
  }
  if (!pages.empty()) {
    std::sort(pages.begin(), pages.end());
    return Recognized{"comic book", pages.front(), {}};
  }
  return std::nullopt;
}
} // namespace

::PreviewStatus showCarried(const SkData &contents, ::Preview::OpenResults::Builder answer,
                            const std::function<::PreviewStatus(sk_sp<SkData>)> &decode) {
  // A Zip archive's local file header comes first.
  if (contents.size() < 4 || std::memcmp(contents.data(), "PK\x03\x04", 4) != 0) {
    return ::PreviewStatus::UNKNOWN;
  }
  auto found = recognize(contents);
  if (!found) {
    return ::PreviewStatus::UNKNOWN;
  }
  answer.setFormat(found->format);
  answer.setTitle(found->title.substr(0, 200));
  if (found->picture.empty()) {
    // Known, with nothing to show of it, which the window says.
    return ::PreviewStatus::UNKNOWN;
  }
  auto picture = partsOf(contents, {found->picture})[found->picture];
  if (picture.empty()) {
    return ::PreviewStatus::UNKNOWN;
  }
  auto status = decode(SkData::MakeWithCopy(picture.data(), picture.size()));
  if (status == ::PreviewStatus::DECODED) {
    answer.setKind(::PreviewKind::CARRIED);
  }
  return status == ::PreviewStatus::DECODED ? status : ::PreviewStatus::UNKNOWN;
}
} // namespace desktop::ui::files::previewer
