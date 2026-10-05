#include <settings/store.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <limits>
#include <sys/stat.h>

// toml11 declares file-stream overloads alongside its string parser, so <fstream> has to be
// declared before it. The settings implementation itself performs file I/O through the OS
// syscalls below rather than through a stream.
#include <fstream>
#include <toml.hpp>
#include <tuple>
#include <unistd.h>
#include <utility>

#include <settings/json.h>
#include <settings/toml.h>

namespace desktop::settings {
namespace {
using TomlValue = toml::ordered_value;

std::string joinPath(std::string_view path, std::string_view key) {
  if (path.empty()) {
    return std::string(key);
  }
  return std::string(path) + "." + std::string(key);
}

void sourceLocation(const toml::source_location &location, Diagnostic &error) {
  if (location.is_ok()) {
    error.line = location.first_line_number();
    error.column = location.first_column_number();
  }
}

bool fromToml(const TomlValue &source, Value &into, Diagnostic &error, std::string_view path) {
  if (source.is_boolean()) {
    into = Value(source.as_boolean());
    return true;
  }
  if (source.is_integer()) {
    into = Value(source.as_integer());
    return true;
  }
  if (source.is_floating()) {
    if (!std::isfinite(source.as_floating())) {
      error.path = std::string(path);
      error.message = "non-finite TOML numbers are not supported in settings";
      sourceLocation(source.location(), error);
      return false;
    }
    into = Value(source.as_floating());
    return true;
  }
  if (source.is_string()) {
    into = Value(source.as_string());
    return true;
  }
  if (source.is_array()) {
    Value::Array converted;
    converted.reserve(source.as_array().size());
    for (size_t index = 0; index < source.as_array().size(); ++index) {
      Value element;
      auto elementPath = std::string(path) + "[" + std::to_string(index) + "]";
      if (!fromToml(source.as_array()[index], element, error, elementPath)) {
        return false;
      }
      converted.push_back(std::move(element));
    }
    into = Value(std::move(converted));
    return true;
  }
  if (source.is_table()) {
    Value::Object converted;
    converted.reserve(source.as_table().size());
    for (const auto &entry : source.as_table()) {
      Value element;
      auto elementPath = joinPath(path, entry.first);
      if (!fromToml(entry.second, element, error, elementPath)) {
        return false;
      }
      converted.emplace_back(entry.first, std::move(element));
    }
    into = Value(std::move(converted));
    return true;
  }

  error.path = std::string(path);
  error.message = "TOML date and time values are not supported in settings; use a string with a "
                  "schema format instead";
  sourceLocation(source.location(), error);
  return false;
}

TomlValue toToml(const Value &value) {
  if (value.isBoolean()) {
    return TomlValue(value.asBoolean());
  }
  if (value.isInteger()) {
    return TomlValue(value.asInteger());
  }
  if (value.type() == Value::Type::kNumber) {
    return TomlValue(value.asNumber());
  }
  if (value.isString()) {
    return TomlValue(value.asString());
  }
  if (value.isArray()) {
    toml::ordered_array array;
    for (const auto &element : value.asArray()) {
      array.push_back(toToml(element));
    }
    return TomlValue(std::move(array));
  }

  toml::ordered_table table;
  for (const auto &entry : value.asObject()) {
    table.emplace(entry.first, toToml(entry.second));
  }
  return TomlValue(std::move(table));
}

bool parseTomlDocument(std::string_view text, TomlValue &document, Value &value,
                       Diagnostic &error) {
  if (text.empty()) {
    document = TomlValue(toml::ordered_table{});
    value = Value(Value::Object{});
    return true;
  }

  try {
    document = toml::parse_str<toml::ordered_type_config>(std::string(text));
  } catch (const toml::syntax_error &thrown) {
    error.message = thrown.what();
    if (!thrown.errors().empty() && !thrown.errors().front().locations().empty()) {
      sourceLocation(thrown.errors().front().locations().front().first, error);
    }
    return false;
  } catch (const std::exception &thrown) {
    error.message = std::string("the TOML document could not be parsed: ") + thrown.what();
    return false;
  }

  if (!document.is_table()) {
    error.message = "a settings document must be a TOML table";
    return false;
  }
  return fromToml(document, value, error, {});
}

bool setTomlPath(TomlValue &root, std::string_view path, const Value &value) {
  if (path.empty()) {
    auto comments = root.comments();
    root = toToml(value);
    root.comments() = std::move(comments);
    return true;
  }
  if (!root.is_table()) {
    return false;
  }

  auto current = &root;
  size_t offset = 0;
  while (true) {
    auto separator = path.find('.', offset);
    auto key = path.substr(offset, separator == std::string_view::npos ? std::string_view::npos
                                                                       : separator - offset);
    if (key.empty()) {
      return false;
    }
    if (separator == std::string_view::npos) {
      if (current->contains(std::string(key))) {
        auto &existing = (*current)[std::string(key)];
        auto comments = existing.comments();
        existing = toToml(value);
        existing.comments() = std::move(comments);
      } else {
        (*current)[std::string(key)] = toToml(value);
      }
      return true;
    }

    auto keyString = std::string(key);
    if (!current->contains(keyString)) {
      (*current)[keyString] = TomlValue(toml::ordered_table{});
    }
    current = &(*current)[keyString];
    if (!current->is_table()) {
      return false;
    }
    offset = separator + 1;
  }
}

bool eraseTomlPath(TomlValue &root, std::string_view path) {
  if (path.empty() || !root.is_table()) {
    return false;
  }
  auto separator = path.rfind('.');
  if (separator == std::string_view::npos) {
    return root.as_table().erase(std::string(path)) != 0;
  }
  auto parentPath = path.substr(0, separator);
  auto *parent = &root;
  size_t offset = 0;
  while (true) {
    auto nextSeparator = parentPath.find('.', offset);
    auto key =
        parentPath.substr(offset, nextSeparator == std::string_view::npos ? std::string_view::npos
                                                                          : nextSeparator - offset);
    if (!parent->is_table() || !parent->contains(std::string(key))) {
      return false;
    }
    parent = &(*parent)[std::string(key)];
    if (nextSeparator == std::string_view::npos) {
      break;
    }
    offset = nextSeparator + 1;
  }
  return parent->is_table() &&
         parent->as_table().erase(std::string(path.substr(separator + 1))) != 0;
}

Value merge(const Value &lower, const Value &higher) {
  if (!lower.isObject() || !higher.isObject()) {
    return higher;
  }
  Value merged = lower;
  for (const auto &entry : higher.asObject()) {
    if (const auto *existing = merged.find(entry.first);
        existing && existing->isObject() && entry.second.isObject()) {
      merged.set(entry.first, merge(*existing, entry.second));
    } else {
      merged.set(entry.first, entry.second);
    }
  }
  return merged;
}

const Value *keyword(const Value &schema, std::string_view name) {
  return schema.isObject() ? schema.find(name) : nullptr;
}

bool numberKeyword(const Value &schema, std::string_view name, double &into) {
  const auto *value = keyword(schema, name);
  if (!value || !value->isNumber()) {
    return false;
  }
  into = value->asNumber();
  return true;
}

bool typeMatches(const Value &value, std::string_view type) {
  if (type == "object") {
    return value.isObject();
  }
  if (type == "array") {
    return value.isArray();
  }
  if (type == "string") {
    return value.isString();
  }
  if (type == "integer") {
    return value.isInteger();
  }
  if (type == "number") {
    return value.isNumber();
  }
  if (type == "boolean") {
    return value.isBoolean();
  }
  return false;
}

void addDiagnostic(std::vector<Diagnostic> &diagnostics, std::string_view path,
                   std::string message) {
  diagnostics.push_back({std::string(path), std::move(message)});
}

// The one `format` the validator asserts: a color written `#RRGGBB`. Other formats, such as
// `date-time`, remain annotations for the GUI and tooling.
bool isColor(std::string_view text) {
  return text.size() == 7 && text[0] == '#' &&
         std::all_of(text.begin() + 1, text.end(), [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
         });
}

bool validateNode(const Value &value, const Value &schema, std::string_view path,
                  std::vector<Diagnostic> &diagnostics) {
  if (!schema.isObject()) {
    addDiagnostic(diagnostics, path, "schema node must be an object");
    return false;
  }

  bool valid = true;
  if (const auto *type = keyword(schema, "type")) {
    bool matches = false;
    if (type->isString()) {
      matches = typeMatches(value, type->asString());
    } else if (type->isArray()) {
      for (const auto &candidate : type->asArray()) {
        if (candidate.isString() && typeMatches(value, candidate.asString())) {
          matches = true;
          break;
        }
      }
    }
    if (!matches) {
      std::string expected;
      if (type->isString()) {
        expected = type->asString();
      } else {
        expected = "one of the declared types";
      }
      addDiagnostic(diagnostics, path,
                    "must be " + expected + ", got " + Value::typeName(value.type()));
      return false;
    }
  }

  if (const auto *enumeration = keyword(schema, "enum")) {
    bool found = false;
    if (enumeration->isArray()) {
      for (const auto &candidate : enumeration->asArray()) {
        if (candidate == value) {
          found = true;
          break;
        }
      }
    }
    if (!found) {
      addDiagnostic(diagnostics, path, "must be one of the allowed values");
      valid = false;
    }
  }

  if (const auto *constant = keyword(schema, "const"); constant && *constant != value) {
    addDiagnostic(diagnostics, path, "must equal the schema constant");
    valid = false;
  }

  if (value.isNumber()) {
    const double number = value.asNumber();
    double limit = 0;
    if (numberKeyword(schema, "minimum", limit) && number < limit) {
      addDiagnostic(diagnostics, path, "must be greater than or equal to " + std::to_string(limit));
      valid = false;
    }
    if (numberKeyword(schema, "maximum", limit) && number > limit) {
      addDiagnostic(diagnostics, path, "must be less than or equal to " + std::to_string(limit));
      valid = false;
    }
    if (numberKeyword(schema, "exclusiveMinimum", limit) && number <= limit) {
      addDiagnostic(diagnostics, path, "must be greater than " + std::to_string(limit));
      valid = false;
    }
    if (numberKeyword(schema, "exclusiveMaximum", limit) && number >= limit) {
      addDiagnostic(diagnostics, path, "must be less than " + std::to_string(limit));
      valid = false;
    }
  }

  if (value.isString()) {
    double limit = 0;
    if (numberKeyword(schema, "minLength", limit) && value.asString().size() < limit) {
      addDiagnostic(diagnostics, path, "is shorter than the schema minimum length");
      valid = false;
    }
    if (numberKeyword(schema, "maxLength", limit) && value.asString().size() > limit) {
      addDiagnostic(diagnostics, path, "is longer than the schema maximum length");
      valid = false;
    }
    if (const auto *format = keyword(schema, "format"); format && format->isString() &&
                                                        format->asString() == "color" &&
                                                        !isColor(value.asString())) {
      addDiagnostic(diagnostics, path, "must be a color written #RRGGBB");
      valid = false;
    }
  }

  if (value.isArray()) {
    double limit = 0;
    if (numberKeyword(schema, "minItems", limit) && value.asArray().size() < limit) {
      addDiagnostic(diagnostics, path, "contains fewer items than the schema minimum");
      valid = false;
    }
    if (numberKeyword(schema, "maxItems", limit) && value.asArray().size() > limit) {
      addDiagnostic(diagnostics, path, "contains more items than the schema maximum");
      valid = false;
    }
    if (const auto *items = keyword(schema, "items")) {
      for (size_t index = 0; index < value.asArray().size(); ++index) {
        auto itemPath = std::string(path) + "[" + std::to_string(index) + "]";
        valid &= validateNode(value.asArray()[index], *items, itemPath, diagnostics);
      }
    }
  }

  if (value.isObject()) {
    if (const auto *required = keyword(schema, "required")) {
      if (required->isArray()) {
        for (const auto &requiredKey : required->asArray()) {
          if (requiredKey.isString() && !value.find(requiredKey.asString())) {
            addDiagnostic(diagnostics, joinPath(path, requiredKey.asString()), "is required");
            valid = false;
          }
        }
      }
    }

    const auto *properties = keyword(schema, "properties");
    const auto *additional = keyword(schema, "additionalProperties");
    for (const auto &entry : value.asObject()) {
      const Value *childSchema = nullptr;
      if (properties && properties->isObject()) {
        childSchema = properties->find(entry.first);
      }
      auto childPath = joinPath(path, entry.first);
      if (childSchema) {
        valid &= validateNode(entry.second, *childSchema, childPath, diagnostics);
      } else if (additional && additional->isBoolean() && !additional->asBoolean()) {
        addDiagnostic(diagnostics, childPath, "is not allowed by the schema");
        valid = false;
      } else if (additional && additional->isObject()) {
        valid &= validateNode(entry.second, *additional, childPath, diagnostics);
      }
    }
  }

  return valid;
}

bool hasDefaults(const Value &schema) {
  if (!schema.isObject()) {
    return false;
  }
  if (schema.find("default")) {
    return true;
  }
  const auto *properties = schema.find("properties");
  if (!properties || !properties->isObject()) {
    return false;
  }
  for (const auto &entry : properties->asObject()) {
    if (hasDefaults(entry.second)) {
      return true;
    }
  }
  return false;
}

void applyDefaults(const Value &schema, Value &value) {
  if (!schema.isObject()) {
    return;
  }
  if (value.isObject()) {
    if (const auto *properties = schema.find("properties"); properties && properties->isObject()) {
      for (const auto &entry : properties->asObject()) {
        const auto *child = value.find(entry.first);
        if (!child) {
          if (const auto *defaultValue = entry.second.find("default")) {
            // A default object, such as {}, still takes its members' own defaults.
            value.set(entry.first, *defaultValue);
            applyDefaults(entry.second, *value.find(entry.first));
          } else if (hasDefaults(entry.second)) {
            Value nested(Value::Object{});
            applyDefaults(entry.second, nested);
            if (!nested.asObject().empty()) {
              value.set(entry.first, std::move(nested));
            }
          }
        } else {
          applyDefaults(entry.second, *value.find(entry.first));
        }
      }
    }
  } else if (value.isArray()) {
    if (const auto *items = schema.find("items")) {
      for (auto &element : value.asArray()) {
        applyDefaults(*items, element);
      }
    }
  }
}

bool readTextFile(const std::string &path, std::string &text, bool &missing, Diagnostic &error) {
  missing = false;
  text.clear();
  if (path.empty()) {
    missing = true;
    return true;
  }
  const int descriptor = ::open(path.c_str(), O_RDONLY);
  if (descriptor < 0) {
    if (errno == ENOENT) {
      missing = true;
      return true;
    }
    error = {path, std::string("could not open settings file: ") + std::strerror(errno)};
    return false;
  }

  char buffer[4096];
  while (true) {
    const auto count = ::read(descriptor, buffer, sizeof(buffer));
    if (count == 0) {
      break;
    }
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      error = {path, std::string("could not read settings file: ") + std::strerror(errno)};
      ::close(descriptor);
      return false;
    }
    text.append(buffer, static_cast<size_t>(count));
  }
  if (::close(descriptor) != 0) {
    error = {path, std::string("could not close settings file: ") + std::strerror(errno)};
    return false;
  }
  return true;
}

// Creates the directories in a file's path, like `mkdir -p`. Nothing else creates the user layer's
// interior directories, so the first save of a domain does. An existing directory is fine; any
// other failure is left for the open below to report, so one failure yields one diagnostic.
void ensureDirectories(const std::string &path) {
  for (size_t position = path.find('/', 1); position != std::string::npos;
       position = path.find('/', position + 1)) {
    ::mkdir(path.substr(0, position).c_str(), 0700);
  }
}

bool writeTextFile(const std::string &path, std::string_view text, Diagnostic &error) {
  if (path.empty()) {
    error = {"", "no user settings path was configured"};
    return false;
  }
  ensureDirectories(path);

  // The temporary file is named for this process so two writers never share one. It is removed
  // before being created because a process that died between creating and renaming it leaves the
  // file behind, and a later process given the same ID would otherwise never be able to save.
  // O_EXCL still prevents clobbering a live writer.
  const auto temporary = path + ".tmp." + std::to_string(static_cast<long long>(::getpid()));
  ::unlink(temporary.c_str());
  const int descriptor = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (descriptor < 0) {
    error = {path,
             std::string("could not create temporary settings file: ") + std::strerror(errno)};
    return false;
  }

  size_t written = 0;
  while (written < text.size()) {
    const auto count = ::write(descriptor, text.data() + written, text.size() - written);
    if (count <= 0) {
      if (count < 0 && errno == EINTR) {
        continue;
      }
      error = {path, std::string("could not write settings file: ") + std::strerror(errno)};
      ::close(descriptor);
      ::unlink(temporary.c_str());
      return false;
    }
    written += static_cast<size_t>(count);
  }
  const bool synced = ::fsync(descriptor) == 0;
  const bool closed = ::close(descriptor) == 0;
  if (!synced || !closed) {
    error = {path, std::string("could not commit settings file: ") + std::strerror(errno)};
    ::unlink(temporary.c_str());
    return false;
  }
  if (::rename(temporary.c_str(), path.c_str()) != 0) {
    error = {path, std::string("could not replace settings file: ") + std::strerror(errno)};
    ::unlink(temporary.c_str());
    return false;
  }
  return true;
}

// The first path a layer sets beneath a readOnly node, or false if none. An empty object sets
// nothing, which lets a read-only domain load when its files are absent.
bool findReadOnly(const Value &schema, const Value &value, const std::string &path,
                  std::string &found) {
  const auto *flag = schema.find("readOnly");
  const bool sets = !value.isObject() || !value.asObject().empty();
  if (flag && flag->isBoolean() && flag->asBoolean() && sets) {
    found = path;
    return true;
  }
  const auto *properties = schema.find("properties");
  if (!value.isObject() || !properties || !properties->isObject()) {
    return false;
  }
  for (const auto &entry : value.asObject()) {
    const auto *child = properties->find(entry.first);
    if (child && findReadOnly(*child, entry.second, joinPath(path, entry.first), found)) {
      return true;
    }
  }
  return false;
}

bool validateEffective(const Schema &schema, Value candidate, Value &effective, Diagnostic &error) {
  if (std::string path; findReadOnly(schema.document(), candidate, {}, path)) {
    error = {path, "is read only"};
    return false;
  }
  schema.applyDefaults(candidate);
  std::vector<Diagnostic> diagnostics;
  if (!schema.validate(candidate, diagnostics)) {
    error = diagnostics.empty() ? Diagnostic{"", "settings do not match their schema"}
                                : diagnostics.front();
    return false;
  }
  effective = std::move(candidate);
  return true;
}

void collectChanges(const Value *before, const Value *after, std::string_view path,
                    std::vector<std::tuple<std::string, const Value *, const Value *>> &changes) {
  if (before && after && *before == *after) {
    return;
  }
  if (before && after && before->isObject() && after->isObject()) {
    for (const auto &entry : before->asObject()) {
      const auto *other = after->find(entry.first);
      collectChanges(&entry.second, other, joinPath(path, entry.first), changes);
    }
    for (const auto &entry : after->asObject()) {
      if (!before->find(entry.first)) {
        collectChanges(nullptr, &entry.second, joinPath(path, entry.first), changes);
      }
    }
    return;
  }
  if (before && before->isArray() && after && after->isArray()) {
    const auto count = std::max(before->asArray().size(), after->asArray().size());
    for (size_t index = 0; index < count; ++index) {
      const auto *left = index < before->asArray().size() ? &before->asArray()[index] : nullptr;
      const auto *right = index < after->asArray().size() ? &after->asArray()[index] : nullptr;
      auto childPath = std::string(path) + "[" + std::to_string(index) + "]";
      collectChanges(left, right, childPath, changes);
    }
    return;
  }
  changes.emplace_back(std::string(path), before, after);
}

bool interested(std::string_view prefix, std::string_view path) {
  if (prefix.empty()) {
    return true;
  }
  if (prefix.ends_with(".*")) {
    prefix.remove_suffix(1);
    return path.starts_with(prefix);
  }
  return path == prefix ||
         (path.size() > prefix.size() && path.starts_with(prefix) && path[prefix.size()] == '.');
}

struct ParsedLayer {
  TomlValue document{toml::ordered_table{}};
  Value value{Value::Object{}};
};
} // namespace

