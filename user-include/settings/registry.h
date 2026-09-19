#pragma once

#include "store.h"
#include <desktop/export.h>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::settings {

// The two trees a domain is resolved in. Held as data rather than compiled in so that a test can
// point a registry at a scratch directory.
struct Export Roots {
  std::string system = "/Desktop/Settings";
  std::string user = "/Home/Settings";
};

// A settings domain: a schema and the files that override it.
//
// A domain's name is the dotted prefix every key in it carries, and is also its location within
// each tree. "system.display" is /Desktop/Settings/System/Display.json, optionally
// /Desktop/Settings/System/Display.toml, and /Home/Settings/System/Display.toml, and it owns the
// key "system.display.scale".
//
// **The schema is the system layer.** It sits in the system tree beside the values that override
// it, and the defaults it declares are what the system ships; the TOML beside it exists for an
// install that wants to differ from them and is normally absent. A .toml with no .json next to it
// declares no domain and is not read.
//
// A domain's files hold only the keys below its name. System/Display.toml says `scale = 2.0`, not
// `[system.display]`, because the name is already the path the file was found at.
namespace domain {

// The relative path of a name, with each dotted component's first letter capitalized:
// "system.display" is "System/Display". Empty when the name is not a well-formed domain name --
// empty, or with an empty, leading-digit or non-alphanumeric component.
Export std::string pathFor(std::string_view name);

// The inverse, taking a relative path with no extension: "System/Display" is "system.display".
// Empty when the path has a component that no name maps to.
Export std::string nameFor(std::string_view path);

// Where a name resolves to under the given roots: the JSON schema in the system tree, and the TOML
// pair a Store loads.
Export std::string schemaFile(const Roots &roots, std::string_view name);
Export SettingsPaths filesFor(const Roots &roots, std::string_view name);

// One domain, without walking the system tree: reads its schema and loads its two files. This is
// what a service that consumes its own settings uses.
//
// Null only when the schema is missing or will not parse, which is a broken install. Files that are
// absent or invalid leave the store at its schema defaults and are reported through the diagnostic,
// because a settings file the system cannot read is worth saying out loud even though the domain
// still answers.
Export std::unique_ptr<Store> open(const Roots &roots, std::string_view name, Diagnostic &error);

} // namespace domain

// Every installed domain, keyed by name, and the fully-qualified key space they add up to.
//
// This is what the Settings GUI, the CLI and automation see. A program that wants one domain does
// not need it: it opens that domain directly with domain::open.
class Export Registry {
public:
  explicit Registry(Roots roots = {});
  ~Registry();

  Registry(Registry &&) noexcept;
  Registry &operator=(Registry &&) noexcept;
  Registry(const Registry &) = delete;
  Registry &operator=(const Registry &) = delete;

  const Roots &roots() const noexcept;

  // Loads every domain the system tree declares a schema for, in tree order. A domain whose schema
  // will not parse is left out and appended to the diagnostics; a domain whose settings files are
  // absent or invalid is kept at its schema defaults and also reported, because a bad file is worth
  // saying out loud even though it changes nothing. False means the schema tree itself could not be
  // read, which leaves the registry empty.
  bool load(std::vector<Diagnostic> &diagnostics);

  // Domain names in the order load() found them.
  const std::vector<std::string> &domains() const noexcept;

  // One domain's store, or null when no schema declares that name.
  Store *domain(std::string_view name) noexcept;
  const Store *domain(std::string_view name) const noexcept;

  // The domain a fully-qualified key belongs to and the key's path within it. The longest declared
  // name that prefixes the key wins, so a domain can be added below another without moving keys.
  // Null when no domain owns the key.
  const Store *owner(std::string_view key, std::string &relative) const noexcept;
  Store *owner(std::string_view key, std::string &relative) noexcept;

  // Fully-qualified access. set() and reset() write the owning domain's user file.
  const Value *get(std::string_view key) const noexcept;
  bool set(std::string_view key, Value value, Diagnostic &error);
  bool reset(std::string_view key, Diagnostic &error);

  // The schema node describing a fully-qualified key, or null when nothing describes it.
  const Value *describe(std::string_view key) const noexcept;

  // Every fully-qualified key the schemas declare, in domain then schema order. Interior keys --
  // the objects that hold other keys -- are included, because they are what the GUI groups by.
  std::vector<std::string> keys() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace desktop::settings
