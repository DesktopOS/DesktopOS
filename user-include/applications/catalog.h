/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   Application catalog
 **********************************************************/
#pragma once
#include <desktop/export.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace desktop::base {
class Executor;
}

namespace desktop::applications {

// Where the catalog looks. Tests point these at a directory of their own.
struct Roots {
  // The system's package manifests, and the directory holding the programs they name.
  std::string manifests = "/Desktop/Manifests";
  std::string system = "/Desktop/Apps";

  // The system's command-line programs and helpers, and its services, whose names no bundle may be
  // installed under either.
  std::string tools = "/Desktop/Tools";
  std::string services = "/Desktop/Services";

  // The user volume's bundles, each a directory holding a program of the same name.
  std::string user = "/User/Apps";

  // The system's application icons, which a system program's entries name theirs in. A bundle's are
  // its own, in kBundleIcons inside it.
  std::string icons = "/Desktop/Icons/Apps.icons";

  // Where the Policy service keeps the entries applications keep for themselves: kKeptEntries, and
  // the icon sets they name in kKeptIcons. See services/open.md#kept-entries.
  std::string kept = "/User/State/Policy";
};

// The file of kept entries and the folder of their icon sets, in Roots::kept, and the name each
// entry's icon has in its set.
inline constexpr const char *kKeptEntries = "Entries.json";
inline constexpr const char *kKeptIcons = "Entries";
inline constexpr const char *kKeptIcon = "icon";

// What a window opened for an entry its program keeps is for (Compositor.createWindow's `entry`):
// the program as the Loader names it, kEntrySeparator, then the entry's id. No program's name or
// path holds the separator, since a path has no empty component, so where windows go back to,
// Quick Launch and the current window know the entry as an application of its own. See
// services/windows.md#where-windows-go-back-to.
inline constexpr std::string_view kEntrySeparator = "//";

inline std::string entryIdentity(std::string_view application, std::string_view id) {
  return std::string(application) + std::string(kEntrySeparator) + std::string(id);
}

// The program an entry's identity is of, or for a program's own name or path, that.
inline std::string programOf(std::string_view identity) {
  return std::string(identity.substr(0, identity.find(kEntrySeparator)));
}

// The name of a bundle's own icon set, beside its program, compiled with the SDK's mkicons.py.
inline constexpr const char *kBundleIcons = "Icons.icons";

// Where an entry's icon is: the compiled set it is in and its name there. Both empty when the entry
// names none.
struct IconSource {
  std::string set;
  std::string name;

  bool operator==(const IconSource &) const = default;
};

// One launch entry of an installed program: a row the launcher shows. See
// apps/shell/launcher.md#application-entries.
struct Entry {
  std::string name;

  // The program as its manifest names it, and the absolute path that starts it: under
  // Roots::system for a system program, the bundle's program for a bundle. Launching by the path
  // runs what is listed, whatever a bare name would resolve to.
  std::string program;
  std::string path;

  std::vector<std::string> arguments;
  std::vector<std::string> keywords;

  // An icon's name, or empty for the generic one. A bundle's icons are its own.
  std::string icon;

  // The bundle's directory, or empty for a system program.
  std::string bundle;

  // For an entry the program keeps for itself rather than declares, the id it keeps it by, which
  // Open.application names it by; empty for one of its manifest's. Its icon is then the name of
  // the icon set in Roots::kept that holds it.
  std::string kept;

  // What the person's choices name it by (settings/launching.h): its program's identity
  // (security.md#identity), a system program's name or the path of a bundle's, followed by each of
  // its arguments after a space, or for an entry the program keeps, the entry's (entryIdentity),
  // which keeping it again with other arguments does not change.
  std::string identity() const {
    auto identity = bundle.empty() ? program : path;
    if (!kept.empty()) {
      return entryIdentity(identity, kept);
    }
    for (const auto &argument : arguments) {
      identity += ' ' + argument;
    }
    return identity;
  }

  bool operator==(const Entry &) const = default;
};

// An installed program that opens files or URLs, as its manifest's `opens` declares, or an entry
// it keeps for itself that opens some: one the Open service may choose for them. See
// services/open.md#handlers.
struct Handler {
  // The program as people see it (nameOf); for an entry it keeps, the entry's name.
  std::string name;

  // The program as its manifest names it, the absolute path that starts it, and the bundle's
  // directory, as for an Entry.
  std::string program;
  std::string path;
  std::string bundle;

  // The media types and URL schemes it opens, as declared, and the extensions of files related to
  // the files it opens, which it is given beside them (services/open.md#related-files).
  std::vector<std::string> types;
  std::vector<std::string> schemes;
  std::vector<std::string> related;