std::string Diagnostic::format() const {
  std::string result;
  if (!source.empty()) {
    result += source;
  }
  if (!path.empty()) {
    if (!result.empty()) {
      result += ":";
    }
    result += path;
  }
  if (line) {
    result += result.empty() ? "" : ":";
    result += std::to_string(line);
    if (column) {
      result += ":" + std::to_string(column);
    }
  }
  if (!result.empty()) {
    result += ": ";
  }
  result += message;
  return result;
}

bool parseToml(std::string_view text, Value &into, Diagnostic &error) {
  TomlValue document;
  return parseTomlDocument(text, document, into, error);
}

bool formatToml(const Value &value, std::string &into, Diagnostic &error) {
  if (!value.isObject()) {
    error = {"", "a settings document must be an object"};
    return false;
  }
  try {
    into = toml::format(toToml(value));
    return true;
  } catch (const std::exception &thrown) {
    error = {"", std::string("the value could not be serialized as TOML: ") + thrown.what()};
    return false;
  }
}

Schema::Schema() : document_(Value::Object{}) {}

bool Schema::parse(std::string_view json, Schema &into, Diagnostic &error) {
  Value document;
  if (!parseJson(json, document, error)) {
    return false;
  }
  if (!document.isObject()) {
    error = {"", "a JSON Schema document must be an object"};
    return false;
  }

  std::function<bool(const Value &, std::string_view)> check = [&](const Value &node,
                                                                   std::string_view path) {
    if (!node.isObject()) {
      error = {std::string(path), "schema nodes must be objects"};
      return false;
    }
    if (const auto *type = node.find("type")) {
      auto checkType = [&](const Value &candidate) {
        if (!candidate.isString() ||
            (candidate.asString() != "object" && candidate.asString() != "array" &&
             candidate.asString() != "string" && candidate.asString() != "integer" &&
             candidate.asString() != "number" && candidate.asString() != "boolean")) {
          error = {std::string(path), "schema type is not supported"};
          return false;
        }
        return true;
      };
      if (type->isString()) {
        if (!checkType(*type)) {
          return false;
        }
      } else if (type->isArray()) {
        if (type->asArray().empty()) {
          error = {std::string(path), "schema type cannot be an empty array"};
          return false;
        }
        for (const auto &candidate : type->asArray()) {
          if (!checkType(candidate)) {
            return false;
          }
        }
      } else {
        error = {std::string(path), "schema type must be a string or array"};
        return false;
      }
    }
    if (const auto *properties = node.find("properties")) {
      if (!properties->isObject()) {
        error = {std::string(path), "schema properties must be an object"};
        return false;
      }
      for (const auto &entry : properties->asObject()) {
        if (!check(entry.second, joinPath(path, entry.first))) {
          return false;
        }
      }
    }
    if (const auto *items = node.find("items")) {
      if (!items->isObject()) {
        error = {std::string(path), "schema items must be an object"};
        return false;
      }
      if (!check(*items, joinPath(path, "items"))) {
        return false;
      }
    }
    if (const auto *additional = node.find("additionalProperties")) {
      if (!additional->isBoolean() && !additional->isObject()) {
        error = {std::string(path), "schema additionalProperties must be a boolean or object"};
        return false;
      }
      if (additional->isObject() && !check(*additional, joinPath(path, "additionalProperties"))) {
        return false;
      }
    }
    if (const auto *required = node.find("required")) {
      if (!required->isArray()) {
        error = {std::string(path), "schema required must be an array"};
        return false;
      }
      for (const auto &entry : required->asArray()) {
        if (!entry.isString()) {
          error = {std::string(path), "schema required entries must be strings"};
          return false;
        }
      }
    }
    if (const auto *enumeration = node.find("enum")) {
      if (!enumeration->isArray() || enumeration->asArray().empty()) {
        error = {std::string(path), "schema enum must be a non-empty array"};
        return false;
      }
    }
    if (const auto *flag = node.find("readOnly"); flag && !flag->isBoolean()) {
      error = {std::string(path), "schema readOnly must be a boolean"};
      return false;
    }
    if (const auto *format = node.find("format"); format && !format->isString()) {
      error = {std::string(path), "schema format must be a string"};
      return false;
    }
    for (const char *keywordName : {"minimum", "maximum", "exclusiveMinimum", "exclusiveMaximum"}) {
      if (const auto *limit = node.find(keywordName); limit && !limit->isNumber()) {
        error = {std::string(path), std::string("schema ") + keywordName + " must be a number"};
        return false;
      }
    }
    for (const char *keywordName : {"minLength", "maxLength", "minItems", "maxItems"}) {
      if (const auto *limit = node.find(keywordName);
          limit && (!limit->isInteger() || limit->asInteger() < 0)) {
        error = {std::string(path),
                 std::string("schema ") + keywordName + " must be a non-negative integer"};
        return false;
      }
    }
    return true;
  };

  if (!check(document, {})) {
    return false;
  }
  into.document_ = std::move(document);
  into.valid_ = true;
  return true;
}

