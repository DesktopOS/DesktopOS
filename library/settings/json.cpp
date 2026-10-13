#include <settings/json.h>

#include <algorithm>
#include <boost/json/parser.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/src.hpp>
#include <boost/json/value.hpp>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <exception>
#include <limits>

namespace desktop::settings {
namespace {
bool fromJson(const boost::json::value &source, Value &into, Diagnostic &error,
              std::string_view path, bool nulls) {
  if (source.is_null()) {
    if (!nulls) {
      error = {std::string(path), "null is not a supported settings value"};
      return false;
    }
    into = Value::null();
    return true;
  }
  if (const auto *value = source.if_bool()) {
    into = Value(*value);
    return true;
  }
  if (const auto *value = source.if_int64()) {
    into = Value(*value);
    return true;
  }
  if (const auto *value = source.if_uint64()) {
    if (*value > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
      error = {std::string(path), "integer is outside the supported range"};
      return false;
    }
    into = Value(static_cast<int64_t>(*value));
    return true;
  }
  if (const auto *value = source.if_double()) {
    into = Value(*value);
    return true;
  }
  if (const auto *value = source.if_string()) {
    into = Value(std::string(value->data(), value->size()));
    return true;
  }
  if (const auto *array = source.if_array()) {
    Value::Array converted;
    converted.reserve(array->size());
    for (size_t index = 0; index < array->size(); ++index) {
      Value element;
      auto elementPath = std::string(path) + "[" + std::to_string(index) + "]";
      if (!fromJson((*array)[index], element, error, elementPath, nulls)) {
        return false;
      }
      converted.push_back(std::move(element));
    }
    into = Value(std::move(converted));
    return true;
  }
  if (const auto *object = source.if_object()) {
    Value::Object converted;
    converted.reserve(object->size());
    for (const auto &entry : *object) {
      Value element;
      auto elementPath = path.empty() ? std::string(entry.key())
                                      : std::string(path) + "." + std::string(entry.key());
      if (!fromJson(entry.value(), element, error, elementPath, nulls)) {
        return false;
      }
      converted.emplace_back(std::string(entry.key()), std::move(element));
    }
    into = Value(std::move(converted));
    return true;
  }

  error = {std::string(path), "unsupported JSON value"};
  return false;
}

// The line and column of a byte offset, both counted from one.
void locate(std::string_view text, size_t offset, Diagnostic &error) {
  error.line = 1;
  error.column = 1;
  for (size_t index = 0; index < offset && index < text.size(); ++index) {
    if (text[index] == '\n') {
      ++error.line;
      error.column = 1;
    } else {
      ++error.column;
    }
  }
}

// The settings-file dialect adds comments, trailing commas and null to plain JSON.
bool parse(std::string_view text, Value &into, Diagnostic &error, bool settingsFile) {
  boost::json::parse_options options;
  options.allow_comments = settingsFile;
  options.allow_trailing_commas = settingsFile;
  boost::json::parser parser({}, options);
  boost::system::error_code failure;
  try {
    const auto consumed = parser.write(text.data(), text.size(), failure);
    if (failure) {
      error = {"", "the document is not valid JSON: " + failure.message()};
      locate(text, consumed, error);
      return false;
    }
    Value converted;
    if (!fromJson(parser.release(), converted, error, {}, settingsFile)) {
      return false;
    }
    into = std::move(converted);
    return true;
  } catch (const std::exception &thrown) {
    error = {"", std::string("the document is not valid JSON: ") + thrown.what()};
    return false;
  }
}

// The shortest text that reads back as the same double, always with a fraction or exponent so that
// it reads back as a number rather than an integer: 2.0, not 2 or Boost's 2E0.
bool appendNumber(double value, std::string &into) {
  if (!std::isfinite(value)) {
    return false;
  }
  char buffer[32];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  const std::string_view text(buffer, static_cast<size_t>(result.ptr - buffer));
  into.append(text);
  if (text.find_first_of(".e") == std::string_view::npos) {
    into.append(".0");
  }
  return true;
}

bool scalar(const Value &value) { return !value.isObject() && !value.isArray(); }

void newline(std::string &into, size_t depth) {
  into.push_back('\n');
  into.append(depth * 2, ' ');
}

// Pretty output expands objects one member to a line and keeps an array of scalars on one line,
// which is how a person would write a settings file.
bool append(const Value &value, std::string &into, bool pretty, size_t depth, Diagnostic &error,
            std::string_view path) {
  switch (value.type()) {
  case Value::Type::kBoolean:
    into.append(value.asBoolean() ? "true" : "false");
    return true;
  case Value::Type::kNull:
    into.append("null");
    return true;
  case Value::Type::kInteger:
    into.append(std::to_string(value.asInteger()));
    return true;
  case Value::Type::kNumber:
    if (!appendNumber(value.asNumber(), into)) {
      error = {std::string(path), "non-finite numbers cannot be written as JSON"};
      return false;
    }
    return true;
  case Value::Type::kString:
    into.append(boost::json::serialize(boost::json::string_view(value.asString())));
    return true;
  case Value::Type::kArray: {
    const auto &array = value.asArray();
    const bool expand =
        pretty && !std::all_of(array.begin(), array.end(),
                               [](const Value &element) { return scalar(element); });
    into.push_back('[');
    for (size_t index = 0; index < array.size(); ++index) {
      if (index != 0) {
        into.append(pretty && !expand ? ", " : ",");
      }
      if (expand) {
        newline(into, depth + 1);
      }
      if (!append(array[index], into, pretty, depth + 1, error,
                  std::string(path) + "[" + std::to_string(index) + "]")) {
        return false;
      }
    }
    if (expand) {
      newline(into, depth);
    }
    into.push_back(']');
    return true;
  }
  case Value::Type::kObject: {
    const auto &object = value.asObject();
    into.push_back('{');
    for (size_t index = 0; index < object.size(); ++index) {
      const auto &[key, member] = object[index];
      if (index != 0) {
        into.push_back(',');
      }
      if (pretty) {
        newline(into, depth + 1);
      }
      into.append(boost::json::serialize(boost::json::string_view(key)));
      into.append(pretty ? ": " : ":");
      if (!append(member, into, pretty, depth + 1, error,
                  path.empty() ? key : std::string(path) + "." + key)) {
        return false;
      }
    }
    if (pretty && !object.empty()) {
      newline(into, depth);
    }
    into.push_back('}');
    return true;
  }
  }
  return false;
}
} // namespace

bool parseJson(std::string_view text, Value &into, Diagnostic &error) {
  return parse(text, into, error, false);
}

bool parseSettingsJson(std::string_view text, Value &into, Diagnostic &error) {
  return parse(text, into, error, true);
}

bool formatJson(const Value &value, std::string &into, Diagnostic &error, bool pretty) {
  std::string text;
  if (!append(value, text, pretty, 0, error, {})) {
    return false;
  }
  if (pretty) {
    text.push_back('\n');
  }
  into = std::move(text);
  return true;
}
} // namespace desktop::settings
