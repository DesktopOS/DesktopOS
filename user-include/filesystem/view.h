/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   File views
 *   Desktop File System Library
 **********************************************************/
#pragma once
#include <algorithm>
#include <cctype>
#include <filesystem/name.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What of the namespace a program sees: subtrees at their real paths, each readable or writable.
// The Loader computes a program's view and tells the namespace with each `vfs` connection, as
// scopes; the namespace serves that connection a root holding only what the view does. Header-only,
// since the Loader, the namespace and the host test all need it. See services/files.md#file-views.
namespace desktop::filesystem {

// One subtree of a view: an absolute path, and whether what is below it may be changed, or is
// missing altogether, as the namespace makes the places no view may see
// (services/files.md#file-views).
struct FileGrant {
  std::string path;
  bool write = false;
  bool hidden = false;
  // A file a person chose in a file dialog for the program to save, which may be written even
  // where it is one of the home directory's dot entries (FileView::home). Only Loader.widen makes
  // one; it means nothing for a grant that is not writable.
  bool chosen = false;

  bool operator==(const FileGrant &) const = default;
};

struct FileView {
  // The whole namespace, as writable as each mount allows, with the shared /tmp. Grants are then
  // unused.
  bool full = true;

  // Otherwise the subtrees it sees. A path's rights are those of the deepest grant holding it; a
  // path no grant holds, or whose deepest grant is hidden, is missing, unless a grant it does not
  // hide lies below it, when it is a directory holding only the names that lead there.
  std::vector<FileGrant> grants;

  // Which /tmp it sees there: the shared one if empty, or the private one of this name, which
  // only views with the same name see. A name nested in another's is written as both, separated
  // by a slash. See services/files.md#private-tmp.
  std::string temporary;

  // In a confined view as the namespace serves it (see protect): where the home directory is. Its
  // dot entries are the person's configuration, and secrets such as tokens among it: one is missing
  // unless the grant deciding it names it or what is below it, and is never written but where a
  // person chose the file in a save dialog. Empty otherwise.
  std::string home;