  // For an entry the program keeps for itself, the id it keeps it by and the entry's arguments,
  // which the program is opened with before the intent; empty for what its manifest declares.
  std::string kept;
  std::vector<std::string> arguments;

  // What the person's choices name it by, its identity (security.md#identity): its name for a
  // system program, the path of its program for a bundle, and for an entry it keeps the entry's
  // identity (entryIdentity).
  std::string application() const {
    auto program = bundle.empty() ? this->program : path;
    return kept.empty() ? program : entryIdentity(program, kept);
  }

  bool operator==(const Handler &) const = default;
};

// An installed bundle that is a media extension, as its manifest's `media` section declares: the
// containers it reads and the codecs it decodes for Previewer, of those the system has names for
// (<media/streams.h>). See library/media/extensions.md.
struct Extension {
  // The program as people see it (nameOf).
  std::string name;

  // The program as its manifest names it, the absolute path that starts it, and the bundle's
  // directory, as for an Entry.
  std::string program;
  std::string path;
  std::string bundle;

  // Media types of containers, and codecs by their manifest names, each known to the system.
  std::vector<std::string> reads;
  std::vector<std::string> decodes;
  // What else its manifest claims, which the system has no name for and so never asks it for.
  std::vector<std::string> unknown;

  bool operator==(const Extension &) const = default;
};

// An installed bundle that provides a network tunnel, as its manifest's `tunnel` section declares,
// which the network service has started while system.network's `tunnels` names it. See
// services/network.md#providers.
struct TunnelProvider {
  // The program as people see it (nameOf).
  std::string name;

  // The program as its manifest names it, the absolute path that starts it, and the bundle's
  // directory, as for an Entry.
  std::string program;
  std::string path;
  std::string bundle;

  // What it is started with, after the program's name.
  std::vector<std::string> arguments;

  bool operator==(const TunnelProvider &) const = default;
};

// An installed bundle that is a Linux tool, as its manifest's `linux` section declares: a command
// in an image's environment, which runs in a Linux guest of the bundle's own. See
// services/vms.md#linux-tools.
struct LinuxTool {
  // The bundle's name, and the absolute path of its program, which is its identity.
  std::string program;
  std::string path;

  // The image and the command in it, which the arguments it is opened with follow.
  std::string image;
  std::vector<std::string> command;

  // The sandbox profile the host's commands its programs run have, where the person allows them, or
  // empty for none.
  std::string desktop;

  // What its manifest declares it uses.
  std::vector<std::string> uses;

  bool operator==(const LinuxTool &) const = default;
};

// A service of the system's that serves a bar item, and whether its manifest declares
// `windows:interrupt`, so the item's status may interrupt a person.
struct BarService {
  std::string name;
  bool interrupts = false;

  bool operator==(const BarService &) const = default;
};

// Every launch entry and handler of the programs installed on the system volume and in bundles
// under Roots::user, read from their manifests' `application` sections, and the entries those
// programs keep for themselves (services/open.md#kept-entries).
//
// Only installed bundles are read (library/loader.md#installed-bundles): one without a manifest is
// left out, and so, with a problem saying why, is one named like a program of the system's, which
// bare names start instead. A manifest whose `application` section is invalid, a bundle manifest
// the Loader would refuse, and a system manifest naming a program the system's Apps directory does
// not hold are left out too, each with a problem saying why. So is an entry a program keeps for
// itself that is malformed, whose program is not installed, or that is named like a program of the
// system's or one of its entries.
//
// Reads with the C library, on the calling thread, like the settings Registry. Built on the build
// machine too, so it is tested there.
class Export Catalog {
public:
  explicit Catalog(Roots roots = {});

  // Reads the system's manifests on the first call, since the system volume is sealed, and the
  // bundles' on every call. True if the entries, handlers, extensions or tunnel providers changed.
  bool read();

  // In order of name, ignoring case, then path.
  const std::vector<Entry> &entries() const { return entries_; }
  const std::vector<Handler> &handlers() const { return handlers_; }

  // The media extensions installed in bundles under Roots::user, in order of path. A name a
  // manifest's `media` section gives that the system does not know is in `unknown`, and a problem.
  const std::vector<Extension> &extensions() const { return extensions_; }

  // The tunnel providers installed in bundles under Roots::user, in order of path. One whose
  // manifest does not declare `network:tunnel` is left out, with a problem, since it could provide
  // none.
  const std::vector<TunnelProvider> &tunnels() const { return tunnels_; }

  // What the last read left out, one sentence each.
  const std::vector<std::string> &problems() const { return problems_; }

  // The bundle directories the last read found, installed or not.
  const std::vector<std::string> &bundles() const { return bundles_; }

  // Every directory under Roots::user the last read looked in, including those that are not
  // bundles because they do not hold their program, in order. What a Watcher follows.
  const std::vector<std::string> &directories() const { return directories_; }

