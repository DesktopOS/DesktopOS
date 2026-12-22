/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   File types
 **********************************************************/
#include <applications/types.h>

#include <algorithm>
#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <cstdint>
#include <fcntl.h>
#include <functional>
#include <unistd.h>

namespace desktop::applications {
namespace {

// A registry is a few kilobytes; one far larger is not read.
constexpr size_t kMaximumRegistry = 1024 * 1024;

bool isLowerAscii(char character) { return (character >= 'a') && (character <= 'z'); }

bool isDigit(char character) { return (character >= '0') && (character <= '9'); }

char lowered(char character) {
  return ((character >= 'A') && (character <= 'Z')) ? static_cast<char>(character + ('a' - 'A'))
                                                    : character;
}

bool isExtension(std::string_view extension) {
  return !extension.empty() && (extension.size() <= Type::kMaximumExtension) &&
         std::ranges::all_of(extension, [](char character) {
           return isLowerAscii(character) || isDigit(character) || (character == '+') ||
                  (character == '-') || (character == '_');
         });
}

int hexDigit(char character) {
  if (isDigit(character)) {
    return character - '0';
  }
  if ((character >= 'a') && (character <= 'f')) {
    return character - 'a' + 10;
  }
  return -1;
}

bool text(const boost::json::value &value, std::string &into) {
  if (!value.is_string()) {
    return false;
  }
  into.assign(value.get_string().data(), value.get_string().size());
  return true;
}

bool texts(const boost::json::value &value, std::vector<std::string> &into) {
  auto array = value.if_array();
  if (!array || array->empty()) {
    return false;
  }
  for (const auto &entry : *array) {
    if (!text(entry, into.emplace_back())) {
      return false;
    }
  }
  return true;
}

// One condition: `bytes` as hexadecimal digits or `text` as ASCII, at `offset`, `caseless` only for
// text.
bool parseCondition(const boost::json::value &value, Condition &condition, std::string &error) {
  auto object = value.if_object();
  if (!object) {
    error = "a condition is an object";
    return false;
  }
  for (const auto &member : *object) {
    auto key = member.key();
    if ((key != "offset") && (key != "bytes") && (key != "text") && (key != "caseless")) {
      error = "unknown condition key \"" + std::string(key) + "\"";
      return false;
    }
  }

  if (auto offset = object->if_contains("offset")) {
    if (!offset->is_int64() || (offset->get_int64() < 0)) {
      error = "a condition's offset is a whole number";
      return false;
    }
    condition.offset = static_cast<size_t>(offset->get_int64());
  }

  auto bytes = object->if_contains("bytes");
  auto ascii = object->if_contains("text");
  if ((bytes != nullptr) == (ascii != nullptr)) {
    error = "a condition has either bytes or text";
    return false;
  }
  std::string written;
  if (bytes) {
    if (!text(*bytes, written) || written.empty() || (written.size() % 2)) {
      error = "a condition's bytes are pairs of hexadecimal digits";
      return false;
    }
    for (size_t index = 0; index < written.size(); index += 2) {
      auto high = hexDigit(written[index]);
      auto low = hexDigit(written[index + 1]);
      if ((high < 0) || (low < 0)) {
        error = "a condition's bytes are pairs of lower-case hexadecimal digits";
        return false;
      }
      condition.bytes.push_back(static_cast<char>((high << 4) | low));
    }
  } else {
    if (!text(*ascii, condition.bytes) || condition.bytes.empty() ||
        !std::ranges::all_of(condition.bytes, [](char character) {
          return (character >= 0x20) && (character < 0x7f);
        })) {
      error = "a condition's text is printable ASCII";
      return false;
    }
  }

  if (auto caseless = object->if_contains("caseless")) {
    if (!caseless->is_bool() || bytes) {
      error = "caseless is true or false, for text";
      return false;
    }
    condition.caseless = caseless->get_bool();
  }

  if ((condition.offset > Type::kHead) ||
      (condition.bytes.size() > Type::kHead - condition.offset)) {
    error = "a condition reaches past the first " + std::to_string(Type::kHead) + " bytes";
    return false;
  }
  return true;
}

bool parseType(std::string_view name, const boost::json::value &value, Type &type,
               std::string &error) {
  auto where = [&](const std::string &what) { error = std::string(name) + ": " + what; };
  auto object = value.if_object();
  if (!object) {
    where("a type is an object");
    return false;
  }
  for (const auto &member : *object) {
    auto key = member.key();
    if ((key != "description") && (key != "conforms") && (key != "extensions") &&
        (key != "magic")) {
      where("unknown key \"" + std::string(key) + "\"");
      return false;
    }
  }

  type.name = name;
  auto description = object->if_contains("description");
  if (!description || !text(*description, type.description) || type.description.empty()) {
    where("a type has a description");
    return false;
  }
  if (auto conforms = object->if_contains("conforms")) {
    if (!texts(*conforms, type.conforms)) {
      where("conforms is a list of types");
      return false;
    }
  }
  if (auto extensions = object->if_contains("extensions")) {
    if (!texts(*extensions, type.extensions) ||
        !std::ranges::all_of(type.extensions, isExtension)) {
      where("extensions are a list of lower-case names without dots");
      return false;
    }
  }
  if (auto magic = object->if_contains("magic")) {
    auto alternatives = magic->if_array();
    if (!alternatives || alternatives->empty()) {
      where("magic is a list of marks");
      return false;
    }
    // A mark is one condition, or a list of them that must all hold.
    for (const auto &alternative : *alternatives) {
      auto &conditions = type.magic.emplace_back();
      std::string reason;
      if (auto list = alternative.if_array()) {
        if (list->empty()) {
          where("a mark has a condition");
          return false;
        }
        for (const auto &condition : *list) {
          if (!parseCondition(condition, conditions.emplace_back(), reason)) {
            where(reason);
            return false;
          }
        }
      } else if (!parseCondition(alternative, conditions.emplace_back(), reason)) {
        where(reason);
        return false;
      }
    }
  }
  return true;
}

bool holds(std::span<const unsigned char> head, const Condition &condition) {
  if ((condition.offset > head.size()) ||
      (condition.bytes.size() > head.size() - condition.offset)) {
    return false;
  }
  for (size_t index = 0; index < condition.bytes.size(); ++index) {
    auto byte = static_cast<char>(head[condition.offset + index]);
    auto wanted = condition.bytes[index];
    if (condition.caseless ? (lowered(byte) != lowered(wanted)) : (byte != wanted)) {
      return false;
    }
  }
  return true;
}

// A file name's extension in lower case, from its last dot on, or empty: a name whose only dot
// begins it has none, nor has one with more after the dot than an extension may be.
std::string extensionOf(std::string_view name) {
  auto slash = name.rfind('/');
  if (slash != std::string_view::npos) {
    name.remove_prefix(slash + 1);
  }
  auto dot = name.rfind('.');
  if ((dot == std::string_view::npos) || (dot == 0) || (dot + 1 == name.size()) ||
      (name.size() - dot - 1 > Type::kMaximumExtension)) {
    return {};
  }
  std::string extension;
  for (auto character : name.substr(dot + 1)) {
    extension.push_back(lowered(character));
  }
  return extension;
}

bool marked(std::span<const unsigned char> head, const Type &type) {
  return std::ranges::any_of(type.magic, [&](const std::vector<Condition> &conditions) {
    return std::ranges::all_of(conditions,
                               [&](const Condition &condition) { return holds(head, condition); });
  });
}

} // namespace

bool looksLikeText(std::span<const unsigned char> head) {
  size_t index = 0;
  while (index < head.size()) {
    auto byte = head[index];
    if (byte < 0x80) {
      if (((byte < 0x20) && (byte != '\t') && (byte != '\n') && (byte != '\r') && (byte != '\f') &&
           (byte != '\v') && (byte != 0x1b)) ||
          (byte == 0x7f)) {
        return false;
      }
      ++index;
      continue;
    }

    // The length a lead byte gives, and the least value it may encode, so an overlong form or a
    // surrogate is not text.
    size_t length = 0;
    uint32_t value = 0;
    uint32_t least = 0;
    if ((byte & 0xe0) == 0xc0) {
      length = 2;
      value = byte & 0x1f;
      least = 0x80;
    } else if ((byte & 0xf0) == 0xe0) {
      length = 3;
      value = byte & 0x0f;
      least = 0x800;
    } else if ((byte & 0xf8) == 0xf0) {
      length = 4;
      value = byte & 0x07;
      least = 0x10000;
    } else {
      return false;
    }
    size_t taken = 1;
    for (; (taken < length) && (index + taken < head.size()); ++taken) {
      auto next = head[index + taken];
      if ((next & 0xc0) != 0x80) {
        return false;
      }
      value = (value << 6) | (next & 0x3f);
    }
    // A character cut off by the end of what was read is not held against the file.
    if (taken == length) {
      if ((value < least) || (value > 0x10ffff) || ((value >= 0xd800) && (value <= 0xdfff))) {
        return false;
      }
    }
    index += taken;
  }
  return true;
}

bool Types::parse(std::string_view text, std::string &error) {
  types_.clear();

  boost::json::value document;
  try {
    document = boost::json::parse(boost::json::string_view(text.data(), text.size()));
  } catch (const std::exception &thrown) {
    error = thrown.what();
    return false;
  }

  auto root = document.if_object();
  if (!root || (root->size() != 1) || !root->if_contains("types") ||
      !root->at("types").is_object()) {
    error = "a registry is an object holding \"types\"";
    return false;
  }

  std::vector<Type> types;
  for (const auto &member : root->at("types").get_object()) {
    std::string_view name(member.key().data(), member.key().size());
    if (!isTypeName(name)) {
      error = "\"" + std::string(name) + "\" is not a media type in lower case";
      return false;
    }
    if (!parseType(name, member.value(), types.emplace_back(), error)) {
      return false;
    }
  }

  // Every type named is defined, and an extension names one type.
  std::vector<std::string_view> extensions;
  for (const auto &type : types) {
    for (const auto &broader : type.conforms) {
      if (std::ranges::find(types, broader, &Type::name) == types.end()) {
        error = type.name + ": conforms to " + broader + ", which is not defined";
        return false;
      }
    }
    for (const auto &extension : type.extensions) {
      if (std::ranges::contains(extensions, extension)) {
        error = "the extension " + extension + " names more than one type";
        return false;
      }
      extensions.push_back(extension);
    }
  }

  // Conformance has no cycle, so a type is never a kind of itself: each type's lineage is walked
  // with the path to it, which a cycle would come back to.
  auto index = [&](std::string_view name) {
    return static_cast<size_t>(std::ranges::find(types, name, &Type::name) - types.begin());
  };
  std::vector<int> state(types.size(), 0);
  std::function<bool(size_t)> acyclic = [&](size_t at) {
    if (state[at] == 2) {
      return true;
    }
    if (state[at] == 1) {
      return false;
    }
    state[at] = 1;
    for (const auto &broader : types[at].conforms) {
      if (!acyclic(index(broader))) {
        return false;
      }
    }
    state[at] = 2;
    return true;
  };
  for (size_t at = 0; at < types.size(); ++at) {
    if (!acyclic(at)) {
      error = types[at].name + ": conforms to a type that conforms to it";
      return false;
    }
  }

  for (auto base : {kDataType, kFolderType, kTextType}) {
    if (index(base) == types.size()) {
      error = "the registry does not define " + std::string(base);
      return false;
    }
  }
  types_ = std::move(types);
  return true;
}

bool Types::read(const std::string &path, std::string &error) {
  const int descriptor = ::open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    error = path + " could not be opened";
    return false;
  }
  std::string text;
  char buffer[4096];
  for (;;) {
    auto count = ::read(descriptor, buffer, sizeof(buffer));
    if (count <= 0) {
      if (count < 0) {
        error = path + " could not be read";
        ::close(descriptor);
        return false;
      }
      break;
    }
    text.append(buffer, static_cast<size_t>(count));
    if (text.size() > kMaximumRegistry) {
      error = path + " is too large";
      ::close(descriptor);
      return false;
    }
  }
  ::close(descriptor);
  if (!parse(text, error)) {
    error = path + ": " + error;
    return false;
  }
  return true;
}

