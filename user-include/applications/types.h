/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   File types
 **********************************************************/
#pragma once
#include <cstddef>
#include <desktop/export.h>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The system's registry of file types, which the build compiles into the sealed volume: each a
// media type, with the broader types it conforms to, the extensions that name it and the bytes that
// mark its contents. See services/open.md#file-types.
namespace desktop::applications {

// Where the system's registry is installed.
inline constexpr const char *kTypesPath = "/Desktop/Data/Types.json";

// The types every registry defines: what any file's contents are, a folder, and text, which text
// formats conform to.
inline constexpr std::string_view kDataType = "application/octet-stream";
inline constexpr std::string_view kFolderType = "inode/directory";
inline constexpr std::string_view kTextType = "text/plain";

// One condition on a file's first bytes: `bytes` found at `offset`, ignoring the case of ASCII
// letters if `caseless`.
struct Condition {
  size_t offset = 0;
  std::string bytes;
  bool caseless = false;

  bool operator==(const Condition &) const = default;
};

struct Type {
  // How much of a file is read to identify it, which every condition lies within.
  static constexpr size_t kHead = 4096;

  // Bounds on what a type declares, so a mistake in the registry is found by the build.
  static constexpr size_t kMaximumName = 127;
  static constexpr size_t kMaximumExtension = 16;

  // The media type, in lower case.
  std::string name;

  // What a person is shown for it, such as "PNG image".
  std::string description;

  // The types it is a kind of, nearest first: HTML conforms to text.
  std::vector<std::string> conforms;

  // The extensions that name it, in lower case and without the dot. Each names one type.
  std::vector<std::string> extensions;

  // Its marks: a file's head is of this type if every condition of any one of them holds.
  std::vector<std::vector<Condition>> magic;

  bool operator==(const Type &) const = default;
};

// A registry, read from its JSON. Built on the build machine too, where the build checks the
// registry it installs and the manifests that name its types.
class Export Types {
public:
  // Parses a registry. False, with `error` set, if it is not one: an unknown key or type, a cycle
  // of conformance, an extension named twice, a condition past kHead, or a missing base type.
  bool parse(std::string_view text, std::string &error);

  // Reads and parses the registry at `path`.
  bool read(const std::string &path, std::string &error);

  // In the registry's order.
  const std::vector<Type> &types() const { return types_; }

  // The type named `name`, or null.
  const Type *find(std::string_view name) const;

  // Whether `type` is `broader` or conforms to it, directly or through types it conforms to.
  bool conforms(std::string_view type, std::string_view broader) const;

  // `type` and every type it conforms to, nearest first: breadth first, each once. Empty for a
  // type the registry does not have.
  std::vector<std::string> lineage(std::string_view type) const;

  // The type an extension names, from the last dot of `name` on, or empty. A name whose only dot
  // begins it, such as .zshrc, has no extension.
  std::string byExtension(std::string_view name) const;

  // What a person is shown for the type of a file known only by its name, as a folder's listing
  // knows it: the description of the type its extension names, or "XYZ file" for an extension no
  // type has, or "File" without one of letters and digits. `folder` is for a folder, whatever its
  // name. The contents may be of another type (identify).
  std::string describe(std::string_view name, bool folder = false) const;

  // The type of a file named `name` whose first bytes are `head`, at most kHead of them: the type
  // its contents are marked as, or text, or data, made more specific by its extension where the
  // extension names a type that conforms to it. A file with no contents is the type of its
  // extension, or text. `folder` is for a folder, which is kFolderType whatever its name.
  std::string identify(std::span<const unsigned char> head, std::string_view name,
                       bool folder = false) const;

  // The nearest type every one of `types` conforms to, or kDataType when they share none.
  std::string common(const std::vector<std::string> &types) const;

private:
  std::vector<Type> types_;
};

// Whether `name` is written as a media type is: a top-level name and a subtype, each of lower-case
// letters, digits and the symbols RFC 6838 allows after the first character, or a subtype of `*`
// for a family of types. Inline, as is isScheme, so the manifest parser checks a handler's
// declaration without the registry.
inline bool isTypeName(std::string_view name) {
  auto part = [](std::string_view part) {
    auto plain = [](char character) {
      return ((character >= 'a') && (character <= 'z')) ||
             ((character >= '0') && (character <= '9'));
    };
    if (part.empty() || !plain(part.front())) {
      return false;
    }
    for (auto character : part) {
      if (!plain(character) &&
          (std::string_view("!#$&^_.+-").find(character) == std::string_view::npos)) {
        return false;
      }
    }
    return true;
  };
  auto slash = name.find('/');
  if ((slash == std::string_view::npos) || (name.size() > Type::kMaximumName)) {
    return false;
  }
  auto subtype = name.substr(slash + 1);
  return part(name.substr(0, slash)) && ((subtype == "*") || part(subtype));
}

// Whether `scheme` is written as a URL's scheme is, in lower case: a letter, then letters, digits,
// `+`, `-` and `.` (RFC 3986), at most kMaximumScheme bytes.
inline constexpr size_t kMaximumScheme = 32;
inline bool isScheme(std::string_view scheme) {
  if (scheme.empty() || (scheme.size() > kMaximumScheme) || (scheme.front() < 'a') ||
      (scheme.front() > 'z')) {
    return false;
  }
  for (auto character : scheme) {
    if (!(((character >= 'a') && (character <= 'z')) ||
          ((character >= '0') && (character <= '9')) || (character == '+') || (character == '-') ||
          (character == '.'))) {
      return false;
    }
  }
  return true;
}

// Whether `head` reads as text: UTF-8, with no control characters but tab, line and page breaks
// and Escape. A character cut off by the end of the head counts.
Export bool looksLikeText(std::span<const unsigned char> head);

} // namespace desktop::applications