const Value *Schema::node(std::string_view path) const noexcept {
  if (path.empty()) {
    return &document_;
  }
  const Value *current = &document_;
  size_t offset = 0;
  while (true) {
    auto separator = path.find('.', offset);
    auto key = path.substr(offset, separator == std::string_view::npos ? std::string_view::npos
                                                                       : separator - offset);
    const auto *properties = current->find("properties");
    current = properties ? properties->find(key) : nullptr;
    if (!current) {
      return nullptr;
    }
    if (separator == std::string_view::npos) {
      return current;
    }
    offset = separator + 1;
  }
}

bool Schema::readOnly(std::string_view path) const noexcept {
  auto marked = [](const Value *node) {
    const auto *flag = node ? node->find("readOnly") : nullptr;
    return flag && flag->isBoolean() && flag->asBoolean();
  };
  if (marked(&document_)) {
    return true;
  }
  for (size_t end = path.find('.'); !path.empty(); end = path.find('.', end + 1)) {
    const auto prefix = path.substr(0, end);
    if (marked(node(prefix))) {
      return true;
    }
    if (end == std::string_view::npos) {
      break;
    }
  }
  return false;
}

void Schema::applyDefaults(Value &value) const {
  if (valid_) {
    ::desktop::settings::applyDefaults(document_, value);
  }
}

