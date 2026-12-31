#pragma once

#include "schema.h"
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::settings {

struct Export SettingsPaths {
  std::string system;
  std::string user;
};

struct Export SettingUpdate {
  std::string path;
  Value value;
};

class Export Store {
public:
  using ChangeHandler =
      std::function<void(std::string_view path, const Value *before, const Value *after)>;

  explicit Store(Schema schema);
  ~Store();

  Store(Store &&) noexcept;
  Store &operator=(Store &&) noexcept;
  Store(const Store &) = delete;
  Store &operator=(const Store &) = delete;

  const Schema &schema() const noexcept;

  // A missing layer is equivalent to an empty object. A failed parse or validation leaves the
  // active configuration untouched.
  bool load(const SettingsPaths &paths, Diagnostic &error);
  bool loadText(std::string_view system, std::string_view user, Diagnostic &error);
  bool reload(Diagnostic &error);

  // What the files last loaded set that the schema has no setting for, which is left out of the
  // configuration, and of the user's file once that is saved.
  const std::vector<Diagnostic> &ignored() const noexcept;

  // Writes the user layer to its file, which takes as long as the disk does. saving() gives what
  // save() would do now, with the values as they are now, for another thread to do: calling it does
  // not touch the store, which belongs to one thread.
  bool save(Diagnostic &error) const;
  std::function<bool(Diagnostic &)> saving() const;

  const Value *get(std::string_view path) const noexcept;
  const Value &effective() const noexcept;

  bool set(std::string_view path, Value value, Diagnostic &error);
  bool setMany(const std::vector<SettingUpdate> &updates, Diagnostic &error);
  bool setRuntime(std::string_view path, Value value, Diagnostic &error);

  // Puts a value back to what the layers below the user's give it, by erasing it from the user
  // layer.
  bool reset(std::string_view path, Diagnostic &error);

  // Removes a map entry -- a member its schema does not name -- including one the schema or system
  // layer ships, by writing null over it in the user layer. reset() brings a removed entry back. A
  // named setting cannot be removed, only reset.
  bool remove(std::string_view path, Diagnostic &error);

  // Calls the handler with the path of each value that changes at or below a prefix, or only below
  // it for a prefix ending ".*". An empty prefix hears every change. Paths are canonical (see
  // settings/path.h), and a change inside an array is reported per element, as servers[0].
  size_t subscribe(std::string prefix, ChangeHandler handler);
  void unsubscribe(size_t token);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace desktop::settings