  bool operator==(const FileView &) const = default;
};

namespace view {

// The components of an absolute path, with the empty ones a leading or doubled slash makes dropped.
inline std::vector<std::string_view> components(std::string_view path) {
  std::vector<std::string_view> parts;
  size_t start = 0;
  while (start < path.size()) {
    auto end = path.find('/', start);
    if (end == std::string_view::npos) {
      end = path.size();
    }
    if (end > start) {
      parts.push_back(path.substr(start, end - start));
    }
    start = end + 1;
  }
  return parts;
}

// Whether `ancestor` is `path` or a directory above it, with components matched as names are.
inline bool holds(std::string_view ancestor, std::string_view path) {
  auto above = components(ancestor);
  auto below = components(path);
  if (above.size() > below.size()) {
    return false;
  }
  for (size_t index = 0; index < above.size(); ++index) {
    if (!sameName(above[index], below[index])) {
      return false;
    }
  }
  return true;
}

// Whether two paths name the same place.
inline bool same(std::string_view first, std::string_view second) {
  return holds(first, second) && holds(second, first);
}

// Orders paths consistently with same(), a directory before what is below it, so a set ordered by
// this holds each place once.
struct PlaceLess {
  bool operator()(std::string_view first, std::string_view second) const {
    // The next component, with the slashes before it and itself taken off `path`.
    auto next = [](std::string_view &path) {
      path.remove_prefix(std::min(path.find_first_not_of('/'), path.size()));
      auto part = path.substr(0, path.find('/'));
      path.remove_prefix(part.size());
      return part;
    };
    for (;;) {
      auto left = next(first);
      auto right = next(second);
      if (left.empty() || right.empty()) {
        return left.empty() && !right.empty();
      }
      if (auto order = compareNames(left, right)) {
        return order < 0;
      }
    }
  }
};

// The grant whose rights apply at `path`: the deepest holding it. Null if none does.
inline const FileGrant *governing(const FileView &view, std::string_view path) {
  const FileGrant *found = nullptr;
  size_t depth = 0;
  for (const auto &grant : view.grants) {
    auto grantDepth = components(grant.path).size();
    if (holds(grant.path, path) && (!found || (grantDepth > depth))) {
      found = &grant;
      depth = grantDepth;
    }
  }
  return found;
}

// Whether `path` is a dot entry directly in the view's home directory, or below one.
inline bool inHomeDotEntry(const FileView &view, std::string_view path) {
  if (view.home.empty() || !holds(view.home, path)) {
    return false;
  }
  auto depth = components(view.home).size();
  auto parts = components(path);
  return (parts.size() > depth) && parts[depth].starts_with('.');
}

// Whether `grant`, deciding `path`, holds the home directory or more rather than naming the dot
// entry `path` is in, which then stays missing.
inline bool passesOver(const FileView &view, std::string_view path, const FileGrant &grant) {
  return inHomeDotEntry(view, path) &&
         (components(grant.path).size() <= components(view.home).size());
}

// Whether the whole of `path` is in the view: a grant holds it, and the deepest does not hide it
// or pass over the home directory's dot entry it is in.
inline bool covered(const FileView &view, std::string_view path) {
  if (view.full) {
    return true;
  }
  const auto *grant = governing(view, path);
  return grant && !grant->hidden && !passesOver(view, path, *grant);
}

// Whether anything at or below `path` is in the view.
inline bool visible(const FileView &view, std::string_view path) {
  if (covered(view, path)) {
    return true;
  }
  for (const auto &grant : view.grants) {
    if (!grant.hidden && holds(path, grant.path)) {
      return true;
    }
  }
  return false;
}

// Whether what is at `path` may be changed: the governing grant's say, which in one of the home
// directory's dot entries says so only for a file a person chose.
inline bool writable(const FileView &view, std::string_view path) {
  if (view.full) {
    return true;
  }
  const auto *grant = governing(view, path);
  return grant && !grant->hidden && grant->write && !passesOver(view, path, *grant) &&
         (grant->chosen || !inHomeDotEntry(view, path));
}

// Whether a grant lies strictly below `path`, so that what is under it is not all one way, or
// `path` holds a home directory the view holds whole, whose dot entries are kept out of it.
inline bool divided(const FileView &view, std::string_view path) {
  if (view.full) {
    return false;
  }
  if (!view.home.empty() && holds(path, view.home) && covered(view, view.home)) {
    return true;
  }
  auto depth = components(path).size();
  for (const auto &grant : view.grants) {
    if (holds(path, grant.path) && (components(grant.path).size() > depth)) {
      return true;
    }
  }
  return false;
}

// Whether `path` is a path a grant may name: absolute, with no `.` or `..` component and no
// component longer than a name may be.
inline bool checkPath(std::string_view path) {
  if (path.empty() || (path.front() != '/')) {
    return false;
  }
  for (auto part : components(path)) {
    if ((part == ".") || (part == "..") || (part.size() > 255)) {
      return false;
    }
  }
  return true;
}

// Whether `grants` are well formed, with `error` saying which is not: every path one checkPath
// accepts, and none named twice.
inline bool checkGrants(const std::vector<FileGrant> &grants, std::string &error) {
  for (size_t index = 0; index < grants.size(); ++index) {
    if (!checkPath(grants[index].path)) {
      error = "file grant \"" + grants[index].path + "\" is not an absolute path without . or ..";
      return false;
    }
    for (size_t earlier = 0; earlier < index; ++earlier) {
      if (same(grants[earlier].path, grants[index].path)) {
        error = "file grant \"" + grants[index].path + "\" is repeated";
        return false;
      }
    }
  }
  return true;
}

// `path` with doubled and trailing slashes removed.
inline std::string normal(std::string_view path) {
  std::string joined;
  for (auto part : components(path)) {
    joined += '/';
    joined += part;
  }
  return joined.empty() ? "/" : joined;
}

// normal(path) with its components in lower case, which orders grants and compares them.
inline std::string key(std::string_view path) {
  std::string folded;
  for (auto part : components(path)) {
    folded += '/';
    for (auto character : part) {
      folded += static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    }
  }
  return folded.empty() ? "/" : folded;
}

// The same view in one form: grants ordered by path, each named once, and none whose rights are
// those of the grant above it, which would change nothing. Two views that give the same rights
// everywhere are equivalent once both are canonical.
inline FileView canonical(FileView view) {
  if (view.full) {
    view.grants.clear();
    view.temporary.clear();
    return view;
  }

  std::sort(view.grants.begin(), view.grants.end(),
            [](const FileGrant &first, const FileGrant &second) {
              auto firstDepth = components(first.path).size();
              auto secondDepth = components(second.path).size();
              return (firstDepth != secondDepth) ? (firstDepth < secondDepth)
                                                 : (key(first.path) < key(second.path));
            });

  // A hidden grant changes something only below a grant that shows what it hides. One entering a
  // name starting with a dot that the grant above it does not is kept whatever its rights, since
  // in a home directory naming a dot entry is what shows it (FileView::home).
  std::vector<FileGrant> kept;
  for (auto &grant : view.grants) {
    auto write = grant.write && !grant.hidden;
    auto chosen = grant.chosen && write;
    FileView sofar{false, kept};
    const auto *above = governing(sofar, grant.path);
    auto entersDot = false;
    if (above && !grant.hidden) {
      auto parts = components(grant.path);
      for (auto index = components(above->path).size(); index < parts.size(); ++index) {
        entersDot = entersDot || parts[index].starts_with('.');
      }
    }
    if (above ? ((((above->hidden == grant.hidden) &&
                   (grant.hidden || ((above->write == write) && (above->chosen == chosen)))) &&
                  !entersDot) ||
                 same(above->path, grant.path))
              : grant.hidden) {
      continue;
    }
    kept.push_back({normal(grant.path), write, grant.hidden, chosen});
  }

  std::sort(kept.begin(), kept.end(), [](const FileGrant &first, const FileGrant &second) {
    return key(first.path) < key(second.path);
  });
  view.grants = std::move(kept);
  return view;
}

// What both views allow: a path is seen where both see it, and may be changed where both say so. A
// file is chosen where both chose it, since the whole namespace is as good as chosen everywhere.
inline FileView intersect(const FileView &first, const FileView &second) {
  if (first.full) {
    return canonical(second);
  }
  if (second.full) {
    return canonical(first);
  }

  // Rights change only at the two views' grant paths, so those are the only grants the result
  // needs. Both views come from one line of launches, so the private /tmp of either is the one
  // they share.
  FileView both;
  both.full = false;
  both.temporary = first.temporary.empty() ? second.temporary : first.temporary;
  for (const auto *from : {&first, &second}) {
    for (const auto &grant : from->grants) {
      const auto *own = governing(first, grant.path);
      const auto *other = governing(second, grant.path);
      if (own && other) {
        auto hidden = own->hidden || other->hidden;
        auto write = !hidden && own->write && other->write;
        both.grants.push_back({grant.path, write, hidden, write && own->chosen && other->chosen});
      }
    }
  }
  return canonical(both);
}

// Whether two canonical views give the same rights everywhere, however their paths are spelled.
inline bool equivalent(const FileView &first, const FileView &second) {
  if ((first.full != second.full) || (first.grants.size() != second.grants.size()) ||
      (first.temporary != second.temporary)) {
    return false;
  }
  for (size_t index = 0; index < first.grants.size(); ++index) {
    if ((first.grants[index].write != second.grants[index].write) ||
        (first.grants[index].hidden != second.grants[index].hidden) ||
        (first.grants[index].chosen != second.grants[index].chosen) ||
        !same(first.grants[index].path, second.grants[index].path)) {
      return false;
    }
  }
  return true;
}

// Whether everything `inner` allows, `outer` allows too. The private /tmp is not compared: it is
// set by the launch, not asked for.
inline bool within(FileView inner, const FileView &outer) {
  inner.temporary = outer.temporary;
  return equivalent(intersect(inner, outer), canonical(inner));
}

// `grants` as `grantor` sees each, so that passing them on never gives more than it has: each
// becomes what the grantor's view holds at and below its path, writable only where the grantor may
// write, with what the grantor's view hides below it hidden. False, leaving `grants` as they were,
// when the grantor does not see the whole of one.
inline bool seenBy(const FileView &grantor, std::vector<FileGrant> &grants) {
  if (grantor.full) {
    return true;
  }
  FileView seen;
  seen.full = false;
  for (const auto &grant : grants) {
    if (!covered(grantor, grant.path)) {
      return false;
    }
    auto both = intersect(FileView{false, {grant}, {}}, grantor);
    seen.grants.insert(seen.grants.end(), both.grants.begin(), both.grants.end());
  }
  grants = canonical(std::move(seen)).grants;
  return true;
}

// `view` with `grants` added, each replacing a grant of the same path. A full view is left as it
// is.
inline FileView widen(FileView view, const std::vector<FileGrant> &grants) {
  if (view.full) {
    return view;
  }
  for (const auto &grant : grants) {
    std::erase_if(view.grants, [&](const FileGrant &held) { return same(held.path, grant.path); });
    view.grants.push_back(grant);
  }
  return canonical(std::move(view));
}

// Whether `name` may name a private /tmp: one component of up to 64 bytes, without a slash.
inline bool checkTemporary(std::string_view name) {
  return !name.empty() && (name.size() <= 64) && (name.find('/') == std::string_view::npos) &&
         (name != ".") && (name != "..");
}

// `view` with a private /tmp named `name` inside whichever /tmp it sees now, and that /tmp
// writable in it.
inline FileView withTemporary(FileView view, std::string_view name) {
  if (view.full) {
    view.full = false;
    view.grants = {{"/", true}};
  }
  view.temporary =
      view.temporary.empty() ? std::string(name) : view.temporary + "/" + std::string(name);
  view.grants.push_back({"/tmp", true});
  return canonical(std::move(view));
}

// The scope naming one grant: "read:", "write:", "chosen:" for a writable file a person chose, or
// "hidden:", then its path.
inline std::string scopeOf(const FileGrant &grant) {
  const char *kind = grant.hidden                    ? "hidden:"
                     : (grant.write && grant.chosen) ? "chosen:"
                     : grant.write                   ? "write:"
                                                     : "read:";
  return kind + grant.path;
}

// The scopes a view's `vfs` connection carries: none for the whole namespace; otherwise "view",
// then each grant's scopeOf.
inline std::vector<std::string> scopesOf(const FileView &view) {
  std::vector<std::string> scopes;
  if (view.full) {
    return scopes;
  }
  scopes.emplace_back("view");
  for (const auto &grant : view.grants) {
    scopes.push_back(scopeOf(grant));
  }
  if (!view.temporary.empty()) {
    scopes.push_back("temporary:" + view.temporary);
  }
  return scopes;
}

// The grant a scope names, as scopeOf writes it; false for a scope that names none, or a malformed
// path.
inline bool grantOf(std::string_view scope, FileGrant &grant) {
  struct Kind {
    std::string_view prefix;
    bool write;
    bool hidden;
    bool chosen;
  };
  for (auto [prefix, write, hidden, chosen] :
       {Kind{"read:", false, false, false}, Kind{"write:", true, false, false},
        Kind{"chosen:", true, false, true}, Kind{"hidden:", false, true, false}}) {
    if (scope.starts_with(prefix) && checkPath(scope.substr(prefix.size()))) {
      grant = {std::string(scope.substr(prefix.size())), write, hidden, chosen};
      return true;
    }
  }
  return false;
}

// The view a connection's scopes describe, as scopesOf writes them. Scopes it does not know are
// ignored, and a malformed grant is dropped, which only narrows the view.
template <typename Scopes> FileView fromScopes(const Scopes &scopes) {
  FileView view;
  for (const auto &scope : scopes) {
    std::string_view text(scope.cStr());
    if (text == "view") {
      view.full = false;
      continue;
    }
    if (text.starts_with("temporary:")) {
      view.temporary = std::string(text.substr(10));
      continue;
    }
    if (FileGrant grant; grantOf(text, grant)) {
      view.grants.push_back(std::move(grant));
    }
  }
  return canonical(view);
}

// Where the user volume is mounted, which the paths below are on.
inline constexpr std::string_view kUserVolume = "/User";

// A path below /User that no file view lets be written, however its grants name it, so
// a program confined to a view cannot plant code or policy that an unconfined one later follows.
// See services/files.md#file-views.
struct ProtectedPath {
  std::string_view path;
};

// The settings, which hold what sandbox profiles allow, the bundles, and what the Policy service
// keeps of what a person approved applications to do and the files given to them: the system's
// own policy, which changes only through the trusted path (security.md), so not even a file a
// person chose in a file dialog there is written. The home directory's dot entries are kept out of
// confined views as FileView::home says.
inline constexpr ProtectedPath kProtected[] = {{"/Settings"}, {"/Apps"}, {"/State/Policy"}};

// Dot entries in the home directory that programs of the system read as they start, with the
// program, as a person knows it, that a save dialog names when one is chosen. Any other dot entry
// is kept out of a confined view alike, as configuration some program reads.
struct StartupFile {
  std::string_view name;
  std::string_view reader;
};
inline constexpr StartupFile kStartupFiles[] = {
    {".zshrc", "zsh"},   {".zshenv", "zsh"}, {".zprofile", "zsh"},  {".zlogin", "zsh"},
    {".zlogout", "zsh"}, {".ssh", "ssh"},    {".gitconfig", "git"}, {".config", "git"},
};

// The dot entry directly in the home directory that `path` is at or below, with the namespace's
// links resolved in it, and the program that reads it as it starts where kStartupFiles knows one;
// false if it is in none.
inline bool homeDotEntry(std::string_view path, std::string &entry, std::string_view &reader) {
  FileView view;
  view.home = std::string(kUserVolume) + "/Home";
  if (!inHomeDotEntry(view, path)) {
    return false;
  }
  auto name = components(path)[components(view.home).size()];
  entry = view.home + "/" + std::string(name);
  reader = {};
  for (const auto &startup : kStartupFiles) {
    if (sameName(startup.name, name)) {
      reader = startup.reader;
    }
  }
  return true;
}

// Paths below /User that are missing from every file view, whatever its grants say:
// where the key agent keeps the person's keys, which programs use through it and never read. See
// services/keys.md#the-store.
inline constexpr std::string_view kHidden[] = {"/State/KeyAgent"};

// `view` with everything at or below each of `paths` missing: grants there are dropped, and one
// above it is cut off by a hidden grant at it. A full view becomes the whole namespace with those
// taken out.
inline FileView hide(FileView view, const std::vector<std::string> &paths) {
  if (paths.empty()) {
    return view;
  }
  if (view.full) {
    view.full = false;
    view.grants = {{"/", true}};
  }
  for (const auto &path : paths) {
    std::erase_if(view.grants, [&](const FileGrant &grant) { return holds(path, grant.path); });
    if (covered(view, path)) {
      view.grants.push_back({path, false, true});
    }
  }
  return canonical(std::move(view));
}

// Where kHidden's paths are on a volume mounted at `mount`.
inline std::vector<std::string> hiddenAt(std::string_view mount) {
  std::vector<std::string> paths;
  for (auto suffix : kHidden) {
    paths.push_back(std::string(mount) + std::string(suffix));
  }
  return paths;
}

// The protected path `path` is at or below, with the namespace's links resolved in it; null if
// none.
inline const ProtectedPath *protectedAt(std::string_view path) {
  for (const auto &guarded : kProtected) {
    if (holds(std::string(kUserVolume) + std::string(guarded.path), path)) {
      return &guarded;
    }
  }
  return nullptr;
}

// `view` as the namespace serves it, with the namespace's links already resolved in its grants'
// paths. Nothing at or below a protected path is writable: a grant
// there is made read-only, and one above it that would let it be written is cut off by a read-only
// one at it. Nothing at or below a hidden path is seen: grants there are dropped, and one above it
// is cut off by a hidden grant at it. The home directory's dot entries are seen only where a grant
// names them, and written only where a person chose the file (FileView::home).
inline FileView protect(FileView view) {
  if (view.full) {
    return view;
  }
  view.home = std::string(kUserVolume) + "/Home";
  std::vector<FileGrant> cut;
  for (const auto &guarded : kProtected) {
    auto path = std::string(kUserVolume) + std::string(guarded.path);
    for (auto &grant : view.grants) {
      if (holds(path, grant.path)) {
        grant.write = false;
      }
    }
    const auto *deciding = governing(view, path);
    if (deciding && !deciding->hidden && deciding->write) {
      cut.push_back({std::move(path), false});
    }
  }
  return hide(widen(std::move(view), cut), hiddenAt(kUserVolume));
}

// Paths below /User that no program reaches without the scope of `vfs` naming it,
// whatever its view, the whole namespace's included: the key agent's store, missing without
// `vfs:keys`, and what the Policy service keeps of what a person approved, read only without
// `vfs:policy`. Only the system's manifests give either, and full access covers neither, so
// neither a confined program nor one a person runs reads the person's keys or answers for them.
// A confined view keeps them as protect() does too. The boot partitions are guarded alike, by
// mount rather than by path (kBootScope). See services/files.md#file-views.
struct GuardedPath {
  std::string_view path;
  std::string_view scope;
  bool hidden;
};

// The scope of `vfs` that reaches the key store, in /User and in its mounted snapshots.
inline constexpr std::string_view kKeysScope = "keys";

inline constexpr GuardedPath kGuarded[] = {{"/State/KeyAgent", kKeysScope, true},
                                           {"/State/Policy", "policy", false}};

// The scope of `vfs` that lets a connection change the boot partitions: the EFI system partitions
// firmware starts the machine from, which hold the loader, the kernel, the boot archive naming the
// system volume and the command line. Without it, each one's mount is read only, whatever the
// connection's view, the whole namespace's included (guardMounts). Only the system's manifests give
// it, and full access does not, so neither a confined program nor one a person runs changes what
// the machine starts. See services/files.md#boot-partitions.
inline constexpr std::string_view kBootScope = "boot";

// The guarded paths that `scopes` do not reach, as the grants that hide them or make them read
// only.
inline std::vector<FileGrant> guards(const std::vector<std::string> &scopes) {
  std::vector<FileGrant> grants;
  for (const auto &guarded : kGuarded) {
    if (std::find(scopes.begin(), scopes.end(), guarded.scope) == scopes.end()) {
      grants.push_back(
          {std::string(kUserVolume) + std::string(guarded.path), false, guarded.hidden});
    }
  }
  return grants;
}

// The whole namespace as the namespace serves it to a program holding `scopes` of `vfs`: every path
// from the root, as writable as each mount allows, with each guarded path the scopes do not reach
// missing or read only, whether or not the user volume is mounted yet. The whole view itself when
// they reach every one and kBootScope; otherwise it is not, since the namespace guards the boot
// partitions in the view as they come and go.
inline FileView guarded(const std::vector<std::string> &scopes) {
  FileView view;
  auto reaching = std::find(scopes.begin(), scopes.end(), kBootScope) != scopes.end();
  view.grants = guards(scopes);
  if (reaching && view.grants.empty()) {
    return view;
  }
  view.full = false;
  view.grants.push_back({"/", true});
  return canonical(std::move(view));
}

// Whether `path`, with the namespace's links resolved in it, is a folder that no program may be
// given whole, by a person choosing it or by a bundle's manifest: one holding /User/State, where
// every application's data is, or within it, which / and /User hold; and /Volumes, which holds
// every other volume, those attached later included. One volume there may be given.
// See services/open.md#chosen-folders.
inline bool withheld(std::string_view path) {
  auto state = std::string(kUserVolume) + "/State";
  return holds(path, state) || holds(state, path) || same(path, "/Volumes");
}

// Whether `path` is such a folder for what it holds of the snapshot of the user volume mounted at
// `snapshot`: one holding the applications' data in it or within that, and the home directory in
// it, whose dot entries a view keeps out only in /User/Home (FileView::home). A folder in that home
// directory may be given.
inline bool withheldIn(std::string_view snapshot, std::string_view path) {
  auto state = std::string(snapshot) + "/State";
  return holds(path, state) || holds(state, path) || same(path, std::string(snapshot) + "/Home");
}

// `view` with nothing at or below any of `mounts`, the mount points of boot partitions, writable,
// as the namespace serves a connection not given kBootScope, but a file a person chose: a grant
// there is made read only unless it is chosen, which only the Open service gives, once the person
// allowed it on the trusted path (services/open.md#the-powerbox), and one above a mount point that
// would let it be written is cut off by a read-only one at it. A full view becomes the whole
// namespace with those cut off.
inline FileView guardMounts(FileView view, const std::vector<std::string> &mounts) {
  if (mounts.empty()) {
    return view;
  }
  if (view.full) {
    view.full = false;
    view.grants = {{"/", true}};
  }
  std::vector<FileGrant> cut;
  for (const auto &mount : mounts) {
    for (auto &grant : view.grants) {
      if (holds(mount, grant.path) && !grant.chosen) {
        grant.write = false;
      }
    }
    const auto *deciding = governing(view, mount);
    if (deciding && !deciding->hidden && deciding->write) {
      cut.push_back({mount, false});
    }
  }
  return widen(std::move(view), cut);
}
} // namespace view
} // namespace desktop::filesystem