bool Schema::validate(const Value &value, std::vector<Diagnostic> &diagnostics) const {
  if (!valid_) {
    diagnostics.push_back({"", "the schema is not valid"});
    return false;
  }
  return validateNode(value, document_, {}, diagnostics) && diagnostics.empty();
}

struct Store::Impl {
  explicit Impl(Schema schema) : schema(std::move(schema)) {}

  Schema schema;
  SettingsPaths paths;
  Value system{Value::Object{}};
  Value user{Value::Object{}};
  Value runtime{Value::Object{}};
  Value effective{Value::Object{}};
  TomlValue userDocument{toml::ordered_table{}};
  bool loaded = false;

  struct Observer {
    size_t token;
    std::string prefix;
    ChangeHandler handler;
  };
  std::vector<Observer> observers;
  size_t nextToken = 1;
};

Store::Store(Schema schema) : impl_(std::make_unique<Impl>(std::move(schema))) {}
Store::~Store() = default;
Store::Store(Store &&) noexcept = default;
Store &Store::operator=(Store &&) noexcept = default;

const Schema &Store::schema() const noexcept { return impl_->schema; }

bool Store::load(const SettingsPaths &paths, Diagnostic &error) {
  if (!impl_->schema.valid()) {
    error = {"", "cannot load settings with an invalid schema"};
    return false;
  }

  std::string systemText, userText;
  bool missing = false;
  if (!readTextFile(paths.system, systemText, missing, error) ||
      !readTextFile(paths.user, userText, missing, error)) {
    return false;
  }

  ParsedLayer systemLayer, userLayer;
  if (!parseTomlDocument(systemText, systemLayer.document, systemLayer.value, error)) {
    error.source = paths.system;
    return false;
  }
  if (!parseTomlDocument(userText, userLayer.document, userLayer.value, error)) {
    error.source = paths.user;
    return false;
  }
  auto candidate = merge(merge(systemLayer.value, userLayer.value), impl_->runtime);
  Value resolved;
  if (!validateEffective(impl_->schema, std::move(candidate), resolved, error)) {
    return false;
  }

  auto before = impl_->effective;
  impl_->paths = paths;
  impl_->system = std::move(systemLayer.value);
  impl_->user = std::move(userLayer.value);
  impl_->userDocument = std::move(userLayer.document);
  impl_->effective = std::move(resolved);
  impl_->loaded = true;

  std::vector<std::tuple<std::string, const Value *, const Value *>> changes;
  collectChanges(&before, &impl_->effective, {}, changes);
  auto observers = impl_->observers;
  for (const auto &[path, oldValue, newValue] : changes) {
    for (const auto &observer : observers) {
      if (interested(observer.prefix, path)) {
        observer.handler(path, oldValue, newValue);
      }
    }
  }
  return true;
}

