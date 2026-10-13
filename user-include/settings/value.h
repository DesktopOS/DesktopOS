#pragma once

#include <cstddef>
#include <cstdint>
#include <desktop/export.h>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace desktop::settings {

// The serialization-independent value set shared by settings and manifests. An absent object
// member represents an unset or inherited setting, so null is not a value a reader ever sees: it
// appears only in a settings file's layer, where a map entry set to null removes that entry from
// the layers below. An effective value, a schema and a manifest never hold one, and parseJson
// refuses it. See library/settings.md, Persistence and precedence.
class Export Value {
public:
  enum class Type : uint8_t {
    kObject,
    kArray,
    kString,
    kInteger,
    kNumber,
    kBoolean,
    kNull,
  };

  using Array = std::vector<Value>;
  using Object = std::vector<std::pair<std::string, Value>>;

  Value();
  explicit Value(bool value);
  explicit Value(int64_t value);
  explicit Value(double value);
  explicit Value(std::string value);
  explicit Value(std::string_view value);
  explicit Value(Array value);
  explicit Value(Object value);

  Value(const char *value) : Value(std::string_view(value)) {}
  static Value null();
  Value(int value) : Value(static_cast<int64_t>(value)) {}
  Value(unsigned int value) : Value(static_cast<int64_t>(value)) {}

  Type type() const noexcept;
  bool isObject() const noexcept;
  bool isArray() const noexcept;
  bool isString() const noexcept;
  bool isInteger() const noexcept;
  bool isNumber() const noexcept;
  bool isBoolean() const noexcept;
  bool isNull() const noexcept;

  bool asBoolean() const;
  int64_t asInteger() const;
  double asNumber() const;
  const std::string &asString() const;
  const Array &asArray() const;
  const Object &asObject() const;

  Array &asArray();
  Object &asObject();

  const Value *find(std::string_view key) const noexcept;
  Value *find(std::string_view key) noexcept;
  void set(std::string key, Value value);
  bool erase(std::string_view key) noexcept;

  // Key paths, spelled as settings/path.h describes: dotted, with a member name quoted when it has
  // to be. An empty path addresses the value itself.
  const Value *atPath(std::string_view path) const noexcept;
  Value *atPath(std::string_view path) noexcept;
  bool setPath(std::string_view path, Value value);
  bool erasePath(std::string_view path) noexcept;

  static std::string typeName(Type type);

  Export friend bool operator==(const Value &left, const Value &right) noexcept;
  friend bool operator!=(const Value &left, const Value &right) noexcept {
    return !(left == right);
  }

private:
  using Storage = std::variant<Object, Array, std::string, int64_t, double, bool, std::nullptr_t>;
  Storage value_;
};

} // namespace desktop::settings
