#pragma once

#include "store.h"
#include <desktop/export.h>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::settings {

// The two trees domains are resolved in. Data rather than constants so tests can use a scratch
// directory.
struct Export Roots {
  std::string system = "/Desktop/Settings";
  std::string user = "/User/Settings";
};

// A settings domain: a schema and the files that override it.
//
// A domain's name is the dotted prefix of its keys and also its path in each tree. "system.display"
// is /Desktop/Settings/System/Display.schema.json, optionally
// /Desktop/Settings/System/Display.json, and /User/Settings/System/Display.json, and owns
// "system.display.scale".
//
// The schema is the system layer: it sits in the system tree, and its defaults are what the system
// ships. The values file beside it is for installations that differ and is normally absent. A
// values file with no schema beside it declares no domain and is not read.
//
// A domain's files only hold the keys below its name. System/Display.json says
// `{"scale": 2.0}`, not `{"system": {"display": ...}}`, since the name is the file's path.
namespace domain {

// The relative path for a name, capitalizing each dotted component: "system.display" is
// "System/Display". Empty if the name is malformed (empty, or with an empty, digit-leading or
// non-alphanumeric component).
Export std::string pathFor(std::string_view name);

// The inverse, for a relative path without extension: "System/Display" is "system.display". Empty
// if a component does not map to a name.
Export std::string nameFor(std::string_view path);

// Where a name resolves under the given roots: the schema in the system tree, and the pair of
// values files a Store loads.
Export std::string schemaFile(const Roots &roots, std::string_view name);
Export SettingsPaths filesFor(const Roots &roots, std::string_view name);

// Opens one domain without walking the system tree: reads its schema and loads its two files. Used
// by services reading their own settings.
//
// Returns null only when the schema is missing or does not parse, which means a broken install.
// Absent or invalid settings files leave the store at the schema defaults and are reported through
// the diagnostic, since an unreadable settings file should be reported even though the domain still
// works.
Export std::unique_ptr<Store> open(const Roots &roots, std::string_view name, Diagnostic &error);

} // namespace domain

// Every installed domain by name, and the combined fully-qualified key space.
//
// Used by the Settings GUI, the CLI and automation. Programs wanting one domain use domain::open.
class Export Registry {
public:
  explicit Registry(Roots roots = {});
  ~Registry();

  Registry(Registry &&) noexcept;
  Registry &operator=(Registry &&) noexcept;
  Registry(const Registry &) = delete;
  Registry &operator=(const Registry &) = delete;

  const Roots &roots() const noexcept;

  // Loads every domain with a schema in the system tree, in tree order. A domain whose schema does
  // not parse is skipped and reported; one whose settings files are absent or invalid is kept at
  // its defaults and also reported. False means the schema tree could not be read, leaving the
  // registry empty.
  bool load(std::vector<Diagnostic> &diagnostics);

  // Domain names in the order load() found them.
  const std::vector<std::string> &domains() const noexcept;

  // One domain's store, or null when no schema declares that name.
  Store *domain(std::string_view name) noexcept;
  const Store *domain(std::string_view name) const noexcept;

  // The domain owning a fully-qualified key, and the key's path within it. The longest matching
  // domain name wins, so a domain can be added below another without moving keys. Null if no domain
  // owns the key.
  const Store *owner(std::string_view key, std::string &relative) const noexcept;
  Store *owner(std::string_view key, std::string &relative) noexcept;

  // Fully-qualified access. set(), reset() and remove() write the owning domain's user file.
  const Value *get(std::string_view key) const noexcept;
  bool set(std::string_view key, Value value, Diagnostic &error);
  bool reset(std::string_view key, Diagnostic &error);
  bool remove(std::string_view key, Diagnostic &error);

  // The schema node describing a fully-qualified key, or null when nothing describes it.
  const Value *describe(std::string_view key) const noexcept;

  // Every fully-qualified key the schemas declare, in domain then schema order. Interior keys
  // (objects holding other keys) are included, since the GUI groups by them.
  std::vector<std::string> keys() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace desktop::settings