bool Store::loadText(std::string_view systemText, std::string_view userText, Diagnostic &error) {
  if (!impl_->schema.valid()) {
    error = {"", "cannot load settings with an invalid schema"};
    return false;
  }
  ParsedLayer systemLayer, userLayer;
  if (!parseTomlDocument(systemText, systemLayer.document, systemLayer.value, error)) {
    error.source = "system settings";
    return false;
  }
  if (!parseTomlDocument(userText, userLayer.document, userLayer.value, error)) {
    error.source = "user settings";
    return false;
  }
  auto candidate = merge(merge(systemLayer.value, userLayer.value), impl_->runtime);
  Value resolved;
  if (!validateEffective(impl_->schema, std::move(candidate), resolved, error)) {
    return false;
  }
  auto before = impl_->effective;
  impl_->system = std::move(systemLayer.value);
  impl_->user = std::move(userLayer.value);
  impl_->userDocument = std::move(userLayer.document);
  impl_->effective = std::move(resolved);
  impl_->loaded = true;
  std::vector<std::tuple<std::string, const Value *, const Value *>> changes;
  collectChanges(&before, &impl_->effective, {}, changes);
  auto observers = impl_->observers;
  for (const auto &[path, oldValue, newValue] : changes) {
    for (const auto &observer : observers) {
      if (interested(observer.prefix, path)) {
        observer.handler(path, oldValue, newValue);
      }
    }
  }
  return true;
}

