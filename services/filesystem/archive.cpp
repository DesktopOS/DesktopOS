/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *
 *   Boot archive
 *   Desktop Core Program
 **********************************************************/
#include "archive.h"

#include <filesystem/entry.h>

namespace desktop::filesystem::archive {
namespace {

// The next component of `path`, and what is left after it. An empty name means the path is spent.
std::string_view step(std::string_view &path) {
  while (!path.empty() && (path.front() == '/')) {
    path.remove_prefix(1);
  }

  auto end = path.find('/');
  if (end == std::string_view::npos) {
    auto name = path;
    path = {};
    return name;
  }

  auto name = path.substr(0, end);
  path.remove_prefix(end);
  return name;
}
} // namespace

size_t Tree::directory(size_t parent, std::string_view name) {
  for (const auto &entry : nodes_[parent].entries) {
    if (entry.directory && base::sameName(entry.name, name)) {
      return entry.index;
    }
  }

  nodes_.push_back({});
  auto index = nodes_.size() - 1;

  // After the push_back, because that is what can move `nodes_` out from under a reference to it.
  nodes_[parent].entries.push_back({std::string(name), 0, true, index});
  return index;
}

bool Tree::build(const BootArchive &archive, std::string_view root) {
  if (!archive) {
    return false;
  }

  nodes_.clear();
  files_.clear();
  nodes_.push_back({});

  bool any = false;
  for (auto entry : archive) {
    // Only what is under the root, and by whole components: a root of /Desktop must not take in a
    // path that merely begins with those bytes.
    if (!entry.path.starts_with(root) || (entry.path.size() <= root.size()) ||
        (entry.path[root.size()] != '/')) {
      continue;
    }

    auto remaining = entry.path.substr(root.size());
    auto at = Tree::kRoot;

    // Every component but the last is a directory that has to exist, whether or not the archive
    // says so anywhere -- which it never does, since it holds no directory records.
    for (auto name = step(remaining); !name.empty(); name = step(remaining)) {
      if (remaining.empty()) {
        files_.push_back({entry.data, entry.size});
        nodes_[at].entries.push_back({std::string(name), entry.size, false, files_.size() - 1});
        any = true;
        break;
      }

      at = directory(at, name);
    }
  }

  return any;
}
} // namespace desktop::filesystem::archive
