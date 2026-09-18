#include <settings/json.h>

#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <boost/json/src.hpp>
#include <boost/json/value.hpp>
#include <cstdint>
#include <exception>
#include <limits>

namespace desktop::settings {
namespace {
bool fromJson(const boost::json::value &source, Value &into, Diagnostic &error,
              std::string_view path) {
  if (source.is_null()) {
    error = {std::string(path), "null is not a supported settings value"};
    return false;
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
      if (!fromJson((*array)[index], element, error, elementPath)) {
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
      if (!fromJson(entry.value(), element, error, elementPath)) {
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

boost::json::value toJson(const Value &value) {
  if (value.isBoolean()) {
    return value.asBoolean();
  }
  if (value.isInteger()) {
    return value.asInteger();
  }
  if (value.type() == Value::Type::kNumber) {
    return value.asNumber();
  }
  if (value.isString()) {
    return boost::json::string(value.asString());
  }
  if (value.isArray()) {
    boost::json::array array;
    for (const auto &element : value.asArray()) {
      array.push_back(toJson(element));
    }
    return array;
  }

  boost::json::object object;
  for (const auto &entry : value.asObject()) {
    object.emplace(entry.first, toJson(entry.second));
  }
  return object;
}
} // namespace

bool parseJson(std::string_view text, Value &into, Diagnostic &error) {
  try {
    auto parsed = boost::json::parse(boost::json::string_view(text.data(), text.size()));
    Value converted;
    if (!fromJson(parsed, converted, error, {})) {
      return false;
    }
    into = std::move(converted);
    return true;
  } catch (const std::exception &thrown) {
    error = {"", std::string("the document is not valid JSON: ") + thrown.what()};
    return false;
  }
}

bool formatJson(const Value &value, std::string &into, Diagnostic &error, bool pretty) {
  (void)pretty;
  try {
    into = boost::json::serialize(toJson(value));
    return true;
  } catch (const std::exception &thrown) {
    error = {"", std::string("the value could not be serialized as JSON: ") + thrown.what()};
    return false;
  }
}
} // namespace desktop::settings