const Type *Types::find(std::string_view name) const {
  auto found = std::ranges::find(types_, name, &Type::name);
  return (found == types_.end()) ? nullptr : &*found;
}

bool Types::conforms(std::string_view type, std::string_view broader) const {
  if (type == broader) {
    return find(type) != nullptr;
  }
  // The registry has no cycles, so this ends; it is a few dozen types deep at most.
  const auto *found = find(type);
  return found && std::ranges::any_of(found->conforms, [&](const std::string &parent) {
           return conforms(parent, broader);
         });
}

std::vector<std::string> Types::lineage(std::string_view type) const {
  std::vector<std::string> lineage;
  if (!find(type)) {
    return lineage;
  }
  lineage.emplace_back(type);
  for (size_t index = 0; index < lineage.size(); ++index) {
    for (const auto &parent : find(lineage[index])->conforms) {
      if (std::ranges::find(lineage, parent) == lineage.end()) {
        lineage.push_back(parent);
      }
    }
  }

  // Breadth first, except that a type waits for every type here that conforms to it, so data comes
  // after text for SVG, which is a picture and XML.
  std::vector<std::string> ordered;
  while (!lineage.empty()) {
    auto next = std::ranges::find_if(lineage, [&](const std::string &candidate) {
      return std::ranges::none_of(lineage, [&](const std::string &other) {
        return (other != candidate) && conforms(other, candidate);
      });
    });
    ordered.push_back(std::move(*next));
    lineage.erase(next);
  }
  return ordered;
}

