#include <settings/store.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <limits>
#include <sys/stat.h>
#include <tuple>
#include <unistd.h>
#include <utility>

#include <settings/json.h>
#include <settings/path.h>

namespace desktop::settings {
namespace {

// A settings file is a JSON object, with comments allowed. A file holding nothing but white space
// sets nothing, as an absent one does, so a file a person has only created is not an error.
bool parseLayer(std::string_view text, Value &value, Diagnostic &error) {
  if (text.find_first_not_of(" \t\r\n") == std::string_view::npos) {
    value = Value(Value::Object{});
    return true;
  }
  if (!parseSettingsJson(text, value, error)) {
    return false;
  }
  if (!value.isObject()) {
    error = {"", "a settings file must hold a JSON object"};
    return false;
  }
  return true;
}

// Applies a higher layer to a lower one as a JSON merge patch (RFC 7396): objects merge member by
// member, a null member removes what the lower layer had there, and anything else replaces it,
// arrays included. The result holds no null.
Value patch(const Value &lower, const Value &higher) {
  if (!higher.isObject()) {
    return higher;
  }
  Value merged = lower.isObject() ? lower : Value(Value::Object{});
  for (const auto &[name, member] : higher.asObject()) {
    if (member.isNull()) {
      merged.erase(name);
      continue;
    }
    const auto *existing = merged.find(name);
    merged.set(name, patch(existing ? *existing : Value(Value::Object{}), member));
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
            addDiagnostic(diagnostics, path::join(path, requiredKey.asString()), "is required");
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
      auto childPath = path::join(path, entry.first);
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

// The value a schema node declares before any file sets it: its own default, with each named
// property's defaults beneath it. A default the node gives a member wins over the member's own,
// being the more specific. False when the node declares none.
bool defaultsOf(const Value &schema, Value &into) {
  if (!schema.isObject()) {
    return false;
  }
  bool found = false;
  if (const auto *declared = schema.find("default")) {
    into = *declared;
    found = true;
  }
  const auto *properties = schema.find("properties");
  if (!properties || !properties->isObject() || (found && !into.isObject())) {
    return found;
  }
  for (const auto &[name, child] : properties->asObject()) {
    Value member;
    if (!defaultsOf(child, member)) {
      continue;
    }
    if (!found) {
      into = Value(Value::Object{});
      found = true;
    }
    if (const auto *given = into.find(name)) {
      member = patch(member, *given);
    }
    into.set(name, std::move(member));
  }
  return found;
}

// What the defaults layer cannot hold: a map entry or array element exists only once a layer adds
// it, so it takes the defaults its entry schema declares when it appears. Named members are walked
// for the maps and arrays below them.
void complete(const Value &schema, Value &value) {
  if (!schema.isObject()) {
    return;
  }
  if (value.isObject()) {
    const auto *properties = schema.find("properties");
    const auto *additional = schema.find("additionalProperties");
    for (auto &[name, member] : value.asObject()) {
      if (const auto *named =
              (properties && properties->isObject()) ? properties->find(name) : nullptr) {
        complete(*named, member);
      } else if (additional && additional->isObject()) {
        if (Value entry; defaultsOf(*additional, entry)) {
          member = patch(entry, member);
        }
        complete(*additional, member);
      }
    }
  } else if (value.isArray()) {
    const auto *items = schema.find("items");
    if (!items || !items->isObject()) {
      return;
    }
    Value item;
    const bool defaulted = defaultsOf(*items, item);
    for (auto &element : value.asArray()) {
      if (defaulted && element.isObject()) {
        element = patch(item, element);
      }
      complete(*items, element);
    }
  }
}

// The schema below a member of an object the given node describes: a named property's, else a map
// entry's, else none.
const Value *memberSchema(const Value &schema, std::string_view name) {
  if (!schema.isObject()) {
    return nullptr;
  }
  if (const auto *properties = schema.find("properties"); properties && properties->isObject()) {
    if (const auto *named = properties->find(name)) {
      return named;
    }
  }
  const auto *additional = schema.find("additionalProperties");
  return (additional && additional->isObject()) ? additional : nullptr;
}

// Whether an object the node describes may hold a member it does not name: a map entry.
bool takesEntries(const Value &schema, std::string_view name) {
  if (!schema.isObject()) {
    return true;
  }
  if (const auto *properties = schema.find("properties"); properties && properties->isObject()) {
    if (properties->find(name)) {
      return false;
    }
  }
  const auto *additional = schema.find("additionalProperties");
  return !additional || !additional->isBoolean() || additional->asBoolean();
}

bool holdsNull(const Value &value) {
  if (value.isNull()) {
    return true;
  }
  if (value.isArray()) {
    return std::any_of(value.asArray().begin(), value.asArray().end(), holdsNull);
  }
  if (value.isObject()) {
    return std::any_of(value.asObject().begin(), value.asObject().end(),
                       [](const auto &entry) { return holdsNull(entry.second); });
  }
  return false;
}

// A null is a removal, so it may stand only where a lower layer could have put an entry the
// schema does not name. A named setting is put back with reset instead, and an array is replaced
// whole, so a null inside one would remove nothing.
bool checkRemovals(const Value *schema, const Value &value, const std::string &path,
                   Diagnostic &error) {
  if (value.isArray()) {
    if (holdsNull(value)) {
      error = {path, "an array cannot hold null"};
      return false;
    }
    return true;
  }
  if (!value.isObject()) {
    return true;
  }
  for (const auto &[name, member] : value.asObject()) {
    const auto memberPath = path::join(path, name);
    if (member.isNull()) {
      if (schema && !takesEntries(*schema, name)) {
        error = {memberPath, "only a map entry can be removed with null"};
        return false;
      }
      continue;
    }
    if (!checkRemovals(schema ? memberSchema(*schema, name) : nullptr, member, memberPath, error)) {
      return false;
    }
  }
  return true;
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
// nothing, which lets a read-only domain load when its files are absent; a null removes something,
// so it counts as setting.
bool findReadOnly(const Value &schema, const Value &value, const std::string &path,
                  std::string &found) {
  const auto *flag = schema.find("readOnly");
  const bool sets = !value.isObject() || !value.asObject().empty();
  if (flag && flag->isBoolean() && flag->asBoolean() && sets) {
    found = path;
    return true;
  }
  if (!value.isObject()) {
    return false;
  }
  for (const auto &entry : value.asObject()) {
    const auto *child = memberSchema(schema, entry.first);
    if (child && findReadOnly(*child, entry.second, path::join(path, entry.first), found)) {
      return true;
    }
  }
  return false;
}

// A layer's own rules, which hold before it is applied: it sets nothing read only, and removes only
// map entries.
bool checkLayer(const Schema &schema, const Value &layer, Diagnostic &error) {
  if (std::string path; findReadOnly(schema.document(), layer, {}, path)) {
    error = {path, "is read only"};
    return false;
  }
  return checkRemovals(&schema.document(), layer, {}, error);
}

// The value the layers make: the schema's defaults, then each layer patched over the one below,
// then each map entry and array element given its own defaults. Fails, leaving `effective` alone,
// when a layer breaks its rules or the result does not match the schema.
bool resolve(const Schema &schema, const Value &system, const Value &user, const Value &runtime,
             Value &effective, Diagnostic &error) {
  for (const auto *layer : {&system, &user, &runtime}) {
    if (!checkLayer(schema, *layer, error)) {
      return false;
    }
  }
  auto candidate = patch(patch(patch(schema.defaults(), system), user), runtime);
  complete(schema.document(), candidate);
  std::vector<Diagnostic> diagnostics;
  if (!schema.validate(candidate, diagnostics)) {
    error = diagnostics.empty() ? Diagnostic{"", "settings do not match their schema"}
                                : diagnostics.front();
    return false;
  }
  effective = std::move(candidate);
  return true;
}

// Erases a member, then each object the erasure leaves empty, so a file keeps no {} that sets
// nothing. False when there was no such member.
bool erasePruning(Value &layer, std::string_view path) {
  std::vector<std::string> names;
  if (!path::split(path, names) || !layer.erasePath(path)) {
    return false;
  }
  for (names.pop_back(); !names.empty(); names.pop_back()) {
    const auto parentPath = path::join(names);
    const auto *parent = layer.atPath(parentPath);
    if (!parent || !parent->isObject() || !parent->asObject().empty()) {
      break;
    }
    layer.erasePath(parentPath);
  }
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
      collectChanges(&entry.second, other, path::join(path, entry.first), changes);
    }
    for (const auto &entry : after->asObject()) {
      if (!before->find(entry.first)) {
        collectChanges(nullptr, &entry.second, path::join(path, entry.first), changes);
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

// Whether a change path is one a subscription asked for. Both are canonical (see subscribe), so a
// textual prefix ending at a component boundary -- a dot, or the bracket of an array element -- is
// a prefix of components.
bool interested(std::string_view prefix, bool descendants, std::string_view path) {
  if (prefix.empty()) {
    return true;
  }
  if (!path.starts_with(prefix)) {
    return false;
  }
  if (path.size() == prefix.size()) {
    return !descendants;
  }
  return path[prefix.size()] == '.' || path[prefix.size()] == '[';
}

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
        if (!check(entry.second, path::join(path, entry.first))) {
          return false;
        }
      }
    }
    if (const auto *items = node.find("items")) {
      if (!items->isObject()) {
        error = {std::string(path), "schema items must be an object"};
        return false;
      }
      if (!check(*items, path::join(path, "items"))) {
        return false;
      }
    }
    if (const auto *additional = node.find("additionalProperties")) {
      if (!additional->isBoolean() && !additional->isObject()) {
        error = {std::string(path), "schema additionalProperties must be a boolean or object"};
        return false;
      }
      if (additional->isObject() && !check(*additional, path::join(path, "additionalProperties"))) {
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
  into.defaults_ = Value(Value::Object{});
  defaultsOf(document, into.defaults_);
  into.document_ = std::move(document);
  into.valid_ = true;
  return true;
}

const Value *Schema::node(std::string_view path) const noexcept {
  std::vector<std::string> names;
  if (!path::split(path, names)) {
    return nullptr;
  }
  const Value *current = &document_;
  for (const auto &name : names) {
    current = memberSchema(*current, name);
    if (!current) {
      return nullptr;
    }
  }
  return current;
}

bool Schema::readOnly(std::string_view path) const noexcept {
  auto marked = [](const Value *node) {
    const auto *flag = node ? node->find("readOnly") : nullptr;
    return flag && flag->isBoolean() && flag->asBoolean();
  };
  std::vector<std::string> names;
  if (marked(&document_) || !path::split(path, names)) {
    return marked(&document_);
  }
  const Value *current = &document_;
  for (const auto &name : names) {
    current = memberSchema(*current, name);
    if (!current) {
      return false;
    }
    if (marked(current)) {
      return true;
    }
  }
  return false;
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
  bool loaded = false;

  struct Observer {
    size_t token;
    std::string prefix;
    bool descendants;
    bool usable;
    ChangeHandler handler;
  };
  std::vector<Observer> observers;
  size_t nextToken = 1;

  // Resolves a candidate set of layers and, if it is valid, makes it current and tells each
  // subscriber what changed. A failure changes nothing.
  bool replace(Value nextSystem, Value nextUser, Value nextRuntime, Diagnostic &error) {
    Value resolved;
    if (!resolve(schema, nextSystem, nextUser, nextRuntime, resolved, error)) {
      return false;
    }
    auto before = std::move(effective);
    system = std::move(nextSystem);
    user = std::move(nextUser);
    runtime = std::move(nextRuntime);
    effective = std::move(resolved);
    loaded = true;

    std::vector<std::tuple<std::string, const Value *, const Value *>> changes;
    collectChanges(&before, &effective, {}, changes);
    const auto current = observers;
    for (const auto &[path, oldValue, newValue] : changes) {
      for (const auto &observer : current) {
        if (observer.usable && interested(observer.prefix, observer.descendants, path)) {
          observer.handler(path, oldValue, newValue);
        }
      }
    }
    return true;
  }

  bool replaceText(std::string_view systemText, std::string_view userText,
                   std::string_view systemSource, std::string_view userSource, Diagnostic &error) {
    Value systemLayer, userLayer;
    if (!parseLayer(systemText, systemLayer, error)) {
      error.source = systemSource;
      return false;
    }
    if (!parseLayer(userText, userLayer, error)) {
      error.source = userSource;
      return false;
    }
    return replace(std::move(systemLayer), std::move(userLayer), runtime, error);
  }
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
  // Kept even when loading fails, so a store left at its defaults can still save over a broken
  // user file and repair it.
  impl_->paths = paths;
  std::string systemText, userText;
  bool missing = false;
  return readTextFile(paths.system, systemText, missing, error) &&
         readTextFile(paths.user, userText, missing, error) &&
         impl_->replaceText(systemText, userText, paths.system, paths.user, error);
}

bool Store::loadText(std::string_view systemText, std::string_view userText, Diagnostic &error) {
  if (!impl_->schema.valid()) {
    error = {"", "cannot load settings with an invalid schema"};
    return false;
  }
  return impl_->replaceText(systemText, userText, "system settings", "user settings", error);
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
  if (!formatJson(impl_->user, text, error)) {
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
  for (const auto &update : updates) {
    if (holdsNull(update.value)) {
      error = {update.path, "null is not a value; remove a map entry instead"};
      return false;
    }
    if (!nextUser.setPath(update.path, update.value)) {
      error = {update.path, "cannot set a child of a non-object value"};
      return false;
    }
  }
  return impl_->replace(impl_->system, std::move(nextUser), impl_->runtime, error);
}

bool Store::set(std::string_view path, Value value, Diagnostic &error) {
  return setMany({SettingUpdate{std::string(path), std::move(value)}}, error);
}

bool Store::setRuntime(std::string_view path, Value value, Diagnostic &error) {
  if (!impl_->loaded) {
    error = {"", "settings have not been loaded"};
    return false;
  }
  if (holdsNull(value)) {
    error = {std::string(path), "null is not a value"};
    return false;
  }
  Value nextRuntime = impl_->runtime;
  if (!nextRuntime.setPath(path, std::move(value))) {
    error = {std::string(path), "cannot set a child of a non-object value"};
    return false;
  }
  return impl_->replace(impl_->system, impl_->user, std::move(nextRuntime), error);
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
  erasePruning(nextUser, path);
  return impl_->replace(impl_->system, std::move(nextUser), impl_->runtime, error);
}

bool Store::remove(std::string_view path, Diagnostic &error) {
  if (!impl_->loaded) {
    error = {"", "settings have not been loaded"};
    return false;
  }
  if (impl_->schema.readOnly(path)) {
    error = {std::string(path), "is read only"};
    return false;
  }
  std::vector<std::string> names;
  if (!path::split(path, names) || names.empty()) {
    error = {std::string(path), "is not a usable key path"};
    return false;
  }
  const auto name = std::move(names.back());
  names.pop_back();
  const auto *parent = impl_->schema.node(path::join(names));
  if (!parent || !takesEntries(*parent, name)) {
    error = {std::string(path), "is not a map entry; reset a named setting instead"};
    return false;
  }

  // An entry the layers below the user's put there is removed by a null; one only the user layer
  // has is simply erased, leaving no null that removes nothing.
  auto below = patch(impl_->schema.defaults(), impl_->system);
  Value nextUser = impl_->user;
  if (below.atPath(path)) {
    if (!nextUser.setPath(path, Value::null())) {
      error = {std::string(path), "cannot set a child of a non-object value"};
      return false;
    }
  } else if (!erasePruning(nextUser, path)) {
    error = {std::string(path), "is not set"};
    return false;
  }
  return impl_->replace(impl_->system, std::move(nextUser), impl_->runtime, error);
}

size_t Store::subscribe(std::string prefix, ChangeHandler handler) {
  // Matched against canonical change paths, so spelled canonically too. One that does not split
  // can name nothing, and hears nothing.
  const bool descendants = prefix.ends_with(".*");
  if (descendants) {
    prefix.resize(prefix.size() - 2);
  }
  std::string canonical;
  const bool usable = path::canonical(prefix, canonical);
  const auto token = impl_->nextToken++;
  impl_->observers.push_back(
      {token, std::move(canonical), descendants, usable, std::move(handler)});
  return token;
}

void Store::unsubscribe(size_t token) {
  impl_->observers.erase(
      std::remove_if(impl_->observers.begin(), impl_->observers.end(),
                     [&](const auto &observer) { return observer.token == token; }),
      impl_->observers.end());
}
} // namespace desktop::settings