  // The services the system's manifests declare that serve bar items, named with the prefix
  // "bar.", in order of name. Only the system's: a bundle provides no services. See
  // library/bar/README.md.
  const std::vector<BarService> &barItems() const { return barItems_; }

  const Roots &roots() const { return roots_; }

  // Where an entry's icon is.
  IconSource iconOf(const Entry &entry) const;

  // The first of its manifest's entries naming an icon of the program a window belongs to, which
  // the Loader names by its name for a program under /Desktop and by its path for a bundle
  // (services/windows.md), or the first of them, or null. Entries it keeps for itself are not
  // its own icon. For an entry's identity (entryIdentity), the entry the program keeps by that id,
  // or the program's own when it keeps none.
  const Entry *forProgram(std::string_view application) const;

  // The name people know an application by, named as forProgram names it: its manifest's
  // `application` name, else its first launch entry's, else its program's own (loader::shownName).
  // Empty for one with no manifest the last read found, which is then known by its program's name.
  // An entry's identity names its program.
  std::string nameOf(std::string_view application) const;

  // What to call an application where it is told from others, as in a list or as it interrupts: for
  // an entry's identity the entry's name, as the launcher lists it, and otherwise nameOf's or its
  // program's name.
  std::string titleOf(std::string_view application) const;

  // Whether the application, named as forProgram names it, declares `"instances": "single"`, so
  // that the Open service gives its running instance each later opening
  // (services/open.md#single-instances).
  bool single(std::string_view application) const;

  // What single() would answer after a read(), from only what decides it: the system's manifests,
  // read once, for a name, and for a path the manifest of the installed bundle whose program it is.
  // For a caller asking about one application, as the Open service is when a program claims its
  // instance, for which reading every bundle would cost far more. Leaves what the other calls
  // return as the last read() left it.
  bool readSingle(std::string_view application);

  // The Linux tool whose program is at `application`, in any case, or none if that is no installed
  // bundle's program or one with no `linux` section. Reads its manifest as it is now, as readSingle
  // does.
  std::optional<LinuxTool> readLinuxTool(std::string_view application) const;

  // Whether the system has a program named `name`, in Roots::system, Roots::tools or
  // Roots::services, so that no bundle of that name is installed.
  bool reserved(std::string_view name) const;

private:
  // The system's manifests, the first time.
  void readSystem();

  // The entries programs keep for themselves, adding to `entries` those of an application the
  // system has or `installed` holds, by its program's path with its manifest's name for it, and to
  // `handlers` those of them that open anything.
  void readKept(const std::map<std::string, std::string> &installed, std::vector<Entry> &entries,
                std::vector<Handler> &handlers, std::vector<std::string> &problems) const;

  Roots roots_;
  bool systemRead_ = false;
  std::vector<Entry> system_;
  std::vector<Handler> systemHandlers_;
  std::vector<std::string> systemProblems_;
  std::vector<BarService> barItems_;
  // Each system program's name, with the name people know it by.
  std::vector<std::pair<std::string, std::string>> systemNames_;

  // The applications declaring a single instance: system programs by name, bundles by path.
  std::vector<std::string> systemSingle_;
  std::vector<std::string> single_;

  std::vector<Entry> entries_;
  std::vector<Handler> handlers_;
  std::vector<Extension> extensions_;
  std::vector<TunnelProvider> tunnels_;
  // Each installed bundle's program, by its path, with the name people know it by.
  std::map<std::string, std::string, std::less<>> names_;
  std::vector<std::string> problems_;
  std::vector<std::string> bundles_;
  std::vector<std::string> directories_;
};

// Rereads a Catalog when a name under Roots::user changes, the manifest or program in one of the
// directories there does, or the file of kept entries does, and calls `changed` when its entries
// did. So once the last step is made,
// what it lists matches a bundle copied in, replaced or removed in steps, as rsync does each file.
// Reads once at construction, without calling `changed`, and after that on a thread of its own, so
// the executor's goes on meanwhile. Problems are logged when they first appear.
//
// Runs on the executor it is given, which must be the thread that owns the catalog. Each read
// replaces the catalog whole, so pointers into it last until the executor next runs, and its owner
// does not read it again itself. Uses libbase-cpp, so it is not part of the host build.
class Export Watcher {
public:
  Watcher(base::Executor &executor, Catalog &catalog, std::function<void()> changed);

  // Stops following, waiting for a read that has begun. `changed` is not called again.
  ~Watcher();

  Watcher(const Watcher &) = delete;
  Watcher &operator=(const Watcher &) = delete;

  struct State;

private:
  std::shared_ptr<State> state_;
};

} // namespace desktop::applications