bool Store::reload(Diagnostic &error) {
  if (!impl_->loaded) {
    error = {"", "settings have not been loaded"};
    return false;
  }
  return load(impl_->paths, error);
}

bool Store::save(Diagnostic &error) const {
  if (!impl_->loaded) {
    error = {"", "settings have not been loaded"};
    return false;
  }
  std::string text;
  try {
    text = toml::format(impl_->userDocument);
  } catch (const std::exception &thrown) {
    error = {"", std::string("the user settings could not be serialized: ") + thrown.what()};
    return false;
  }
  return writeTextFile(impl_->paths.user, text, error);
}

const Value *Store::get(std::string_view path) const noexcept {
  return impl_->effective.atPath(path);
}
const Value &Store::effective() const noexcept { return impl_->effective; }

bool Store::setMany(const std::vector<SettingUpdate> &updates, Diagnostic &error) {
  if (!impl_->loaded) {
    error = {"", "settings have not been loaded"};
    return false;
  }
  Value nextUser = impl_->user;
  TomlValue nextDocument = impl_->userDocument;
  for (const auto &update : updates) {
    if (!nextUser.setPath(update.path, update.value) ||
        !setTomlPath(nextDocument, update.path, update.value)) {
      error = {update.path, "cannot set a child of a non-object value"};
      return false;
    }
  }
  auto candidate = merge(merge(impl_->system, nextUser), impl_->runtime);
  Value resolved;
  if (!validateEffective(impl_->schema, std::move(candidate), resolved, error)) {
    return false;
  }
  auto before = impl_->effective;
  impl_->user = std::move(nextUser);
  impl_->userDocument = std::move(nextDocument);
  impl_->effective = std::move(resolved);

  std::vector<std::tuple<std::string, const Value *, const Value *>> changes;
  collectChanges(&before, &impl_->effective, {}, changes);
  auto observers = impl_->observers;
  for (const auto &[path, oldValue, newValue] : changes) {
    for (const auto &observer : observers) {
      if (interested(observer.prefix, path)) {
        observer.handler(path, oldValue, newValue);
      }
    }
  }
  return true;
}

