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
  // The schema node describing a path: a named property's, or for a member a node does not name,
  // its additionalProperties.
  const Value *node(std::string_view path) const noexcept;

  // Whether the node at a path, or any ancestor, is marked `"readOnly": true`. A read-only value is
  // always its schema default: a Store refuses layers that set one, so files, set() and reset()
  // cannot change it.
  bool readOnly(std::string_view path) const noexcept;

  // What the schema declares before any file sets a value: each node's default, with its named
  // properties' defaults below it. A map entry's defaults are not here, since the entry exists only
  // once a layer adds it; a Store fills them in then.
  const Value &defaults() const noexcept { return defaults_; }

  // Validates a value and appends one diagnostic for each violated constraint.
  bool validate(const Value &value, std::vector<Diagnostic> &diagnostics) const;

private:
  Value document_;
  Value defaults_;
  bool valid_ = false;
};

} // namespace desktop::settings
