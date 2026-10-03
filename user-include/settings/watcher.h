#pragma once

#include "registry.h"
#include <desktop/export.h>
#include <functional>
#include <memory>
#include <string_view>

namespace desktop::base {
class Executor;
}

namespace desktop::settings {

// Reloads one domain's Store whenever its user file changes, so that the store's subscribers hear
// about settings changed by another program or by editing the file directly.
//
// Only the user file is followed. The schema and the system TOML are on /Desktop, which is sealed,
// so the user file is the only one that changes on a running system. It is followed from before it
// exists -- through a missing /User/Settings, or a /User whose volume has not attached yet -- and
// its appearing, being replaced and being removed are all changes. See library/settings.md.
//
// Each change reloads both files, as Store::load does. Subscribers are called only for values that
// differ from what the store held, so a reload that changes nothing calls none of them. A reload
// that fails, because the file does not parse or does not match the schema, leaves the store as it
// was and is reported to `failed`.
//
// Runs on the executor it is given, which must be the thread that owns the store. Uses libbase-cpp,
// so it is not part of the host build.
class Export Watcher {
public:
  using Failed = std::function<void(const Diagnostic &error)>;

  Watcher(base::Executor &executor, Store &store, const Roots &roots, std::string_view name,
          Failed failed = {});

  // Stops following. The store is not reloaded again, even from inside one of its subscribers.
  ~Watcher();

  Watcher(const Watcher &) = delete;
  Watcher &operator=(const Watcher &) = delete;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace desktop::settings
