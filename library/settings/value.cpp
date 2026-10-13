#include <settings/value.h>

#include <algorithm>
#include <stdexcept>

namespace desktop::settings {
namespace {
bool validPath(std::string_view path) {
  if (path.empty()) {
    return true;
  }
  if (path.front() == '.' || path.back() == '.') {
    return false;
  }
  return path.find("..") == std::string_view::npos;
}

bool equal(const Value &left, const Value &right) noexcept {
  if (left.isNumber() && right.isNumber()) {
    return left.asNumber() == right.asNumber();
  }
  if (left.type() != right.type()) {
    return false;
  }
  if (left.isObject()) {
    const auto &leftObject = left.asObject();
    const auto &rightObject = right.asObject();
    if (leftObject.size() != rightObject.size()) {
      return false;
    }
    for (const auto &entry : leftObject) {
      const auto *other = right.find(entry.first);
      if (!other || !equal(entry.second, *other)) {
        return false;
      }
    }
    return true;
  }
  if (left.isArray()) {
    const auto &leftArray = left.asArray();
    const auto &rightArray = right.asArray();
    if (leftArray.size() != rightArray.size()) {
      return false;
    }
    for (size_t index = 0; index < leftArray.size(); ++index) {
      if (!equal(leftArray[index], rightArray[index])) {
        return false;
      }
    }
    return true;
  }
  if (left.isString()) {
    return left.asString() == right.asString();
  }
  if (left.isInteger()) {
    return left.asInteger() == right.asInteger();
  }
  if (left.isBoolean()) {
    return left.asBoolean() == right.asBoolean();
  }
  return left.isNull();
}
} // namespace

Value::Value() : value_(Object{}) {}
Value::Value(bool value) : value_(value) {}
Value::Value(int64_t value) : value_(value) {}
Value::Value(double value) : value_(value) {}
Value::Value(std::string value) : value_(std::move(value)) {}
Value::Value(std::string_view value) : value_(std::string(value)) {}
Value::Value(Array value) : value_(std::move(value)) {}
Value::Value(Object value) : value_(std::move(value)) {}

Value Value::null() {
  Value value;
  value.value_ = nullptr;
  return value;
}

Value::Type Value::type() const noexcept {
  switch (value_.index()) {
  case 0:
    return Type::kObject;
  case 1:
    return Type::kArray;
  case 2:
    return Type::kString;
  case 3:
    return Type::kInteger;
  case 4:
    return Type::kNumber;
  case 5:
    return Type::kBoolean;
  case 6:
    return Type::kNull;
  }
  return Type::kObject;
}

bool Value::isObject() const noexcept { return std::holds_alternative<Object>(value_); }
bool Value::isArray() const noexcept { return std::holds_alternative<Array>(value_); }
bool Value::isString() const noexcept { return std::holds_alternative<std::string>(value_); }
bool Value::isInteger() const noexcept { return std::holds_alternative<int64_t>(value_); }
bool Value::isNumber() const noexcept {
  return isInteger() || std::holds_alternative<double>(value_);
}
bool Value::isBoolean() const noexcept { return std::holds_alternative<bool>(value_); }
bool Value::isNull() const noexcept { return std::holds_alternative<std::nullptr_t>(value_); }

bool Value::asBoolean() const { return std::get<bool>(value_); }
int64_t Value::asInteger() const { return std::get<int64_t>(value_); }
double Value::asNumber() const {
  if (isInteger()) {
    return static_cast<double>(asInteger());
  }
  return std::get<double>(value_);
}
const std::string &Value::asString() const { return std::get<std::string>(value_); }
const Value::Array &Value::asArray() const { return std::get<Array>(value_); }
const Value::Object &Value::asObject() const { return std::get<Object>(value_); }
Value::Array &Value::asArray() { return std::get<Array>(value_); }
Value::Object &Value::asObject() { return std::get<Object>(value_); }

const Value *Value::find(std::string_view key) const noexcept {
  if (!isObject()) {
    return nullptr;
  }
  for (const auto &entry : asObject()) {
    if (entry.first == key) {
      return &entry.second;
    }
  }
  return nullptr;
}

Value *Value::find(std::string_view key) noexcept {
  if (!isObject()) {
    return nullptr;
  }
  for (auto &entry : asObject()) {
    if (entry.first == key) {
      return &entry.second;
    }
  }
  return nullptr;
}

void Value::set(std::string key, Value value) {
  if (!isObject()) {
    value_ = Object{};
  }
  if (auto *existing = find(key)) {
    *existing = std::move(value);
    return;
  }
  asObject().emplace_back(std::move(key), std::move(value));
}

bool Value::erase(std::string_view key) noexcept {
  if (!isObject()) {
    return false;
  }
  auto &object = asObject();
  auto found = std::find_if(object.begin(), object.end(),
                            [&](const auto &entry) { return entry.first == key; });
  if (found == object.end()) {
    return false;
  }
  object.erase(found);
  return true;
}

const Value *Value::atPath(std::string_view path) const noexcept {
  if (!validPath(path)) {
    return nullptr;
  }
  if (path.empty()) {
    return this;
  }
  const Value *current = this;
  size_t offset = 0;
  while (true) {
    auto separator = path.find('.', offset);
    auto key = path.substr(offset, separator == std::string_view::npos ? std::string_view::npos
                                                                       : separator - offset);
    current = current->find(key);
    if (!current) {
      return nullptr;
    }
    if (separator == std::string_view::npos) {
      return current;
    }
    offset = separator + 1;
  }
}

Value *Value::atPath(std::string_view path) noexcept {
  return const_cast<Value *>(std::as_const(*this).atPath(path));
}

bool Value::setPath(std::string_view path, Value value) {
  if (!validPath(path)) {
    return false;
  }
  if (path.empty()) {
    *this = std::move(value);
    return true;
  }

  auto current = this;
  size_t offset = 0;
  while (true) {
    auto separator = path.find('.', offset);
    auto key = path.substr(offset, separator == std::string_view::npos ? std::string_view::npos
                                                                       : separator - offset);
    if (separator == std::string_view::npos) {
      current->set(std::string(key), std::move(value));
      return true;
    }
    if (!current->isObject()) {
      return false;
    }
    auto *next = current->find(key);
    if (!next) {
      current->set(std::string(key), Value(Object{}));
      next = current->find(key);
    }
    if (!next->isObject()) {
      return false;
    }
    current = next;
    offset = separator + 1;
  }
}

bool Value::erasePath(std::string_view path) noexcept {
  if (!validPath(path) || path.empty()) {
    return false;
  }
  auto separator = path.rfind('.');
  if (separator == std::string_view::npos) {
    return erase(path);
  }
  auto *parent = atPath(path.substr(0, separator));
  return parent && parent->erase(path.substr(separator + 1));
}

std::string Value::typeName(Type type) {
  switch (type) {
  case Type::kObject:
    return "object";
  case Type::kArray:
    return "array";
  case Type::kString:
    return "string";
  case Type::kInteger:
    return "integer";
  case Type::kNumber:
    return "number";
  case Type::kBoolean:
    return "boolean";
  case Type::kNull:
    return "null";
  }
  return "unknown";
}

bool operator==(const Value &left, const Value &right) noexcept { return equal(left, right); }
} // namespace desktop::settings
