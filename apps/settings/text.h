#pragma once
#include <cstdio>
#include <cstdlib>
#include <settings/json.h>
#include <settings/value.h>
#include <string>
#include <string_view>

// Settings values as a person reads and writes them. The command line and the form both need this,
// and they have to agree: what `get` prints is what `set` accepts, and what a text field shows is
// what the same field parses back.
namespace desktop::settings::text {

// A value as a person reads it. Scalars are spelled the way they are written back -- a string bare
// rather than quoted, and a number in the fewest digits that still read back as itself, so a scale
// of two is "2" and not JSON's "2E0". Arrays and objects have no such spelling and stay JSON.
inline std::string format(const Value &value) {
  char buffer[32];
  switch (value.type()) {
  case Value::Type::kString:
    return value.asString();
  case Value::Type::kBoolean:
    return value.asBoolean() ? "true" : "false";
  case Value::Type::kInteger:
    std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(value.asInteger()));
    return buffer;
  case Value::Type::kNumber:
    // Six significant digits covers anything a person types; the loop ensures a number needing more
    // is not printed as a different number.
    for (int digits = 6; digits <= 17; ++digits) {
      std::snprintf(buffer, sizeof(buffer), "%.*g", digits, value.asNumber());
      if (std::strtod(buffer, nullptr) == value.asNumber()) {
        break;
      }
    }
    return buffer;
  default:
    break;
  }
  std::string json;
  Diagnostic error;
  return formatJson(value, json, error, false) ? json : std::string();
}

// Text as a value of the type the schema asks for. Answers false when the text is not that type at
// all; whether the value is *allowed* is the schema validator's question, not this one's.
//
// An empty type parses as JSON and falls back to a string, which is what a command line word with
// no schema behind it has to do.
inline bool parse(std::string_view input, std::string_view type, Value &into) {
  const std::string owned(input);
  if (type == "boolean") {
    if (owned == "true") {
      into = Value(true);
      return true;
    }
    if (owned == "false") {
      into = Value(false);
      return true;
    }
    return false;
  }
  if (type == "integer" || type == "number") {
    char *end = nullptr;
    if (type == "integer") {
      const auto parsed = std::strtoll(owned.c_str(), &end, 10);
      if (end == owned.c_str() || *end != '\0') {
        return false;
      }
      into = Value(static_cast<int64_t>(parsed));
      return true;
    }
    const auto parsed = std::strtod(owned.c_str(), &end);
    if (end == owned.c_str() || *end != '\0') {
      return false;
    }
    into = Value(parsed);
    return true;
  }
  if (type == "string") {
    into = Value(owned);
    return true;
  }

  Diagnostic error;
  if (parseJson(owned, into, error)) {
    return true;
  }
  into = Value(owned);
  return true;
}

} // namespace desktop::settings::text