bool Store::set(std::string_view path, Value value, Diagnostic &error) {
  return setMany({SettingUpdate{std::string(path), std::move(value)}}, error);
}

bool Store::setRuntime(std::string_view path, Value value, Diagnostic &error) {
  if (!impl_->loaded) {
    error = {"", "settings have not been loaded"};
    return false;
  }
  Value nextRuntime = impl_->runtime;
  if (!nextRuntime.setPath(path, std::move(value))) {
    error = {std::string(path), "cannot set a child of a non-object value"};
    return false;
  }
  auto candidate = merge(merge(impl_->system, impl_->user), nextRuntime);
  Value resolved;
  if (!validateEffective(impl_->schema, std::move(candidate), resolved, error)) {
    return false;
  }
  auto before = impl_->effective;
  impl_->runtime = std::move(nextRuntime);
  impl_->effective = std::move(resolved);
  std::vector<std::tuple<std::string, const Value *, const Value *>> changes;
  collectChanges(&before, &impl_->effective, {}, changes);
  auto observers = impl_->observers;
  for (const auto &[changedPath, oldValue, newValue] : changes) {
    for (const auto &observer : observers) {
      if (interested(observer.prefix, changedPath)) {
        observer.handler(changedPath, oldValue, newValue);
      }
    }
  }
  return true;
}

