#pragma once

#include "value.h"
#include <cstddef>
#include <desktop/export.h>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::settings {

struct Export Diagnostic {
  std::string path;
  std::string message;
  size_t line = 0;
  size_t column = 0;
  std::string source;

  std::string format() const;
};

class Export Schema {
public:
  Schema();

  static bool parse(std::string_view json, Schema &into, Diagnostic &error);

  bool valid() const noexcept { return valid_; }
  const Value &document() const noexcept { return document_; }
  const Value *node(std::string_view path) const noexcept;

  // Whether the node at a path, or any node above it, is marked `"readOnly": true`. A read-only
  // value is its schema default: a Store refuses a layer that sets one, so its files cannot
  // override it and set() and reset() cannot change it.
  bool readOnly(std::string_view path) const noexcept;

  // Applies schema defaults without changing explicitly supplied values.
  void applyDefaults(Value &value) const;

  // Validates a value and appends one diagnostic for each violated constraint.
  bool validate(const Value &value, std::vector<Diagnostic> &diagnostics) const;

private:
  Value document_;
  bool valid_ = false;
};

} // namespace desktop::settings
