#pragma once

#include "store.h"
#include <desktop/export.h>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::settings {

// Where domains are resolved: the system and user settings trees, the directory of application
// bundles a bare name finds first, and the one holding each program's data directory, where an
// application's user layer is. Data rather than constants so tests can use a scratch directory.
struct Export Roots {
  std::string system = "/Desktop/Settings";
  std::string user = "/User/Settings";
  std::string bundles = "/User/Apps";
  std::string state = "/User/State";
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
//
// An application's domain is apps.<program>. A system application's schema is in the system tree,
// as /Desktop/Settings/Apps/Terminal.schema.json; a bundle carries its own beside its program, as
// /User/Apps/Doom/Settings.schema.json. Either way the user file is in the program's data
// directory, /User/State/Doom/Settings.json, which the program can write when the desktop opens it.
// A bundle in the bundles root declares the same name a system application of its name would, and
// wins, as the Loader runs it in the system application's place.
namespace domain {

// The relative path for a name, capitalizing each dotted component: "system.display" is
// "System/Display". Empty if the name is malformed (empty, or with an empty, digit-leading or
// non-alphanumeric component).
Export std::string pathFor(std::string_view name);

// The inverse, for a relative path without extension: "System/Display" is "system.display". Empty
// if a component does not map to a name.
Export std::string nameFor(std::string_view path);

// Where a name resolves under the given roots: the schema -- a bundle's, for an application with a
// bundle in the bundles root, else the system tree's -- and the pair of values files a Store loads,
// the user one in the state root for an application's domain.
Export std::string schemaFile(const Roots &roots, std::string_view name);
Export SettingsPaths filesFor(const Roots &roots, std::string_view name);

// The largest schema a bundle may carry. A bundle is not trusted, and its schema is read by the
// Settings command and the program alike.
inline constexpr size_t kMaximumBundleSchema = 64 * 1024;

// The domain of the program the Loader found at `path`, and its schema: a bundle's own for a
// program in a bundle, wherever the bundle is, or the system tree's for one in /Desktop/Apps. False
// for anything else, such as a service, or a program whose name is not a usable domain component.
struct Export Application {
  std::string name;
  std::string schema;
};
Export bool forProgram(const Roots &roots, std::string_view path, Application &into);

// Opens one domain without walking the system tree: reads its schema and loads its two files. Used
// by services reading their own settings.
//
// Returns null only when the schema is missing or does not parse, which means a broken install.
// Absent or invalid settings files leave the store at the schema defaults and are reported through
// the diagnostic, since an unreadable settings file should be reported even though the domain still
// works.
Export std::unique_ptr<Store> open(const Roots &roots, std::string_view name, Diagnostic &error);

// Opens the domain of the program at `path`, as forProgram finds it.
Export std::unique_ptr<Store> openProgram(const Roots &roots, std::string_view path,
                                          Diagnostic &error);

// Opens the calling program's own domain, as forProgram finds it from base::programPath(), so a
// bundle run from anywhere reads the schema it carries. Null, with the reason, when the program has
// no domain or its schema cannot be read.
Export std::unique_ptr<Store> openApplication(Diagnostic &error, const Roots &roots = {});

} // namespace domain

// Every installed domain by name, and the combined fully-qualified key space.
//
// Used by the Settings window, the CLI and automation. Programs wanting one domain use domain::open
// or domain::openApplication.
class Export Registry {
public:
  // Which domains load() finds. The Settings window shows the system's settings only; applications
  // keep their own settings in windows of their own. The command line reaches every domain.
  enum class Scope {
    kSystem,     // system.*, from the system tree's System directory.
    kEverything, // Those, every application domain in the system tree, and each bundle's.
  };

  explicit Registry(Roots roots = {}, Scope scope = Scope::kEverything);
  ~Registry();

  Registry(Registry &&) noexcept;
  Registry &operator=(Registry &&) noexcept;
  Registry(const Registry &) = delete;
  Registry &operator=(const Registry &) = delete;

  const Roots &roots() const noexcept;

  // Loads every domain in scope: the system tree's in tree order, then the bundles' in name order,
  // a bundle taking the place of a system application's domain of the same name. A domain whose
  // schema does not parse is skipped and reported; one whose settings files are absent or invalid
  // is kept at its defaults and also reported. False means the system tree could not be read,
  // leaving the registry empty; an absent bundles root is not an error.
  bool load(std::vector<Diagnostic> &diagnostics);

  // Adds a domain opened elsewhere, replacing one of the same name: how an application shows its
  // own domain, opened with domain::openApplication, in a settings window.
  void adopt(std::string name, std::unique_ptr<Store> store);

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