bool Store::reset(std::string_view path, Diagnostic &error) {
  if (!impl_->loaded) {
    error = {"", "settings have not been loaded"};
    return false;
  }
  if (impl_->schema.readOnly(path)) {
    error = {std::string(path), "is read only"};
    return false;
  }
  Value nextUser = impl_->user;
  TomlValue nextDocument = impl_->userDocument;
  nextUser.erasePath(path);
  eraseTomlPath(nextDocument, path);
  auto candidate = merge(merge(impl_->system, nextUser), impl_->runtime);
  Value resolved;
  if (!validateEffective(impl_->schema, std::move(candidate), resolved, error)) {
    return false;
  }
  auto before = impl_->effective;
  impl_->user = std::move(nextUser);
  impl_->userDocument = std::move(nextDocument);
  impl_->effective = std::move(resolved);
  std::vector<std::tuple<std::string, const Value *, const Value *>> changes;
  collectChanges(&before, &impl_->effective, {}, changes);
  auto observers = impl_->observers;
  for (const auto &[changedPath, oldValue, newValue] : changes) {
    for (const auto &observer : observers) {
      if (interested(observer.prefix, changedPath)) {
        observer.handler(changedPath, oldValue, newValue);
      }
    }
  }
  return true;
}

size_t Store::subscribe(std::string prefix, ChangeHandler handler) {
  const auto token = impl_->nextToken++;
  impl_->observers.push_back({token, std::move(prefix), std::move(handler)});
  return token;
}

void Store::unsubscribe(size_t token) {
  impl_->observers.erase(
      std::remove_if(impl_->observers.begin(), impl_->observers.end(),
                     [&](const auto &observer) { return observer.token == token; }),
      impl_->observers.end());
}
} // namespace desktop::settings