std::string Types::byExtension(std::string_view name) const {
  auto extension = extensionOf(name);
  if (extension.empty()) {
    return {};
  }
  for (const auto &type : types_) {
    if (std::ranges::find(type.extensions, extension) != type.extensions.end()) {
      return type.name;
    }
  }
  return {};
}

std::string Types::describe(std::string_view name, bool folder) const {
  if (const auto *type = find(folder ? std::string(kFolderType) : byExtension(name))) {
    return type->description;
  }
  if (folder) {
    return "Folder";
  }
  // Digits alone are a version or a date more often than a format, as in libz.so.1.
  auto extension = extensionOf(name);
  if (!std::ranges::any_of(extension, isLowerAscii) ||
      !std::ranges::all_of(extension, [](char character) {
        return isLowerAscii(character) || isDigit(character);
      })) {
    return "File";
  }
  for (auto &character : extension) {
    if (isLowerAscii(character)) {
      character = static_cast<char>(character - ('a' - 'A'));
    }
  }
  return extension + " file";
}

std::string Types::identify(std::span<const unsigned char> head, std::string_view name,
                            bool folder) const {
  if (folder) {
    return std::string(kFolderType);
  }
  if (head.size() > Type::kHead) {
    head = head.first(Type::kHead);
  }

  auto named = byExtension(name);
  if (head.empty()) {
    return named.empty() ? std::string(kTextType) : named;
  }

  // The most specific type whose mark the contents carry: of two marked types where one conforms to
  // the other, the narrower, and otherwise the first in the registry.
  const Type *found = nullptr;
  for (const auto &type : types_) {
    if (marked(head, type) && (!found || conforms(type.name, found->name))) {
      found = &type;
    }
  }

  // The extension says more only where it names a kind of what the contents are.
  auto refined = [&](std::string_view sniffed) {
    return (!named.empty() && conforms(named, sniffed)) ? named : std::string(sniffed);
  };
  if (found) {
    return refined(found->name);
  }
  if (looksLikeText(head)) {
    return refined(kTextType);
  }
  // Contents with no mark that are not text: a format named only by its extension, unless that is
  // a text format these contents cannot be.
  if (!named.empty() && !conforms(named, kTextType)) {
    return named;
  }
  return std::string(kDataType);
}

std::string Types::common(const std::vector<std::string> &types) const {
  if (types.empty()) {
    return std::string(kDataType);
  }
  for (const auto &candidate : lineage(types.front())) {
    if (std::ranges::all_of(types,
                            [&](const std::string &type) { return conforms(type, candidate); })) {
      return candidate;
    }
  }
  return std::string(kDataType);
}

} // namespace desktop::applications
